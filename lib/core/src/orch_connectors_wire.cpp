#include "nimbus/orch/connectors_wire.h"
#include "nimbus/orch/model_family.h"   // isMistralLarge4 - the Large 4 alias table
#include "nimbus/orch/mcp_client.h"   // slugifyServer
#include "nimbus/orch/connector_grant.h"   // attachBuiltinsOnly - whose request it is (CUM-828)
#include "nimbus/orch/provider_slots.h"   // kProviderSlots - the keyed walk past the priority list

#include <cstring>   // std::strcmp (provider match, connector tools[] scan)

#include "nimbus/util/sha256.h"   // mistralKeyTag: a key fingerprint, never the key

namespace nimbus {
namespace orch {

// ---- known catalog -----------------------------------------------------------
// Compact Tier-1 set (+ Mistral built-ins). Descriptions stay one-line; the rich
// per-connector setup recipe lives in docs/connectors.md (docsSlug anchors it).
static const KnownConnector kKnown[] = {
    // caps verified LIVE against api.githubcopilot.com/mcp/ tools/list
    // (2026-08-13, 44 tools): create_repository + push_files/create_or_update_file
    // ARE exposed; Actions and Gists are NOT; releases are read-only.
    {"github", "GitHub", "openai,anthropic,mistral", "mcp", "",
     "GitHub PAT (ghp_…)",
     "Issues, pull requests, code search, new repositories and files.", "github",
     "MCP (OpenAI/Anthropic, toolset verified live): read + write issues/PRs/"
     "code+commit search, CREATE repositories, and push file contents via the "
     "GitHub API (the PAT needs repo scope; only repos the token/app can access "
     "- private repos otherwise return 'not accessible'); no Actions or Gists "
     "tools; releases are read-only. Mistral (Studio github_app): toolset "
     "unverified - confirm a write tool exists before promising it. It cannot "
     "CLONE, BUILD, or RUN code.",
     "https://api.githubcopilot.com/mcp/"},
    // Ruling 748: the five apps Mistral holds (kind "connector", Mistral first) have one way, the accounts found with the
    // Mistral key, where only reading tools are given to the assistant: so that is what the one line promises.
    {"gmail", "Gmail", "mistral,openai", "connector", "connector_gmail",
     "OAuth refresh token (minted off-device)",
     "Read and search your mail.", "gmail",
     "Mistral (Studio): draft/read/search/label ONLY - NO send tool. OpenAI "
     "(first-party connector_gmail): READ-ONLY - read/search/profile, NO send, NO "
     "draft. You cannot SEND email on any provider - draft it and ask the owner "
     "to send; never claim an email was sent."},
    {"gcal", "Google Calendar", "mistral,openai", "connector", "connector_googlecalendar",
     "OAuth refresh token (minted off-device)",
     "Read your calendar.", "google-calendar", ""},
    {"gdrive", "Google Drive", "mistral,openai", "connector", "connector_googledrive",
     "OAuth refresh token (minted off-device)",
     "Find and read the files in your Drive.", "google-drive",
     "Mistral (Studio): create + read + copy - NO share (can't grant access to an "
     "email) and NO edit of an existing doc. OpenAI (first-party connector_googledrive): "
     "READ-ONLY - search/read/fetch, NO create/edit/share."},
    {"notion", "Notion", "mistral,openai,anthropic", "mcp", "",
     "Internal Integration token (secret_…)",
     "Find and write pages and databases.", "notion",
     "create/read/update/delete pages - verified. Pages must be shared with the "
     "integration first.",
     "https://mcp.notion.com/mcp", true},
    // CUM-514 (L20 docs audit): Slack runs as a Mistral Studio connector, attached
    // by connector_id with NO device secret (the old "Bot token (xoxb-...)" hint
    // asked for a credential nothing reads).
    {"slack", "Slack", "mistral", "connector", "",
     "None on the device - connect Slack in your Mistral account",
     "Read and search messages.", "slack", ""},
    // In Mistral two connectors, outlook and outlook_calendar.
    {"outlook", "Outlook", "mistral", "connector", "",
     "None on the device - connect Outlook in your Mistral account",
     "Read your Outlook mail and calendar.", "outlook", ""},
    {"linear", "Linear", "openai,anthropic,mistral", "mcp", "",
     "Linear API key (Bearer)",
     "Find, create, and update issues and projects.", "linear", "",
     "https://mcp.linear.app/mcp", true},
    // Lane E2-SIGN1: services with a public tool server of their own, each looked at on its own pages on 1 Jan 2027: the
    // address, that a sign-in in the browser is offered, and that a program may register itself for it.
    {"atlassian", "Jira and Confluence", "any", "mcp", "", "",
     "Find, read, and write Jira issues and Confluence pages.", "atlassian", "",
     "https://mcp.atlassian.com/v1/mcp/authv2", true},
    {"sentry", "Sentry", "any", "mcp", "", "",
     "Look into errors and issues of your projects.", "sentry", "",
     "https://mcp.sentry.dev/mcp", true},
    {"stripe", "Stripe", "any", "mcp", "", "",
     "Look up and manage customers, payments, and invoices.", "stripe", "",
     "https://mcp.stripe.com", true},
    {"airtable", "Airtable", "any", "mcp", "", "",
     "Read and change the records of your bases.", "airtable", "",
     "https://mcp.airtable.com/mcp", true},
    {"todoist", "Todoist", "any", "mcp", "", "",
     "Find, add, and complete tasks.", "todoist", "",
     "https://ai.todoist.net/mcp", true},
    {"calendly", "Calendly", "any", "mcp", "", "",
     "See event types and meetings, and book them.", "calendly", "",
     "https://mcp.calendly.com", true},
    {"fastmail", "Fastmail", "any", "mcp", "", "",
     "Read and write email, contacts, and calendar events.", "fastmail", "",
     "https://api.fastmail.com/mcp", true},
    {"zapier", "Zapier", "any", "mcp", "",
     "Connection token from mcp.zapier.com",
     "The actions of other apps that you pick in Zapier.", "zapier", "",
     "https://mcp.zapier.com/api/v1/connect"},
    // Mistral hosted built-ins - no secret on device (authenticated in Studio).
    {"web_search", "Web Search (Mistral built-in)", "mistral", "builtin", "",
     "None - runs with your Mistral key",
     "Hosted web search with citations, on your own turns.", "mistral-builtins", ""},
    // The Code sandbox switch (Abilities) is its only control
    // (applyCodeSandbox): the web page shows no card for it. The entry stays for
    // the caps line and the docs anchor.
    {"code_interpreter", "Code Interpreter (hosted Python)", "mistral,openai", "builtin", "",
     "None - turn on Code sandbox under Abilities",
     "Hosted Python that can make files such as charts and PDFs. Turn it on with "
     "Code sandbox under Abilities.",
     "mistral-builtins",
     "Mistral: images/text output only - its sandbox ERRORS on PDF/CSV files. "
     "OpenAI: full file output INCLUDING PDF. For a PDF use the route the "
     "TO DELIVER A PDF line names."},
    {"image_generation", "Image Generation (Mistral built-in)", "mistral", "builtin", "",
     "None - runs with your Mistral key",
     "Hosted image generation.", "mistral-builtins", ""},
    {"document_library", "Document Library (Mistral built-in)", "mistral", "builtin", "",
     "None - uses the Libraries you make in Mistral Studio",
     "Hosted RAG over your Studio document library.", "mistral-builtins", ""},
};

const KnownConnector* knownConnectors(int& countOut) {
  countOut = (int)(sizeof(kKnown) / sizeof(kKnown[0]));
  return kKnown;
}

// ---- blob parse (no silent drop) ---------------------------------------------

bool connectorOn(JsonVariantConst v) { return (v | 0) != 0 || (v | false); }

ConnectorInfo connectorEntry(JsonObjectConst c) {
  ConnectorInfo ci;
  ci.name        = (const char*)(c["name"] | "");
  ci.prov        = (const char*)(c["prov"] | "any");
  ci.kind        = (const char*)(c["kind"] | "mcp");
  ci.url         = (const char*)(c["url"]  | "");
  ci.connectorId = (const char*)(c["cid"]  | "");
  const char* ty = c["type"] | "";
  ci.type        = ty[0] ? ty : ci.name;      // type defaults to name (match list())
  ci.enabled     = connectorOn(c["en"]);
  ci.deviceDialed = c["dev"].as<bool>();       // false for 0, false, null and no mark, true for anything else
  ci.approved    = (c["appr"] | 0) != 0;
  ci.hasToken    = ((const char*)(c["tok"] | ""))[0] != 0;
  ci.hasOauth    = !c["oauth"].isNull();
  ci.ownOnly     = connectorOn(c["own"]);
  for (JsonVariantConst t : c["free"].as<JsonArrayConst>())
    if (t.is<const char*>() && ci.freeTools.size() < ConnectorInfo::kMaxFree) ci.freeTools.push_back(t.as<std::string>());
  return ci;
}

ConnectorInfo connectorCard(JsonObjectConst c, JsonObject out) {
  const ConnectorInfo ci = connectorEntry(c);
  out["name"] = ci.name;
  out["prov"] = ci.prov;
  out["kind"] = ci.kind;
  out["url"]  = ci.url;
  out["cid"]  = ci.connectorId;
  out["type"] = c["type"] | "";
  out["en"]   = (int)ci.enabled;
  out["dev"]  = (int)ci.deviceDialed;
  if (!c["appr"].isNull()) out["appr"] = (int)ci.approved;
  out["hasTok"]   = ci.hasToken;
  out["hasOauth"] = ci.hasOauth;
  if (ci.ownOnly) out["own"] = 1;
  for (const std::string& t : ci.freeTools) out["free"].add(t);
  return ci;
}

int parseConnectorsJson(const char* blobJson, std::vector<ConnectorInfo>& out,
                        int maxN, int* totalEntries) {
  out.clear();
  if (totalEntries) *totalEntries = 0;
  if (!blobJson || !blobJson[0] || maxN <= 0) return 0;
  JsonDocument d;
  if (deserializeJson(d, blobJson)) return 0;   // malformed blob: no connectors
  JsonArrayConst arr = d.as<JsonArrayConst>();
  if (arr.isNull()) return 0;                    // not an array
  if (totalEntries) *totalEntries = (int)arr.size();
  int n = 0;
  for (JsonObjectConst c : arr) {
    if (n >= maxN) break;   // caller compares n to *totalEntries to see the drop
    ConnectorInfo ci = connectorEntry(c);
    if (ci.name.empty()) continue;              // nameless: skipped, still counted
    for (const ConnectorInfo& before : out) ci.nameTaken = ci.nameTaken || before.name == ci.name;
    if (ci.nameTaken) ci.hasToken = ci.hasOauth = false;
    out.push_back(std::move(ci));
    n++;
  }
  return n;
}

// ---- helpers -----------------------------------------------------------------
static bool provMatches(const ConnectorInfo& c, const char* prov) {
  return c.enabled && (c.prov == prov || c.prov == "any");
}

// ---- prov routing guard (CUM-255) -------------------------------------------
namespace {

std::string lowerStr(std::string s) {
  for (char& ch : s)
    if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
  return s;
}

// Extract the lowercased host from an http/https URL. Returns "" if the scheme
// is not http(s) or the URL has no host. Strips the port and any IPv6 brackets.
std::string hostOf(const std::string& url) {
  std::string::size_type sep = url.find("://");
  if (sep == std::string::npos) return "";
  std::string scheme = lowerStr(url.substr(0, sep));
  if (scheme != "http" && scheme != "https") return "";
  std::string rest = url.substr(sep + 3);
  std::string::size_type end = rest.find_first_of("/?#");  // authority ends at path/query/fragment
  std::string hostport = (end == std::string::npos) ? rest : rest.substr(0, end);
  std::string::size_type at = hostport.rfind('@');       // strip user:pass@ userinfo
  if (at != std::string::npos) hostport = hostport.substr(at + 1);
  if (!hostport.empty() && hostport[0] == '[') {         // [IPv6]:port
    std::string::size_type close = hostport.find(']');
    return close == std::string::npos ? "" : lowerStr(hostport.substr(1, close - 1));
  }
  std::string::size_type colon = hostport.find(':');     // host:port
  if (colon != std::string::npos) hostport = hostport.substr(0, colon);
  std::string h = lowerStr(hostport);
  if (h.size() > 1 && h.back() == '.') h.pop_back();     // drop a trailing FQDN dot
  return h;
}

// Parse a dotted-quad into four octets; false if `h` is not a bare IPv4 literal.
bool parseIPv4(const std::string& h, int oct[4]) {
  int n = 0, val = 0, digits = 0;
  for (std::string::size_type i = 0; i <= h.size(); i++) {
    char ch = (i < h.size()) ? h[i] : '.';
    if (ch == '.') {
      if (digits == 0 || n >= 4) return false;
      oct[n++] = val; val = 0; digits = 0;
    } else if (ch >= '0' && ch <= '9') {
      val = val * 10 + (ch - '0');
      if (val > 255 || ++digits > 3) return false;
    } else {
      return false;   // any non-digit, non-dot char => not an IPv4 literal
    }
  }
  return n == 4;
}

bool hasSuffix(const std::string& s, const char* suf) {
  const std::string t(suf);
  return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

// RFC-1918 / loopback / link-local / unspecified IPv4.
bool privateIPv4(const int o[4]) {
  return o[0] == 127 || o[0] == 10 || o[0] == 0 ||
         (o[0] == 172 && o[1] >= 16 && o[1] <= 31) ||
         (o[0] == 192 && o[1] == 168) ||
         (o[0] == 169 && o[1] == 254);
}

int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Parse a non-empty base-10 or base-16 digit string into v; false on any bad digit.
bool parseUint(const std::string& s, int base, unsigned long& v) {
  v = 0;
  for (char c : s) {
    int d = (base == 16) ? hexDigit(c) : ((c >= '0' && c <= '9') ? c - '0' : -1);
    if (d < 0) return false;
    v = v * base + d;
  }
  return !s.empty();
}

// A bare-integer / 0x-hex host (`3232235521`, `0x7f000001`) is an obfuscated
// IPv4 - no legitimate hostname is all digits - so decode it to octets. Returns
// false when `h` is not one of those numeric forms.
bool numericHostToIPv4(const std::string& h, int oct[4]) {
  unsigned long v = 0;
  const bool hex = (h.rfind("0x", 0) == 0 || h.rfind("0X", 0) == 0);
  const bool ok = hex ? (h.size() >= 3 && h.size() <= 10 && parseUint(h.substr(2), 16, v))
                      : (h.size() <= 10 && parseUint(h, 10, v));
  if (!ok || v > 0xFFFFFFFFul) return false;
  oct[0] = (v >> 24) & 0xFF; oct[1] = (v >> 16) & 0xFF;
  oct[2] = (v >> 8) & 0xFF;  oct[3] = v & 0xFF;
  return true;
}

// The IPv4 embedded in a mapped/compat IPv6 literal (`::ffff:a.b.c.d`, `::a.b.c.d`),
// or "" if there is none. Lets a mapped RFC-1918/loopback address be classified
// by its IPv4 rather than slipping past the IPv6 prefix checks.
std::string embeddedIPv4(const std::string& h) {
  std::string::size_type dot = h.find('.');
  if (dot == std::string::npos) return "";
  std::string::size_type colon = h.rfind(':', dot);
  return colon == std::string::npos ? "" : h.substr(colon + 1);
}

// True for the loopback (`::1` and any zero-run spelling like `0:0:0:0:0:0:0:1`)
// or the unspecified `::` address. Errs closed on exotic all-but-one-zero forms.
bool ipv6Loopbackish(const std::string& h) {
  std::string digits;
  for (char ch : h) if (ch != ':') digits += ch;
  std::string::size_type nz = digits.find_first_not_of('0');
  return nz == std::string::npos || digits.substr(nz) == "1";
}

// Loopback / unique-local (fc00::/7) / link-local (fe80::/10) IPv6 literal,
// including IPv4-mapped forms that re-encode a private address.
bool privateIPv6(const std::string& h) {
  if (h.find(':') == std::string::npos) return false;   // not an IPv6 literal
  std::string emb = embeddedIPv4(h);
  if (!emb.empty()) { int o[4]; return parseIPv4(emb, o) && privateIPv4(o); }
  if (h.rfind("fc", 0) == 0 || h.rfind("fd", 0) == 0) return true;         // ULA fc00::/7
  if (h.rfind("fe", 0) == 0 && h.size() > 2 && h[2] >= '8' && h[2] <= 'b')  // fe80::/10
    return true;
  return ipv6Loopbackish(h);
}

// A host a provider's CLOUD cannot dial: loopback, private/link-local IP (in any
// spelling), the unspecified address, or an mDNS `.local` / localhost name.
bool privateHost(const std::string& h) {
  if (h.empty() || h == "localhost") return true;
  if (hasSuffix(h, ".local") || hasSuffix(h, ".localhost")) return true;
  if (privateIPv6(h)) return true;
  int o[4];
  if (parseIPv4(h, o)) return privateIPv4(o);
  return numericHostToIPv4(h, o) && privateIPv4(o);   // obfuscated integer/hex IPv4
}

// The provider heads an entry can be forwarded to. An unknown/future prov names
// none of them (fail-closed) - the class rule the host test locks.
bool provTargetsAnyHead(const std::string& prov) {
  return prov == "openai" || prov == "anthropic" || prov == "mistral" || prov == "any";
}

}  // namespace

bool urlRoutableToProviderHead(const std::string& url) {
  std::string h = hostOf(url);
  return !h.empty() && !privateHost(h);
}

bool forwardsToProviderHead(const ConnectorInfo& c, const char* head) {
  if (!provMatches(c, head)) return false;              // disabled / wrong prov
  // A device-dialed server left at the default "any" routes to the device's own
  // MCP client - it is never handed to a cloud head (CUM-61: doing so 424'd the
  // turn). An EXPLICIT prov still opts a public server into head-attach.
  if (c.deviceDialed && c.prov == "any") return false;
  // Hard invariant: ANY entry that would put a URL on the wire (a remote MCP, or a
  // connector whose first-party connector_id is absent so its url is emitted as
  // server_url) must carry a URL the cloud can reach. A private URL never leaves
  // the device (CUM-61: it only 424s the head). Keyed on url PRESENCE, not kind, so
  // the connector-with-empty-connector_id path cannot smuggle a LAN url past it.
  if (!c.url.empty() && !urlRoutableToProviderHead(c.url)) return false;
  // A remote MCP server with NO url is nothing to dial: on the OpenAI wire it went
  // out as server_url "" on every request (the old Code Interpreter card saved as
  // openai did exactly this). Mistral reads a non-built-in entry as a Studio
  // connector by name, so only the URL-addressed heads refuse it.
  if (c.kind == "mcp" && c.url.empty() && std::strcmp(head, "mistral") != 0) return false;
  return true;
}

bool onProviderWire(const ConnectorInfo& c, const char* head, const std::string& bearer) {
  if (c.kind == "builtin" || !forwardsToProviderHead(c, head)) return false;
  if (c.kind == "mcp" && c.tools != ConnectorInfo::Tools::NotAsked && c.readers.empty()) return false;
  if (!std::strcmp(head, "anthropic")) return c.kind == "mcp" && !c.url.empty();   // Anthropic = BYO MCP by URL
  // First-party connector_id entries REQUIRE authorization ("Must specify
  // 'authorization' parameter with 'connector_id'" - grid-validated
  // 2026-08-07): attaching one without a token 400s the ENTIRE turn, the
  // same blast radius as the server_label bug below. Enabled-but-unauthed
  // stays a catalog/setup note, never a poisoned request.
  return c.kind != "connector" || !bearer.empty();
}

std::string connectorConfigError(const ConnectorInfo& c) {
  if (c.url.empty()) {
    // An MCP server needs its address (Mistral reads a non-built-in entry as a
    // Studio connector by name, so it is exempt).
    if (c.kind == "mcp" && c.prov != "mistral")
      return "MCP server \"" + c.name + "\" has no URL. Add its https address, or remove it.";
    return "";
  }
  if (urlRoutableToProviderHead(c.url)) return "";       // reachable from a cloud head: fine
  // A device-dialed server is dialed by the device itself, so a private URL is
  // expected and safe there - not a config error. The trap is a NON-device-dialed
  // entry aimed at a provider head (explicit prov or the default "any"): nothing
  // can reach it, so reject the save with the exact next step.
  if (c.deviceDialed || !provTargetsAnyHead(c.prov)) return "";
  // CUM-514 (L20 docs audit): there is no "device-dialed" switch on the web page;
  // the flag is the entry's "dev":1 in the raw JSON editor, then an approval.
  return "MCP server \"" + c.name + "\" has a private or local URL that a "
         "provider's cloud can't reach. Use a public https address, or have the "
         "device connect to it directly: add \"dev\":1 to its entry under Advanced "
         "- edit raw JSON, save, then approve it on its card.";
}

std::string connectorSetError(const std::vector<ConnectorInfo>& cs) {
  for (size_t i = 0; i < cs.size(); i++) {
    const std::string e = connectorConfigError(cs[i]);
    if (!e.empty()) return e;
    for (size_t j = 0; j < i; j++) {
      if (cs[j].name == cs[i].name) return "Two connectors are named \"" + cs[i].name + "\". Rename or remove one, then try again.";
      // Lane E2-SIGN1: the assistant would find the tools of one of them only.
      if (cs[i].kind == "mcp" && cs[j].kind == "mcp" && mcp::slugifyServer(cs[j].name) == mcp::slugifyServer(cs[i].name))
        return "The tools of \"" + cs[j].name + "\" and \"" + cs[i].name + "\" would have the same names. Rename or remove one, then try again.";
    }
  }
  return "";
}

bool connectorPatches(const std::string& text, JsonDocument& list, std::string& error) {
  const size_t from = text.find_first_not_of(" \t\r\n"), to = text.find_last_not_of(" \t\r\n,");
  error = "patch must be a JSON object";
  if (from == std::string::npos || (text[from] != '{' && text[from] != '[')) return false;
  const std::string body = text.substr(from, to + 1 - from);
  if (deserializeJson(list, body[0] == '[' ? body : "[" + body + "]") || list.as<JsonArrayConst>().size() == 0) return false;
  for (JsonVariantConst one : list.as<JsonArrayConst>()) {
    if (!one.is<JsonObjectConst>()) return false;
    if ((one["name"] | "")[0]) continue;
    error = "patch needs a name";
    return false;
  }
  error.clear();
  return true;
}

JsonObject connectorForPatch(JsonArray list, JsonObjectConst patch) {
  const char* name = patch["name"] | "";
  const char* type = patch["type"] | "";
  for (JsonObject o : list)
    if (!std::strcmp(name, o["name"] | "")) return o;
  if (!type[0]) return JsonObject();
  for (JsonObject o : list)
    if (!(o["name"] | "")[0] && !std::strcmp(type, o["type"] | "")) return o;
  return JsonObject();
}

void patchConnector(JsonArray list, JsonObjectConst patch) {
  const auto any = [](const char* key, std::initializer_list<const char*> of) {
    for (const char* one : of)
      if (!std::strcmp(key, one)) return true;
    return false;
  };
  JsonObject dst = connectorForPatch(list, patch);
  const bool moved = !dst.isNull() && patch["url"].is<const char*>() && std::strcmp(patch["url"] | "", dst["url"] | "") != 0;
  if (dst.isNull()) dst = list.add<JsonObject>();
  for (const char* his : {"appr", "free", "own", "tok", "oauth"})
    if (moved) dst.remove(his);
  for (ArduinoJson::JsonPairConst kv : patch) {
    const char* const key = kv.key().c_str();
    const bool blank = kv.value().isNull() || (kv.value().is<const char*>() && !kv.value().as<const char*>()[0]);
    if (blank && any(key, {"tok", "oauth"})) continue;
    if (moved && any(key, {"appr", "free", "own"})) continue;   // no answer comes with the address it is asked about
    dst[kv.key()] = kv.value();
  }
}

void removeConnector(JsonArray list, const char* name, int nth) {
  for (size_t i = 0; i < list.size(); i++) {
    if (std::strcmp(name, list[i]["name"] | "") || nth-- > 0) continue;
    list.remove(i);
    return;
  }
}

// ---- Code sandbox and file delivery (one rule) --------------------------------
static bool isCodeInterpreter(const ConnectorInfo& c) {
  return (c.type.empty() ? c.name : c.type) == "code_interpreter" || c.name == "code_interpreter";
}

void applyCodeSandbox(std::vector<ConnectorInfo>& cs, bool on) {
  std::vector<ConnectorInfo> kept;
  kept.reserve(cs.size() + 2);
  for (ConnectorInfo& c : cs)
    if (!isCodeInterpreter(c)) kept.push_back(std::move(c));
  if (on) {
    // provMatches() is an EXACT provider match, so one entry per provider that
    // hosts a code_interpreter, never a comma list that would match neither.
    for (const char* prov : {"openai", "mistral"}) {
      ConnectorInfo sb;
      sb.name = sb.type = "code_interpreter";
      sb.prov = prov;
      sb.kind = "builtin";
      sb.enabled = true;
      sb.auth = -1;   // built-ins authenticate provider-side
      kept.push_back(std::move(sb));
    }
  }
  cs.swap(kept);
}

bool codeInterpreterOnWire(const std::vector<ConnectorInfo>& cs, const char* head) {
  // Mirrors the attach builders exactly: an enabled built-in forwarded to `head`.
  for (const ConnectorInfo& c : cs)
    if (c.kind == "builtin" && isCodeInterpreter(c) && forwardsToProviderHead(c, head)) return true;
  return false;
}

namespace {
// The sandbox routes as the PDF rule sees them. CUM-821 (review of 4e9cf28f): Lumi's route
// was openai while OpenAI was paused, and the file task's spawn went there, so a held-off
// sandbox is no route.
struct Sandboxes {
  bool capture = false;   // the device can keep a file a sub-agent builds
  bool oaiOpen = false;   // an open openai sub with code_interpreter on its wire
  bool antOpen = false;   // an open anthropic sub
  bool held = false;      // a keyed sandbox provider is held off right now
  std::string heldFact;   // its pause fact, without the final period
};
Sandboxes sandboxes(const std::vector<ConnectorInfo>& cs, const ProviderState& ps) {
  Sandboxes s;
  s.capture = ps.fileCapture && ps.fileStoreReady;
  const bool oaiSbx = ps.openaiKeyed && codeInterpreterOnWire(cs, "openai");
  const bool oaiHeld = oaiSbx && pauseHolds(ps.openaiPause);
  const bool antHeld = ps.anthropicKeyed && pauseHolds(ps.anthropicPause);
  s.oaiOpen = s.capture && oaiSbx && !oaiHeld;
  s.antOpen = s.capture && ps.anthropicKeyed && !antHeld;
  s.held = s.capture && (oaiHeld || antHeld);
  if (s.held) {
    s.heldFact = oaiHeld ? providerPauseFact("OpenAI", ps.openaiPause)
                         : providerPauseFact("Anthropic", ps.anthropicPause);
    if (!s.heldFact.empty() && s.heldFact.back() == '.') s.heldFact.pop_back();
  }
  return s;
}

// Why no route exists, in the order the owner would fix it.
void noPdfRoute(const ProviderState& ps, const Sandboxes& sb, PdfRoute& r) {
  if (!ps.fileStoreReady) {
    r.blocker = "this device has no SD card, so it cannot keep a generated file (the owner "
                "inserts one)";
    r.slug = "nostore";
  } else if (!ps.fileCapture) {
    r.blocker = "this instance cannot collect a file a sub-agent builds";
    r.slug = "nocapture";
  } else if (sb.held) {
    r.blocker = sb.heldFact;
    r.slug = "paused";
  } else if (ps.openaiKeyed) {
    r.blocker = "openai's Code Interpreter is off (the owner turns on Code sandbox on the "
                "device web page, Abilities > Tool use)";
    r.slug = "sandboxoff";
  } else {
    r.blocker = "it needs the owner's own OpenAI or Anthropic API key (a Cumulo or Mistral "
                "key cannot bring a PDF back)";
    r.slug = "nokey";
  }
}
}  // namespace

PdfRoute pdfRoute(const std::vector<ConnectorInfo>& cs, const ProviderState& ps) {
  PdfRoute r;
  const Sandboxes sb = sandboxes(cs, ps);
  if (sb.oaiOpen) {
    r.path = PdfPath::OpenAiSandbox;
    r.slug = "openai";
  } else if (sb.antOpen) {
    r.path = PdfPath::AnthropicSandbox;
    r.slug = "anthropic";
  } else if (ps.pdfWriter && ps.fileStoreReady) {
    r.path = PdfPath::DeviceWriter;
    r.slug = sb.held ? "devicepaused" : "device";
  } else {
    noPdfRoute(ps, sb, r);
  }
  return r;
}

const char* pdfRouteProvider(const PdfRoute& r) {
  switch (r.path) {
    case PdfPath::OpenAiSandbox:    return "openai";
    case PdfPath::AnthropicSandbox: return "anthropic";
    default:                        return "";
  }
}

// ---- attach builders ---------------------------------------------------------

// Lane E2-ASK2: the tools of `c` a provider may run, those that only read. No list: not written (ConnectorInfo::Tools).
static void putReaders(JsonObject at, const char* key, const ConnectorInfo& c) {
  for (const std::string& tool : c.readers) at[key].add(tool);
}

void attachOpenAIWire(JsonDocument& d, const std::vector<ConnectorInfo>& cs, const BearerFn& bearer,
                      bool builtinsOnly) {
  builtinsOnly = attachBuiltinsOnly(builtinsOnly);   // someone else's request: no owner connectors (CUM-828)
  if (attachNothing()) return;   // a turn that may not spend: no tool rides it (RB-Q2a)
  for (const ConnectorInfo& c : cs) {
    if (builtinsOnly && c.kind != "builtin") continue;  // cumulo route: built-ins only
    // OpenAI hosted built-ins ride their own tool type, NOT the mcp shape (a
    // builtin routed through the mcp branch would 400 on the missing server_url).
    // code_interpreter is the one we attach: it can PRODUCE FILES (incl. PDF -
    // verified live 2026-08-08; Mistral's sandbox 500s on PDF/CSV, so OpenAI is
    // the PDF path) which the device captures via the container-files endpoint.
    if (c.kind == "builtin") {
      if (forwardsToProviderHead(c, "openai") && (c.type.empty() ? c.name : c.type) == "code_interpreter") {
        JsonObject t = d["tools"].add<JsonObject>();
        t["type"] = "code_interpreter";
        t["container"]["type"] = "auto";
      }
      continue;   // no other OpenAI builtins are wired; never fall into mcp shape
    }
    if (!forwardsToProviderHead(c, "openai")) continue;   // no token is asked for one that does not ride
    std::string b = bearerOf(c, bearer);
    if (!onProviderWire(c, "openai", b)) continue;
    JsonObject t = d["tools"].add<JsonObject>();
    t["type"] = "mcp";
    t["require_approval"] = "never";  // headless: no approval UI exists
    // server_label is REQUIRED on every OpenAI MCP tool - first-party
    // connector_id entries included. Omitting it on the connector_id branch
    // 400'd EVERY head turn the moment an owner enabled a first-party
    // connector ("Missing required parameter: 'tools[N].server_label'",
    // live on nimbus-5 2026-08-07 - the L13-era verification only ever
    // exercised the MCP+PAT branch below).
    t["server_label"] = c.name;
    if (c.kind == "connector" && !c.connectorId.empty()) {
      t["connector_id"] = c.connectorId;  // first-party (Gmail, GCal…)
    } else {
      t["server_url"] = c.url;  // remote MCP (GitHub, custom…)
      putReaders(t, "allowed_tools", c);
    }
    if (!b.empty()) t["authorization"] = b;
  }
}

std::string mistralConnectorId(const ConnectorInfo& c) {
  // Mistral's connector ids are its OWN namespace (workspace-listable via GET
  // /v1/connectors) - NOT OpenAI's "connector_*" first-party ids the known-catalog
  // defaults carry. An owner-set explicit id wins; a blank or OpenAI-namespace id
  // maps through the canonical table by type/name.
  std::string cid = c.connectorId;
  if (cid.empty() || cid.rfind("connector_", 0) == 0) {
    const std::string& t2 = c.type.empty() ? c.name : c.type;
    cid = (t2 == "github") ? "github_app"
        : (t2 == "gcal")   ? "google_calendar"
        : (t2 == "gdrive") ? "google_drive_mcp"
                           : t2;
  }
  return cid;
}

namespace {
// A forward-only, NON-RECURSIVE reader for the /v1/connectors body. The live body
// (~300 KB) nests 26 levels deep inside fields we do not read (tool input schemas),
// and a filtered ArduinoJson parse still descends into every skipped value: at its
// default nesting limit it rejects the body (TooDeep, so the probe never landed an
// answer), and raising the limit trades that for a stack that grows with the
// provider's schema depth - on the device that runs on a small verify task stack.
// This reader descends only root -> items[] -> item{} (a fixed depth); every other
// value, however deep, is skipped with a bracket counter. Stack use is constant.
class WorkspaceScanner {
 public:
  explicit WorkspaceScanner(const char* p) : p_(p) {}

  void ws() {
    while (*p_ == ' ' || *p_ == '\t' || *p_ == '\n' || *p_ == '\r') p_++;
  }
  char peek() {
    ws();
    return *p_;
  }
  // A JSON string at the cursor, into `out` (nullptr = skip). Escapes keep the
  // escaped byte (enough for ids/names; a \u sequence stays literal). false when
  // the cursor is not on a string or it is unterminated.
  bool str(std::string* out) {
    if (peek() != '"') return false;
    for (p_++; *p_ && *p_ != '"'; p_++) {
      if (*p_ == '\\') {
        if (!*++p_) return false;
      }
      if (out) out->push_back(*p_);
    }
    if (*p_ != '"') return false;
    p_++;
    return true;
  }
  // Skip one value of ANY depth: strings honored (a bracket inside one does not
  // count), containers balanced by a counter - never by recursion.
  bool skip() {
    const char c = peek();
    if (c == '"') return str(nullptr);
    if (c != '{' && c != '[') return scalar();
    int depth = 0;
    while (*p_) {
      if (*p_ == '"') {
        if (!str(nullptr)) return false;
        continue;
      }
      if (*p_ == '{' || *p_ == '[') depth++;
      if ((*p_ == '}' || *p_ == ']') && --depth == 0) {
        p_++;
        return true;
      }
      p_++;
    }
    return false;   // unterminated (e.g. a truncated body)
  }
  // true/false at the cursor -> 1/0; any other value is skipped -> -1; a broken
  // value -> -2.
  int boolean() {
    ws();
    if (!std::strncmp(p_, "true", 4)) { p_ += 4; return 1; }
    if (!std::strncmp(p_, "false", 5)) { p_ += 5; return 0; }
    return skip() ? -1 : -2;
  }
  // Walk an object's members; `fn(key)` is called with the cursor on the value and
  // must consume it. false on any structural error.
  template <class F>
  bool members(F fn) {
    if (peek() != '{') return false;
    p_++;
    if (peek() == '}') { p_++; return true; }
    for (;;) {
      std::string key;
      if (!str(&key) || peek() != ':') return false;
      p_++;
      if (!fn(key)) return false;
      const char c = peek();
      if (c != '}' && c != ',') return false;   // includes end of input
      p_++;
      if (c == '}') return true;
    }
  }
  // Walk an array's elements; `fn()` is called with the cursor on each element.
  template <class F>
  bool elements(F fn) {
    if (peek() != '[') return false;
    p_++;
    if (peek() == ']') { p_++; return true; }
    for (;;) {
      if (!fn()) return false;
      const char c = peek();
      if (c != ']' && c != ',') return false;   // includes end of input
      p_++;
      if (c == ']') return true;
    }
  }

 private:
  bool scalar() {
    const char* start = p_;
    while (*p_ && !std::strchr(",}] \t\r\n", *p_)) p_++;
    return p_ != start;
  }
  const char* p_;
};

// One items[] entry's four fields we read.
struct WorkspaceItem {
  std::string id, name;
  int active = -1;   // 1/0, -1 absent or not a bool (treated as active)
  int signedIn = -1; // is_authenticated: 1 only when literally true
};

bool scanWorkspaceItem(WorkspaceScanner& sc, WorkspaceItem& it) {
  return sc.members([&](const std::string& k) {
    if (k == "id" || k == "name") {
      std::string& dst = (k == "id") ? it.id : it.name;
      return sc.peek() == '"' ? sc.str(&dst) : sc.skip();
    }
    if (k == "active" || k == "is_authenticated") {
      const int b = sc.boolean();
      (k == "active" ? it.active : it.signedIn) = b;
      return b != -2;
    }
    return sc.skip();
  });
}
}  // namespace

bool parseMistralWorkspaceConnectors(const char* body, std::vector<std::string>& listedOut,
                                     std::vector<std::string>* signedInOut) {
  if (!body || !body[0]) return false;
  WorkspaceScanner sc(body);
  std::vector<std::string> listed, signedIn;   // committed only on a clean parse
  bool sawItems = false;
  int seen = 0;
  const bool ok = sc.members([&](const std::string& key) {
    if (key != "items") return sc.skip();
    sawItems = true;
    return sc.elements([&]() {
      if (sc.peek() != '{') return sc.skip();   // a non-object element is ignored
      WorkspaceItem it;
      if (!scanWorkspaceItem(sc, it)) return false;
      // Bounded, above the probe's page size; the rest is still walked (so a
      // malformed tail is still caught) but not kept.
      if (++seen > kMistralWorkspaceMaxItems) return true;
      if (it.active == 0) return true;   // explicitly inactive: not usable; absent = active
      // is_authenticated is a hint only: a listed connector reporting false still
      // works (measured live), so it never decides usability.
      for (const std::string* v : {&it.name, &it.id}) {
        if (v->empty()) continue;
        listed.push_back(*v);
        if (it.signedIn == 1) signedIn.push_back(*v);
      }
      return true;
    });
  });
  if (!ok || !sawItems) return false;   // not the expected shape: "no signal"
  listedOut.insert(listedOut.end(), listed.begin(), listed.end());
  if (signedInOut) signedInOut->insert(signedInOut->end(), signedIn.begin(), signedIn.end());
  return true;
}

namespace {
// Membership in a "\nid\nid\n" set. An id carrying a newline can never match (and
// could otherwise straddle two entries).
bool inIdSet(const std::string& set, const std::string& id) {
  if (id.empty() || id.find('\n') != std::string::npos) return false;
  return set.find("\n" + id + "\n") != std::string::npos;
}
std::string toIdSet(const std::vector<std::string>& ids) {
  std::string s = "\n";
  for (const std::string& id : ids)
    if (id.find('\n') == std::string::npos) s += id + "\n";
  return s;
}
}  // namespace

bool MistralWorkspace::isListed(const std::string& id) const { return inIdSet(listed, id); }
bool MistralWorkspace::isSignedIn(const std::string& id) const { return inIdSet(signedIn, id); }

bool noteMistralWorkspaceProbe(MistralWorkspace& ws, const char* body) {
  std::vector<std::string> listed, signedIn;
  if (!parseMistralWorkspaceConnectors(body, listed, &signedIn)) return false;
  ws.listed = toIdSet(listed);       // full replace: a connector removed in Mistral drops out
  ws.signedIn = toIdSet(signedIn);
  ws.probed = true;
  return true;
}

// ---- the last good workspace answer on flash ------------------------------------
namespace {
constexpr char kWsDumpHeader[] = "nimbus-mistral-ws 1";
void dumpIdSet(std::string& out, const char* tag, const std::string& set) {
  size_t at = 1;   // a set is "\nid\nid\n"
  while (at < set.size()) {
    const size_t nl = set.find('\n', at);
    if (nl == std::string::npos) break;
    if (nl > at) out += std::string(tag) + " " + set.substr(at, nl - at) + "\n";
    at = nl + 1;
  }
}
}  // namespace

std::string mistralKeyTag(const std::string& key) {
  if (key.empty()) return "";
  nimbus::crypto::Sha256 h;
  h.update(key);
  uint8_t d[nimbus::crypto::Sha256::kDigestLen];
  h.final(d);
  static const char* hex = "0123456789abcdef";
  std::string tag;
  for (int i = 0; i < 6; i++) {   // 48 bits: tells keys apart, says nothing about them
    tag += hex[d[i] >> 4];
    tag += hex[d[i] & 15];
  }
  return tag;
}

std::string dumpMistralWorkspace(const MistralWorkspace& ws, const std::string& keyTag) {
  std::string out = std::string(kWsDumpHeader) + "\nkey " + keyTag + "\n";
  dumpIdSet(out, "listed", ws.listed);
  dumpIdSet(out, "signed", ws.signedIn);
  return out;
}

bool loadMistralWorkspace(const std::string& text, const std::string& keyTag,
                          MistralWorkspace& ws) {
  if (keyTag.empty()) return false;
  std::vector<std::string> listed, signedIn;
  bool header = false, keyOk = false;
  size_t at = 0;
  while (at < text.size()) {
    size_t nl = text.find('\n', at);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = text.substr(at, nl - at);
    at = nl + 1;
    if (!header) {
      if (line != kWsDumpHeader) return false;
      header = true;
    } else if (line.rfind("key ", 0) == 0) {
      keyOk = line.substr(4) == keyTag;
    } else if (line.rfind("listed ", 0) == 0) {
      listed.push_back(line.substr(7));
    } else if (line.rfind("signed ", 0) == 0) {
      signedIn.push_back(line.substr(7));
    }
  }
  if (!header || !keyOk) return false;
  ws.listed = toIdSet(listed);
  ws.signedIn = toIdSet(signedIn);
  ws.probed = true;
  return true;
}

bool isMistralStudioConnector(const ConnectorInfo& c) {
  return c.prov == "mistral" && c.kind == "connector";
}

namespace {
// Lowercase with '.', '-' and ' ' folded to '_' (Google-Calendar == google_calendar).
std::string foldId(const std::string& s) {
  std::string out = lowerStr(s);
  for (char& ch : out)
    if (ch == '.' || ch == '-' || ch == ' ') ch = '_';
  return out;
}
}  // namespace

// The catalog id a connector reference maps to, case-insensitive and alias-aware:
// a Mistral workspace id (github_app, google_calendar, google_drive_mcp) or an
// OpenAI connector id (connector_gmail, connector_googlecalendar) IS the catalog
// entry (github, gcal, gdrive, gmail) - the attach remap in reverse.
static std::string canonicalConnectorId(const std::string& raw) {
  std::string t = lowerStr(raw);
  if (t == "github_app") return "github";
  if (t == "google_calendar") return "gcal";
  if (t == "google_drive_mcp") return "gdrive";
  if (t.rfind("connector_", 0) == 0) t = t.substr(10);   // connector_gmail -> gmail
  if (t == "googlecalendar") return "gcal";
  if (t == "googledrive") return "gdrive";
  return t;
}

// `want`: a folded name.
static bool goesBy(const ConnectorInfo& c, const std::string& want) {
  const std::string ids[] = {c.name, c.type, c.connectorId, c.prov == "mistral" ? mistralConnectorId(c) : std::string()};
  for (const std::string& id : ids)
    if (!id.empty() && foldId(id) == want) return true;
  return false;
}

std::string connectorProviderForName(const std::vector<ConnectorInfo>& cs, const std::string& name) {
  const std::string want = foldId(name);
  if (want.empty()) return "";
  for (const ConnectorInfo& c : cs)
    if (c.enabled && !c.deviceDialed && goesBy(c, want)) return c.prov.empty() ? std::string("any") : c.prov;
  return "";
}

const ConnectorInfo* connectorNamed(const std::vector<ConnectorInfo>& cs, const std::string& name) {
  const std::string want = foldId(name);
  const ConnectorInfo* off = nullptr;
  for (const ConnectorInfo& c : cs) {
    if (want.empty() || !goesBy(c, want)) continue;
    if (c.enabled) return &c;
    if (!off) off = &c;
  }
  return off;
}

// ---- connector provenance (CUM-536) -------------------------------------------

bool isFileSkill(const std::string& skill) {
  return skill == "code_interpreter" || skill == "deliver-pdf";
}

bool isProviderBuiltinTool(const std::string& name) {
  return name == "web_search" || name == "web_search_premium" || name == "code_interpreter" ||
         name == "image_generation" || name == "document_library";
}

namespace {
// What a connector's data IS for the owner ("not your calendar"), and the
// phrases a task may use for the OWNER'S data instead of the connector's name.
// Phrases, not bare words: "research the Gregorian calendar" must not read as a
// request for the owner's calendar. A phrase is matched case-insensitively,
// except one with a capital letter, which is matched as written or with its
// first letter capitalized ("in Linear", "In Linear," are the product; "in linear
// time" is not). `tail` limits what may follow it, and `notAfter` names the words
// (space-separated) that may not come right before it. Ids are catalog ids; lists
// end in a null text.
enum class Tail : uint8_t {
  Any,           // any word boundary
  NotTitleCase,  // not another capitalized word ("from Linear Algebra Done Right" is a title)
  NotBookTitle,  // nor a colon and a capitalized word: "from Slack: Getting Past Burnout"
                 // cites a book ("post this to Slack: Deploy finished" is still an ask)
  NoWord,        // no further word ("in my linear" ends the ask; "my linear algebra" does not)
  NextStep,      // no further word, or one that starts the next step, a time or a
                 // topic of the ask (kAfterFromSlack: "and", "then", "about", "since",
                 // ...), lowercase, and no book subtitle
};
struct Phrase {
  const char* text;
  Tail tail = Tail::Any;
  const char* notAfter = nullptr;   // "up": "picked up my slack" is the idiom
};
const Phrase kGcalPhrases[] = {{"my calendar"},     {"your calendar"}, {"'s calendar"},
                               {"calendar event"},  {"calendar events"}, {"my schedule"},
                               {"your schedule"},   {"'s schedule"},   {nullptr}};
const Phrase kGmailPhrases[] = {{"my inbox"},  {"your inbox"}, {"'s inbox"}, {"my email"},
                                {"my emails"}, {"'s email"},   {"'s emails"}, {nullptr}};
// "notion" has no ordinary reading after these prepositions, so they match in any
// case ("add this to notion"). "my notion" is the owner's workspace only after a
// preposition and at the end of the ask ("put the plan in my notion"): "my notion
// of fairness" and "the paragraph is my notion." are the word.
const Phrase kNotionPhrases[] = {{"notion page"},      {"notion pages"},     {"notion database"},
                                 {"notion databases"}, {"notion workspace"}, {"notion doc"},
                                 {"notion docs"},      {"notion connector"}, {"in notion"},
                                 {"from notion"},      {"to notion"},        {"on notion"},
                                 {"in my notion", Tail::NoWord},             {"into my notion", Tail::NoWord},
                                 {"to my notion", Tail::NoWord},             {nullptr}};
const Phrase kGithubPhrases[] = {{"my repo"},           {"my repos"},   {"my repository"},
                                 {"my repositories"},   {"your repo"},  {"your repos"},
                                 {"your repository"},   {"your repositories"},
                                 {"'s repo"},           {"'s repos"},   {nullptr}};
// "slack" is an ordinary word after "in", "on", "to" and "from" ("in slack
// periods", "low on slack this sprint", "tend to slack in August", "from slack to
// taut", "slack off"), so those lowercase forms must end the ask ("post the
// summary in slack", "send it to slack"), "from slack" may go on only with the next
// step, a time or a topic ("summarize the messages from slack about the outage" is
// an ask; "from slack demand" is not), and none counts after the
// words that make it the ordinary one: an infinitive frame before "to slack"
// ("teams tend to slack.", "do they want to slack?") or "low" / "short" before "on
// slack" ("we ran low on slack."). The capitalized product name may go on ("post
// it in Slack for the team") unless a title follows; Slack's own features (Slack
// Connect, a canvas, a huddle, a workflow) name it in any case. "my slack" is the
// owner's workspace ("read my slack and summarize the day") except in the idiom
// "pick up my slack".
// constexpr: a const char* variable is no constant expression, so without it the
// phrase table may be built at boot in RAM instead of flash (it was: +320 B).
constexpr const char* kInfinitiveFrame =
    "tend tends tended tending want wants wanted wanting going begin begins began start starts "
    "started starting seem seems seemed need needs needed try tries tried trying like likes "
    "liked used allowed able how not never";
// The words that may follow a lowercase "from slack" in an ask: the next step, a
// time or a topic ("from slack and draft a reply", "from slack about the outage",
// "from slack since Monday"). Any other word reads "slack" as the plain word ("from
// slack to taut", "from slack demand", "from slack labor markets").
constexpr const char* kAfterFromSlack =
    "and then about for this that these those today yesterday tonight tomorrow since on at over "
    "during regarding re last past";
const Phrase kSlackPhrases[] = {{"slack channel"},   {"slack channels"}, {"slack message"},
                                {"slack messages"},  {"slack thread"},   {"slack threads"},
                                {"slack dm"},        {"slack dms"},      {"slack workspace"},
                                {"slack connector"}, {"slack connect"},  {"slack canvas"},
                                {"slack canvases"},  {"slack huddle"},   {"slack huddles"},
                                {"slack workflow"},  {"slack workflows"},
                                {"in slack", Tail::NoWord},
                                {"on slack", Tail::NoWord, "low short"},
                                {"from slack", Tail::NextStep},
                                {"to slack", Tail::NoWord, kInfinitiveFrame},
                                {"in Slack", Tail::NotTitleCase},    {"on Slack", Tail::NotTitleCase},
                                {"from Slack", Tail::NotBookTitle},  {"to Slack", Tail::NotTitleCase},
                                {"my slack", Tail::Any, "up"},       {nullptr}};
// "linear" is an ordinary word after any preposition ("in linear time"), so those
// phrases need the capital, and a title ("in Linear Programming") is not the product.
// "my linear" is the workspace only after a preposition and at the end of the ask
// ("file it in my linear"), as for Notion.
const Phrase kLinearPhrases[] = {{"linear issue"},     {"linear issues"},  {"linear ticket"},
                                 {"linear tickets"},   {"linear project"}, {"linear projects"},
                                 {"linear workspace"}, {"linear connector"},
                                 {"in Linear", Tail::NotTitleCase},   {"from Linear", Tail::NotBookTitle},
                                 {"to Linear", Tail::NotTitleCase},   {"in my linear", Tail::NoWord},
                                 {"into my linear", Tail::NoWord},    {"to my linear", Tail::NoWord},
                                 {nullptr}};
const Phrase kOutlookPhrases[] = {{"outlook mail"},     {"outlook mails"},    {"outlook inbox"}, {"outlook email"},
                                  {"outlook emails"},   {"outlook calendar"}, {"my outlook"},    {nullptr}};
struct ProvenanceWords {
  const char* id;
  const char* noun;
  const Phrase* phrases;   // nullptr = none
  // The catalog name is an ordinary English word ("explain linear regression",
  // "the notion of", "some slack in the plan"): the bare id or display name never
  // names the connector, only a phrase does.
  bool phraseOnly;
};
const ProvenanceWords kProvenance[] = {
    {"gcal", "your calendar", kGcalPhrases, false},
    {"gmail", "your email", kGmailPhrases, false},
    {"gdrive", "your Drive files", nullptr, false},
    {"notion", "your Notion pages", kNotionPhrases, true},
    {"github", "your GitHub data", kGithubPhrases, false},
    {"slack", "your Slack messages", kSlackPhrases, true},
    {"linear", "your Linear issues", kLinearPhrases, true},
    {"outlook", "your Outlook mail", kOutlookPhrases, true},   // "the economic outlook" is the word
};

const ProvenanceWords* provenanceFor(const std::string& canonId) {
  for (const auto& p : kProvenance)
    if (canonId == p.id) return &p;
  return nullptr;
}

const KnownConnector* catalogEntry(const std::string& canonId) {
  int n = 0;
  const KnownConnector* k = knownConnectors(n);
  for (int i = 0; i < n; i++)
    if (canonId == k[i].id) return &k[i];
  return nullptr;
}

// The catalog id an attached connector stands for: its wire id's, else its device
// type's (an owner-set explicit id like "notion_mcp" on a notion connector), else
// the wire id itself (a custom connector).
std::string canonOf(const AttachedConnector& a) {
  const std::string fromId = canonicalConnectorId(a.id);
  if (catalogEntry(fromId) || a.type.empty()) return fromId;
  const std::string fromType = canonicalConnectorId(a.type);
  return catalogEntry(fromType) ? fromType : fromId;
}

// The owner-facing name: the catalog name, else the device name, else the wire id.
std::string displayOf(const AttachedConnector& a, const std::string& canon) {
  if (const KnownConnector* k = catalogEntry(canon)) return k->displayName;
  return a.name.empty() ? a.id : a.name;
}

bool isWordChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// text[at, at + n) is `word` (lowercase, n characters), in any case.
bool sameWordAt(const std::string& text, size_t at, const char* word, size_t n) {
  for (size_t i = 0; i < n; ++i)
    if (tolower((unsigned char)text[at + i]) != word[i]) return false;
  return true;
}

// The word starting at `at` of `text` is one of `words` (lowercase, space-separated),
// whole, in any case.
bool wordIsOneOf(const std::string& text, size_t at, const char* words) {
  for (const char* w = words; *w;) {
    const char* e = std::strchr(w, ' ');
    const size_t n = e ? (size_t)(e - w) : std::strlen(w);
    const bool whole = at + n <= text.size() && (at + n == text.size() || !isWordChar(text[at + n]));
    if (whole && sameWordAt(text, at, w, n)) return true;
    w += n + (e ? 1 : 0);
  }
  return false;
}

// A colon at `at` followed by a capitalized word: a subtitle ("from Slack: Getting
// Past Burnout" names a book, not the product).
bool subtitleAt(const std::string& text, size_t at) {
  if (at >= text.size() || text[at] != ':') return false;
  size_t i = at + 1;
  while (i < text.size() && text[i] == ' ') i++;
  return i < text.size() && text[i] >= 'A' && text[i] <= 'Z';
}

// What follows a phrase that ended at `end` of `text` is allowed by `tail`. `text`
// is the task as written, so a subtitle is seen after a lowercase phrase too.
bool tailOk(const std::string& text, size_t end, Tail tail) {
  size_t at = end;
  while (at < text.size() && text[at] == ' ') at++;
  const bool word = at < text.size() && isWordChar(text[at]);
  const bool capital = word && text[at] >= 'A' && text[at] <= 'Z';
  switch (tail) {
    case Tail::Any: return true;
    case Tail::NoWord: return !word;
    case Tail::NextStep:
      return !subtitleAt(text, at) && (!word || (!capital && wordIsOneOf(text, at, kAfterFromSlack)));
    case Tail::NotTitleCase: return !capital;
    case Tail::NotBookTitle: return !capital && !subtitleAt(text, at);
  }
  return true;   // unreachable: every Tail is a case above (-Wswitch flags a new one)
}

// The word right before `at` in `text` (spaces skipped) is one of `words`
// (lowercase, space-separated), in any case.
bool wordBefore(const std::string& text, size_t at, const char* words) {
  while (at > 0 && text[at - 1] == ' ') at--;
  size_t b = at;
  while (b > 0 && isWordChar(text[b - 1])) b--;
  for (const char* w = words; *w;) {
    const char* e = std::strchr(w, ' ');
    const size_t n = e ? (size_t)(e - w) : std::strlen(w);
    if (n == at - b && sameWordAt(text, b, w, n)) return true;
    w += n + (e ? 1 : 0);
  }
  return false;
}

// `needle` occurs in `hay` with no letter or digit against either edge that is
// itself a letter or digit ("calendar events" matches "Google Calendar events",
// not "calendar eventsx"; "'s calendar" matches "dana's calendar"), and `tail`
// allows what follows it, and the word before it is none of `notAfter` (when set).
// Exact bytes: the caller lowercases both sides for a case-insensitive match and
// passes the task as written (`cased`, same length) for the tail to read.
bool containsWord(const std::string& hay, const std::string& needle, Tail tail = Tail::Any,
                  const char* notAfter = nullptr, const std::string* cased = nullptr) {
  if (needle.empty()) return false;
  const bool wordStart = isWordChar(needle.front());
  const bool wordEnd = isWordChar(needle.back());
  for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) {
    const bool startOk = !wordStart || at == 0 || !isWordChar(hay[at - 1]);
    const size_t end = at + needle.size();
    const bool endOk = !wordEnd || end >= hay.size() || !isWordChar(hay[end]);
    const bool leadOk = !notAfter || !wordBefore(hay, at, notAfter);
    if (startOk && endOk && leadOk && tailOk(cased ? *cased : hay, end, tail)) return true;
  }
  return false;
}

bool hasUpper(const std::string& s) {
  for (char c : s)
    if (c >= 'A' && c <= 'Z') return true;
  return false;
}

// One phrase against the task: case-insensitively (`hay` is lowercased), or, with a
// capital in it, as written or with its first letter capitalized (sentence start).
bool phraseMatches(const std::string& task, const std::string& hay, const Phrase& ph) {
  const std::string text = ph.text;
  if (!hasUpper(text)) return containsWord(hay, text, ph.tail, ph.notAfter, &task);
  std::string initial = text;
  initial[0] = (char)toupper((unsigned char)initial[0]);
  return containsWord(task, text, ph.tail) || containsWord(task, initial, ph.tail);
}

// An owner-chosen name cannot be an ordinary word when it holds a digit, a
// separator or a space, or mixes case past its first letter ("crm-eu", "work_cal",
// "HubSpot"). One made of plain letters in one case ("notes", "work", "CRM") may be
// one.
bool distinctiveName(const std::string& n) {
  bool innerUpper = false, lower = false;
  for (size_t i = 0; i < n.size(); ++i) {
    const char c = n[i];
    const bool upper = c >= 'A' && c <= 'Z';
    if (!upper && !(c >= 'a' && c <= 'z')) return true;
    innerUpper = innerUpper || (upper && i > 0);
    lower = lower || !upper;
  }
  return innerUpper && lower;
}

// A plain-letter owner-chosen name counts only in an owner-data frame: "my notes",
// "our crm", "your crm", "the notes connector", "from crm".
bool inOwnerFrame(const std::string& hay, const std::string& name) {
  for (const char* pre : {"my ", "our ", "your ", "from "})
    if (containsWord(hay, pre + name)) return true;
  return containsWord(hay, name + " connector");
}

// The provenance words for an attached connector: its catalog entry's, else, for
// a connector outside the catalog whose device name or type is an ordinary-word
// catalog id (a custom connector named "Linear"), that entry's, so the word stays
// phrase-only however the connector was added.
const ProvenanceWords* provenanceWordsFor(const AttachedConnector& a, const std::string& canon) {
  if (const ProvenanceWords* p = provenanceFor(canon)) return p;
  for (const std::string& form : {lowerStr(a.name), lowerStr(a.type)}) {
    const ProvenanceWords* p = provenanceFor(form);
    if (p && p->phraseOnly) return p;
  }
  return nullptr;
}

// Whether the task names connector `a` by one of its own names (`hay` lowercased).
// A catalog connector is named by its catalog id, display name or standard wire
// id, never by the name the owner gave it (a Notion connector named "notes" must
// not claim "summarize the meeting notes"). A connector outside the catalog has
// only its own names: a distinctive one counts bare, a plain-letter one only in an
// owner-data frame. An ordinary-word catalog id (linear, notion, slack) never
// counts bare, however the connector was added.
bool namesByName(const std::string& hay, const AttachedConnector& a, const std::string& canon,
                 const std::string& display, const ProvenanceWords* p) {
  struct Form { const std::string* text; bool fixed; };   // fixed: the catalog's own name, counts bare
  const bool catalog = catalogEntry(canon) != nullptr;
  // A fixed array pointing at the strings already held: no container is built per
  // call on the device turn path, and no static storage either.
  const Form forms[] = {{&a.id, catalog && canonicalConnectorId(a.id) == canon},
                        {&canon, catalog},
                        {&display, catalog},
                        {catalog ? nullptr : &a.name, false},
                        {catalog ? nullptr : &a.type, false}};
  for (const Form& form : forms) {
    if (!form.text) continue;
    const std::string f = lowerStr(*form.text);
    if (f.empty() || (p && p->phraseOnly && f == p->id)) continue;   // an ordinary word: phrases only
    const bool bare = form.fixed || distinctiveName(*form.text);
    if (bare ? containsWord(hay, f) : inOwnerFrame(hay, f)) return true;
  }
  return false;
}

// Whether the task (`task` as written, `hay` lowercased) names this connector: by
// one of its names, or by an owner-data phrase.
bool taskNames(const std::string& task, const std::string& hay, const AttachedConnector& a,
               const std::string& canon, const std::string& display) {
  const ProvenanceWords* p = provenanceWordsFor(a, canon);
  if (namesByName(hay, a, canon, display, p)) return true;
  if (!p || !p->phrases) return false;
  for (const Phrase* ph = p->phrases; ph->text; ++ph)
    if (phraseMatches(task, hay, *ph)) return true;
  return false;
}

// `name` (a tool.execution name, lowercase) is a run of attached connector `a`:
// it starts with the wire id, the catalog id, the wire id without a "_mcp"/"_app"
// suffix (google_drive_mcp runs google_drive_*), the device name or the device
// type, then "_" or end.
bool runNamedFor(const std::string& name, const AttachedConnector& a) {
  std::string forms[5] = {lowerStr(a.id), canonOf(a), lowerStr(a.id), lowerStr(a.name),
                          lowerStr(a.type)};
  for (const char* suffix : {"_mcp", "_app"}) {
    const size_t n = std::strlen(suffix);
    if (forms[2].size() > n && forms[2].compare(forms[2].size() - n, n, suffix) == 0)
      forms[2].resize(forms[2].size() - n);
  }
  for (const std::string& f : forms) {
    if (f.empty() || name.compare(0, f.size(), f) != 0) continue;
    if (name.size() == f.size() || name[f.size()] == '_') return true;
  }
  return false;
}
}  // namespace

std::string connectorAskedFor(const std::string& task, const std::string& skill,
                              const std::vector<AttachedConnector>& attached,
                              std::string* askedIdOut) {
  const std::string hay = lowerStr(task);
  const std::string wantSkill = canonicalConnectorId(skill);
  for (const AttachedConnector& a : attached) {
    if (a.id.empty()) continue;
    const std::string canon = canonOf(a);
    const std::string display = displayOf(a, canon);
    const bool skillNames =
        !wantSkill.empty() && (wantSkill == canon || wantSkill == lowerStr(a.name));
    if (skillNames || taskNames(task, hay, a, canon, display)) {
      if (askedIdOut) *askedIdOut = a.id;
      return display;
    }
  }
  return "";
}

bool countsAsConnectorRun(const std::string& toolName, const std::string& askedId,
                          const std::vector<AttachedConnector>& attached) {
  if (isProviderBuiltinTool(toolName)) return false;
  const std::string name = lowerStr(toolName);
  if (askedId.empty()) return true;
  for (const AttachedConnector& a : attached)
    if (a.id == askedId && runNamedFor(name, a)) return true;
  for (const AttachedConnector& other : attached)
    if (other.id != askedId && runNamedFor(name, other)) return false;   // another connector ran
  return true;   // nameless or unrecognized: some connector ran, give it the benefit of the doubt
}

std::vector<AttachedConnector> mistralAttachedConnectors(const JsonDocument& doc) {
  std::vector<AttachedConnector> out;
  for (JsonObjectConst t : doc["tools"].as<JsonArrayConst>()) {
    if (std::strcmp(t["type"] | "", "connector") != 0) continue;
    out.emplace_back(std::string(t["connector_id"] | ""), std::string(t["device_name"] | ""),
                     std::string(t["device_type"] | ""));
  }
  return out;
}

std::string connectorNotCalledNote(const std::string& displayName) {
  std::string noun = "data from your " + displayName;
  int n = 0;
  const KnownConnector* k = knownConnectors(n);
  for (int i = 0; i < n; i++) {
    if (displayName != k[i].displayName) continue;
    if (const ProvenanceWords* p = provenanceFor(k[i].id)) noun = p->noun;
    break;
  }
  return "The " + displayName + " connector was NOT called. The text below is the model's own "
         "guess, not " + noun + ".";
}

ConnectorInfo::Workspace mistralWorkspaceState(const ConnectorInfo& c, const MistralWorkspace& ws) {
  using W = ConnectorInfo::Workspace;
  if (!isMistralStudioConnector(c)) return W::NotApplicable;
  if (!ws.probed) return W::Unprobed;
  const std::string id = mistralConnectorId(c);
  if (!ws.isListed(id)) return W::NotListed;
  return ws.isSignedIn(id) ? W::ListedSignedIn : W::ListedNotSignedIn;
}

int8_t connectorAuthFor(const ConnectorInfo& c, const MistralWorkspace& ws, int8_t oauthState) {
  using W = ConnectorInfo::Workspace;
  if (c.kind == "builtin") return -1;   // authenticates provider-side
  if (c.refused)           return 0;    // a token is there, and the service does not take it
  if (c.hasToken)          return 1;
  if (c.hasOauth)          return oauthState;
  if (isMistralStudioConnector(c)) {
    const W w = mistralWorkspaceState(c, ws);
    return (w == W::ListedSignedIn || w == W::ListedNotSignedIn) ? 1 : 2;
  }
  return 2;   // a credential is required and none is stored
}

void applyConnectorAuth(std::vector<ConnectorInfo>& cs, const MistralWorkspace& ws,
                        const OauthStateFn& oauthState) {
  for (ConnectorInfo& c : cs) {
    const int8_t oauth = (c.hasOauth && oauthState) ? oauthState(c) : (int8_t)-1;
    c.auth = connectorAuthFor(c, ws, oauth);
    c.workspace = mistralWorkspaceState(c, ws);
  }
}

namespace {
std::string trimHost(const std::string& t) {
  const size_t b = t.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return std::string();
  return t.substr(b, t.find_last_not_of(" \t\r\n") - b + 1);
}

// The first keyed token of the comma-separated priority list ("" for none); `head`
// receives the first token, keyed or not.
std::string firstKeyedInPriority(const std::string& priority,
                                 const std::function<bool(const std::string&)>& keyed, std::string& head) {
  for (size_t start = 0; start <= priority.size();) {
    const size_t comma = priority.find(',', start);
    const size_t end = comma == std::string::npos ? priority.size() : comma;
    const std::string tok = trimHost(priority.substr(start, end - start));
    if (!tok.empty()) {
      if (head.empty()) head = tok;
      if (keyed && keyed(tok)) return tok;
    }
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return std::string();
}

// Any keyed provider in registry order, then the custom endpoint; "" for none.
std::string anyKeyedProvider(const std::function<bool(const std::string&)>& keyed) {
  if (!keyed) return std::string();
  for (size_t i = 0; i < kProviderSlotCount; ++i)
    if (keyed(kProviderSlots[i].slug)) return kProviderSlots[i].slug;
  return keyed("custom") ? std::string("custom") : std::string();
}
}  // namespace

std::string resolveHeadHost(const std::string& orchHost, const std::string& priority,
                            const std::function<bool(const std::string&)>& keyed,
                            const std::string& routerFallback) {
  // HOST-FALLBACK (22 Oct bench): a pin whose key was cleared is skipped like an
  // unkeyed priority token, so the turn runs on a keyed host instead of dialing the
  // pin keyless (HTTP 401). With no key anywhere the pin still names the head (the
  // turn is refused locally before any request).
  const std::string pin = trimHost(orchHost);
  if (!pin.empty() && (!keyed || keyed(pin))) return pin;
  std::string head;
  const std::string first = firstKeyedInPriority(priority, keyed, head);
  if (!first.empty()) return first;
  const std::string rf = trimHost(routerFallback);
  if (!rf.empty()) return rf;
  // A keyed provider the priority list leaves out (the bench: priority "anthropic",
  // only Mistral keyed) still runs the turn rather than nothing.
  const std::string any = anyKeyedProvider(keyed);
  if (!any.empty()) return any;
  return pin.empty() ? head : pin;
}

std::string headAfterKey(const std::string& was, const std::string& now, const std::string& saved,
                         const std::function<bool(const std::string&)>& works) {
  if (!was.empty() && works(was)) return now == was ? std::string() : was;
  return now == was && saved != was && works(saved) ? saved : std::string();
}

bool wantsMistralWorkspaceProbe(const std::vector<ConnectorInfo>& cs) {
  for (const ConnectorInfo& c : cs)
    if (c.enabled && isMistralStudioConnector(c)) return true;
  return false;
}

bool mistralWorkspaceStale(const std::vector<ConnectorInfo>& cs, const MistralWorkspace& ws) {
  using W = ConnectorInfo::Workspace;
  for (const ConnectorInfo& c : cs) {
    if (!c.enabled || !isMistralStudioConnector(c)) continue;
    const W st = mistralWorkspaceState(c, ws);
    if (st != W::ListedSignedIn && st != W::ListedNotSignedIn) return true;
  }
  return false;
}

const char* studioCardState(const ConnectorInfo& c, const MistralWorkspace& ws, bool probePending) {
  using W = ConnectorInfo::Workspace;
  // A pending probe outranks an old "not listed": the owner may have just
  // connected it in Mistral and saved, which is exactly what queued the probe.
  switch (mistralWorkspaceState(c, ws)) {
    case W::Unprobed:  return probePending ? "checking" : "unchecked";
    case W::NotListed: return probePending ? "checking" : "unlisted";
    default:           return "";   // not a Studio connector, or listed (usable)
  }
}

void attachMistralWire(JsonDocument& d, const std::vector<ConnectorInfo>& cs, bool builtinsOnly) {
  builtinsOnly = attachBuiltinsOnly(builtinsOnly);   // someone else's request: no owner connectors (CUM-828)
  if (attachNothing()) return;   // a turn that may not spend: no tool rides it (RB-Q2a)
  // Two shapes, per the Mistral Conversations API (docs.mistral.ai):
  //   hosted built-in TOOL (web_search, code_interpreter, image_generation,
  //     document_library): {type:"<name>"} - the name IS the tool type.
  //   Studio CONNECTOR (github/gmail/notion or a custom beta.connectors MCP):
  //     {type:"connector", connector_id:"<name-or-uuid>"} - authenticated in
  //     Studio, referenced by name/UUID; no secret on device.
  for (const ConnectorInfo& c : cs) {
    if (builtinsOnly && c.kind != "builtin") continue;  // cumulo route: built-ins only
    if (!forwardsToProviderHead(c, "mistral")) continue;
    if (c.kind == "builtin") {
      // document_library needs a library id - bare it 422s the whole request
      // (grid-validated). Until a library id rides the blob, skip it.
      if (c.name == "document_library") continue;
      d["tools"].add<JsonObject>()["type"] = c.name;
    } else {
      // A Studio connector the workspace answer does NOT list stays off the wire:
      // Mistral silently ignores an id its workspace does not offer, so the sub
      // would run without it and guess. The catalog says the same (connectorRowNote).
      // An UNCHECKED one still rides (the check may not have landed yet) and the
      // catalog calls it unconfirmed.
      if (c.workspace == ConnectorInfo::Workspace::NotListed) continue;
      JsonObject t = d["tools"].add<JsonObject>();
      t["type"] = "connector";
      // The Mistral workspace id (shared mistralConnectorId, also used by the
      // connector-verify probe). An unknown id is SILENTLY ignored by the API (the
      // request 200s, the tools never appear - field-hit on nimbus-5: "github"
      // instead of "github_app" made every GitHub probe come back empty).
      t["connector_id"] = mistralConnectorId(c);
      if (d[kMistralIdentityProbe] | false) {   // scratch doc only (never sent)
        t["device_name"] = c.name;
        t["device_type"] = c.type;
      }
    }
  }
}

int mistralWireToolCount(const std::vector<ConnectorInfo>& cs) {
  JsonDocument d;
  attachMistralWire(d, cs);
  return (int)d["tools"].size();
}

void attachAnthropicWire(JsonDocument& agentBody, const std::vector<ConnectorInfo>& cs,
                         const BearerFn& bearer, bool builtinsOnly) {
  builtinsOnly = attachBuiltinsOnly(builtinsOnly);   // someone else's request: no owner connectors (CUM-828)
  if (attachNothing()) return;   // a turn that may not spend: no tool rides it (RB-Q2a)
  for (const ConnectorInfo& c : cs) {
    // Anthropic has no built-in connector kind here, so a cumulo route (built-ins
    // only) attaches NOTHING - the owner's BYO MCP servers stay off the shared key.
    if (builtinsOnly) continue;
    if (!onProviderWire(c, "anthropic", std::string())) continue;
    JsonObject s = agentBody["mcp_servers"].add<JsonObject>();
    s["type"] = "url";
    s["url"] = c.url;
    s["name"] = c.name;
    std::string b = bearerOf(c, bearer);
    if (!b.empty()) s["authorization_token"] = b;
    putReaders(s, kReadersNote, c);   // not for the provider: anthropicToolset takes it out
  }
}

void anthropicToolset(JsonObject server, JsonObject toolset, bool helper) {
  toolset["type"] = "mcp_toolset";
  toolset["mcp_server_name"] = server["name"];
  const JsonArray readers = server[kReadersNote];
  if (!readers.isNull()) toolset["default_config"]["enabled"] = false;
  // A helper's toolset defaults to always_ask, which would park its session for good: the device has no confirmation path.
  if (helper) toolset["default_config"]["permission_policy"]["type"] = "always_allow";
  for (JsonVariant tool : readers) {
    JsonObject on = helper ? toolset["configs"].add<JsonObject>() : toolset["configs"][tool.as<const char*>()].to<JsonObject>();
    if (helper) on["name"] = tool;
    on["enabled"] = true;
    if (helper) on["permission_policy"]["type"] = "always_allow";
  }
  server.remove(kReadersNote);
}

// ---- catalog text ------------------------------------------------------------

// The parenthetical after an enabled connector's name in its provider row. W12:
// enabled is a CHECKBOX, not health - only the states that need intervention (or
// that change what a result means) get a note, so a bare name means "no known
// problem" and enabled-but-unusable can't masquerade as working.
static std::string connectorRowNote(const ConnectorInfo& c, const char* prov,
                                    bool probePending) {
  using W = ConnectorInfo::Workspace;
  if (c.auth == 0) return " (sign-in FAILED - tell the owner)";
  if (c.auth == 2) {
    // Fail-closed, but honest about WHY: an unchecked workspace is not the same
    // next step as a connector the workspace does not offer, and a check that is
    // running right now (a save or restart queued it) settles both.
    // The note says what the wire does (attachMistralWire): an unchecked Studio
    // connector still rides mistral sub-agents, a not-listed one does not.
    if (c.workspace == W::Unprobed)
      return probePending
                 ? " (unconfirmed: the Mistral workspace check is running now. It still "
                   "rides mistral sub-agents, so you may try it through one; if the result "
                   "says the connector was not called, say it is not connected yet)"
                 : " (unconfirmed: the Mistral workspace has not been checked yet. It still "
                   "rides mistral sub-agents, so you may try it through one; if the result "
                   "says the connector was not called, tell the owner to connect it in "
                   "Mistral Studio)";
    if (c.workspace == W::NotListed)
      return probePending
                 ? " (not attached: the last Mistral workspace check did not list it, and a "
                   "new check is running now, so try again in a minute rather than sending "
                   "the owner to Mistral)"
                 : " (not attached: the owner's Mistral workspace does not offer it, so it "
                   "is NOT sent to mistral sub-agents; tell the owner to connect it in "
                   "Mistral Studio, then press Check Now on its card)";
    // A Mistral hosted built-in has NO device credential: it is authorized in the
    // owner's Mistral account and referenced by name here, so "add a credential" is
    // the wrong instruction - point at Mistral instead.
    if (!std::strcmp(prov, "mistral") && c.kind != "mcp")
      return " (not usable until the owner enables it in their Mistral Studio account)";
    return " (NO credential - not usable until the owner adds one)";
  }
  // Usable. is_authenticated is a hint, never a gate: a listed connector that
  // reports it false still ran live. CUM-822 (Lumi, 27 Oct): "always try it first"
  // read as "Notion first for anything", so a rail and weather lookup searched Notion
  // twice and found nothing. The note is scoped to the owner's data in it.
  if (c.workspace == W::ListedNotSignedIn)
    return " (for the owner's " + c.name + " data only: call it for that even though "
           "Mistral says it is not signed in; only a reply asking to sign in means it is "
           "not connected, then tell the owner to connect it in Mistral)";
  return "";
}

namespace {
// A known connector's caps line. GitHub's names where clone, build and run work can go,
// from the providers open now (check of c962b5d0: it sent that work to a paused anthropic;
// check of abe4c6a8: it said no provider runs code while an open code_interpreter sub did).
std::string capsText(const KnownConnector& k, bool antUp, bool codeSubUp) {
  std::string text = k.caps;
  if (std::strcmp(k.id, "github") != 0) return text;
  if (!text.empty() && text.back() == '.') text.pop_back();
  if (antUp) return text + " - for that, spawn an anthropic sandbox sub.";
  if (codeSubUp)
    return text + " - an openai/mistral code_interpreter sub runs Python (see CODE SANDBOX) but cannot "
                  "clone or build a repo.";
  return text + " - and no open provider can run code now (see the rows).";
}

// CUM-821: a provider's display name ("OpenAI"), else its slug.
std::string providerDisplay(const char* prov) {
  const ProviderSlot* s = findProviderSlot(prov);
  return s ? std::string(s->label) : std::string(prov);
}

// Mistral's hosted web search rides its sub-agents only while the built-in is on
// the wire (the attachMistralWire rule).
bool mistralWebSearchOnWire(const std::vector<ConnectorInfo>& cs) {
  for (const ConnectorInfo& c : cs)
    if (c.kind == "builtin" && (c.name == "web_search" || c.name == "web_search_premium") &&
        forwardsToProviderHead(c, "mistral"))
      return true;
  return false;
}

// CUM-822 (Lumi, 27 Oct): a rail and weather lookup on Mistral went to Notion and the
// head then told the owner Notion was its only source, with web search on the same
// request. Public facts come from web search on a provider that is open now; a
// connector only holds the owner's own data.
std::string webFactsLine(const std::vector<ConnectorInfo>& cs, const ProviderState& ps,
                         bool oaiUp, bool antUp, bool misUp) {
  // Every route asks for the source of each fact (live 27 Oct: mistral-small subs
  // returned bare facts and the head passed them on unsourced).
  std::vector<std::string> routes;
  if (ps.webSearchTool) routes.push_back("call web.search on your own turn and keep its sources");
  if (misUp && mistralWebSearchOnWire(cs))
    routes.push_back("spawn on mistral with skill web_search and write \"use the web_search "
                     "tool and name the source of each fact\" in the task");
  if (oaiUp) routes.push_back("spawn on openai (hosted web_search) and ask for the source of each fact");
  if (antUp) routes.push_back("spawn on anthropic (web search/fetch) and ask for the source of each fact");
  std::string out = "PUBLIC WEB FACTS (weather, travel and train status, news, prices, opening "
                    "hours) come from a fresh web search, not memory or earlier answers: ";
  if (routes.empty()) {
    out += "none is available right now, so say so plainly";
  } else {
    for (size_t i = 0; i < routes.size(); i++) out += (i ? "; or " : "") + routes[i];
    out += ". Name the sources in your reply";
  }
  out += ". Connectors (Notion, Gmail, Calendar, Drive) hold only the owner's own data: use "
         "one only for that data, never for public facts.\n";
  return out;
}
}  // namespace

// Whether the CURRENT head refuses the connectors of its own provider (today only
// a mistral head on a mistral-large-4 model). Such a head can never run them on
// its own turns: the wire layer drops the attach after one refused request, so
// every surface must route the work to a spawned sub-agent instead.
static bool headRefusesOwnConnectors(const ProviderState& ps) {
  return ps.currentHost == "mistral" && modelRefusesBuiltinConnectors(ps.headModel);
}

namespace {
// A keyed provider could run a connector attachable to `providers`.
bool keyedFor(const ProviderState& ps, const char* providers) {
  const std::string p(providers);
  return (ps.openaiKeyed && p.find("openai") != std::string::npos) ||
         (ps.anthropicKeyed && p.find("anthropic") != std::string::npos) ||
         (ps.mistralKeyed && p.find("mistral") != std::string::npos);
}
// Whether the owner has catalog connector `id` (`have`) and whether one of them is on (`en`).
void connectorHeld(const std::vector<ConnectorInfo>& cs, const std::string& id, bool& have, bool& en) {
  have = en = false;
  for (const ConnectorInfo& c : cs)
    if (canonicalConnectorId(c.type.empty() ? c.name : c.type) == id || canonicalConnectorId(c.name) == id) {
      have = true;
      en = en || c.enabled;
    }
}
}  // namespace

std::vector<ConnectorSetup> connectorSetups(const std::vector<ConnectorInfo>& cs, const ProviderState& ps) {
  int kn = 0;
  const KnownConnector* kk = knownConnectors(kn);
  std::vector<ConnectorSetup> out;
  for (int i = 0; i < kn; i++) {
    const std::string id = kk[i].id;
    // document_library needs library-id plumbing; code_interpreter is the Code sandbox switch, not a card; a
    // connector no keyed provider can run is never promised.
    if (id == "document_library" || id == "code_interpreter" || !keyedFor(ps, kk[i].providers)) continue;
    bool have = false, en = false;
    connectorHeld(cs, id, have, en);
    if (have && en) continue;
    ConnectorSetup s;
    s.id = id;
    s.state = have ? ConnectorSetup::Off : ConnectorSetup::NotAdded;
    s.mistral = ps.mistralKeyed && std::string(kk[i].providers).find("mistral") != std::string::npos;
    out.push_back(s);
  }
  return out;
}

std::string catalogText(const std::vector<ConnectorInfo>& cs, const ProviderState& ps) {
  std::string out = "\n[PROVIDERS & CONNECTORS]\n";
  const std::string& host = ps.currentHost;
  const bool hostKnown = (host == "openai" || host == "anthropic" || host == "mistral");
  // CUM-821: a provider held off right now (ProviderState.*Pause) is PAUSED, not
  // available: its row says why and when it lifts, and no line routes work to it.
  const std::string oaiPaused = providerPauseFact(providerDisplay("openai"), ps.openaiPause);
  const std::string antPaused = providerPauseFact(providerDisplay("anthropic"), ps.anthropicPause);
  const std::string misPaused = providerPauseFact(providerDisplay("mistral"), ps.mistralPause);
  const bool oaiUp = ps.openaiKeyed && oaiPaused.empty();
  const bool antUp = ps.anthropicKeyed && antPaused.empty();
  const bool misUp = ps.mistralKeyed && misPaused.empty();
  // Where the head runs reads its own Chat seam (ps.hostPause), never the Spawn rows: a
  // Chat-only 403 on the head moves every turn elsewhere (check of c962b5d0).
  const std::string hostFact =
      hostKnown ? providerPauseFact(providerDisplay(host.c_str()), ps.hostPause) : std::string();
  const bool hostPaused = !hostFact.empty();
  if (hostPaused) {
    // The turns of a paused head run elsewhere, named per request in [THIS TURN RUNS ON].
    out += "Your chosen head, " + host + ", is PAUSED for your own turns: " + hostFact +
           " Each turn runs on another provider, named in the turn's [THIS TURN RUNS ON] line. "
           "Connectors on that provider are callable on YOUR OWN turns; connectors on the other "
           "providers are reachable only by spawning a sub-agent on that provider.\n";
  } else if (hostKnown) {
    out += "You are currently running on ";
    out += host;
    // Lane CONN: a head model that refuses its provider's built-in connectors
    // (mistral-large-4-0 on mistral) can never run them on its own turns, so the
    // "callable on YOUR OWN turns" promise would invite a guessed answer.
    if (headRefusesOwnConnectors(ps)) {
      out += " on the model " + ps.headModel + ", which refuses Mistral's built-in "
             "connectors, so connectors on mistral run ONLY on a sub-agent you spawn "
             "on mistral, never on your own turns here. Connectors on the other "
             "providers are reachable only by spawning a sub-agent on that provider.\n";
    } else {
      out += ". Connectors on ";
      out += host;
      out += " are callable on YOUR OWN turns; connectors on the other providers are "
             "reachable only by spawning a sub-agent on that provider.\n";
    }
  }
  if (hostKnown) {
    if (host == "mistral" && !hostPaused && headRefusesOwnConnectors(ps))
      out += "EXCEPTION: your head model (" + ps.headModel + ") refuses Mistral's "
             "built-in connectors, so NO Mistral connector or hosted built-in runs "
             "on your own turns here: they run ONLY on a sub-agent you spawn on "
             "mistral (session_ops spawn: provider = mistral, skill = the connector "
             "name), which runs on a model that accepts them.\n";
    else if (host == "mistral" && !hostPaused && !ps.mistralHeadCarriesStudio)
      out += "EXCEPTION: Mistral Studio connectors (calendar, Notion, Slack, Gmail, "
             "Drive, GitHub...) are NOT attached to your own turns here; they run ONLY "
             "on a sub-agent you spawn on mistral (session_ops spawn: provider = "
             "mistral, skill = the connector name).\n";
    out += "For a HEAVY connector action - creating or updating a document/page/"
           "issue, or fetching a large file - prefer to SPAWN a sub-agent on the "
           "connector's provider (session_ops spawn: provider = that provider, "
           "skill = the connector name) rather than doing it on your own turn. The "
           "sub-agent runs the connector on the provider's compute and returns a "
           "short result; use your own turn for light reads.\n";
  }

  struct Row {
    const char* prov;
    bool keyed;
    int8_t verified;    // 1 ok / 0 rejected / -1 unchecked
    const std::string* paused;   // providerPauseFact, "" = open
    const char* native;
  };
  // Lane CONN: on a head model that refuses the built-in connectors, the mistral
  // row must not promise the single-shot attach - the wire drops it after one
  // refused request, so the sub-agent is the only honest route.
  const std::string misNative = headRefusesOwnConnectors(ps)
      ? "connectors + built-ins attach ONLY to sub-agents you spawn on mistral "
        "(your head model refuses them): spawn a mistral sub for ALL connector work"
      : ps.mistralHeadCarriesStudio
            ? std::string("connectors + built-ins attach to a single-shot turn AND to "
                          "sub-agents you spawn on mistral, but NOT to your tool-loop "
                          "turns (the loop forces tool_choice, which the provider "
                          "rejects with built-ins) - so on your own loop turns you "
                          "have only the registry tools; spawn a mistral sub for "
                          "connector work")
            : std::string("built-ins attach to a single-shot turn AND to sub-agents "
                          "you spawn on mistral; Studio connectors run ONLY on "
                          "sub-agents you spawn on mistral, never on your own turns: "
                          "spawn a mistral sub for connector work");
  const Row rows[] = {
      {"openai", ps.openaiKeyed, ps.openaiVerified, &oaiPaused,
       "connectors/MCP run server-side on your own turns AND on sub-agents; "
       "hosted web_search on sub-agents"},
      {"anthropic", ps.anthropicKeyed, ps.anthropicVerified, &antPaused,
       "sub-agents run in a cloud sandbox with bash, file read/write, web "
       "search/fetch; connectors (BYO MCP by URL) attach to SUB-AGENTS only, "
       "not your own turns"},
      {"mistral", ps.mistralKeyed, ps.mistralVerified, &misPaused, misNative.c_str()},
  };
  for (const Row& r : rows) {
    out += "- ";
    out += r.prov;
    if (hostKnown && host == r.prov) out += hostPaused ? " (your chosen head)" : " (YOU are here)";
    if (r.keyed && !r.paused->empty()) {
      // Nothing on a paused provider runs: its tools are not listed, its connectors by
      // name only, so the head never denies having the owner's Notion (review of 4e9cf28f).
      out += ": PAUSED. " + *r.paused + " Nothing on it runs until then: no sub-agents";
      std::string names;
      for (const ConnectorInfo& c : cs)
        if (provMatches(c, r.prov)) names += (names.empty() ? "" : ", ") + c.name;
      out += names.empty() ? ".\n" : "; its connectors (" + names + ") wait until it returns.\n";
      continue;
    }
    // key-presence is NOT validity: say which it is (owner: truly tested). With
    // validation OFF (capProbe==0) the device makes no verified/rejected claim -
    // it just reports the key is present and trusts it.
    out += !r.keyed          ? ": NO KEY (unavailable). "
         : ps.capProbe == 0  ? ": key present (validation off - trusting key presence). "
         : r.verified == 1   ? ": available, VERIFIED. "
         : r.verified == 0   ? ": key present but REJECTED on last check (likely unusable). "
                             : ": key present, not yet verified. ";
    out += r.native;
    bool any = false;
    for (const ConnectorInfo& c : cs) {
      if (!provMatches(c, r.prov)) continue;
      out += any ? ", " : ". Enabled connectors: ";
      out += c.name;
      out += connectorRowNote(c, r.prov, ps.mistralProbePending);   // W12 state note ("" when healthy)
      any = true;
    }
    out += "\n";
  }
  out += webFactsLine(cs, ps, oaiUp, antUp, misUp);
  // Per-connector real capabilities/limits - so you use only tools that EXIST and
  // never fake an outcome (owner-caught: claimed 'email sent' when Gmail only drafts).
  int kn = 0;
  const KnownConnector* kk = knownConnectors(kn);
  std::string capsBlock;
  bool ciCaps = false;   // the code_interpreter line once, not once per provider
  // An open openai/mistral code_interpreter sub (the CODE SANDBOX line's rule).
  const bool codeSubUp = (oaiUp && codeInterpreterOnWire(cs, "openai")) ||
                         (misUp && codeInterpreterOnWire(cs, "mistral"));
  for (const ConnectorInfo& c : cs) {
    if (!c.enabled) continue;
    // A paused provider's connectors do not run (its row says so): no caps line.
    if ((c.prov == "openai" && !oaiPaused.empty()) || (c.prov == "anthropic" && !antPaused.empty()) ||
        (c.prov == "mistral" && !misPaused.empty()))
      continue;
    if (isCodeInterpreter(c)) {
      if (ciCaps) continue;
      ciCaps = true;
    }
    const KnownConnector* known = nullptr;
    for (int i = 0; i < kn; i++)
      if (c.type == kk[i].id || c.name == kk[i].id) { known = &kk[i]; break; }
    if (known && known->caps[0]) {
      capsBlock += "  - " + c.name + ": " + capsText(*known, antUp, codeSubUp) + "\n";
    } else if (c.kind == "mcp" && !c.url.empty()) {
      // A CUSTOM MCP the owner added (not in the built-in catalog): the model
      // used to see only its bare name with no idea what it does. Surface the
      // endpoint + an honest "capabilities unknown - discover its tools, don't
      // assume" so it's usable without a hand-authored caps entry.
      capsBlock += "  - " + c.name + " (custom MCP at " + c.url +
                   "): capabilities not catalogued - call it to discover its "
                   "tools; do not assume what it can do.\n";
    }
  }
  if (!capsBlock.empty())
    out += "Connector capabilities/limits (use only tools that exist; verify writes "
           "by reading them back; if an action has no tool, say so):\n" + capsBlock;

  // Discoverability (live bad answer: "can you create git repos?" - GitHub was
  // unconfigured, so the caps block said NOTHING about it and the model was left
  // to guess). Two bounded lines name the available-but-unconfigured catalog
  // entries and the configured-but-DISABLED ones, so the model can answer
  // "could you do X?" honestly: yes, once the owner sets it up / re-enables it.
  // Placed before [SUB-AGENT CAPABILITIES]; the section clips from the tail, so
  // early lines are safe. Rules (prism-folded):
  //  - matching is case-insensitive and alias-aware (a Mistral-namespace
  //    "github_app" row IS the github entry - the attach remap in reverse);
  //  - an id whose providers intersect NO keyed provider is skipped (advertising
  //    "owner can add slack" with no Mistral key would be a false promise);
  //  - document_library is skipped until its library-id plumbing exists.
  {
    std::string notCfg, disabled, misNotCfg;
    for (const ConnectorSetup& s : connectorSetups(cs, ps)) {
      std::string& list = s.state == ConnectorSetup::Off ? disabled : notCfg;
      if (!list.empty()) list += ", ";
      list += s.id;
      // Lane CONN: a Mistral-reachable connector is authorized in Mistral's
      // console first, then enabled on the device - the model must tell a
      // Mistral client both steps, in that order, never just "add a card".
      if (s.state == ConnectorSetup::NotAdded && s.mistral) {
        if (!misNotCfg.empty()) misNotCfg += ", ";
        misNotCfg += s.id;
      }
    }
    if (!notCfg.empty())
      out += "Not configured (owner can add on the device web page, "
             "Connected apps): " + notCfg + "\n";
    if (!misNotCfg.empty())
      out += "For the Mistral ones (" + misNotCfg + "): the owner authorizes the "
             "connector in Mistral's console (Studio > Connectors), then enables it "
             "on the device web page with Mistral as the provider.\n";
    if (!disabled.empty())
      out += "Configured but turned OFF (owner can re-enable on the device web page, "
             "Connected apps): " +
             disabled + "\n";
  }

  // [SUB-AGENT CAPABILITIES] - generated per KEYED provider from the live enabled
  // set, so the model plans spawns against what actually exists (owner: dynamic,
  // not hardcoded). The universal truth first: a sub-agent is text-only.
  out += "\n[SUB-AGENT CAPABILITIES]\n"
         "A sub-agent returns TEXT ONLY to you and has NO DEVICE tools: it cannot "
         "send Telegram, write the device file store, or touch memory - so YOU "
         "(the head) do every OWNER-delivery step after it returns (artifact.save, "
         "then delivery). It CAN run its provider's connectors server-side, so to "
         "DRAFT an email or CREATE a Notion/Drive page, spawn a sub on a provider "
         "that has that connector and it performs the action in its own run and "
         "reports back. Decompose a big ask this way: sub-agents GATHER/RESEARCH "
         "(and run connectors); the HEAD assembles the results and delivers to the "
         "owner. Give each sub a project so its full reply auto-saves as a doc you "
         "can then deliver.\n";
  // A paused provider is no spawn target (CUM-821): its row says why and until when.
  auto spawnTargets = [&](const char* prov, bool up) {
    if (!up) return;
    std::string line = std::string("- spawn on ") + prov + ": ";
    std::vector<std::string> names;
    for (const ConnectorInfo& c : cs)
      if (provMatches(c, prov)) names.push_back(c.name);
    if (!std::strcmp(prov, "anthropic"))
      line += "cloud sandbox (bash, file read/write, web search/fetch)";
    else if (!std::strcmp(prov, "mistral") && !mistralWebSearchOnWire(cs))
      line += "hosted tools (its web_search is off)";
    else
      line += "web_search + hosted tools";
    if (!names.empty()) {
      line += "; connectors: ";
      for (size_t i = 0; i < names.size(); i++) line += (i ? ", " : "") + names[i];
    }
    out += line + "\n";
  };
  spawnTargets("openai", oaiUp);
  spawnTargets("anthropic", antUp);
  spawnTargets("mistral", misUp);
  // W12 (owner ask): what each sandbox is FOR - "can a sub be used for coding?"
  // had no honest answer in the prompt.
  // Verified live against the hosted GitHub MCP (tools/list): create_repository
  // and push_files/create_or_update_file ARE exposed - the old "no sub can push"
  // line was false in the API-write sense. The true limit is clone/build/run.
  out += "For CODING tasks: ";
  if (antUp) out += "an anthropic sub has a real sandbox (writes AND runs code, bash + files); ";
  out += "openai/mistral subs run Python via code_interpreter "
         "when the CODE SANDBOX line says so. The github connector works the GitHub API - issues/"
         "PRs/code search, and with a repo-scoped PAT it can CREATE repositories "
         "and push file contents - but it cannot clone, build, or run a repo.\n";

  // ⚠ HOW LONG A SUB MAY RUN - this was disclosed NOWHERE, and the model had no
  // way to know it. Live (2026-08-09, Nimbus-4): asked for an AI-news digest, the
  // model sent a multi-source sweep to a mistral sub; Mistral's Conversations API
  // is SYNCHRONOUS (no background/job id), the device's read deadline is 60 s, and
  // the sub's work was simply lost. The finance sub, a lighter ask, came back
  // fine. Routing is the ONLY lever - the cap is a provider limitation, not a knob
  // (and NEVER a reason to add device concurrency; see the stability constraint in
  // AGENTS.md). Emitted only for the providers that are actually keyed.
  if (misUp && (oaiUp || antUp)) {
    out += "HOW LONG A SUB MAY RUN: a spawned mistral sub-agent is capped at ~60 "
           "SECONDS (this is not a limit on your own turns) - its "
           "API is synchronous, so the device cannot wait past that and the sub's "
           "work is LOST, not delayed. Keep mistral subs to ONE focused lookup. "
           "For anything longer - a multi-source sweep, reading several pages, "
           "producing a document - spawn on ";
    out += oaiUp ? (antUp ? "openai or anthropic" : "openai") : "anthropic";
    out += ", which run asynchronously and may take minutes.\n";
  } else if (misUp) {
    out += "HOW LONG A SUB MAY RUN: a spawned mistral sub-agent is capped at ~60 "
           "SECONDS (its API is synchronous; this is not a limit on your own turns) "
           "and its work is LOST past that, so keep each sub "
           "to ONE focused lookup and split a big ask across several waves.\n";
  }

  // PDF/binary delivery and the code sandbox, from ONE rule (pdfRoute, critique B1).
  // "I can't make PDFs" was said on hardware while a route existed, and the opposite
  // lie was told too: Board 1 (2026-08-09) promised the openai path on a board whose
  // only code_interpreter was registered under mistral, and Lumi (Oct 2026) printed
  // "not possible", "CODE SANDBOX: available" and "OpenAI: full file output" in one
  // prompt. Every line below reads the same route, so they cannot disagree. The
  // PROCEDURE lives in the deliver-pdf skill (owner-editable, no OTA to fix a
  // recipe); the catalog carries only the config-gated DISCLOSURE.
  const PdfRoute pdf = pdfRoute(cs, ps);
  switch (pdf.path) {
    case PdfPath::OpenAiSandbox:
      out += "TO DELIVER A PDF (or other generated document): POSSIBLE on this device "
             "through an openai sub's code_interpreter. Do NOT say you cannot produce a "
             "PDF and do not downgrade to markdown - read the deliver-pdf skill (skill.get) "
             "and follow it.\n";
      break;
    case PdfPath::AnthropicSandbox:
      out += "TO DELIVER A PDF (or other generated document): POSSIBLE on this device "
             "through an anthropic sub's sandbox (the sub saves the file under "
             "/mnt/session/outputs/ and the device collects it). Do NOT say you cannot "
             "produce a PDF and do not downgrade to markdown - read the deliver-pdf skill "
             "(skill.get) and follow it.\n";
      break;
    case PdfPath::DeviceWriter:
      out += "TO DELIVER A PDF (or other generated document): POSSIBLE on this device "
             "with its own PDF writer (files.pdf: headings, text and simple tables; no "
             "charts or images). Do NOT downgrade to markdown - read the deliver-pdf "
             "skill (skill.get) and follow it.\n";
      break;
    case PdfPath::None:
      out += std::string("TO DELIVER A PDF: not possible right now - ") + pdf.blocker +
             ". Offer markdown or text and tell the owner exactly that. Do not spawn a "
             "sub to 'make a PDF': it cannot bring the file back.\n";
      break;
  }
  const bool oaiSbx = oaiUp && codeInterpreterOnWire(cs, "openai");
  const bool misSbx = misUp && codeInterpreterOnWire(cs, "mistral");
  if (oaiSbx || misSbx) {
    const char* which = "mistral";
    if (oaiSbx && misSbx) which = "openai and mistral";
    else if (oaiSbx) which = "openai";
    out += std::string("CODE SANDBOX: available on ") + which +
           " sub-agents (hosted code_interpreter): you can run code to build files";
    out += pdf.path == PdfPath::OpenAiSandbox || pdf.path == PdfPath::AnthropicSandbox
               ? "; finished files land under Files on the device.\n"
               : ", but this device cannot collect them yet (see the PDF line).\n";
  } else {
    // The switch on, its providers paused: say so, never "turn it on" (check of c962b5d0).
    const bool switchOn = (ps.openaiKeyed && codeInterpreterOnWire(cs, "openai")) ||
                          (ps.mistralKeyed && codeInterpreterOnWire(cs, "mistral"));
    out += switchOn ? "CODE SANDBOX: on, but the providers that run it are paused now (see their rows)."
                    : "CODE SANDBOX: the hosted code_interpreter is off. The owner turns on Code "
                      "sandbox on the device web page (Abilities > Tool use); it runs on an "
                      "OpenAI or Mistral key.";
    if (antUp) out += " An anthropic sub always has its own sandbox.";
    out += "\n";
  }

  bool anyEnabled = false;
  for (const ConnectorInfo& c : cs)
    if (c.enabled) { anyEnabled = true; break; }
  if (!anyEnabled)
    out += "(no connectors configured; the owner adds them on the device web page)\n";
  return out;
}

std::string knownCatalogJson() {
  JsonDocument d;
  JsonArray arr = d.to<JsonArray>();
  int n = 0;
  const KnownConnector* k = knownConnectors(n);
  for (int i = 0; i < n; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["id"] = k[i].id;
    o["name"] = k[i].displayName;
    o["providers"] = k[i].providers;
    o["kind"] = k[i].kind;
    o["cid"] = k[i].connectorId;
    // The id the card prefills when the owner picks Mistral: Mistral's own
    // workspace id (gcal -> google_calendar), never the OpenAI connector id above.
    if (std::strstr(k[i].providers, "mistral") && std::strcmp(k[i].kind, "builtin") != 0) {
      ConnectorInfo ci;
      ci.name = ci.type = k[i].id;
      ci.prov = "mistral";
      ci.kind = "connector";
      o["mcid"] = mistralConnectorId(ci);
    }
    o["cred"] = k[i].credentialLabel;
    o["desc"] = k[i].oneLine;
    o["docs"] = k[i].docsSlug;
    o["caps"] = k[i].caps;
    if (k[i].url[0]) o["url"] = k[i].url;
    if (k[i].signin) o["signin"] = true;
  }
  std::string out;
  serializeJson(d, out);
  return out;
}

// --- capability scope (CUM-159) ----------------------------------------------
const char* capScopeSlug(CapScope s) {
  switch (s) {
    case CapScope::OrchestratorDirect: return "orchestrator-direct";
    case CapScope::SubsessionsOnly:    return "subsessions-only";
    case CapScope::Unavailable:        return "unavailable";
  }
  return "unavailable";
}

const char* capScopeLabel(CapScope s) {
  switch (s) {
    case CapScope::OrchestratorDirect: return "Orchestrator";
    case CapScope::SubsessionsOnly:    return "Sub-agents";
    case CapScope::Unavailable:        return "Unavailable";
  }
  return "Unavailable";
}

static bool providerKeyed(const std::string& prov, const ProviderState& ps) {
  if (prov == "openai")    return ps.openaiKeyed;
  if (prov == "anthropic") return ps.anthropicKeyed;
  if (prov == "mistral")   return ps.mistralKeyed;
  // A provider-agnostic connector ("any") rides whatever provider the turn uses,
  // so it is usable as long as ANY provider is keyed.
  if (prov == "any")       return ps.openaiKeyed || ps.anthropicKeyed || ps.mistralKeyed;
  return false;   // a custom/unknown provider name has no key state here
}


// ---- lane CONN: the head model's connector refusal ----------------------------
bool modelRefusesBuiltinConnectors(const std::string& model) {
  return isMistralLarge4(model);   // under every id that means it (model_family.h)
}

CapScope connectorScope(const ConnectorInfo& c, const ProviderState& ps) {
  if (!providerKeyed(c.prov, ps)) return CapScope::Unavailable;   // NO KEY
  if (!c.enabled)                 return CapScope::Unavailable;   // owner turned it off
  if (c.auth == 0 || c.auth == 2) return CapScope::Unavailable;   // sign-in FAILED / credential missing
  // Keyed + enabled + credential ok. The head can run it on its OWN turns only
  // when the connector lives on the current host provider (or is provider-
  // agnostic); otherwise the head must spawn a sub-agent on that provider - the
  // exact split catalogText() states in prose.
  const bool onHost = (c.prov == "any") ||
                      (!ps.currentHost.empty() && c.prov == ps.currentHost);
  // A Studio connector that does not ride the Mistral head turn is sub-agent-only
  // even when mistral is the head (see ProviderState.mistralHeadCarriesStudio).
  if (onHost && !ps.mistralHeadCarriesStudio && isMistralStudioConnector(c))
    return CapScope::SubsessionsOnly;
  // Lane CONN: a head model that refuses its provider's built-in connectors
  // (mistral-large-4-0) can never run them on its own turns, whatever the attach
  // wiring says - the wire drops them after one refused request. Sub-agent only.
  if (onHost && headRefusesOwnConnectors(ps)) return CapScope::SubsessionsOnly;
  return onHost ? CapScope::OrchestratorDirect : CapScope::SubsessionsOnly;
}

}  // namespace orch
}  // namespace nimbus
