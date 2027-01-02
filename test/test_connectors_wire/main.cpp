#include <algorithm>
#include <unity.h>

#include <map>

#include <functional>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "nimbus/orch/connectors_wire.h"
#include "nimbus/orch/token_cache.h"
#include "nimbus/orch/token_refusals.h"

using nimbus::orch::attachAnthropicWire;
using nimbus::orch::attachMistralWire;
using nimbus::orch::attachOpenAIWire;
using nimbus::orch::catalogText;
using nimbus::orch::ConnectorInfo;
using nimbus::orch::knownCatalogJson;
using nimbus::orch::knownConnectors;
using nimbus::orch::ProviderState;
using nimbus::orch::CapScope;
using nimbus::orch::capScopeSlug;
using nimbus::orch::connectorScope;
using nimbus::orch::urlRoutableToProviderHead;
using nimbus::orch::forwardsToProviderHead;
using nimbus::orch::connectorConfigError;
using nimbus::orch::mistralConnectorId;
using nimbus::orch::connectorAuthFor;
using nimbus::orch::mistralWorkspaceState;
using nimbus::orch::noteMistralWorkspaceProbe;
using nimbus::orch::parseMistralWorkspaceConnectors;

void setUp() {}
void tearDown() {}

static ConnectorInfo mk(const char* name, const char* prov, const char* kind,
                        const char* url = "", const char* cid = "", bool en = true) {
  ConnectorInfo c;
  c.name = name;
  c.prov = prov;
  c.kind = kind;
  c.url = url;
  c.connectorId = cid;
  c.type = name;
  c.enabled = en;
  return c;
}

static std::string dump(const JsonDocument& d) {
  std::string s;
  serializeJson(d, s);
  return s;
}
static bool has(const JsonDocument& d, const char* needle) {
  return dump(d).find(needle) != std::string::npos;
}

// A bearer closure that returns a fixed token for a named connector.
static nimbus::orch::BearerFn fixedBearer(const char* forName, const char* tok) {
  std::string n = forName, t = tok;
  return [n, t](const ConnectorInfo& c) -> std::string { return c.name == n ? t : std::string(); };
}

// ---- golden helper (same contract as test_harness_goldens) ------------------
// GOLDEN_UPDATE=1 blesses; in compare mode a missing golden is a FAILURE and a
// drift dumps the current text to test/golden/out/<name> for `diff`.
static const char* kGoldenDir = "test/golden";
static const char* kOutDir = "test/golden/out";
static bool blessMode() {
  const char* e = std::getenv("GOLDEN_UPDATE");
  return e && std::strcmp(e, "1") == 0;
}
static bool readFileG(const std::string& path, std::string& out) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  char buf[4096];
  size_t n;
  out.clear();
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  std::fclose(f);
  return true;
}
static void writeFileG(const std::string& path, const std::string& text) {
  FILE* f = std::fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path.c_str());
  std::fwrite(text.data(), 1, text.size(), f);
  std::fclose(f);
}
static void checkTextGolden(const char* name, const std::string& current) {
  std::string goldenPath = std::string(kGoldenDir) + "/" + name;
  if (blessMode()) {
    writeFileG(goldenPath, current);
    TEST_MESSAGE((std::string("blessed ") + goldenPath).c_str());
    return;
  }
  std::string blessed;
  if (!readFileG(goldenPath, blessed)) {
    writeFileG(std::string(kOutDir) + "/" + name, current);
    TEST_FAIL_MESSAGE((std::string("missing golden ") + goldenPath).c_str());
    return;
  }
  if (blessed != current) {
    writeFileG(std::string(kOutDir) + "/" + name, current);
    TEST_FAIL_MESSAGE((std::string("catalog drift vs ") + goldenPath +
                       " - diff it against " + kOutDir + "/" + name).c_str());
  }
}

// ---- OpenAI attach ----------------------------------------------------------

static void test_openai_first_party_connector_id() {
  std::vector<ConnectorInfo> cs = {mk("gmail", "openai", "connector", "", "connector_gmail")};
  JsonDocument d;
  // First-party connectors attach only WITH a bearer (below: without one).
  attachOpenAIWire(d, cs, [](const ConnectorInfo&) { return std::string("tok123"); });
  TEST_ASSERT_EQUAL(1, d["tools"].as<JsonArrayConst>().size());
  TEST_ASSERT_EQUAL_STRING("mcp", d["tools"][0]["type"]);
  TEST_ASSERT_EQUAL_STRING("connector_gmail", d["tools"][0]["connector_id"]);
  TEST_ASSERT_EQUAL_STRING("never", d["tools"][0]["require_approval"]);
  TEST_ASSERT_FALSE(d["tools"][0]["server_url"].is<const char*>());
  // REGRESSION (live, nimbus-5 2026-08-07): server_label is required by the
  // OpenAI API on EVERY mcp tool - the connector_id branch omitted it, so one
  // enabled first-party connector 400'd every head turn on that provider.
  TEST_ASSERT_EQUAL_STRING("gmail", d["tools"][0]["server_label"]);
}

static void test_openai_remote_mcp_with_bearer() {
  std::vector<ConnectorInfo> cs = {mk("github", "openai", "mcp", "https://api.githubcopilot.com/mcp/")};
  JsonDocument d;
  attachOpenAIWire(d, cs, fixedBearer("github", "ghp_secret"));
  TEST_ASSERT_EQUAL_STRING("github", d["tools"][0]["server_label"]);
  TEST_ASSERT_EQUAL_STRING("https://api.githubcopilot.com/mcp/", d["tools"][0]["server_url"]);
  TEST_ASSERT_EQUAL_STRING("ghp_secret", d["tools"][0]["authorization"]);
}

static void test_openai_prov_filtering() {
  std::vector<ConnectorInfo> cs = {
      mk("a", "mistral", "builtin"),          // wrong provider -> skip
      mk("b", "any", "mcp", "https://x"),     // "any" -> included
      mk("c", "openai", "mcp", "https://y"),  // openai -> included
      mk("d", "openai", "mcp", "https://z", "", false),  // disabled -> skip
  };
  JsonDocument d;
  attachOpenAIWire(d, cs, nullptr);
  TEST_ASSERT_EQUAL(2, d["tools"].as<JsonArrayConst>().size());
  TEST_ASSERT_FALSE(has(d, "\"a\""));
  TEST_ASSERT_TRUE(has(d, "https://x"));
  TEST_ASSERT_TRUE(has(d, "https://y"));
  TEST_ASSERT_FALSE(has(d, "https://z"));
}

// ---- CUM-255: prov-routing guard (LAN MCP URL must never reach a head) -------

// A device-dialed MCP with a private (LAN) URL. mk() leaves deviceDialed false,
// so set it (and appr) the way the connectors blob "dev":1/"appr":1 flags parse.
static ConnectorInfo mkDeviceDialed(const char* name, const char* prov, const char* url) {
  ConnectorInfo c = mk(name, prov, "mcp", url);
  c.deviceDialed = true;
  c.approved = true;
  return c;
}

// THE REGRESSION (CUM-61 live validation -> CUM-255): a device-dialed MCP entry
// with `prov` omitted parses to prov=="any"; the old provMatches() then forwarded
// its LAN URL to the OpenAI head as server_url, which OpenAI's cloud cannot reach
// (HTTP 424) - killing the WHOLE turn. The guard keeps a device-dialed default
// entry device-side: zero tools attached to any head, so the turn survives and
// only the device-side client dials it.
static void test_cum255_device_dialed_lan_not_forwarded_to_head() {
  ConnectorInfo lan = mkDeviceDialed("myfs", "any", "http://192.168.50.145:8765/mcp");
  std::vector<ConnectorInfo> cs = {lan};
  JsonDocument oa;
  attachOpenAIWire(oa, cs, nullptr);
  TEST_ASSERT_FALSE(oa["tools"].is<JsonArrayConst>());   // nothing forwarded -> turn survives
  JsonDocument an;
  attachAnthropicWire(an, cs, nullptr);
  TEST_ASSERT_FALSE(an["mcp_servers"].is<JsonArrayConst>());
  JsonDocument mi;
  attachMistralWire(mi, cs);
  TEST_ASSERT_FALSE(mi["tools"].is<JsonArrayConst>());
  // The guard predicate agrees for every head.
  TEST_ASSERT_FALSE(forwardsToProviderHead(lan, "openai"));
  TEST_ASSERT_FALSE(forwardsToProviderHead(lan, "anthropic"));
  TEST_ASSERT_FALSE(forwardsToProviderHead(lan, "mistral"));
}

// urlRoutableToProviderHead: only a public http(s) host is routable from a
// provider's cloud. Loopback, RFC-1918, link-local, .local, non-http => false.
static void test_url_routable_predicate() {
  TEST_ASSERT_TRUE(urlRoutableToProviderHead("https://api.githubcopilot.com/mcp/"));
  TEST_ASSERT_TRUE(urlRoutableToProviderHead("https://mcp.linear.app/mcp"));
  TEST_ASSERT_TRUE(urlRoutableToProviderHead("http://93.184.216.34/mcp"));  // public IP
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://192.168.1.20:3111/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://10.0.0.5/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://172.16.4.4/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://172.31.255.1/mcp"));
  TEST_ASSERT_TRUE(urlRoutableToProviderHead("http://172.15.0.1/mcp"));     // just outside 172.16/12
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://169.254.10.10/mcp")); // link-local
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://127.0.0.1:8080/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://localhost:3000/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://nimbus-6.local/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://0.0.0.0/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://[::1]:9000/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("ftp://example.com/mcp"));    // non-http scheme
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://user@192.168.1.1/mcp"));  // userinfo can't hide a LAN host
  TEST_ASSERT_FALSE(urlRoutableToProviderHead(""));
  // Evasion variants a review confirmed (CUM-255 hardening) - all must be caught:
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://127.0.0.1?x=1"));      // query, no path
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://10.0.0.5#frag"));      // fragment, no path
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://[::ffff:10.0.0.1]/mcp"));   // IPv4-mapped private
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://[::ffff:127.0.0.1]/mcp"));  // IPv4-mapped loopback
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://[0:0:0:0:0:0:0:1]/mcp"));   // non-canonical loopback
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://[0::1]/mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://localhost./mcp"));     // trailing-dot FQDN
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://printer.local./mcp"));
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://10.0.0.1./mcp"));      // trailing-dot IPv4
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://2130706433/mcp"));     // decimal 127.0.0.1
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://0x7f000001/mcp"));     // hex 127.0.0.1
  TEST_ASSERT_FALSE(urlRoutableToProviderHead("http://3232235521/mcp"));     // decimal 192.168.0.1
  // A public IPv4-mapped IPv6 and a public integer host stay routable.
  TEST_ASSERT_TRUE(urlRoutableToProviderHead("http://[::ffff:93.184.216.34]/mcp"));
}

// A kind=="connector" entry with an EMPTY connector_id falls into attachOpenAIWire's
// server_url branch, so a private URL there must ALSO be blocked - the guard keys on
// URL presence, not kind=="mcp". (Review-confirmed bypass; CUM-255 hardening.)
static void test_cum255_connector_kind_empty_cid_lan_blocked() {
  ConnectorInfo c = mk("x", "openai", "connector", "http://192.168.1.10/mcp", "");  // cid empty
  std::vector<ConnectorInfo> cs = {c};
  JsonDocument d;
  attachOpenAIWire(d, cs, [](const ConnectorInfo&) { return std::string("tok"); });
  TEST_ASSERT_FALSE(d["tools"].is<JsonArrayConst>());   // LAN url never emitted as server_url
  TEST_ASSERT_FALSE(forwardsToProviderHead(c, "openai"));
  // The same shape with a PUBLIC url still forwards (server_url branch works).
  ConnectorInfo pub = mk("y", "openai", "connector", "https://api.example.com/mcp", "");
  std::vector<ConnectorInfo> cs2 = {pub};
  JsonDocument d2;
  attachOpenAIWire(d2, cs2, [](const ConnectorInfo&) { return std::string("tok"); });
  TEST_ASSERT_EQUAL(1, d2["tools"].as<JsonArrayConst>().size());
}

// CLASS GUARD (the invariant, not the instance): over the WHOLE prov-resolution
// table, a private/LAN MCP URL is forwarded to NO head for ANY prov value, and a
// new/unknown prov value routes to NO head (fail-closed). A public URL keeps its
// explicit routing. If a future prov is added without an explicit routing rule,
// this test FAILS rather than silently forwarding it.
static void test_prov_routing_table_is_fail_closed() {
  const char* heads[] = {"openai", "anthropic", "mistral"};
  // Every prov value a blob might carry, including an unknown/future one.
  const char* provs[] = {"openai", "anthropic", "mistral", "any", "device", "", "grok"};

  for (const char* p : provs) {
    // 1. A private/LAN MCP URL must NEVER be forwarded, whatever the prov says.
    ConnectorInfo lan = mk("srv", p, "mcp", "http://192.168.1.50:3111/mcp");
    for (const char* h : heads)
      TEST_ASSERT_FALSE_MESSAGE(forwardsToProviderHead(lan, h),
                                "a LAN MCP URL must never reach a provider head");

    // 2. A device-dialed entry at this prov never reaches a head unless the prov
    //    EXPLICITLY names that head (public URL, so the URL guard is not the cause).
    ConnectorInfo dev = mkDeviceDialed("srv", p, "https://public.example.com/mcp");
    for (const char* h : heads) {
      bool expect = (std::string(p) == h);   // explicit head name only; never via "any"
      TEST_ASSERT_EQUAL_MESSAGE(expect, forwardsToProviderHead(dev, h),
                                "device-dialed routes to a head only on an explicit prov");
    }

    // 3. A plain (not device-dialed) public MCP: only the explicit head or "any".
    ConnectorInfo pub = mk("srv", p, "mcp", "https://public.example.com/mcp");
    for (const char* h : heads) {
      bool expect = (std::string(p) == h) || (std::string(p) == "any");
      TEST_ASSERT_EQUAL_MESSAGE(expect, forwardsToProviderHead(pub, h),
                                "an unknown/future prov must route to NO head");
    }
  }
}

// The config-time validator: an entry that WOULD be forwarded to a head with an
// unroutable URL is rejected with a clear error; every safe shape passes.
static void test_connector_config_error() {
  // A plain LAN MCP with prov omitted (parses to "any") would be forwarded -> reject.
  TEST_ASSERT_FALSE(connectorConfigError(mk("x", "any", "mcp", "http://192.168.1.9/mcp")).empty());
  // Explicitly routed to a head with a LAN URL -> reject (names the next step).
  std::string e = connectorConfigError(mk("x", "openai", "mcp", "http://10.1.2.3/mcp"));
  TEST_ASSERT_FALSE(e.empty());
  // CUM-514: the step it names exists (the raw JSON editor's "dev":1 + approval),
  // never a "device-dialed" switch the web page does not have.
  TEST_ASSERT_TRUE(e.find("Advanced - edit raw JSON") != std::string::npos);
  TEST_ASSERT_TRUE(e.find("\"dev\":1") != std::string::npos);
  TEST_ASSERT_TRUE(e.find("Turn on device-dialed") == std::string::npos);
  // A device-dialed LAN entry at the default prov "any" is device-side -> OK.
  TEST_ASSERT_TRUE(connectorConfigError(mkDeviceDialed("x", "any", "http://192.168.1.9/mcp")).empty());
  // A device-dialed entry with an EXPLICIT head prov + LAN url is still device-side
  // (the attach guard blocks the head path); do not flag it with "turn on
  // device-dialed" when it already is - review-confirmed wording bug.
  TEST_ASSERT_TRUE(connectorConfigError(mkDeviceDialed("x", "openai", "http://192.168.1.9/mcp")).empty());
  // A public MCP URL routed to a head -> OK.
  TEST_ASSERT_TRUE(connectorConfigError(mk("x", "openai", "mcp", "https://api.example.com/mcp")).empty());
  // Non-mcp kinds carry no dialed URL -> never this error.
  TEST_ASSERT_TRUE(connectorConfigError(mk("gmail", "openai", "connector", "", "connector_gmail")).empty());
  TEST_ASSERT_TRUE(connectorConfigError(mk("web_search", "mistral", "builtin")).empty());
  // An unknown/future prov targets no head, so a LAN URL there is not a config
  // error (it simply attaches nowhere) - the attach guard still keeps it off heads.
  TEST_ASSERT_TRUE(connectorConfigError(mk("x", "grok", "mcp", "http://192.168.1.9/mcp")).empty());
}

// Lane E2-ASK1: a whole list. Of two entries with one name a save, an approval and the token find the first (an approval of the second was
// the first one's, and the second went to its provider with the first one's token), so a list with such a pair is refused.
static void test_a_name_stands_once_in_a_list() {
  using nimbus::orch::connectorSetError;
  const ConnectorInfo own = mkDeviceDialed("home", "any", "https://a.example.dev/mcp"),
                      sent = mk("home", "openai", "mcp", "https://b.example.dev/mcp"),
                      work = mk("work", "openai", "mcp", "https://b.example.dev/mcp");
  const char* kTwice = "Two connectors are named \"home\". Rename or remove one, then try again.";
  for (const std::vector<ConnectorInfo>& cs : {std::vector<ConnectorInfo>{own, own}, {own, sent}, {sent, own}, {own, work, sent}, {work, sent, own}})
    TEST_ASSERT_EQUAL_STRING(kTwice, connectorSetError(cs).c_str());
  ConnectorInfo off = sent;   // off, it is still what a card's Save would find
  off.enabled = false;
  TEST_ASSERT_EQUAL_STRING(kTwice, connectorSetError({own, off}).c_str());
  ConnectorInfo type = work;   // two of one service under two names are two connectors
  type.type = "home";
  for (const std::vector<ConnectorInfo>& cs : {std::vector<ConnectorInfo>{}, {own}, {own, work}, {own, type}})
    TEST_ASSERT_EQUAL_STRING("", connectorSetError(cs).c_str());
  // Lane E2-SIGN1: two servers whose tools would have one name (mcp.my_notes.find). Anything but a tool server has no such names.
  const ConnectorInfo spaced = mkDeviceDialed("my notes", "any", "https://a.example.dev/mcp"),
                      dashed = mk("my-notes", "openai", "mcp", "https://b.example.dev/mcp");
  const std::string slugs = connectorSetError({spaced, work, dashed});
  TEST_ASSERT_TRUE_MESSAGE(slugs.find("\"my notes\"") != std::string::npos && slugs.find("\"my-notes\"") != std::string::npos, slugs.c_str());
  TEST_ASSERT_EQUAL_STRING("", connectorSetError({spaced, mk("my-notes", "openai", "connector", "", "connector_gmail")}).c_str());
  // An entry's own error is found wherever it stands.
  const ConnectorInfo lan = mk("lan", "openai", "mcp", "http://10.1.2.3/mcp");
  TEST_ASSERT_EQUAL_STRING(connectorConfigError(lan).c_str(), connectorSetError({own, work, lan}).c_str());
}

// List 243: a list an earlier version stored can hold two entries of one name. A token is found by the name, so it is the first
// one's: the second goes out without one, whether the first is on, off or another provider's.
static void test_the_second_of_one_name_goes_without_a_token() {
  const nimbus::orch::BearerFn byName = [](const ConnectorInfo& c) { return c.name == "work" ? std::string("FIRST") : std::string("OTHER"); };
  for (const char* first : {R"("prov":"anthropic","en":1)", R"("prov":"openai","en":0)", R"("dev":1,"appr":1,"en":1)"}) {
    const std::string blob = std::string(R"([{"name":"work","kind":"mcp","url":"https://a.example.dev/mcp","tok":"FIRST",)") + first +
        R"(},{"name":"work","kind":"mcp","url":"https://b.example.dev/mcp","prov":"any","en":1,"tok":"SECOND"},)"
        R"({"name":"other","kind":"mcp","url":"https://c.example.dev/mcp","prov":"any","en":1,"tok":"OTHER"}])";
    std::vector<ConnectorInfo> cs;
    TEST_ASSERT_EQUAL_INT(3, parseConnectorsJson(blob.c_str(), cs, 24));
    JsonDocument oa, an;
    attachOpenAIWire(oa, cs, byName);
    attachAnthropicWire(an, cs, byName);
    std::string sent, ant;
    serializeJson(oa, sent);
    serializeJson(an, ant);
    TEST_ASSERT_TRUE_MESSAGE(sent.find("FIRST") == std::string::npos, sent.c_str());
    TEST_ASSERT_TRUE_MESSAGE(sent.find("b.example.dev") != std::string::npos && sent.find("OTHER") != std::string::npos, sent.c_str());
    const size_t b = ant.find("b.example.dev");   // Anthropic's request: no token in that server's own part
    TEST_ASSERT_TRUE_MESSAGE(b != std::string::npos, ant.c_str());
    const size_t from = ant.rfind('{', b), to = ant.find('}', b);
    TEST_ASSERT_TRUE_MESSAGE(ant.substr(from, to - from).find("FIRST") == std::string::npos, ant.c_str());
  }
}

// ---- Mistral attach ---------------------------------------------------------

static void test_mistral_builtin_and_studio_connector() {
  ConnectorInfo notion = mk("notion", "mistral", "connector");  // Studio connector by name
  ConnectorInfo custom = mk("wiki", "mistral", "connector");
  custom.connectorId = "conn_abc123";                           // custom MCP by UUID
  std::vector<ConnectorInfo> cs = {
      mk("web_search", "mistral", "builtin"),
      notion,
      custom,
      mk("github", "openai", "mcp", "https://x"),               // wrong provider -> skip
  };
  JsonDocument d;
  attachMistralWire(d, cs);
  TEST_ASSERT_EQUAL(3, d["tools"].as<JsonArrayConst>().size());
  // built-in tool: {type:"web_search"}
  TEST_ASSERT_EQUAL_STRING("web_search", d["tools"][0]["type"]);
  TEST_ASSERT_FALSE(d["tools"][0]["connector_id"].is<const char*>());
  // Studio connector by name: {type:"connector", connector_id:"notion"}
  TEST_ASSERT_EQUAL_STRING("connector", d["tools"][1]["type"]);
  TEST_ASSERT_EQUAL_STRING("notion", d["tools"][1]["connector_id"]);
  // custom connector by UUID takes connectorId over name
  TEST_ASSERT_EQUAL_STRING("connector", d["tools"][2]["type"]);
  TEST_ASSERT_EQUAL_STRING("conn_abc123", d["tools"][2]["connector_id"]);
}

// ---- Anthropic attach -------------------------------------------------------

static void test_anthropic_mcp_servers_with_token() {
  std::vector<ConnectorInfo> cs = {
      mk("notion", "anthropic", "mcp", "https://mcp.notion.com"),
      mk("gmail", "anthropic", "connector", "", "connector_gmail"),  // no url -> skip
      mk("web_search", "mistral", "builtin"),                        // wrong provider
  };
  JsonDocument d;
  attachAnthropicWire(d, cs, fixedBearer("notion", "secret_ntn"));
  TEST_ASSERT_EQUAL(1, d["mcp_servers"].as<JsonArrayConst>().size());
  TEST_ASSERT_EQUAL_STRING("url", d["mcp_servers"][0]["type"]);
  TEST_ASSERT_EQUAL_STRING("https://mcp.notion.com", d["mcp_servers"][0]["url"]);
  TEST_ASSERT_EQUAL_STRING("notion", d["mcp_servers"][0]["name"]);
  TEST_ASSERT_EQUAL_STRING("secret_ntn", d["mcp_servers"][0]["authorization_token"]);
}

static void test_anthropic_no_tools_key_polluted() {
  // Anthropic connectors must NOT land in tools[] (that is the agent toolset).
  std::vector<ConnectorInfo> cs = {mk("notion", "any", "mcp", "https://mcp.notion.com")};
  JsonDocument d;
  attachAnthropicWire(d, cs, nullptr);
  TEST_ASSERT_FALSE(d["tools"].is<JsonArrayConst>());
  TEST_ASSERT_EQUAL(1, d["mcp_servers"].as<JsonArrayConst>().size());
}

// ---- catalog text -----------------------------------------------------------

static void test_catalog_marks_current_provider() {
  std::vector<ConnectorInfo> cs = {
      mk("github", "openai", "mcp", "https://x"),
      mk("web_search", "mistral", "builtin"),
  };
  ProviderState ps;
  ps.openaiKeyed = ps.mistralKeyed = true;
  ps.currentHost = "openai";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("currently running on openai") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("openai (YOU are here)") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("Enabled connectors: github") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("web_search") != std::string::npos);
  // The current host is NOT anthropic, so anthropic is not the "you" line.
  TEST_ASSERT_TRUE(t.find("anthropic (YOU are here)") == std::string::npos);
}

// A Mistral connector (Studio connector or hosted built-in) has no device
// credential - it is authorized in the owner's Mistral account. So an enabled-but-
// unauthorized (auth==2) Mistral non-mcp connector must point at Mistral Studio, NOT
// tell the owner to "add a credential" here; a device-token MCP still says the latter.
static void test_catalog_mistral_studio_points_at_studio_not_device() {
  ConnectorInfo studio = mk("gcal", "mistral", "connector");  // Studio connector by name
  studio.enabled = true; studio.auth = 2;                     // enabled, not authorized
  ConnectorInfo mcp = mk("slack", "mistral", "mcp");          // device-token MCP
  mcp.enabled = true; mcp.auth = 2;
  std::vector<ConnectorInfo> cs = {studio, mcp};
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "mistral";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("Mistral Studio account") != std::string::npos);          // gcal
  TEST_ASSERT_TRUE(t.find("NO credential - not usable until the owner adds one")
                   != std::string::npos);                                            // slack
}

// CUM-523: files.send (like reply.telegram) is offered only on a turn that can
// deliver over Telegram, while the connector catalog rides every turn. So no
// catalog text names it: not the built-ins' blurbs, not [SUB-AGENT CAPABILITIES],
// on any provider, with every catalog connector enabled.
static void test_catalog_never_names_files_send() {
  int n = 0;
  const nimbus::orch::KnownConnector* k = knownConnectors(n);
  std::vector<ConnectorInfo> cs;
  for (int i = 0; i < n; i++) {
    for (const char* f : {k[i].oneLine, k[i].caps, k[i].credentialLabel})
      TEST_ASSERT_TRUE_MESSAGE(std::string(f).find("files.send") == std::string::npos, k[i].id);
    const std::string provs = k[i].providers;
    cs.push_back(mk(k[i].id, provs.substr(0, provs.find(',')).c_str(), k[i].kind));
  }
  for (const char* host : {"openai", "anthropic", "mistral"}) {
    ProviderState ps;
    ps.openaiKeyed = ps.anthropicKeyed = ps.mistralKeyed = true;
    ps.currentHost = host;
    const std::string t = catalogText(cs, ps);
    TEST_ASSERT_TRUE_MESSAGE(t.find("files.send") == std::string::npos, host);
    TEST_ASSERT_TRUE_MESSAGE(t.find("[SUB-AGENT CAPABILITIES]") != std::string::npos, host);
  }
}

static void test_catalog_no_connectors() {
  std::vector<ConnectorInfo> cs;
  ProviderState ps;
  ps.anthropicKeyed = true;
  ps.currentHost = "anthropic";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("no connectors configured") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("NO KEY") != std::string::npos);  // openai/mistral unkeyed
}

// ---- known catalog ----------------------------------------------------------

static void test_known_catalog_json_shape() {
  std::string j = knownCatalogJson();
  JsonDocument d;
  TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(d, j).code());
  TEST_ASSERT_TRUE(d.is<JsonArrayConst>());
  int n = 0;
  knownConnectors(n);
  TEST_ASSERT_EQUAL(n, (int)d.as<JsonArrayConst>().size());
  TEST_ASSERT_TRUE(j.find("\"github\"") != std::string::npos);
  TEST_ASSERT_TRUE(j.find("\"gmail\"") != std::string::npos);
  TEST_ASSERT_TRUE(j.find("mistral-builtins") != std::string::npos);
  // Every row carries the join + link fields + the honest capability caps.
  for (JsonObjectConst o : d.as<JsonArrayConst>()) {
    TEST_ASSERT_TRUE(o["id"].is<const char*>());
    TEST_ASSERT_TRUE(o["docs"].is<const char*>());
    TEST_ASSERT_TRUE(o["cred"].is<const char*>());
    TEST_ASSERT_TRUE(o["caps"].is<const char*>());
  }
  // The honest Gmail caveat (draft-only, no send) is carried in the catalog.
  TEST_ASSERT_TRUE(j.find("NO send") != std::string::npos);
  // CUM-514 (L20 audit): the class - a Mistral-only connector with no device
  // field to fill (Studio-authorized: no connector_id slot, no token read) never
  // asks for a token in its credential hint. Slack used to ask for "xoxb-...".
  for (JsonObjectConst o : d.as<JsonArrayConst>()) {
    const std::string id = o["id"] | "", prov = o["providers"] | "", cred = o["cred"] | "";
    if (prov != "mistral" || std::string(o["kind"] | "") == "builtin") continue;
    TEST_ASSERT_TRUE_MESSAGE(cred.find("xoxb") == std::string::npos, id.c_str());
    TEST_ASSERT_TRUE_MESSAGE(cred.find("Mistral") != std::string::npos, id.c_str());
  }
}

// Lane E2-SIGN1: a row with a tool server of its own names an address the client takes (https, a public name), a sign-in needs one,
// and a row that no provider runs is of no use without one. The page gets all three.
static void test_catalog_addresses() {
  int n = 0, signins = 0;
  const nimbus::orch::KnownConnector* k = knownConnectors(n);
  JsonDocument d;
  deserializeJson(d, knownCatalogJson());
  for (int i = 0; i < n; i++) {
    const std::string url = k[i].url, host = url.size() > 8 ? url.substr(8, url.find('/', 8) - 8) : "";
    if (std::string(k[i].providers) == "any") TEST_ASSERT_FALSE_MESSAGE(url.empty(), k[i].id);
    if (k[i].signin) TEST_ASSERT_FALSE_MESSAGE(url.empty(), k[i].id);
    if (!url.empty()) {
      TEST_ASSERT_TRUE_MESSAGE(url.rfind("https://", 0) == 0 && host.find('.') != std::string::npos, k[i].id);
      TEST_ASSERT_TRUE_MESSAGE(host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") == std::string::npos, k[i].id);
      TEST_ASSERT_TRUE_MESSAGE(std::string(k[i].kind) == "mcp", k[i].id);
      // His own key or nothing: a card says which.
      TEST_ASSERT_TRUE_MESSAGE(k[i].signin || k[i].credentialLabel[0], k[i].id);
    }
    TEST_ASSERT_EQUAL_STRING(k[i].url, d[i]["url"] | "");
    TEST_ASSERT_EQUAL(k[i].signin, d[i]["signin"] | false);
    for (int j = 0; j < i; j++) TEST_ASSERT_TRUE_MESSAGE(std::string(k[i].id) != k[j].id, k[i].id);
    signins += k[i].signin;
  }
  TEST_ASSERT_EQUAL(9, signins);
}

// A caps'd, ENABLED connector surfaces its real capability/limit line to the model
// so it can't hallucinate an action the connector has no tool for (the Gmail-send
// hallucination regression).
static void test_catalog_surfaces_connector_caps() {
  std::vector<ConnectorInfo> cs = {mk("gmail", "mistral", "connector")};
  ProviderState ps;
  ps.mistralKeyed = true;
  ps.currentHost = "mistral";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("capabilities/limits") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("NO send tool") != std::string::npos);
}

// GitHub caps honesty - verified LIVE against api.githubcopilot.com/mcp/
// tools/list (44 tools): repo creation + file pushes EXIST; Actions/Gists do
// not. The old string was silent on creation and claimed Actions/Gists - the
// model either refused something that works or promised something absent
// (the eval-baseline confabulated-422 class).
static void test_github_caps_state_repo_creation() {
  std::vector<ConnectorInfo> cs = {mk("github", "openai", "mcp", "https://x")};
  ProviderState ps;
  ps.openaiKeyed = true;
  ps.currentHost = "openai";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("CREATE repositories") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("repo scope") != std::string::npos);
  // The clone/build/run limit is still stated; the false blanket "cannot push"
  // is gone (the API pushes file contents; it does not git-push a clone).
  TEST_ASSERT_TRUE(t.find("cannot CLONE, BUILD, or RUN") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("No sub can push") == std::string::npos);
}

// Discoverability: available-but-unconfigured catalog entries are named in ONE
// line so "could you do X?" is answerable when nothing is set up - and a
// configured id must NOT appear in that line.
static void test_catalog_names_unconfigured_connectors() {
  ProviderState ps;
  ps.openaiKeyed = true;
  ps.currentHost = "openai";
  // Nothing configured: the line lists the catalog (github among it).
  std::string t0 = catalogText({}, ps);
  size_t at = t0.find("Not configured (owner can add");
  TEST_ASSERT_TRUE(at != std::string::npos);
  std::string line0 = t0.substr(at, t0.find('\n', at) - at);
  TEST_ASSERT_TRUE(line0.find("github") != std::string::npos);
  // github configured: it leaves the line; others (e.g. notion) stay.
  std::vector<ConnectorInfo> cs = {mk("github", "openai", "mcp", "https://x")};
  std::string t1 = catalogText(cs, ps);
  at = t1.find("Not configured (owner can add");
  TEST_ASSERT_TRUE(at != std::string::npos);
  std::string line1 = t1.substr(at, t1.find('\n', at) - at);
  TEST_ASSERT_TRUE(line1.find("github") == std::string::npos);
  TEST_ASSERT_TRUE(line1.find("notion") != std::string::npos);
}

// GRID-BORN (2026-08-07): a first-party connector with NO auth token must be
// SKIPPED, not attached - OpenAI rejects connector_id without authorization,
// which poisons the whole turn (the nimbus-5 field-failure class).
static void test_openai_first_party_without_bearer_is_skipped() {
  std::vector<ConnectorInfo> cs = {mk("gmail", "openai", "connector", "", "connector_gmail")};
  JsonDocument d;
  attachOpenAIWire(d, cs, nullptr);
  TEST_ASSERT_EQUAL(0, d["tools"].as<JsonArrayConst>().size());
}

// GRID-BORN: Mistral connector ids are Mistral's OWN namespace. An unknown id
// is silently IGNORED by the API (200, no tools) - so an OpenAI-namespace or
// legacy id must map to the workspace-listed canonical id.
static void test_mistral_ids_map_to_the_mistral_namespace() {
  std::vector<ConnectorInfo> cs = {
      mk("github", "mistral", "connector", "", ""),                    // blank -> canonical
      mk("gdrive", "mistral", "connector", "", "connector_googledrive"),  // OpenAI ns -> canonical
      mk("gcal", "mistral", "connector", "", "connector_googlecalendar"),
      mk("notion", "mistral", "connector", "", "0198f11d-uuid"),       // explicit id WINS
  };
  JsonDocument d;
  attachMistralWire(d, cs);
  TEST_ASSERT_EQUAL_STRING("github_app", d["tools"][0]["connector_id"]);
  TEST_ASSERT_EQUAL_STRING("google_drive_mcp", d["tools"][1]["connector_id"]);
  TEST_ASSERT_EQUAL_STRING("google_calendar", d["tools"][2]["connector_id"]);
  TEST_ASSERT_EQUAL_STRING("0198f11d-uuid", d["tools"][3]["connector_id"]);
}

// GRID-BORN: bare document_library 422s the whole Mistral request (it needs a
// library id) - skipped until one can ride the blob.
static void test_mistral_document_library_bare_is_skipped() {
  std::vector<ConnectorInfo> cs = {mk("document_library", "mistral", "builtin", "", "")};
  JsonDocument d;
  attachMistralWire(d, cs);
  TEST_ASSERT_EQUAL(0, d["tools"].as<JsonArrayConst>().size());
}

// ---- W3: verified marking + custom MCP + [SUB-AGENT CAPABILITIES] ----------

static void test_catalog_marks_verified_state() {
  std::vector<ConnectorInfo> cs;
  ProviderState ps;
  ps.openaiKeyed = true;    ps.openaiVerified = 1;    // verified
  ps.anthropicKeyed = true; ps.anthropicVerified = 0; // rejected
  ps.mistralKeyed = true;   ps.mistralVerified = -1;  // unchecked
  ps.currentHost = "openai";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("available, VERIFIED") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("REJECTED on last check") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("not yet verified") != std::string::npos);
}

// W7b: the OpenAI code_interpreter BUILTIN attaches as its own tool type (with
// the auto container), never the mcp shape - and an unknown openai builtin is
// skipped rather than emitted as a doomed mcp entry.
// CUM-49: the CODE SANDBOX availability line must be gated on a KEYED provider, not
// just an enabled code_interpreter builtin (the toggle injects the builtin regardless
// of keys). Off when no key; available only when keyed.
static void test_code_sandbox_availability_key_gated() {
  std::vector<ConnectorInfo> cs = {mk("code_interpreter", "openai", "builtin")};
  ProviderState off;                          // no provider keyed
  std::string toff = catalogText(cs, off);
  TEST_ASSERT_TRUE(toff.find("CODE SANDBOX: the hosted code_interpreter is off") != std::string::npos);
  TEST_ASSERT_TRUE(toff.find("CODE SANDBOX: available") == std::string::npos);
  ProviderState on;
  on.openaiKeyed = true;                      // now a keyed provider can run it
  std::string ton = catalogText(cs, on);
  TEST_ASSERT_TRUE(ton.find("CODE SANDBOX: available") != std::string::npos);
}

static void test_openai_code_interpreter_builtin_attaches() {
  std::vector<ConnectorInfo> cs = {
      mk("code_interpreter", "openai", "builtin"),
      mk("image_generation", "openai", "builtin"),   // not wired -> skipped
  };
  JsonDocument d;
  attachOpenAIWire(d, cs, nullptr);
  TEST_ASSERT_EQUAL(1, d["tools"].as<JsonArrayConst>().size());
  TEST_ASSERT_EQUAL_STRING("code_interpreter", d["tools"][0]["type"]);
  TEST_ASSERT_EQUAL_STRING("auto", d["tools"][0]["container"]["type"]);
  TEST_ASSERT_FALSE(d["tools"][0]["server_label"].is<const char*>());  // no mcp shape
}

// W12: enabled is a checkbox, not health - the catalog surfaces the two states
// that need intervention (failed sign-in, missing credential) and leaves a
// healthy connector as a bare name.
static void test_catalog_marks_connector_auth_problems() {
  ConnectorInfo ok = mk("notion", "mistral", "mcp", "https://mcp.notion.com");
  ok.auth = 1;
  ConnectorInfo failed = mk("gmail", "mistral", "connector");
  failed.auth = 0;
  ConnectorInfo missing = mk("linear", "mistral", "mcp", "https://mcp.linear.app/mcp");
  missing.auth = 2;
  std::vector<ConnectorInfo> cs = {ok, failed, missing};
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "mistral";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("gmail (sign-in FAILED - tell the owner)") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("linear (NO credential - not usable") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("notion,") != std::string::npos ||
                   t.find("notion\n") != std::string::npos);   // bare name, no marker
  TEST_ASSERT_TRUE(t.find("notion (") == std::string::npos);
  // W12 coding guidance is present
  TEST_ASSERT_TRUE(t.find("For CODING tasks") != std::string::npos);
}

// W3b: with validation OFF (capProbe==0) the catalog makes NO verified/rejected
// claim even when the cache has one - it reports key-presence and trusts it.
static void test_catalog_validation_off_makes_no_claim() {
  std::vector<ConnectorInfo> cs;
  ProviderState ps;
  ps.openaiKeyed = true; ps.openaiVerified = 1;   // cache SAYS verified...
  ps.capProbe = 0;                                // ...but validation is OFF
  ps.currentHost = "openai";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("validation off - trusting key presence") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("available, VERIFIED") == std::string::npos);  // no claim
}

static void test_catalog_custom_mcp_gets_a_line() {
  std::vector<ConnectorInfo> cs = {
      mk("mywiki", "mistral", "mcp", "https://wiki.example/mcp")};  // not in kKnown
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "mistral";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("mywiki (custom MCP at https://wiki.example/mcp)") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("do not assume what it can do") != std::string::npos);
}

static void test_subagent_capabilities_block_is_generated() {
  std::vector<ConnectorInfo> cs = {
      mk("web_search", "mistral", "builtin"),
      mk("notion", "mistral", "connector"),
  };
  ProviderState ps;
  ps.mistralKeyed = true; ps.anthropicKeyed = true;   // openai NOT keyed
  ps.currentHost = "mistral";
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("[SUB-AGENT CAPABILITIES]") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("returns TEXT ONLY") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("YOU (the head) do") != std::string::npos);
  // per-keyed-provider spawn lines, built from the live enabled set
  TEST_ASSERT_TRUE(t.find("spawn on mistral:") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("web_search, notion") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("spawn on anthropic:") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("cloud sandbox") != std::string::npos);
  // openai unkeyed -> no spawn-on-openai line
  TEST_ASSERT_TRUE(t.find("spawn on openai:") == std::string::npos);
}

// A representative LIVE catalog block, as the model sees it on the grid board
// (Nimbus-4): mistral host, all three providers keyed AND verified, the full
// enabled connector set. This golden is the human-reviewable render of the
// [PROVIDERS & CONNECTORS] + [SUB-AGENT CAPABILITIES] dynamic input block. Any
// wording drift is a red diff (re-bless only intentionally).
static void test_catalog_full_golden() {
  std::vector<ConnectorInfo> cs = {
      mk("web_search", "mistral", "builtin"),
      mk("code_interpreter", "mistral", "builtin"),
      // The OpenAI-side sandbox is a SEPARATE entry - it is what makes the PDF
      // path real (Mistral's sandbox errors on PDF/CSV). A board with only the
      // mistral one gets the honest "not possible right now" text instead.
      mk("code_interpreter", "openai", "builtin"),
      mk("image_generation", "mistral", "builtin"),
      mk("github", "mistral", "connector"),
      mk("gmail", "mistral", "connector"),
      mk("gcal", "mistral", "connector"),
      mk("gdrive", "mistral", "connector"),
      mk("notion", "mistral", "connector"),
      mk("slack", "mistral", "connector"),
      mk("linear", "mistral", "connector"),
  };
  ProviderState ps;
  ps.openaiKeyed = ps.anthropicKeyed = ps.mistralKeyed = true;
  ps.openaiVerified = ps.anthropicVerified = ps.mistralVerified = 1;
  ps.currentHost = "mistral";
  ps.fileStoreReady = true;   // an SD card: the file routes can run
  checkTextGolden("orch_catalog_full.txt", catalogText(cs, ps));
}

// ⚠ Found live on Nimbus-4 (2026-08-09): asked for an AI-news digest, the model
// sent a multi-source sweep to a MISTRAL sub. Mistral's Conversations API is
// synchronous, the device's read deadline is 60 s, and the sub's work was simply
// LOST - no file, no error the head could see, and the head then invented a
// filename for output that never existed. The cap was disclosed NOWHERE in the
// prompt, so the model had no way to route around it. Routing is the only lever
// (the cap is a provider limit, and on-device concurrency is banned).
static void test_mistral_60s_cap_is_disclosed_and_routes_elsewhere() {
  std::vector<ConnectorInfo> cs = {mk("web_search", "mistral", "builtin")};
  ProviderState ps;
  ps.mistralKeyed = ps.openaiKeyed = ps.anthropicKeyed = true;
  ps.currentHost = "mistral";
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE_MESSAGE(t.find("~60 SECONDS") != std::string::npos,
                           "the mistral sub duration cap must be disclosed");
  TEST_ASSERT_TRUE_MESSAGE(t.find("LOST") != std::string::npos,
                           "must say the work is lost, not merely delayed");
  TEST_ASSERT_TRUE_MESSAGE(t.find("spawn on openai or anthropic") != std::string::npos,
                           "must name where to send long work");
  // With no long-running provider keyed there is nowhere to route, so the advice
  // becomes "split it into waves" rather than naming a provider that isn't there.
  ProviderState only;
  only.mistralKeyed = true;
  only.currentHost = "mistral";
  const std::string t2 = catalogText(cs, only);
  TEST_ASSERT_TRUE(t2.find("~60 SECONDS") != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(t2.find("spawn on openai") == std::string::npos,
                           "must not route to a provider with no key");
  TEST_ASSERT_TRUE(t2.find("waves") != std::string::npos);
  // The cap is a sub-agent fact: on 18 Oct the head blamed it for its own
  // failed night. Both variants scope it.
  for (const std::string* s : {&t, &t2})
    TEST_ASSERT_TRUE(s->find("not a limit on your own turns)") != std::string::npos);
}

// The device cannot render a PDF, but a sub CAN and the firmware captures the
// file (W7/W7b). On hardware the model twice told the owner "the device cannot
// create PDFs" and downgraded to markdown, because the recipe lived only in a
// per-connector footnote. State it where decomposition is planned.
static void test_pdf_recipe_is_stated_and_routed_to_openai() {
  // The recipe holds only when an OPENAI-reachable code_interpreter is enabled.
  std::vector<ConnectorInfo> cs = {mk("code_interpreter", "openai", "builtin")};
  ProviderState ps;
  ps.openaiKeyed = ps.mistralKeyed = true;
  ps.currentHost = "mistral";
  ps.fileStoreReady = true;
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE_MESSAGE(t.find("TO DELIVER A PDF") != std::string::npos,
                           "the PDF recipe must be present");
  TEST_ASSERT_TRUE_MESSAGE(t.find("Do NOT say you cannot produce a PDF") != std::string::npos,
                           "the observed failure must be named explicitly");
  TEST_ASSERT_TRUE(t.find("code_interpreter") != std::string::npos);
  // No OpenAI key => the honest answer is that PDF is unavailable, not silence.
  ProviderState nokey;
  nokey.mistralKeyed = true;
  nokey.currentHost = "mistral";
  nokey.fileStoreReady = true;
  const std::string t2 = catalogText(cs, nokey);
  TEST_ASSERT_TRUE(t2.find("own OpenAI or Anthropic API key") != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(t2.find("Spawn on openai with a project") == std::string::npos,
                           "must not advertise a PDF path that has no key");
}

// ⚠ Live on Board 1 (2026-08-09): openai was keyed and verified, but the board's
// only code_interpreter was registered under MISTRAL. The first version of this
// guidance promised the openai PDF path anyway; the model spawned on openai, the
// sub had no sandbox, and it returned prose plus a retry sub that came back
// "(completed, no text output)". Promising a capability the board is not
// configured for is the same lie the block exists to remove.
static void test_pdf_recipe_requires_an_openai_reachable_code_interpreter() {
  std::vector<ConnectorInfo> mistralOnly = {mk("code_interpreter", "mistral", "builtin")};
  ProviderState ps;
  ps.openaiKeyed = ps.mistralKeyed = true;
  ps.currentHost = "mistral";
  ps.fileStoreReady = true;
  const std::string t = catalogText(mistralOnly, ps);
  TEST_ASSERT_TRUE_MESSAGE(t.find("not possible right now") != std::string::npos,
                           "must admit PDF is unavailable when openai has no sandbox");
  TEST_ASSERT_TRUE_MESSAGE(t.find("openai's Code Interpreter is off") != std::string::npos,
                           "must name the exact thing the owner has to enable");
  TEST_ASSERT_TRUE_MESSAGE(t.find("Spawn on openai with a project") == std::string::npos,
                           "must NOT advertise the openai PDF recipe with no openai sandbox");
  // A disabled openai entry is no better than none.
  std::vector<ConnectorInfo> off = {mk("code_interpreter", "openai", "builtin", "", "", false)};
  TEST_ASSERT_TRUE(catalogText(off, ps).find("not possible right now") != std::string::npos);
}

// ---- CUM-44: parseConnectorsJson - the no-silent-drop blob parser -----------
using nimbus::orch::parseConnectorsJson;

// REGRESSION (Board 1, 2026-08-09): a hardcoded Info[8] silently dropped every
// blob entry past the eighth from the catalog + wire attach while /api/connectors
// showed them. The cap is now kMaxConnectors=24 and the parser must return ALL
// entries up to it - here nine, the exact count that used to vanish.
static void test_parse_connectors_reads_past_eight() {
  std::string blob = "[";
  for (int i = 0; i < 9; i++) {
    if (i) blob += ",";
    blob += "{\"name\":\"c" + std::to_string(i) + "\",\"kind\":\"mcp\",\"en\":1}";
  }
  blob += "]";
  std::vector<ConnectorInfo> out;
  int total = -1;
  int n = parseConnectorsJson(blob.c_str(), out, 24, &total);
  TEST_ASSERT_EQUAL(9, n);
  TEST_ASSERT_EQUAL(9, (int)out.size());
  TEST_ASSERT_EQUAL(9, total);
  TEST_ASSERT_EQUAL_STRING("c8", out[8].name.c_str());  // the 9th, once dropped
}

// Over the cap: the parser writes maxN and reports the true total so the caller
// can see (and LOUD-LOG) that a drop happened - never a silent truncation.
static void test_parse_connectors_caps_and_reports_drop() {
  std::string blob = "[";
  for (int i = 0; i < 30; i++) {
    if (i) blob += ",";
    blob += "{\"name\":\"c" + std::to_string(i) + "\"}";
  }
  blob += "]";
  std::vector<ConnectorInfo> out;
  int total = 0;
  int n = parseConnectorsJson(blob.c_str(), out, 24, &total);
  TEST_ASSERT_EQUAL(24, n);
  TEST_ASSERT_EQUAL(30, total);       // the drop is observable: total > n
  TEST_ASSERT_TRUE(total > n);
}

static void test_parse_connectors_skips_nameless_but_counts_it() {
  const char* blob = "[{\"name\":\"a\"},{\"kind\":\"mcp\"},{\"name\":\"b\"}]";
  std::vector<ConnectorInfo> out;
  int total = 0;
  int n = parseConnectorsJson(blob, out, 24, &total);
  TEST_ASSERT_EQUAL(2, n);            // the nameless middle entry is not written
  TEST_ASSERT_EQUAL(3, total);        // but it IS counted (array had 3)
  TEST_ASSERT_EQUAL_STRING("a", out[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("b", out[1].name.c_str());
}

static void test_parse_connectors_defaults_and_flags() {
  const char* blob =
      "[{\"name\":\"srv\",\"url\":\"https://x/mcp\",\"tok\":\"abcd1234\",\"en\":1,\"dev\":1,\"appr\":1},"
      "{\"name\":\"o\",\"oauth\":{\"rurl\":\"https://t\"}}]";
  std::vector<ConnectorInfo> out;
  int n = parseConnectorsJson(blob, out, 24, nullptr);
  TEST_ASSERT_EQUAL(2, n);
  // defaults: prov -> "any", kind -> "mcp", type -> name
  TEST_ASSERT_EQUAL_STRING("any", out[0].prov.c_str());
  TEST_ASSERT_EQUAL_STRING("mcp", out[0].kind.c_str());
  TEST_ASSERT_EQUAL_STRING("srv", out[0].type.c_str());
  TEST_ASSERT_TRUE(out[0].enabled);
  TEST_ASSERT_TRUE(out[0].deviceDialed);   // "dev":1
  TEST_ASSERT_TRUE(out[0].approved);       // "appr":1
  TEST_ASSERT_TRUE(out[0].hasToken);       // presence only - no secret carried
  TEST_ASSERT_FALSE(out[0].hasOauth);
  // secret VALUE is never copied into the portable struct
  TEST_ASSERT_FALSE(out[1].hasToken);
  TEST_ASSERT_TRUE(out[1].hasOauth);
  TEST_ASSERT_FALSE(out[1].deviceDialed);
  TEST_ASSERT_FALSE(out[1].approved);      // fail-closed: absent -> not approved
}

// Lane E2-ASK1, round 4: one reading of an entry. The page showed "dev":true as "called by the device" and the core took it as not
// marked: with no provider named, the server's address and token then went to every provider. `true` says what 1 says. A mark that is
// neither yes nor no keeps the server from every provider, does not turn an entry on, and is never an approval.
struct MarkRow {
  const char* written;   // as it stands in the entry; nullptr: not there
  bool dev, on, approved;
};
static const MarkRow kMarks[] = {
    {"1", true, true, true},        {"0", false, false, false},     {"true", true, true, false},    {"false", false, false, false},
    {"\"1\"", true, false, false}, {"\"\"", true, false, false}, {"null", false, false, false},   {nullptr, false, false, false},
};
// A public server with no provider named: `key` written as the row says, the others 1.
static std::string markedEntry(const char* key, const char* written) {
  std::string e = "[{\"name\":\"srv\",\"kind\":\"mcp\",\"url\":\"https://mcp.example.dev/mcp\",\"tok\":\"t\"";
  for (const char* k : {"dev", "en", "appr"}) {
    const char* v = std::strcmp(k, key) ? "1" : written;
    if (v) e += std::string(",\"") + k + "\":" + v;
  }
  return e + "}]";
}

static void test_a_mark_is_read_one_way() {
  for (const MarkRow& r : kMarks) {
    const std::string w = r.written ? r.written : "missing";
    std::vector<ConnectorInfo> out;
    TEST_ASSERT_EQUAL(1, parseConnectorsJson(markedEntry("dev", r.written).c_str(), out, 24, nullptr));
    TEST_ASSERT_EQUAL_MESSAGE(r.dev, out[0].deviceDialed, ("dev " + w).c_str());
    for (const char* head : {"openai", "anthropic", "mistral"})
      TEST_ASSERT_EQUAL_MESSAGE(!r.dev, forwardsToProviderHead(out[0], head), ("dev " + w + " at " + head).c_str());
    TEST_ASSERT_EQUAL(1, parseConnectorsJson(markedEntry("en", r.written).c_str(), out, 24, nullptr));
    TEST_ASSERT_EQUAL_MESSAGE(r.on, out[0].enabled, ("en " + w).c_str());
    TEST_ASSERT_EQUAL(1, parseConnectorsJson(markedEntry("appr", r.written).c_str(), out, 24, nullptr));
    TEST_ASSERT_EQUAL_MESSAGE(r.approved, out[0].approved, ("appr " + w).c_str());
  }
}

// What the page is told: the reading above, not what stands in the entry.
static void test_the_page_is_told_what_was_read() {
  for (const MarkRow& r : kMarks)
    for (const char* key : {"dev", "en", "appr"}) {
      const std::string w = std::string(key) + " " + (r.written ? r.written : "missing");
      JsonDocument in, card;
      TEST_ASSERT_FALSE(deserializeJson(in, markedEntry(key, r.written)));
      const ConnectorInfo ci = nimbus::orch::connectorCard(in[0].as<JsonObjectConst>(), card.to<JsonObject>());
      TEST_ASSERT_EQUAL_MESSAGE(ci.enabled, card["en"].as<int>(), w.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(ci.deviceDialed, card["dev"].as<int>(), w.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(ci.approved, card["appr"].as<int>(), w.c_str());
      TEST_ASSERT_TRUE_MESSAGE(card["en"].is<int>() && card["dev"].is<int>(), w.c_str());
      const bool asked = std::strcmp(key, "appr") || (r.written && std::strcmp(r.written, "null"));   // nothing written: nobody answered yet
      TEST_ASSERT_EQUAL_MESSAGE(asked, card["appr"].is<int>(), w.c_str());
      TEST_ASSERT_TRUE(card["hasTok"].as<bool>() && !card["hasOauth"].as<bool>() && card["tok"].isNull());   // never the secret
      TEST_ASSERT_EQUAL_STRING("any", card["prov"].as<const char*>());   // none named: what the core takes it for
      TEST_ASSERT_EQUAL_STRING("srv", card["name"].as<const char*>());
      TEST_ASSERT_EQUAL_STRING("mcp", card["kind"].as<const char*>());
      TEST_ASSERT_EQUAL_STRING("https://mcp.example.dev/mcp", card["url"].as<const char*>());
    }
}

static void test_parse_connectors_malformed_and_empty() {
  std::vector<ConnectorInfo> out;
  int total = 5;
  TEST_ASSERT_EQUAL(0, parseConnectorsJson("{not json", out, 24, &total));
  TEST_ASSERT_EQUAL(0, total);
  TEST_ASSERT_EQUAL(0, parseConnectorsJson("", out, 24, &total));
  TEST_ASSERT_EQUAL(0, parseConnectorsJson("{\"name\":\"x\"}", out, 24, &total));  // object, not array
  TEST_ASSERT_EQUAL(0, total);
  TEST_ASSERT_EQUAL(0, parseConnectorsJson("[{\"name\":\"a\"}]", out, 0, nullptr));  // maxN 0
}

// --- capability scope (CUM-159) ----------------------------------------------
static ProviderState psAllKeyed(const char* host) {
  ProviderState ps;
  ps.openaiKeyed = ps.anthropicKeyed = ps.mistralKeyed = true;
  ps.currentHost = host;
  return ps;
}

static void test_capscope_slugs_are_frozen() {
  TEST_ASSERT_EQUAL_STRING("orchestrator-direct", capScopeSlug(CapScope::OrchestratorDirect));
  TEST_ASSERT_EQUAL_STRING("subsessions-only", capScopeSlug(CapScope::SubsessionsOnly));
  TEST_ASSERT_EQUAL_STRING("unavailable", capScopeSlug(CapScope::Unavailable));
}

static void test_capscope_on_host_is_orchestrator_direct() {
  ProviderState ps = psAllKeyed("openai");
  ConnectorInfo c = mk("github", "openai", "mcp", "https://x/", "");
  TEST_ASSERT_EQUAL(int(CapScope::OrchestratorDirect), int(connectorScope(c, ps)));
}

static void test_capscope_off_host_is_subsessions_only() {
  // Keyed + enabled but on a provider that is NOT the current head: the head can
  // only reach it by spawning a sub-agent on that provider.
  ProviderState ps = psAllKeyed("openai");
  ConnectorInfo c = mk("notion", "anthropic", "mcp", "https://x/", "");
  TEST_ASSERT_EQUAL(int(CapScope::SubsessionsOnly), int(connectorScope(c, ps)));
}

static void test_capscope_unkeyed_provider_is_unavailable() {
  ProviderState ps;                 // only openai keyed
  ps.openaiKeyed = true;
  ps.currentHost = "openai";
  ConnectorInfo c = mk("notion", "anthropic", "mcp");
  TEST_ASSERT_EQUAL(int(CapScope::Unavailable), int(connectorScope(c, ps)));
}

static void test_capscope_disabled_is_unavailable() {
  ProviderState ps = psAllKeyed("openai");
  ConnectorInfo c = mk("github", "openai", "mcp", "", "", /*en=*/false);
  TEST_ASSERT_EQUAL(int(CapScope::Unavailable), int(connectorScope(c, ps)));
}

static void test_capscope_auth_failed_is_unavailable() {
  ProviderState ps = psAllKeyed("openai");
  ConnectorInfo c = mk("gmail", "openai", "connector", "", "connector_gmail");
  c.auth = 0;                       // last OAuth sign-in FAILED
  TEST_ASSERT_EQUAL(int(CapScope::Unavailable), int(connectorScope(c, ps)));
}

static void test_capscope_any_provider_rides_the_host() {
  ProviderState ps = psAllKeyed("mistral");
  ConnectorInfo c = mk("web_search", "any", "builtin");
  TEST_ASSERT_EQUAL(int(CapScope::OrchestratorDirect), int(connectorScope(c, ps)));
}

// CUM-242 x1 item 2: a Cumulo-routed session (builtinsOnly=true) advertises the
// provider BUILT-IN tools only; a direct-key session (false) advertises built-ins
// PLUS the account's private connectors. The advertised sets must provably differ,
// so the orchestrator can distinguish cumulo/<model> from direct <model>.
static void test_cumulo_route_advertises_builtins_only_openai() {
  std::vector<ConnectorInfo> cs = {
      mk("code_interpreter", "openai", "builtin"),
      mk("github", "openai", "mcp", "https://api.githubcopilot.com/mcp/"),
  };
  auto bearer = fixedBearer("github", "ghp_secret");
  // Direct: built-in + private MCP = 2 tools.
  JsonDocument direct;
  attachOpenAIWire(direct, cs, bearer, /*builtinsOnly=*/false);
  TEST_ASSERT_EQUAL(2, direct["tools"].as<JsonArrayConst>().size());
  // Cumulo route: only the code_interpreter built-in survives.
  JsonDocument routed;
  attachOpenAIWire(routed, cs, bearer, /*builtinsOnly=*/true);
  TEST_ASSERT_EQUAL(1, routed["tools"].as<JsonArrayConst>().size());
  TEST_ASSERT_EQUAL_STRING("code_interpreter", routed["tools"][0]["type"]);
  // The sets provably DIFFER.
  TEST_ASSERT_NOT_EQUAL(direct["tools"].as<JsonArrayConst>().size(),
                        routed["tools"].as<JsonArrayConst>().size());
}

static void test_cumulo_route_advertises_builtins_only_mistral() {
  std::vector<ConnectorInfo> cs = {
      mk("web_search", "mistral", "builtin"),
      mk("github", "mistral", "connector", "", "github_app"),
  };
  JsonDocument direct;
  attachMistralWire(direct, cs, /*builtinsOnly=*/false);
  TEST_ASSERT_EQUAL(2, direct["tools"].as<JsonArrayConst>().size());
  JsonDocument routed;
  attachMistralWire(routed, cs, /*builtinsOnly=*/true);
  TEST_ASSERT_EQUAL(1, routed["tools"].as<JsonArrayConst>().size());
  TEST_ASSERT_EQUAL_STRING("web_search", routed["tools"][0]["type"]);
}

static void test_cumulo_route_anthropic_drops_private_mcp() {
  std::vector<ConnectorInfo> cs = {
      mk("github", "anthropic", "mcp", "https://api.githubcopilot.com/mcp/"),
  };
  auto bearer = fixedBearer("github", "ghp_secret");
  JsonDocument direct;
  attachAnthropicWire(direct, cs, bearer, /*builtinsOnly=*/false);
  TEST_ASSERT_EQUAL(1, direct["mcp_servers"].as<JsonArrayConst>().size());
  // Anthropic has no built-in kind, so a cumulo route attaches nothing at all.
  JsonDocument routed;
  attachAnthropicWire(routed, cs, bearer, /*builtinsOnly=*/true);
  TEST_ASSERT_FALSE(routed["mcp_servers"].is<JsonArrayConst>());
}

// The shared device->Mistral-workspace id map (used by both the wire attach and the
// connector-verify probe, so they can never drift). Owner-set ids win unless they are
// an OpenAI-namespace default; those map through the canonical table by type/name.
static void test_mistral_connector_id_shared_map() {
  auto mk = [](const char* type, const char* name, const char* cid) {
    ConnectorInfo c; c.type = type; c.name = name; c.connectorId = cid; c.prov = "mistral";
    c.kind = "connector"; return c;
  };
  // Canonical remaps when the cid is blank or an OpenAI "connector_*" default.
  TEST_ASSERT_EQUAL_STRING("google_calendar", mistralConnectorId(mk("gcal", "gcal", "connector_googlecalendar")).c_str());
  TEST_ASSERT_EQUAL_STRING("google_calendar", mistralConnectorId(mk("gcal", "gcal", "")).c_str());
  TEST_ASSERT_EQUAL_STRING("github_app",      mistralConnectorId(mk("github", "github", "")).c_str());
  TEST_ASSERT_EQUAL_STRING("google_drive_mcp", mistralConnectorId(mk("gdrive", "gdrive", "")).c_str());
  // A workspace-native name passes through; an owner-set explicit id wins.
  TEST_ASSERT_EQUAL_STRING("notion",  mistralConnectorId(mk("notion", "notion", "notion")).c_str());
  TEST_ASSERT_EQUAL_STRING("my-uuid", mistralConnectorId(mk("gcal", "gcal", "my-uuid")).c_str());
}

// ---- Mistral workspace probe: listed + active => usable ----------------------
// Measured live (2026-09-27): GET /v1/connectors listed google_calendar with
// is_authenticated:false, active:true - and the SAME key's Conversations call ran
// google_calendar_list_events server-side and returned the owner's real events. So
// the workspace LISTING (active) is the usability signal and is_authenticated is a
// hint only. kLiveListing mirrors that live response: the 18 items in the order
// Mistral returned them, with name/active/is_authenticated as observed (ids are
// placeholders; the ~300 KB of per-item metadata is dropped).
static const char* kLiveListing =
    "{\"items\":["
    "{\"id\":\"0198e70f-0000-7000-8000-000000000001\",\"name\":\"atlassian\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"0198f11d-0000-7000-8000-000000000002\",\"name\":\"notion\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"0198f11d-0000-7000-8000-000000000003\",\"name\":\"box\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"0198f11e-0000-7000-8000-000000000004\",\"name\":\"stripe\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"0198f11e-0000-7000-8000-000000000005\",\"name\":\"linear\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019cfb41-0000-7000-8000-000000000006\",\"name\":\"slack\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019d8b52-0000-7000-8000-000000000007\",\"name\":\"github_app\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019dafec-0000-7000-8000-000000000008\",\"name\":\"outlook_calendar\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019df75b-0000-7000-8000-000000000009\",\"name\":\"gmail\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019df75b-0000-7000-8000-000000000010\",\"name\":\"outlook\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019df75b-0000-7000-8000-000000000011\",\"name\":\"google_calendar\",\"is_authenticated\":false,\"active\":true,"
    "\"description\":\"cal\",\"tools\":[],\"connection_config\":{\"type\":\"mcp\"}},"
    "{\"id\":\"019e641f-0000-7000-8000-000000000012\",\"name\":\"document_library\",\"is_authenticated\":true,\"active\":true},"
    "{\"id\":\"019e693b-0000-7000-8000-000000000013\",\"name\":\"slack_http\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019e721b-0000-7000-8000-000000000014\",\"name\":\"github_http\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019eab87-0000-7000-8000-000000000015\",\"name\":\"sharepoint_mcp\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019ed053-0000-7000-8000-000000000016\",\"name\":\"bigquery_\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"019f4b9c-0000-7000-8000-000000000017\",\"name\":\"google_drive_mcp\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"01a0d3b2-0000-7000-8000-000000000018\",\"name\":\"gitlab_http\",\"is_authenticated\":false,\"active\":true}"
    "],\"pagination\":{\"next_cursor\":null,\"page_size\":100}}";

using nimbus::orch::MistralWorkspace;
using W = ConnectorInfo::Workspace;

static MistralWorkspace probed(const char* body) {
  MistralWorkspace ws;
  TEST_ASSERT_TRUE(noteMistralWorkspaceProbe(ws, body));
  return ws;
}

// A Studio connector card as the web UI saves it (the OpenAI-namespace default cid
// for gcal/gdrive, remapped by mistralConnectorId).
static ConnectorInfo studio(const char* type, const char* cid = "") {
  return mk(type, "mistral", "connector", "", cid);
}

static void test_workspace_listed_is_usable_even_when_not_signed_in() {
  MistralWorkspace ws = probed(kLiveListing);
  ConnectorInfo gcal = studio("gcal", "connector_googlecalendar");
  // The live case: listed + active + is_authenticated:false => USABLE (auth 1).
  TEST_ASSERT_EQUAL(1, connectorAuthFor(gcal, ws, -1));
  TEST_ASSERT_EQUAL((int)W::ListedNotSignedIn, (int)mistralWorkspaceState(gcal, ws));
  for (const char* t : {"notion", "slack", "gmail", "github", "gdrive", "linear"})
    TEST_ASSERT_EQUAL_MESSAGE(1, connectorAuthFor(studio(t), ws, -1), t);
  // The one item reporting is_authenticated:true reads SignedIn (same auth).
  ConnectorInfo lib = studio("document_library");
  TEST_ASSERT_EQUAL((int)W::ListedSignedIn, (int)mistralWorkspaceState(lib, ws));
  TEST_ASSERT_EQUAL(1, connectorAuthFor(lib, ws, -1));
}

// Class guard for the old fixed 16-slot table: EVERY item of the live 18-item
// listing must read listed (google_drive_mcp is item 17), by name AND by id.
static void test_workspace_keeps_every_listed_item() {
  MistralWorkspace ws = probed(kLiveListing);
  std::vector<std::string> ids;
  TEST_ASSERT_TRUE(parseMistralWorkspaceConnectors(kLiveListing, ids));
  TEST_ASSERT_EQUAL(36, (int)ids.size());   // 18 names + 18 ids
  for (const std::string& id : ids) {
    ConnectorInfo c = studio("custom", id.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, connectorAuthFor(c, ws, -1), id.c_str());
  }
  TEST_ASSERT_EQUAL(1, connectorAuthFor(studio("gdrive", "connector_googledrive"), ws, -1));
}

// Unlisted or explicitly inactive => refused (auth 2, "enable it in Mistral").
static void test_workspace_unlisted_or_inactive_is_refused() {
  MistralWorkspace ws = probed(
      "{\"items\":[{\"name\":\"slack\",\"is_authenticated\":true,\"active\":false},"
      "{\"name\":\"gmail\",\"is_authenticated\":false}]}");   // active absent => active
  ConnectorInfo slack = studio("slack");
  ConnectorInfo notion = studio("notion");
  TEST_ASSERT_EQUAL(2, connectorAuthFor(slack, ws, -1));   // inactive, even though signed in
  TEST_ASSERT_EQUAL((int)W::NotListed, (int)mistralWorkspaceState(slack, ws));
  TEST_ASSERT_EQUAL(2, connectorAuthFor(notion, ws, -1));  // not in the listing
  TEST_ASSERT_EQUAL(1, connectorAuthFor(studio("gmail"), ws, -1));
  std::vector<ConnectorInfo> cs = {slack, notion};
  nimbus::orch::applyConnectorAuth(cs, ws);
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "mistral";
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("slack (not attached: the owner's Mistral workspace does not "
                          "offer it") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("notion (not attached: the owner's Mistral workspace does not offer it")
                   != std::string::npos);
  for (const ConnectorInfo& c : cs)
    TEST_ASSERT_EQUAL((int)CapScope::Unavailable, (int)connectorScope(c, ps));
  // 22 Oct honesty: the wire agrees - neither rides a Mistral request.
  JsonDocument d;
  attachMistralWire(d, cs);
  TEST_ASSERT_EQUAL(0, (int)d["tools"].size());
}

// Fail-closed: before any workspace answer a Studio connector is NOT usable, and the
// catalog says why (not checked) instead of sending the owner to Mistral for nothing.
static void test_workspace_unprobed_is_fail_closed() {
  MistralWorkspace ws;   // never probed
  std::vector<ConnectorInfo> cs = {studio("gcal", "connector_googlecalendar")};
  nimbus::orch::applyConnectorAuth(cs, ws);
  TEST_ASSERT_EQUAL(2, cs[0].auth);
  TEST_ASSERT_EQUAL((int)W::Unprobed, (int)cs[0].workspace);
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "mistral";
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("gcal (unconfirmed: the Mistral workspace has not been checked yet")
                   != std::string::npos);
  TEST_ASSERT_EQUAL((int)CapScope::Unavailable, (int)connectorScope(cs[0], ps));
  // 22 Oct honesty: unconfirmed still rides (the catalog says so), by its Mistral id.
  JsonDocument d;
  attachMistralWire(d, cs);
  TEST_ASSERT_EQUAL(1, (int)d["tools"].size());
  TEST_ASSERT_EQUAL_STRING("google_calendar", d["tools"][0]["connector_id"] | "");
}

// A non-parseable / wrong-shape body is "no signal", never "nothing listed": the
// parse returns false and the last good answer survives (a transient HTTP error must
// not silently strip a working connector). An EMPTY listing is a real answer.
static void test_workspace_bad_body_is_no_signal() {
  const char* bad[] = {"not json at all", "{\"error\":\"unauthorized\"}",
                       "{\"detail\":\"Unauthorized\"}", "{\"items\":{}}", ""};
  for (const char* b : bad) {
    std::vector<std::string> ids;
    TEST_ASSERT_FALSE_MESSAGE(parseMistralWorkspaceConnectors(b, ids), b);
    TEST_ASSERT_EQUAL(0, (int)ids.size());
  }
  std::vector<std::string> none;
  TEST_ASSERT_FALSE(parseMistralWorkspaceConnectors(nullptr, none));
  MistralWorkspace ws = probed(kLiveListing);
  ConnectorInfo gcal = studio("gcal");
  for (const char* b : bad) TEST_ASSERT_FALSE(noteMistralWorkspaceProbe(ws, b));
  TEST_ASSERT_EQUAL(1, connectorAuthFor(gcal, ws, -1));   // last good answer kept
  TEST_ASSERT_TRUE(noteMistralWorkspaceProbe(ws, "{\"items\":[]}"));
  TEST_ASSERT_TRUE(ws.probed);
  TEST_ASSERT_EQUAL(2, connectorAuthFor(gcal, ws, -1));   // empty workspace: nothing usable
}

// Each probe is a FULL replace: a connector removed in Mistral stops being usable.
static void test_workspace_probe_is_full_replace() {
  MistralWorkspace ws = probed("{\"items\":[{\"name\":\"google_calendar\",\"is_authenticated\":true}]}");
  ConnectorInfo gcal = studio("gcal");
  TEST_ASSERT_EQUAL((int)W::ListedSignedIn, (int)mistralWorkspaceState(gcal, ws));
  TEST_ASSERT_TRUE(noteMistralWorkspaceProbe(ws, "{\"items\":[{\"name\":\"notion\"}]}"));
  TEST_ASSERT_EQUAL((int)W::NotListed, (int)mistralWorkspaceState(gcal, ws));
  TEST_ASSERT_EQUAL(1, connectorAuthFor(studio("notion"), ws, -1));
}

// The Conversations API accepts a uuid as connector_id, so an owner-set uuid that
// the workspace lists is usable; an id containing a newline can never match.
static void test_workspace_matches_uuid_and_rejects_newline_ids() {
  MistralWorkspace ws = probed(kLiveListing);
  TEST_ASSERT_EQUAL(1, connectorAuthFor(studio("notion", "0198f11d-0000-7000-8000-000000000002"), ws, -1));
  TEST_ASSERT_EQUAL(2, connectorAuthFor(studio("notion", "0198f11d-ffff-7000-8000-000000000002"), ws, -1));
  TEST_ASSERT_FALSE(ws.isListed("notion\nslack"));
  TEST_ASSERT_FALSE(ws.isListed(""));
}

// THE CLASS RULE, over every (listed?, active, is_authenticated) combination:
// usable <=> listed and not explicitly inactive; is_authenticated NEVER changes
// auth or capability scope, only the hint.
static void test_workspace_signed_in_never_gates_class() {
  const char* actives[] = {"", ",\"active\":true", ",\"active\":false"};
  const char* signs[] = {"", ",\"is_authenticated\":true", ",\"is_authenticated\":false"};
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "openai"; ps.openaiKeyed = true;
  int combos = 0;
  for (int listed = 0; listed < 2; listed++)
    for (const char* a : actives)
      for (const char* s : signs) {
        std::string body = "{\"items\":[{\"name\":\"";
        body += listed ? "google_calendar" : "outlook";
        body += "\"" + std::string(a) + s + "}]}";
        MistralWorkspace ws = probed(body.c_str());
        std::vector<ConnectorInfo> cs = {studio("gcal")};
        nimbus::orch::applyConnectorAuth(cs, ws);
        const bool usable = listed && std::strcmp(a, ",\"active\":false") != 0;
        TEST_ASSERT_EQUAL_MESSAGE(usable ? 1 : 2, cs[0].auth, body.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(usable ? (int)CapScope::SubsessionsOnly : (int)CapScope::Unavailable,
                                  (int)connectorScope(cs[0], ps), body.c_str());
        if (usable) {
          const bool signedIn = std::strcmp(s, ",\"is_authenticated\":true") == 0;
          TEST_ASSERT_EQUAL_MESSAGE(signedIn ? (int)W::ListedSignedIn : (int)W::ListedNotSignedIn,
                                    (int)cs[0].workspace, body.c_str());
        }
        combos++;
      }
  TEST_ASSERT_EQUAL(18, combos);
}

// The hint: usable + not signed in => the catalog cautions that results may come
// back empty, but never calls it unusable; signed in => a bare, healthy name.
static void test_catalog_hint_when_listed_but_not_signed_in() {
  MistralWorkspace ws = probed(
      "{\"items\":[{\"name\":\"google_calendar\",\"is_authenticated\":false,\"active\":true},"
      "{\"name\":\"notion\",\"is_authenticated\":true,\"active\":true}]}");
  std::vector<ConnectorInfo> cs = {studio("gcal", "connector_googlecalendar"), studio("notion")};
  nimbus::orch::applyConnectorAuth(cs, ws);
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "mistral";
  const std::string t = catalogText(cs, ps);
  // The hint must steer the model to TRY the connector (live 2026-09-28: the first
  // wording, "reports it not signed in", made the model refuse notion/slack without
  // trying - the hint acting as a gate), and only then relay a needs-connect result.
  // CUM-822: only for the owner's data in it - "always try it first" sent a rail and
  // weather lookup to Notion.
  TEST_ASSERT_TRUE(t.find("gcal (for the owner's gcal data only: call it for that even though "
                          "Mistral says it is not signed in;") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("only a reply asking to sign in means it is not connected") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("always try it first") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("returns nothing or asks to sign in") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("gcal (not usable") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("notion\n") != std::string::npos || t.find("notion,") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("notion (") == std::string::npos);
  for (const ConnectorInfo& c : cs)
    TEST_ASSERT_EQUAL((int)CapScope::OrchestratorDirect, (int)connectorScope(c, ps));
}

// The LIVE body nests 26 levels deep inside fields the probe does not read (tool
// input schemas), and a filtered ArduinoJson parse still descends into them: at its
// default limit it answered TooDeep, so a real probe NEVER landed an answer (caught
// by the first live hosted e2e, 2026-09-27). The class: any depth, any junk inside
// ignored fields, brackets/quotes inside strings, nested keys that reuse our field
// names - only an item's own top-level id/name/active/is_authenticated count.
static std::string deepValue(int depth) {
  std::string v;
  for (int i = 0; i < depth; i++) v += (i % 2) ? "[" : "{\"k\":";
  v += "\"leaf \\\" }] {[ \"";
  for (int i = depth - 1; i >= 0; i--) v += (i % 2) ? "]" : "}";
  return v;
}

static void test_workspace_parses_any_depth_and_ignores_nested_names() {
  std::string body = "{\"pagination\":{\"next_cursor\":null,\"deep\":" + deepValue(60) +
                     "},\"items\":[";
  const char* names[] = {"notion", "google_calendar", "document_library", "slack"};
  for (int i = 0; i < 4; i++) {
    if (i) body += ",";
    body += "{\"locale\":{\"name\":{\"en\":\"Display " + std::to_string(i) + "\"}},";
    body += "\"tools\":[{\"name\":\"tool_x\",\"input_schema\":" + deepValue(40) + "}],";
    body += "\"description\":\"has \\\"quotes\\\" and ]} brackets\",";
    body += std::string("\"name\":\"") + names[i] + "\",\"id\":\"uuid-" + std::to_string(i) + "\",";
    body += std::string("\"is_authenticated\":") + (i == 2 ? "true" : "false") + ",\"active\":true}";
  }
  body += "]}";
  std::vector<std::string> ids, signedIn;
  TEST_ASSERT_TRUE(parseMistralWorkspaceConnectors(body.c_str(), ids, &signedIn));
  TEST_ASSERT_EQUAL(8, (int)ids.size());          // 4 names + 4 ids, nothing nested
  TEST_ASSERT_EQUAL(2, (int)signedIn.size());     // document_library name + id
  auto has = [](const std::vector<std::string>& v, const char* n) {
    for (const auto& x : v) if (x == n) return true;
    return false;
  };
  TEST_ASSERT_TRUE(has(ids, "google_calendar"));
  TEST_ASSERT_TRUE(has(ids, "uuid-3"));
  TEST_ASSERT_FALSE(has(ids, "tool_x"));          // a nested "name" is not an item name
  TEST_ASSERT_FALSE(has(ids, "Display 0"));
  TEST_ASSERT_TRUE(has(signedIn, "document_library"));
  MistralWorkspace ws = probed(body.c_str());
  TEST_ASSERT_EQUAL(1, connectorAuthFor(studio("gcal"), ws, -1));
}

// Structure: a truncated or wrong-shape body is no signal; key order and a
// non-bool active do not matter; an absent items[] is no signal.
static void test_workspace_scanner_structure() {
  std::string full = kLiveListing;
  std::vector<std::string> ids;
  for (size_t cut : {full.size() / 3, full.size() / 2, full.size() - 3}) {
    ids.clear();
    TEST_ASSERT_FALSE(parseMistralWorkspaceConnectors(full.substr(0, cut).c_str(), ids));
    TEST_ASSERT_EQUAL(0, (int)ids.size());        // nothing leaks from a half parse
  }
  const char* noSignal[] = {"[]", "{\"pagination\":{}}", "{\"items\":\"x\"}",
                            "{\"items\":[{\"name\":\"a\" \"id\":\"b\"}]}", "   "};
  for (const char* b : noSignal) {
    ids.clear();
    TEST_ASSERT_FALSE_MESSAGE(parseMistralWorkspaceConnectors(b, ids), b);
  }
  ids.clear();
  TEST_ASSERT_TRUE(parseMistralWorkspaceConnectors(
      " {\n \"pagination\" : {\"page_size\":100} ,\"items\" : [ 7, null,"
      "{\"active\":null,\"name\":\"a\"},{\"active\":\"false\",\"name\":\"b\"},"
      "{\"active\":false,\"name\":\"c\"}] } ", ids));
  TEST_ASSERT_EQUAL(2, (int)ids.size());          // a, b (non-bool active = absent); c inactive
  TEST_ASSERT_EQUAL_STRING("a", ids[0].c_str());
  TEST_ASSERT_EQUAL_STRING("b", ids[1].c_str());
}

// The catalog's "YOU are here" must be the head the turn engine dispatches to. The
// class: pin > first KEYED priority token (any slug, router ones included) > router
// fallback > bare first token. A BYOK-only keyed check named mistral on a
// cumulo-first device that really runs on cumulo; the raw first token named an
// unkeyed openai on a mistral-only one.
static void test_resolve_head_host_matches_the_engine_rule() {
  using nimbus::orch::resolveHeadHost;
  auto keyedSet = [](std::vector<std::string> ks) {
    return [ks](const std::string& h) {
      for (const auto& k : ks) if (k == h) return true;
      return false;
    };
  };
  TEST_ASSERT_EQUAL_STRING("cumulo",
      resolveHeadHost("", "cumulo,mistral", keyedSet({"cumulo", "mistral"}), "cumulo").c_str());
  TEST_ASSERT_EQUAL_STRING("mistral",
      resolveHeadHost("", "openai,anthropic,mistral,cumulo", keyedSet({"mistral"}), "").c_str());
  // HOST-FALLBACK (22 Oct bench): a pin whose key was cleared is skipped.
  TEST_ASSERT_EQUAL_STRING("openai",
      resolveHeadHost(" anthropic ", "openai,mistral", keyedSet({"openai"}), "").c_str());
  TEST_ASSERT_EQUAL_STRING("anthropic",
      resolveHeadHost(" anthropic ", "openai,mistral", keyedSet({"openai", "anthropic"}), "").c_str());
  TEST_ASSERT_EQUAL_STRING("zai",
      resolveHeadHost("", "openai, mistral", keyedSet({}), "zai").c_str());
  TEST_ASSERT_EQUAL_STRING("openai",
      resolveHeadHost("", " openai , mistral", keyedSet({}), "").c_str());
  TEST_ASSERT_EQUAL_STRING("mistral",
      resolveHeadHost("", "openai,,  mistral ", keyedSet({"mistral"}), "").c_str());
  TEST_ASSERT_EQUAL_STRING("", resolveHeadHost("", "", keyedSet({}), "").c_str());
  TEST_ASSERT_EQUAL_STRING("mistral", resolveHeadHost("", "mistral", nullptr, "").c_str());
}


// HOST-FALLBACK, the class over every combination: which providers hold a key (all
// 64 subsets of the five slots plus custom), the pin, the priority list and the
// router fallback the device derives (Cumulo, then Z.ai). Whenever ANY provider has a
// key the head has one; a keyed pin wins; then the priority list's first keyed; then
// the router fallback; then any keyed slot; with no key anywhere the pin, else the
// raw head (the turn is then answered locally). The bench: pin anthropic with its key
// cleared and only Mistral keyed ran keyless (401); priority "anthropic" with Mistral
// keyed ran on nothing ("Done.").
static std::string trimmedHost(std::string t) {
  t.erase(0, t.find_first_not_of(' '));
  t.erase(t.find_last_not_of(' ') + 1);
  return t;
}
// The rule written out plainly, as the oracle for the class test below.
static std::string expectedHead(const std::function<bool(const std::string&)>& keyed, const std::string& pin,
                                const std::string& prio, const std::string& rf) {
  if (!pin.empty() && keyed(pin)) return pin;
  for (size_t a = 0; a <= prio.size();) {
    size_t c = prio.find(',', a);
    if (c == std::string::npos) c = prio.size();
    const std::string t = trimmedHost(prio.substr(a, c - a));
    if (!t.empty() && keyed(t)) return t;
    a = c + 1;
  }
  if (!rf.empty()) return rf;
  for (const char* sl : {"cumulo", "openai", "anthropic", "mistral", "zai", "custom"})
    if (keyed(sl)) return sl;
  return std::string();
}
static void test_resolve_head_host_never_picks_a_keyless_host_when_one_is_keyed() {
  using nimbus::orch::resolveHeadHost;
  const char* const kAll[] = {"openai", "anthropic", "mistral", "cumulo", "zai", "custom"};
  const char* const kPins[] = {"", "anthropic", "zai", "custom", " mistral "};
  const char* const kPrio[] = {"", "anthropic", "openai,anthropic,mistral", "mistral, openai", "zai,cumulo"};
  int checked = 0;
  for (unsigned mask = 0; mask < 64; ++mask) {
    std::function<bool(const std::string&)> keyed = [mask, &kAll](const std::string& h) {
      for (unsigned i = 0; i < 6; ++i)
        if ((mask & (1u << i)) && h == kAll[i]) return true;
      return false;
    };
    const std::string rf = keyed("cumulo") ? "cumulo" : keyed("zai") ? "zai" : "";
    for (const char* pin : kPins) {
      for (const char* prio : kPrio) {
        const std::string got = resolveHeadHost(pin, prio, keyed, rf);
        const std::string p = trimmedHost(pin);
        const std::string tag = std::string("mask ") + std::to_string(mask) + " pin '" + pin + "' prio '" + prio + "'";
        if (mask) {
          TEST_ASSERT_TRUE_MESSAGE(keyed(got), tag.c_str());   // the class: never keyless while one is keyed
          TEST_ASSERT_EQUAL_STRING_MESSAGE(expectedHead(keyed, p, prio, rf).c_str(), got.c_str(), tag.c_str());
        } else if (!p.empty()) {
          TEST_ASSERT_EQUAL_STRING_MESSAGE(p.c_str(), got.c_str(), tag.c_str());
        }
        ++checked;
      }
    }
  }
  TEST_ASSERT_EQUAL(64 * 5 * 5, checked);
  // The two bench shapes, by name.
  auto only = [](const char* k) { return [k](const std::string& h) { return h == k; }; };
  TEST_ASSERT_EQUAL_STRING("mistral", resolveHeadHost("anthropic", "anthropic", only("mistral"), "").c_str());
  TEST_ASSERT_EQUAL_STRING("mistral", resolveHeadHost("", "anthropic", only("mistral"), "").c_str());
}

// Ruling 747: what the page's raw box may hold.
static void test_connector_patches() {
  struct { const char* text; int n; } good[] = {
      {"{\"name\":\"a\"}", 1}, {" \n[ {\"name\":\"a\"} ]\n", 1}, {"{\"name\":\"a\"},{\"name\":\"b\"}", 2}, {"{\"name\":\"a\"},\n", 1}, {"[{\"name\":\"a\"},{\"name\":\"b\"}]", 2}};
  for (const auto& t : good) {
    JsonDocument d;
    std::string why = "x";
    TEST_ASSERT_TRUE_MESSAGE(nimbus::orch::connectorPatches(t.text, d, why), t.text);
    TEST_ASSERT_EQUAL_MESSAGE(t.n, d.size(), t.text);
    TEST_ASSERT_EQUAL_STRING("", why.c_str());
  }
  for (const char* t : {"", "  ", "[]", "{}", "name", "[1]", "[[{\"name\":\"a\"}]]", "{\"name\":\"a\"", "[{\"name\":\"a\"},{\"prov\":\"b\"}]"}) {
    JsonDocument d;
    std::string why;
    TEST_ASSERT_FALSE_MESSAGE(nimbus::orch::connectorPatches(t, d, why), t);
    TEST_ASSERT_TRUE(!why.empty());
  }
}

// Ruling 746: who answers never changes by itself. Every order of saving, refusing and removing keys, as a device and a Virtual
// Nimbus do it: note the head, write the key, resolve again, store the pin the rule names.
struct HeadBench {
  std::map<std::string, int> key;   // 1 works or not asked yet, 0 refused
  std::string pin, prio = "openai,anthropic,mistral";
  bool has(const std::string& h) const { return key.count(h) > 0; }
  std::string head() const {
    return nimbus::orch::resolveHeadHost(pin, prio, [this](const std::string& h) { return has(h); },
                                         has("cumulo") ? "cumulo" : has("zai") ? "zai" : "");
  }
  void write(const std::string& p, bool set) {
    const std::string was = head();
    if (set) key[p] = 1;
    else key.erase(p);
    const std::string keep = nimbus::orch::headAfterKey(was, head(), p, [this](const std::string& h) { return has(h) && key[h]; });
    if (!keep.empty()) pin = keep;
  }
};
static void test_who_answers_never_changes_by_itself() {
  {   // his own key first, Cumulo later
    HeadBench b;
    b.write("mistral", true);
    TEST_ASSERT_EQUAL_STRING("mistral", b.head().c_str());
    TEST_ASSERT_EQUAL_STRING("", b.pin.c_str());   // nothing is pinned that did not have to be
    b.write("cumulo", true);
    TEST_ASSERT_EQUAL_STRING("mistral", b.head().c_str());
    b.write("openai", true);   // the order of priority names it first
    TEST_ASSERT_EQUAL_STRING("mistral", b.head().c_str());
  }
  {   // Cumulo first, his own key later: the newcomer who adds a Mistral key to read his mail
    HeadBench b;
    b.write("cumulo", true);
    b.write("mistral", true);
    TEST_ASSERT_EQUAL_STRING("cumulo", b.head().c_str());
    b.write("mistral", false);   // another key goes
    TEST_ASSERT_EQUAL_STRING("cumulo", b.head().c_str());
    b.write("anthropic", true);
    b.write("cumulo", true);     // a new key of the place itself
    TEST_ASSERT_EQUAL_STRING("cumulo", b.head().c_str());
    b.write("cumulo", false);    // its own key goes: the usual order
    TEST_ASSERT_EQUAL_STRING("anthropic", b.head().c_str());
    b.write("cumulo", true);     // and comes back: who answers now goes on
    TEST_ASSERT_EQUAL_STRING("anthropic", b.head().c_str());
  }
  {   // the place that answers holds a refused key: the one he saves now takes over
    HeadBench b;
    b.write("cumulo", true);
    b.pin = "cumulo";
    b.key["cumulo"] = 0;
    b.write("mistral", true);
    TEST_ASSERT_EQUAL_STRING("mistral", b.head().c_str());
  }
  {   // another one's key was refused before: that says nothing about who answers
    HeadBench b;
    b.write("cumulo", true);
    b.key["openai"] = 0;
    b.pin = "cumulo";
    b.write("openai", true);
    TEST_ASSERT_EQUAL_STRING("cumulo", b.head().c_str());
  }
  // The class: whatever is saved or removed, a head whose key is still there and not refused stays.
  const char* const kAll[] = {"openai", "anthropic", "mistral", "cumulo", "zai", "custom"};
  for (unsigned mask = 1; mask < 64; ++mask)
    for (const char* pin : {"", "openai", "cumulo", "zai"})
      for (const char* p : kAll)
        for (bool set : {true, false}) {
          HeadBench b;
          b.pin = pin;
          for (unsigned i = 0; i < 6; ++i)
            if (mask & (1u << i)) b.key[kAll[i]] = 1;
          const std::string was = b.head();
          b.write(p, set);
          const std::string now = b.head();
          if (b.has(was)) TEST_ASSERT_EQUAL_STRING(was.c_str(), now.c_str());
          else TEST_ASSERT_TRUE(b.key.empty() || b.has(now));
        }
}

// Hosted wiring (ProviderState.mistralHeadCarriesStudio = false): Studio connectors
// never ride the Mistral head turn (strict schema + Studio connector never answers),
// so with mistral as the head they are sub-agent-only, the catalog says so, and the
// hosted built-ins stay on the head. The device default (true) is unchanged.
static void test_studio_connectors_sub_only_when_the_head_cannot_carry_them() {
  MistralWorkspace ws = probed(kLiveListing);
  std::vector<ConnectorInfo> cs = {studio("gcal", "connector_googlecalendar"),
                                   mk("web_search", "mistral", "builtin")};
  nimbus::orch::applyConnectorAuth(cs, ws);
  ProviderState ps; ps.mistralKeyed = true; ps.currentHost = "mistral";
  TEST_ASSERT_EQUAL((int)CapScope::OrchestratorDirect, (int)connectorScope(cs[0], ps));
  const std::string dflt = catalogText(cs, ps);
  TEST_ASSERT_TRUE(dflt.find("EXCEPTION: Mistral Studio connectors") == std::string::npos);
  ps.mistralHeadCarriesStudio = false;
  TEST_ASSERT_EQUAL((int)CapScope::SubsessionsOnly, (int)connectorScope(cs[0], ps));
  TEST_ASSERT_EQUAL((int)CapScope::OrchestratorDirect, (int)connectorScope(cs[1], ps));
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("EXCEPTION: Mistral Studio connectors") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("Studio connectors run ONLY on sub-agents you spawn on mistral") !=
                   std::string::npos);
  ps.currentHost = "openai"; ps.openaiKeyed = true;   // another head: the usual split
  TEST_ASSERT_EQUAL((int)CapScope::SubsessionsOnly, (int)connectorScope(cs[0], ps));
  TEST_ASSERT_TRUE(catalogText(cs, ps).find("EXCEPTION:") == std::string::npos);
  // The attach the hosted head uses: built-ins only, never the Studio connector.
  JsonDocument head;
  attachMistralWire(head, cs, /*builtinsOnly=*/true);
  TEST_ASSERT_FALSE(has(head, "connector_id"));
  TEST_ASSERT_TRUE(has(head, "\"type\":\"web_search\""));
}

// A full page (page_size 100) is never truncated; a runaway body is bounded.
static void test_workspace_item_cap() {
  auto body = [](int n) {
    std::string b = "{\"items\":[";
    for (int i = 0; i < n; i++) b += (i ? ",{\"name\":\"c" : "{\"name\":\"c") + std::to_string(i) + "\"}";
    return b + "]}";
  };
  std::vector<std::string> ids;
  TEST_ASSERT_TRUE(parseMistralWorkspaceConnectors(body(100).c_str(), ids));
  TEST_ASSERT_EQUAL(100, (int)ids.size());
  ids.clear();
  TEST_ASSERT_TRUE(parseMistralWorkspaceConnectors(body(200).c_str(), ids));
  TEST_ASSERT_EQUAL(nimbus::orch::kMistralWorkspaceMaxItems, (int)ids.size());
  MistralWorkspace ws = probed(body(100).c_str());
  TEST_ASSERT_TRUE(ws.isListed("c99"));
}

// The shared credential rule every surface (device + hosted) reads.
static void test_connector_auth_rule_table() {
  MistralWorkspace ws = probed(kLiveListing);
  ConnectorInfo bi = mk("web_search", "mistral", "builtin");
  ConnectorInfo tok = mk("github", "openai", "mcp", "https://api.githubcopilot.com/mcp/");
  tok.hasToken = true;
  ConnectorInfo oa = mk("gmail", "openai", "connector", "", "connector_gmail");
  oa.hasOauth = true;
  ConnectorInfo bare = mk("linear", "openai", "mcp", "https://mcp.linear.app/mcp");
  ConnectorInfo anyConn = mk("gcal", "any", "connector");
  TEST_ASSERT_EQUAL(-1, connectorAuthFor(bi, ws, -1));
  TEST_ASSERT_EQUAL(1, connectorAuthFor(tok, ws, -1));
  TEST_ASSERT_EQUAL(0, connectorAuthFor(oa, ws, 0));
  TEST_ASSERT_EQUAL(1, connectorAuthFor(oa, ws, 1));
  TEST_ASSERT_EQUAL(-1, connectorAuthFor(oa, ws, -1));
  TEST_ASSERT_EQUAL(2, connectorAuthFor(bare, ws, -1));
  TEST_ASSERT_EQUAL(2, connectorAuthFor(anyConn, ws, -1));   // only prov=mistral reads the workspace
  std::vector<ConnectorInfo> cs = {bi, tok, oa, bare, studio("gcal")};
  nimbus::orch::applyConnectorAuth(cs, ws, [](const ConnectorInfo&) { return (int8_t)0; });
  TEST_ASSERT_EQUAL(0, cs[2].auth);   // the OAuth callback feeds the rule
  for (int i = 0; i < 4; i++) TEST_ASSERT_EQUAL((int)W::NotApplicable, (int)cs[i].workspace);
  TEST_ASSERT_EQUAL((int)W::ListedNotSignedIn, (int)cs[4].workspace);
}

static void test_wants_probe_only_for_enabled_studio_connectors() {
  using nimbus::orch::wantsMistralWorkspaceProbe;
  std::vector<ConnectorInfo> none = {mk("web_search", "mistral", "builtin"),
                                     mk("slack", "mistral", "mcp", "https://x.example/mcp"),
                                     mk("gcal", "openai", "connector"),
                                     mk("gcal", "mistral", "connector", "", "", false)};
  TEST_ASSERT_FALSE(wantsMistralWorkspaceProbe(none));
  none.push_back(studio("notion"));
  TEST_ASSERT_TRUE(wantsMistralWorkspaceProbe(none));
}

// ---- CUM-538: a connector called as a tool names the provider that runs it ----
// The Mistral head called `gcal` as a tool; the recovery text needs the provider
// whose sub-agents run that connector. Every spelling the model may use (device
// name, Mistral workspace id, cased/dashed) resolves; a disabled entry, a
// device-dialed MCP (its tools are registered on the device) and an unknown name
// do not.
static void test_cum538_connector_provider_for_name() {
  std::vector<ConnectorInfo> cs = {
      mk("gcal", "mistral", "connector", "", "connector_googlecalendar"),
      mk("gmail", "openai", "connector", "", "connector_gmail"),
      mk("notion", "mistral", "connector", "", "", /*en=*/false),
      mkDeviceDialed("myfs", "any", "http://192.168.50.145:8765/mcp"),
      mk("linear", "any", "mcp", "https://mcp.linear.app/sse"),
  };
  TEST_ASSERT_EQUAL_STRING("mistral", nimbus::orch::connectorProviderForName(cs, "gcal").c_str());
  TEST_ASSERT_EQUAL_STRING("mistral",
                           nimbus::orch::connectorProviderForName(cs, "google_calendar").c_str());
  TEST_ASSERT_EQUAL_STRING("mistral",
                           nimbus::orch::connectorProviderForName(cs, "Google-Calendar").c_str());
  TEST_ASSERT_EQUAL_STRING("openai",
                           nimbus::orch::connectorProviderForName(cs, "connector_gmail").c_str());
  TEST_ASSERT_EQUAL_STRING("any", nimbus::orch::connectorProviderForName(cs, "linear").c_str());
  TEST_ASSERT_EQUAL_STRING("", nimbus::orch::connectorProviderForName(cs, "notion").c_str());
  TEST_ASSERT_EQUAL_STRING("", nimbus::orch::connectorProviderForName(cs, "myfs").c_str());
  TEST_ASSERT_EQUAL_STRING("", nimbus::orch::connectorProviderForName(cs, "session_ops").c_str());
  TEST_ASSERT_EQUAL_STRING("", nimbus::orch::connectorProviderForName(cs, "").c_str());
}

// ---- CUM-514: model- and user-facing copy names the page that exists -----------
// The head told the owner to add a connector "under Capabilities > Connectors";
// the device web page has no such place. The connector digest must name the real
// one: the Assistant page, Connectors subtab (and Tools > Tool use for the sandbox).
static void test_cum514_catalog_names_real_web_location() {
  std::vector<ConnectorInfo> cs = {
      mk("gcal", "mistral", "connector", "", "", /*en=*/true),
      mk("notion", "mistral", "connector", "", "", /*en=*/false),
  };
  ProviderState ps;
  ps.mistralKeyed = true;
  ps.openaiKeyed = true;
  ps.currentHost = "mistral";
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("Not configured (owner can add on the device web page, "
                          "Connected apps)") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("Configured but turned OFF (owner can re-enable on the device "
                          "web page, Connected apps)") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("(Abilities > Tool use)") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("Capabilities") == std::string::npos);
}

// The class: no shipped source, header, web fragment or doc points at a web page
// location that does not exist. Reads the tree relative to the project root (the
// cwd pio test runs from), like test_nvs_full's static guards.
static void test_cum514_no_stale_web_location_in_sources() {
  namespace fs = std::filesystem;
  const char* roots[] = {"src", "lib", "include", "docs", "tools/harness-lab/src"};
  const char* stale[] = {
      "Capabilities >", "Capabilities &gt;", "Capabilities &rarr;", "Capabilities &rsaquo;",
      "Capabilities \\xE2\\x86\\x92", "Capabilities \xE2\x86\x92", "check Capabilities",
      "Settings > Providers", "web UI \\xE2\\x86\\x92",
  };
  int scanned = 0;
  for (const char* root : roots) {
    TEST_ASSERT_TRUE_MESSAGE(fs::is_directory(root), root);
    for (const auto& e : fs::recursive_directory_iterator(root)) {
      if (!e.is_regular_file()) continue;
      const std::string ext = e.path().extension().string();
      if (ext != ".cpp" && ext != ".h" && ext != ".md") continue;
      FILE* f = std::fopen(e.path().string().c_str(), "rb");
      if (!f) continue;
      std::string body;
      char buf[8192];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) body.append(buf, n);
      std::fclose(f);
      scanned++;
      for (const char* s : stale) {
        const std::string msg = e.path().string() + ": " + s;
        TEST_ASSERT_TRUE_MESSAGE(body.find(s) == std::string::npos, msg.c_str());
      }
    }
  }
  TEST_ASSERT_TRUE(scanned > 100);   // the walk really saw the tree
}

// ---- CUM-536: connector provenance helpers ------------------------------------
// The T02b sub-agent task ("Fetch all Google Calendar events for the current
// week...") asked for the attached google_calendar connector; a task that names no
// attached connector asks for none, so a research job with gcal merely attached is
// never marked.
static void test_cum536_connector_asked_for() {
  using nimbus::orch::connectorAskedFor;
  const std::vector<nimbus::orch::AttachedConnector> gcal = {"google_calendar"};
  TEST_ASSERT_EQUAL_STRING("Google Calendar",
      connectorAskedFor("Fetch all Google Calendar events for the current week", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("Google Calendar",
      connectorAskedFor("Use the gcal connector now and list the events", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("Google Calendar",
      connectorAskedFor("What is on my calendar on Friday?", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("Google Calendar",
      connectorAskedFor("Fetch Dana's calendar for next week", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("Google Calendar",
      connectorAskedFor("List the calendar events for Tuesday", "", gcal).c_str());
  // Talk ABOUT calendars is not a request for the owner's calendar.
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Summarize the history of the Gregorian "
                                                 "calendar", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Research the best calendar app for "
                                                 "freelancers", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Tips for inbox zero", "", {"gmail"}).c_str());
  std::string askedId;
  connectorAskedFor("check my calendar", "", {"gmail", "google_calendar"}, &askedId);
  TEST_ASSERT_EQUAL_STRING("google_calendar", askedId.c_str());
  TEST_ASSERT_EQUAL_STRING("Google Calendar", connectorAskedFor("check it", "gcal", gcal).c_str());
  // Word boundaries and no-mention: never a false marker.
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Compare wood-fibre insulation prices", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("list the calendars of EU agencies", "", gcal).c_str());
  // A named connector that was NOT attached is not this job's connector.
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Search my Gmail inbox", "", gcal).c_str());
  TEST_ASSERT_EQUAL_STRING("Gmail",
      connectorAskedFor("Search my Gmail inbox", "", {"google_calendar", "gmail"}).c_str());
  // A connector outside the catalog keeps its attach id as its name.
  TEST_ASSERT_EQUAL_STRING("crm_x", connectorAskedFor("pull rows from crm_x", "", {"crm_x"}).c_str());
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Fetch my calendar", "", {}).c_str());
}

// ---- CUM-536 gate: catalog names that are ordinary English words -------------
// Every enabled Mistral Studio connector rides every Mistral sub-agent, so with the
// Linear connector enabled a research task like "Explain linear regression" used to
// be marked "connector was NOT called ... the model's own guess" and lose its turn's
// memory writes. A catalog name that is an ordinary word now needs an owner-data
// phrase (or "<Name> connector"); a name that is not a word still counts bare.
static void test_cum536_word_names_need_an_owner_data_phrase() {
  using nimbus::orch::connectorAskedFor;
  struct Case { const char* task; const char* id; const char* want; };
  static const Case kCases[] = {
      // The gate's research tasks: never a connector request.
      {"Explain linear regression for the report", "linear", ""},
      {"Explain linear regression with a worked example", "linear", ""},
      {"Survey linear regression libraries for ESP32", "linear", ""},
      {"Linear interpolation vs cubic splines", "linear", ""},
      {"Why does the algorithm run in linear time?", "linear", ""},
      {"There is some slack in the build schedule", "slack", ""},
      {"Pick up the slack on the Q4 plan", "slack", ""},
      {"Explain the notion of back-pressure", "notion", ""},
      {"Notion of free will: a short survey", "notion", ""},
      // Owner-data phrases, one or more per list.
      {"List my open Linear issues", "linear", "Linear"},
      {"Create a Linear ticket for the crash", "linear", "Linear"},
      {"Find the bugs filed in Linear this week", "linear", "Linear"},
      {"Use the Linear connector to list projects", "linear", "Linear"},
      {"Create a Notion page with the summary", "notion", "Notion"},
      {"Query the roadmap database in Notion", "notion", "Notion"},
      {"Publish the report to Notion", "notion", "Notion"},
      {"Summarize the #eng Slack channel", "slack", "Slack"},
      {"Read my Slack messages from today", "slack", "Slack"},
      {"Post the digest on Slack", "slack", "Slack"},
      {"List my repos with open pull requests", "github_app", "GitHub"},
      {"Which of your repositories has the most stars?", "github_app", "GitHub"},
      // GitHub is not a dictionary word: its bare name still counts.
      {"Open a GitHub issue for the crash", "github_app", "GitHub"},
  };
  for (const Case& c : kCases)
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.want, connectorAskedFor(c.task, "", {c.id}).c_str(), c.task);
  // The skill path stays the exact ask for a word-named connector.
  TEST_ASSERT_EQUAL_STRING("Linear", connectorAskedFor("triage the backlog", "linear", {"linear"}).c_str());
  // A phrase with a capital matches only as written: "in linear" is not "in Linear".
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("topics in linear algebra", "", {"linear"}).c_str());
}

// The class: every catalog connector a sub-agent can carry is classified here, so a
// new one cannot ship without a decision on whether its name is an ordinary word
// (the bare name in research text must not mark the job) and with an owner-data
// phrase that names it without the bare word.
static void test_cum536_every_catalog_connector_is_classified() {
  using nimbus::orch::connectorAskedFor;
  struct Expect { const char* id; bool bareCounts; const char* phrase; };
  static const Expect kExpect[] = {
      {"github", true, "list my repos"},
      {"gmail", true, "search my inbox"},
      {"gcal", true, "what is on my calendar"},
      {"gdrive", true, "find the deck in google drive"},
      {"notion", false, "update the notion page"},
      {"slack", false, "read the slack channel"},
      {"linear", false, "close the linear issue"},
      {"outlook", false, "search my outlook mail"},
  };
  int n = 0;
  const nimbus::orch::KnownConnector* k = knownConnectors(n);
  for (int i = 0; i < n; i++) {
    if (std::string(k[i].kind) == "builtin") continue;
    if (std::string(k[i].providers) == "any") continue;   // no provider runs it, so no sub-agent carries it (E2-SIGN1)
    const Expect* e = nullptr;
    for (const Expect& x : kExpect)
      if (std::string(x.id) == k[i].id) e = &x;
    TEST_ASSERT_NOT_NULL_MESSAGE(e, k[i].id);   // a new catalog connector: classify it above
    // Attached by the wire id the Mistral attach really sends.
    ConnectorInfo ci = mk(k[i].id, "mistral", "connector");
    const nimbus::orch::AttachedConnector att(nimbus::orch::mistralConnectorId(ci));
    const std::string research = std::string("Research the history of ") + k[i].displayName +
                                 " and the word " + k[i].id;
    TEST_ASSERT_EQUAL_STRING_MESSAGE(e->bareCounts ? k[i].displayName : "",
                                     connectorAskedFor(research, "", {att}).c_str(), k[i].id);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(k[i].displayName,
                                     connectorAskedFor(e->phrase, "", {att}).c_str(), e->phrase);
  }
}

// CUM-536 gate 3: one rule for every string the gate findings named.
//  (a) the name the owner gave a CATALOG connector is never a bare form (a Notion
//      connector named "notes" claimed "the meeting notes"), and a plain-letter
//      name of a connector outside the catalog counts only in an owner-data frame;
//  (b) lowercase owner asks for Slack, Notion and Linear count again ("post the
//      summary in slack" stopped marking after the L21 rule);
//  (c) a sentence-initial "In Linear," counts, while a Title Case title ("from
//      Linear Algebra Done Right") does not.
// Plus every earlier research-text negative and the ordinary readings the new
// phrases must leave alone.
static void test_cum536_one_rule_for_every_gate_string() {
  using nimbus::orch::AttachedConnector;
  using nimbus::orch::connectorAskedFor;
  const char* uuid = "3f2a9c1e-7d41-4b0a-9e55-0c1d2e3f4a5b";
  const AttachedConnector notesNotion("notion", "notes", "notion");   // catalog, owner-named
  const AttachedConnector notesCustom(uuid, "notes", "notes");
  const AttachedConnector workCustom(uuid, "work", "work");
  const AttachedConnector crmCustom(uuid, "crm", "crm");
  const AttachedConnector crmEu(uuid, "crm-eu", "crm-eu");
  const AttachedConnector crmCaps(uuid, "CRM", "CRM");      // one case: may be a word
  const AttachedConnector workCaps(uuid, "WORK", "WORK");
  const AttachedConnector hubspot(uuid, "HubSpot", "HubSpot");   // mixed case: a name
  struct Case { const char* task; AttachedConnector att; const char* want; };
  const Case kCases[] = {
      // (a) owner-chosen names
      {"Summarize the meeting notes I pasted below", notesNotion, ""},
      {"Update my Notion page with the summary", notesNotion, "Notion"},
      {"Research the release notes for ESP-IDF 5.3", notesCustom, ""},
      {"Pull my notes from the notes connector", notesCustom, "notes"},
      {"Research how remote work affects productivity", workCustom, ""},
      {"Use the work connector to list my tickets", workCustom, "work"},
      {"Pull my open deals from crm", crmCustom, "crm"},
      {"Explain the CRM market for small shops", crmCustom, ""},
      {"List the open deals in crm-eu", crmEu, "crm-eu"},
      {"Explain the CRM market for small shops", crmCaps, ""},
      {"Research how remote WORK affects productivity", workCaps, ""},
      {"Pull my open deals from CRM", crmCaps, "CRM"},
      {"Sync the deals into HubSpot", hubspot, "HubSpot"},
      // (b) lowercase owner asks
      {"post the summary in slack", "slack", "Slack"},
      {"add this to notion", "notion", "Notion"},
      {"In Slack, post the digest", "slack", "Slack"},
      {"file it in my linear", "linear", "Linear"},
      {"read my slack and summarize the day", "slack", "Slack"},
      {"put the plan in my notion", "notion", "Notion"},
      {"list my linear issues", "linear", "Linear"},
      {"create linear tickets for each crash", "linear", "Linear"},
      {"open the notion pages about hiring", "notion", "Notion"},
      {"summarize the slack channel and the slack messages", "slack", "Slack"},
      // (c) capitals
      {"In Linear, list the open bugs assigned to me", "linear", "Linear"},
      {"On Slack, post the digest", "slack", "Slack"},
      {"In Notion, update the roadmap", "notion", "Notion"},
      {"Move the bug to Linear.", "linear", "Linear"},
      {"In linear algebra, a basis spans the space", "linear", ""},
      {"Summarize chapter 3 from Linear Algebra Done Right", "linear", ""},
      {"Read the proof in Linear Programming by Vanderbei", "linear", ""},
      // The earlier research-text negatives (L21).
      {"Explain linear regression for the report", "linear", ""},
      {"Explain linear regression with a worked example", "linear", ""},
      {"Survey linear regression libraries for ESP32", "linear", ""},
      {"Linear interpolation vs cubic splines", "linear", ""},
      {"Why does the algorithm run in linear time?", "linear", ""},
      {"topics in linear algebra", "linear", ""},
      {"There is some slack in the build schedule", "slack", ""},
      {"Pick up the slack on the Q4 plan", "slack", ""},
      {"Explain the notion of back-pressure", "notion", ""},
      {"Notion of free will: a short survey", "notion", ""},
      // Ordinary readings the new phrases leave alone.
      {"My notion of fairness differs from yours", "notion", ""},
      {"Is it fine to slack off on Fridays?", "slack", ""},
      {"Write it up in my linear algebra notebook", "linear", ""},
      // The final gate's research-text negatives (CUM-536): a lowercase "slack"
      // after a preposition goes on with a word, the idiom "pick up my slack", and a
      // bare "my notion" / "my linear" that is not after a preposition.
      {"Demand falls in slack periods; explain the seasonality", "slack", ""},
      {"Explain why teams tend to slack in December", "slack", ""},
      {"Who picked up my slack last week? Summarize what Dana covered", "slack", ""},
      {"Research why employees tend to slack in August and what managers can do", "slack", ""},
      {"Why do students tend to slack on Fridays?", "slack", ""},
      {"We ran low on slack this sprint", "slack", ""},
      {"Critique the draft; the second paragraph is my notion.", "notion", ""},
      {"Compare his notion of fairness with my notion", "notion", ""},
      {"The first fit is quadratic and the second is my linear", "linear", ""},
      // ... and the owner asks they must keep.
      {"send it to slack", "slack", "Slack"},
      {"add this to slack", "slack", "Slack"},
      {"pull yesterday's thread from slack", "slack", "Slack"},
      {"get the notes from slack and draft a reply", "slack", "Slack"},
      {"post it in Slack for the team", "slack", "Slack"},
      {"Send the summary to Slack when it is done", "slack", "Slack"},
      {"save the outline into my notion", "notion", "Notion"},
      {"move these bugs to my linear", "linear", "Linear"},
      // The last gate (CUM-536): the verb after an infinitive frame at the end of a
      // clause, "low on slack", "from slack" in its ordinary readings ...
      {"Why do students tend to slack?", "slack", ""},
      {"Explain why teams tend to slack.", "slack", ""},
      {"We ran low on slack.", "slack", ""},
      {"Do people want to slack?", "slack", ""},
      {"Explain why remote teams start to slack", "slack", ""},
      {"Teams that tend not to slack ship on time.", "slack", ""},
      {"Explain how a mooring line goes from slack to taut under load", "slack", ""},
      {"Explain how a rope goes from slack to taut", "slack", ""},
      {"Research the recovery from slack demand", "slack", ""},
      {"Summarize chapter 3 from Slack: Getting Past Burnout", "slack", ""},
      // ... while the owner asks stay asks, Slack's own features included.
      {"post it to slack.", "slack", "Slack"},
      {"Send the digest to slack?", "slack", "Slack"},
      {"get the notes from Slack and draft a reply", "slack", "Slack"},
      {"pull the thread from slack, then draft a reply", "slack", "Slack"},
      {"Share the quote in Slack Connect with the vendor", "slack", "Slack"},
      {"Start it in Slack Huddles", "slack", "Slack"},
      {"post it on Slack Huddles", "slack", "Slack"},
      {"Add the plan in Slack Canvas for the team", "slack", "Slack"},
      {"Run the standup in a slack workflow", "slack", "Slack"},
      // Review: a colon after the product names the message, not a book subtitle,
      // unless the phrase cites a source ("from").
      {"Post this to Slack: Deploy finished", "slack", "Slack"},
      {"File it in Linear: Login page broken", "linear", "Linear"},
      {"Quote chapter 2 from Linear: A Field Guide", "linear", ""},
      {"save to my notion: Reading List", "notion", "Notion"},
  };
  std::string wrong;   // every mismatch, so one run lists them all
  for (const Case& c : kCases) {
    const std::string got = connectorAskedFor(c.task, "", {c.att});
    if (got != c.want) wrong += std::string(" | \"") + c.task + "\" -> \"" + got + "\" want \"" + c.want + "\"";
  }
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", wrong.c_str(), "connector-ask table mismatches");
}

// ---- Convergence gate: lowercase "from slack" reads on --------------------------
// "from slack" went on only to "and" / "then", so ordinary owner asks with a
// following word stopped counting. It now refuses only the readings that make
// "slack" a plain word: "from slack to ...", an adjective before a noun ("from slack
// demand"), or a book subtitle (the earlier negatives in the table above stay).
static void test_cum536_from_slack_reads_on() {
  using nimbus::orch::AttachedConnector;
  using nimbus::orch::connectorAskedFor;
  const AttachedConnector slack("slack");
  struct Case { const char* task; const char* want; };
  const Case kCases[] = {
      {"summarize the messages from slack about the outage", "Slack"},
      {"pull yesterday's notes from slack for the standup", "Slack"},
      {"get the decisions from slack this week", "Slack"},
      {"Research the recovery from slack periods in retail", ""},
      {"Model the shift from slack times to peak load", ""},
      // Spot gate: the rule is an allowlist of what may follow (the next step, a
      // time or a topic), so an unlisted reading stays the plain word, and a title
      // after a capitalized "from Slack" is a book even without a colon.
      {"Research the move from slack labor markets to full employment", ""},
      {"Explain the move from slack inventory policies to lean ones", ""},
      {"Summarize chapter 3 from Slack Getting Past Burnout", ""},
      {"get the notes from slack, then draft a reply", "Slack"},
      {"collect the decisions from slack since Monday", "Slack"},
  };
  std::string wrong;
  for (const Case& c : kCases) {
    const std::string got = connectorAskedFor(c.task, "", {slack});
    if (got != c.want) wrong += std::string(" | \"") + c.task + "\" -> \"" + got + "\" want \"" + c.want + "\"";
  }
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", wrong.c_str(), "from-slack mismatches");
}

// ---- CUM-536 gate: custom or explicitly-id'd Studio connectors -------------------
// A custom Studio connector rides by UUID, and a catalog connector may carry an
// owner-set explicit id; the task names it by its device name or catalog name, so
// provenance resolves the wire id through the device's own connector list (the
// identity probe of the attach) for both the ask and the run count.
static void test_cum536_custom_ids_resolve_through_the_device_list() {
  using nimbus::orch::AttachedConnector;
  using nimbus::orch::connectorAskedFor;
  using nimbus::orch::countsAsConnectorRun;
  const char* uuid = "3f2a9c1e-7d41-4b0a-9e55-0c1d2e3f4a5b";
  ConnectorInfo crm = mk("crm", "mistral", "connector", "", uuid);
  ConnectorInfo notion = mk("team-wiki", "mistral", "connector", "", "notion_mcp");
  notion.type = "notion";
  ConnectorInfo gcal = mk("gcal", "mistral", "connector", "", "connector_googlecalendar");
  const std::vector<ConnectorInfo> cs = {crm, notion, gcal};
  // The real request carries wire ids only - byte-identical to before.
  JsonDocument wire;
  nimbus::orch::attachMistralWire(wire, cs);
  TEST_ASSERT_FALSE(has(wire, "device_name"));
  TEST_ASSERT_FALSE(has(wire, nimbus::orch::kMistralIdentityProbe));
  const auto bare = nimbus::orch::mistralAttachedConnectors(wire);
  TEST_ASSERT_EQUAL(3, (int)bare.size());
  TEST_ASSERT_EQUAL_STRING(uuid, bare[0].id.c_str());
  TEST_ASSERT_EQUAL_STRING("", bare[0].name.c_str());
  // The identity probe (a scratch doc) adds the device name and type.
  JsonDocument probe;
  probe[nimbus::orch::kMistralIdentityProbe] = true;
  nimbus::orch::attachMistralWire(probe, cs);
  const auto att = nimbus::orch::mistralAttachedConnectors(probe);
  TEST_ASSERT_EQUAL(3, (int)att.size());
  TEST_ASSERT_EQUAL_STRING("crm", att[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("notion", att[1].type.c_str());
  // The ask, by device name (custom) and by catalog name (explicit id).
  std::string askedId;
  TEST_ASSERT_EQUAL_STRING("crm", connectorAskedFor("Pull my open deals from crm", "", att, &askedId).c_str());
  TEST_ASSERT_EQUAL_STRING(uuid, askedId.c_str());
  TEST_ASSERT_EQUAL_STRING("Notion", connectorAskedFor("Create a Notion page with the plan", "", att).c_str());
  TEST_ASSERT_EQUAL_STRING("Google Calendar", connectorAskedFor("check my calendar", "", att).c_str());
  // Without the device identity the UUID connector is invisible (the old blind spot).
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Pull my open deals from crm", "", bare).c_str());
  // A connector outside the catalog named for an ordinary-word catalog id stays
  // phrase-only: research text never names it.
  const std::vector<AttachedConnector> customLinear = {AttachedConnector(uuid, "Linear", "")};
  TEST_ASSERT_EQUAL_STRING("", connectorAskedFor("Explain linear regression", "", customLinear).c_str());
  TEST_ASSERT_EQUAL_STRING("Linear", connectorAskedFor("List my open Linear issues", "", customLinear).c_str());
  // The run count: a crm_* run is crm's, so it counts for crm and never vouches for
  // the calendar; a notion_* run counts for the explicitly-id'd Notion connector.
  TEST_ASSERT_TRUE(countsAsConnectorRun("crm_search_deals", uuid, att));
  TEST_ASSERT_FALSE(countsAsConnectorRun("crm_search_deals", "google_calendar", att));
  TEST_ASSERT_TRUE(countsAsConnectorRun("notion_search", "notion_mcp", att));
  TEST_ASSERT_FALSE(countsAsConnectorRun("notion_search", uuid, att));
}

static void test_cum536_not_called_note_and_builtins() {
  TEST_ASSERT_EQUAL_STRING(
      "The Google Calendar connector was NOT called. The text below is the model's own "
      "guess, not your calendar.",
      nimbus::orch::connectorNotCalledNote("Google Calendar").c_str());
  TEST_ASSERT_TRUE(nimbus::orch::connectorNotCalledNote("crm_x").find(
                       "not data from your crm_x.") != std::string::npos);
  // Every Mistral built-in the attach builder can emit is a built-in here, so a
  // web_search run never counts as the calendar connector having run.
  for (const char* b : {"web_search", "web_search_premium", "code_interpreter",
                        "image_generation", "document_library"})
    TEST_ASSERT_TRUE_MESSAGE(nimbus::orch::isProviderBuiltinTool(b), b);
  TEST_ASSERT_FALSE(nimbus::orch::isProviderBuiltinTool("google_calendar_list_events"));
  TEST_ASSERT_FALSE(nimbus::orch::isProviderBuiltinTool(""));
  // Attribution: which runs count for the asked connector.
  using nimbus::orch::countsAsConnectorRun;
  const std::vector<nimbus::orch::AttachedConnector> att = {"google_calendar", "gmail",
                                                            "google_drive_mcp"};
  TEST_ASSERT_TRUE(countsAsConnectorRun("google_calendar_list_events", "google_calendar", att));
  TEST_ASSERT_FALSE(countsAsConnectorRun("gmail_search", "google_calendar", att));
  TEST_ASSERT_FALSE(countsAsConnectorRun("google_drive_search", "google_calendar", att));
  TEST_ASSERT_FALSE(countsAsConnectorRun("web_search", "google_calendar", att));
  TEST_ASSERT_TRUE(countsAsConnectorRun("list_events", "google_calendar", att));   // unclaimed
  TEST_ASSERT_TRUE(countsAsConnectorRun("", "google_calendar", att));             // nameless
  TEST_ASSERT_TRUE(countsAsConnectorRun("gmail_search", "", att));                // none asked
  // The prefix needs "_" or the end: google_calendarx is claimed by nobody, so it counts.
  TEST_ASSERT_TRUE(countsAsConnectorRun("google_calendarx", "gmail", {"gmail", "google_calendar"}));
  // The class: every catalog BUILT-IN is recognized (a new one must be added).
  int n = 0;
  const nimbus::orch::KnownConnector* k = knownConnectors(n);
  for (int i = 0; i < n; i++)
    if (std::string(k[i].kind) == "builtin")
      TEST_ASSERT_TRUE_MESSAGE(nimbus::orch::isProviderBuiltinTool(k[i].id), k[i].id);
}

// ---- CUM-537: a connector save queues the workspace probe ----------------------
// L16 saved the gcal card on a verified Mistral key; GET /api/connectors kept
// auth 2 and the card read "connect it in Mistral" until a manual key re-verify,
// though gcal was connected in Mistral all along. The save now queues the probe
// when the answer is stale for the stored set, and the card reads the real state.
static nimbus::orch::MistralWorkspace wsListing(const char* namesJson) {
  nimbus::orch::MistralWorkspace ws;
  const std::string body = std::string("{\"items\":") + namesJson + "}";
  TEST_ASSERT_TRUE(noteMistralWorkspaceProbe(ws, body.c_str()));
  return ws;
}

static void test_cum537_save_queues_probe_only_when_stale() {
  using nimbus::orch::mistralWorkspaceStale;
  const std::vector<ConnectorInfo> gcal = {mk("gcal", "mistral", "connector", "", "connector_googlecalendar")};
  const nimbus::orch::MistralWorkspace none;   // fresh boot: never probed
  TEST_ASSERT_TRUE(mistralWorkspaceStale(gcal, none));
  const auto listed = wsListing("[{\"id\":\"u1\",\"name\":\"google_calendar\",\"active\":true,"
                                "\"is_authenticated\":false}]");
  TEST_ASSERT_FALSE(mistralWorkspaceStale(gcal, listed));   // already usable: no probe
  const auto other = wsListing("[{\"id\":\"u2\",\"name\":\"notion\",\"active\":true}]");
  TEST_ASSERT_TRUE(mistralWorkspaceStale(gcal, other));     // the owner may have just added it
  // Nothing to probe for: a disabled Studio connector, a built-in, another provider.
  TEST_ASSERT_FALSE(mistralWorkspaceStale(
      {mk("gcal", "mistral", "connector", "", "", /*en=*/false)}, none));
  TEST_ASSERT_FALSE(mistralWorkspaceStale({mk("web_search", "mistral", "builtin")}, none));
  TEST_ASSERT_FALSE(mistralWorkspaceStale({mk("gmail", "openai", "connector", "", "connector_gmail")}, none));
}

static void test_cum537_card_state_never_says_connect_while_unchecked() {
  using nimbus::orch::studioCardState;
  const ConnectorInfo gcal = mk("gcal", "mistral", "connector", "", "connector_googlecalendar");
  const nimbus::orch::MistralWorkspace none;
  TEST_ASSERT_EQUAL_STRING("checking", studioCardState(gcal, none, /*probePending=*/true));
  TEST_ASSERT_EQUAL_STRING("unchecked", studioCardState(gcal, none, false));
  const auto other = wsListing("[{\"id\":\"u2\",\"name\":\"notion\",\"active\":true}]");
  TEST_ASSERT_EQUAL_STRING("unlisted", studioCardState(gcal, other, false));
  // A probe queued by a save outranks an old "not listed": the owner may have just
  // connected it in Mistral, so the badge must not send them there meanwhile.
  TEST_ASSERT_EQUAL_STRING("checking", studioCardState(gcal, other, true));
  const auto listed = wsListing("[{\"id\":\"u1\",\"name\":\"google_calendar\",\"active\":true}]");
  TEST_ASSERT_EQUAL_STRING("", studioCardState(gcal, listed, true));
  TEST_ASSERT_EQUAL_STRING("", studioCardState(mk("web_search", "mistral", "builtin"), none, true));
  TEST_ASSERT_EQUAL_STRING("", studioCardState(mk("github", "openai", "mcp", "https://x.example/mcp"),
                                               none, true));
}

// The head's catalog row agrees with the card: a running check is "running now",
// not a reason to send the owner to Mistral.
static void test_cum537_catalog_row_says_check_is_running() {
  std::vector<ConnectorInfo> cs = {mk("gcal", "mistral", "connector", "", "connector_googlecalendar")};
  nimbus::orch::applyConnectorAuth(cs, nimbus::orch::MistralWorkspace());
  ProviderState ps;
  ps.mistralKeyed = true;
  ps.currentHost = "mistral";
  ps.mistralProbePending = true;
  const std::string running = catalogText(cs, ps);
  TEST_ASSERT_TRUE(running.find("gcal (unconfirmed: the Mistral workspace check is running "
                                "now") != std::string::npos);
  // ...and for a connector the last answer did not list while a re-check runs.
  std::vector<ConnectorInfo> unl = {mk("gcal", "mistral", "connector", "", "connector_googlecalendar")};
  nimbus::orch::applyConnectorAuth(unl, wsListing("[{\"id\":\"u2\",\"name\":\"notion\",\"active\":true}]"));
  TEST_ASSERT_TRUE(catalogText(unl, ps).find("check is running now") != std::string::npos);
  ps.mistralProbePending = false;
  const std::string idle = catalogText(cs, ps);
  TEST_ASSERT_TRUE(idle.find("gcal (unconfirmed: the Mistral workspace has not been checked "
                             "yet") != std::string::npos);
  TEST_ASSERT_TRUE(idle.find("check is running") == std::string::npos);
}


// ---- 22 Oct 2026: Mistral connector honesty ----------------------------------
using nimbus::orch::dumpMistralWorkspace;
using nimbus::orch::loadMistralWorkspace;
using nimbus::orch::mistralKeyTag;
using nimbus::orch::mistralWireToolCount;

// (3) The class rule: for every workspace state and check state, the catalog row and
// the wire agree. A row that says "not attached" never rides; one that rides is never
// called not attached. Every Studio connector of the catalog is covered.
static void test_honesty_wire_matches_catalog_for_every_state() {
  const char* listings[] = {
      nullptr,                                                         // never checked
      "[{\"id\":\"u9\",\"name\":\"other\",\"active\":true}]",               // checked, not listed
      "[{\"id\":\"u1\",\"name\":\"google_calendar\",\"active\":true},"
      "{\"name\":\"notion\"},{\"name\":\"slack\"},{\"name\":\"gmail\"},"
      "{\"name\":\"github_app\"},{\"name\":\"google_drive_mcp\"},{\"name\":\"linear\"}]",  // listed
  };
  int kn = 0;
  const nimbus::orch::KnownConnector* kk = knownConnectors(kn);
  int checked = 0;
  for (int li = 0; li < 3; li++) {
    const char* listing = listings[li];
    for (int pending = 0; pending < 2; pending++) {
      for (int i = 0; i < kn; i++) {
        if (!std::strstr(kk[i].providers, "mistral") || !std::strcmp(kk[i].kind, "builtin")) continue;
        std::vector<ConnectorInfo> cs = {mk(kk[i].id, "mistral", "connector")};
        const nimbus::orch::MistralWorkspace ws =
            listing ? wsListing(listing) : nimbus::orch::MistralWorkspace();
        nimbus::orch::applyConnectorAuth(cs, ws);
        ProviderState ps;
        ps.mistralKeyed = true;
        ps.currentHost = "anthropic";
        ps.mistralProbePending = pending != 0;
        const std::string t = catalogText(cs, ps);
        JsonDocument d;
        attachMistralWire(d, cs);
        const bool rides = d["tools"].size() == 1;
        const bool saysOff = t.find(std::string(kk[i].id) + " (not attached") != std::string::npos;
        char msg[96];
        std::snprintf(msg, sizeof msg, "%s listing=%d pending=%d", kk[i].id, li, pending);
        TEST_ASSERT_TRUE_MESSAGE(rides != saysOff, msg);
        // An unconfirmed connector that rides is named as unconfirmed.
        if (rides && cs[0].auth == 2)
          TEST_ASSERT_TRUE_MESSAGE(t.find(std::string(kk[i].id) + " (unconfirmed") != std::string::npos, msg);
        checked++;
      }
    }
  }
  TEST_ASSERT_GREATER_OR_EQUAL(36, checked);   // 6 Studio connectors x 3 listings x 2
}

// (1) The last good answer survives a restart: a dump loads back under the same key,
// never under another key, an empty key, or from a file that is not a dump.
static void test_honesty_workspace_dump_round_trip() {
  const auto ws = wsListing("[{\"id\":\"u-1 x\",\"name\":\"google_calendar\",\"active\":true,"
                            "\"is_authenticated\":true},{\"name\":\"notion\"}]");
  const std::string tag = mistralKeyTag("sk-test" "-0001");
  TEST_ASSERT_EQUAL(12, (int)tag.size());
  TEST_ASSERT_TRUE(tag.find("sk") == std::string::npos);   // a fingerprint, not the key
  const std::string dump = dumpMistralWorkspace(ws, tag);
  nimbus::orch::MistralWorkspace back;
  TEST_ASSERT_TRUE(loadMistralWorkspace(dump, tag, back));
  TEST_ASSERT_TRUE(back.probed);
  TEST_ASSERT_EQUAL_STRING(ws.listed.c_str(), back.listed.c_str());
  TEST_ASSERT_EQUAL_STRING(ws.signedIn.c_str(), back.signedIn.c_str());
  TEST_ASSERT_TRUE(back.isListed("u-1 x"));
  TEST_ASSERT_TRUE(back.isSignedIn("google_calendar"));
  // The same connector reads usable after the "restart".
  std::vector<ConnectorInfo> cs = {mk("gcal", "mistral", "connector", "", "connector_googlecalendar")};
  nimbus::orch::applyConnectorAuth(cs, back);
  TEST_ASSERT_EQUAL(1, cs[0].auth);
  // Never under another key, an empty tag, or from garbage.
  nimbus::orch::MistralWorkspace other;
  TEST_ASSERT_FALSE(loadMistralWorkspace(dump, mistralKeyTag("sk-test" "-0002"), other));
  TEST_ASSERT_FALSE(other.probed);
  TEST_ASSERT_FALSE(loadMistralWorkspace(dump, "", other));
  TEST_ASSERT_FALSE(loadMistralWorkspace("listed google_calendar\n", tag, other));
  TEST_ASSERT_FALSE(loadMistralWorkspace("", tag, other));
  TEST_ASSERT_EQUAL_STRING("", mistralKeyTag("").c_str());
  // An empty (probed, nothing listed) answer round-trips as probed and empty.
  nimbus::orch::MistralWorkspace empty;
  empty.probed = true;
  empty.listed = empty.signedIn = "\n";
  TEST_ASSERT_TRUE(loadMistralWorkspace(dumpMistralWorkspace(empty, tag), tag, back));
  TEST_ASSERT_TRUE(back.probed);
  TEST_ASSERT_FALSE(back.isListed("google_calendar"));
}

// A tool server that refused the token its card holds: the state is 0, as of a sign-in that has ended, and the answer's
// status alone says so. It is of that token at that address, so a new one of either is a new question.
static void test_a_refused_token_shows_as_refused() {
  using nimbus::orch::TokenRefusals;
  ConnectorInfo c = mk("github", "any", "mcp", "https://t.example/mcp");
  c.hasToken = true;
  const auto state = [&c](TokenRefusals& r, const char* token) {
    c.refused = r.refused(c, token);
    return int(connectorAuthFor(c, MistralWorkspace{}, -1));
  };
  TokenRefusals r;
  TEST_ASSERT_EQUAL(1, state(r, "old"));
  r.answered("github", c.url, "old", 401, false);
  TEST_ASSERT_EQUAL(0, state(r, "old"));
  TEST_ASSERT_EQUAL(1, state(r, "new"));   // he saved another one
  for (int s : {0, 404, 429, 500, 503}) r.answered("github", c.url, "old", s, true);   // says nothing of the token
  TEST_ASSERT_EQUAL(0, state(r, "old"));
  r.answered("github", c.url, "old", 200, false);
  TEST_ASSERT_EQUAL(1, state(r, "old"));
  r.answered("github", c.url, "old", 403, false);   // this one tool is not allowed: the token is taken
  TEST_ASSERT_EQUAL(1, state(r, "old"));
  r.answered("github", c.url, "old", 403, true);    // not let in at all
  TEST_ASSERT_EQUAL(0, state(r, "old"));
  c.url = "https://other.example/mcp";
  TEST_ASSERT_EQUAL(1, state(r, "old"));
  // No token is there, and the server asks for one.
  c.hasToken = false;
  r.answered("github", c.url, "", 401, true);
  TEST_ASSERT_EQUAL(0, state(r, ""));
  // A card with a sign-in of its own, before the sign-in: nothing was refused.
  c.url = "https://mcp.notion.com/mcp";
  r.answered("github", c.url, "", 401, true);
  TEST_ASSERT_EQUAL(2, state(r, ""));
}

// Ruling 748: Gmail, Calendar, Drive, Outlook and Slack have one way, the account found with the Mistral key, and only
// reading tools are given there. So Mistral is the first provider of each, none is an address of its own, and its one
// line promises reading, never sending or changing.
static void test_the_apps_over_mistral_promise_reading_only() {
  JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, knownCatalogJson()));
  int seen = 0;
  for (JsonObjectConst k : d.as<JsonArrayConst>()) {
    const std::string id = k["id"] | "", desc = k["desc"] | "", prov = k["providers"] | "";
    if (id != "gmail" && id != "gcal" && id != "gdrive" && id != "slack" && id != "outlook") continue;
    seen++;
    TEST_ASSERT_EQUAL_MESSAGE(0, prov.find("mistral"), id.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("connector", k["kind"] | "", id.c_str());
    TEST_ASSERT_TRUE_MESSAGE(k["url"].isNull(), id.c_str());
    for (const char* w : {"post", "draft", "send", "write", "change", "label", "delete"})
      TEST_ASSERT_TRUE_MESSAGE(desc.find(w) == std::string::npos, desc.c_str());
    TEST_ASSERT_TRUE_MESSAGE(desc.find("ead") != std::string::npos, desc.c_str());
  }
  TEST_ASSERT_EQUAL(5, seen);
}

// (4) The card prefills Mistral's own id when the owner picks Mistral.
static void test_honesty_known_catalog_carries_the_mistral_id() {
  JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, knownCatalogJson()));
  int seen = 0;
  for (JsonObjectConst k : d.as<JsonArrayConst>()) {
    const std::string id = k["id"] | "";
    if (id == "gcal") { TEST_ASSERT_EQUAL_STRING("google_calendar", k["mcid"] | ""); seen++; }
    if (id == "github") { TEST_ASSERT_EQUAL_STRING("github_app", k["mcid"] | ""); seen++; }
    if (id == "gdrive") { TEST_ASSERT_EQUAL_STRING("google_drive_mcp", k["mcid"] | ""); seen++; }
    if (id == "notion") { TEST_ASSERT_EQUAL_STRING("notion", k["mcid"] | ""); seen++; }
    if (id == "web_search" || id == "code_interpreter") TEST_ASSERT_TRUE(k["mcid"].isNull());
    // The OpenAI id stays where it was, for the OpenAI choice.
    if (id == "gcal") TEST_ASSERT_EQUAL_STRING("connector_googlecalendar", k["cid"] | "");
  }
  TEST_ASSERT_EQUAL(4, seen);
}

// (5) The count the web page warns on is what a Mistral request really carries.
static void test_honesty_mistral_tool_count() {
  std::vector<ConnectorInfo> cs = {mk("web_search", "mistral", "builtin"),
                                   mk("gcal", "mistral", "connector"),
                                   mk("notion", "mistral", "connector"),
                                   mk("document_library", "mistral", "builtin"),   // never attached
                                   mk("github", "openai", "mcp", "https://x.example/mcp"),
                                   mk("slack", "mistral", "connector", "", "", /*en=*/false)};
  TEST_ASSERT_EQUAL(3, mistralWireToolCount(cs));
  TEST_ASSERT_TRUE(mistralWireToolCount(cs) > nimbus::orch::kMistralToolsAdvised);
  // A not-listed connector does not count: it does not ride.
  nimbus::orch::applyConnectorAuth(cs, wsListing("[{\"name\":\"google_calendar\"}]"));
  TEST_ASSERT_EQUAL(2, mistralWireToolCount(cs));
  TEST_ASSERT_EQUAL(0, mistralWireToolCount({}));
}


// ---- wf_plan 3 / critique B1: the Code sandbox and PDF rule -------------------
using nimbus::orch::applyCodeSandbox;
using nimbus::orch::codeInterpreterOnWire;
using nimbus::orch::pdfRoute;
using nimbus::orch::PdfPath;

static bool wireHasCodeInterpreter(const std::vector<ConnectorInfo>& cs, const char* head) {
  JsonDocument d;
  if (!std::strcmp(head, "openai")) attachOpenAIWire(d, cs, nullptr);
  else attachMistralWire(d, cs);
  for (JsonObjectConst t : d["tools"].as<JsonArrayConst>())
    if (!std::strcmp(t["type"] | "", "code_interpreter")) return true;
  return false;
}

// The toggle is the only control: every stored code_interpreter entry (a card on
// either provider, enabled or not, built-in or the empty-URL MCP entry the old card
// saved) is removed; "on" adds the built-in for openai and mistral, "off" leaves none.
static void test_apply_code_sandbox_is_the_only_control() {
  std::vector<ConnectorInfo> stored = {
      mk("code_interpreter", "mistral", "builtin"),                    // Lumi's card
      mk("code_interpreter", "openai", "mcp", "", "", true),          // the empty-URL entry
      mk("code_interpreter", "openai", "builtin", "", "", false),     // a disabled card
      mk("notion", "mistral", "connector")};
  std::vector<ConnectorInfo> on = stored;
  applyCodeSandbox(on, true);
  int ci = 0;
  for (const ConnectorInfo& c : on)
    if (c.name == "code_interpreter") {
      ci++;
      TEST_ASSERT_EQUAL_STRING("builtin", c.kind.c_str());
      TEST_ASSERT_TRUE(c.enabled);
    }
  TEST_ASSERT_EQUAL(2, ci);
  TEST_ASSERT_TRUE(wireHasCodeInterpreter(on, "openai"));
  TEST_ASSERT_TRUE(wireHasCodeInterpreter(on, "mistral"));
  // The empty-URL MCP entry never reaches the OpenAI wire as server_url "".
  JsonDocument d;
  attachOpenAIWire(d, on, nullptr);
  for (JsonObjectConst t : d["tools"].as<JsonArrayConst>())
    TEST_ASSERT_TRUE(t["server_url"].isNull());
  std::vector<ConnectorInfo> off = stored;
  applyCodeSandbox(off, false);
  TEST_ASSERT_EQUAL(1, (int)off.size());
  TEST_ASSERT_EQUAL_STRING("notion", off[0].name.c_str());
  TEST_ASSERT_FALSE(wireHasCodeInterpreter(off, "openai"));
  TEST_ASSERT_FALSE(wireHasCodeInterpreter(off, "mistral"));
  // Fresh device: no connector blob at all.
  std::vector<ConnectorInfo> fresh;
  applyCodeSandbox(fresh, false);
  TEST_ASSERT_EQUAL(0, (int)fresh.size());
  applyCodeSandbox(fresh, true);
  TEST_ASSERT_EQUAL(2, (int)fresh.size());
}

// Lumi's exact shape (Oct 2026): Code sandbox ON, a Code Interpreter card saved as a
// Mistral built-in, every provider keyed, an SD card. The old rule skipped OpenAI's
// sandbox because ANY code_interpreter card existed; now the PDF line says POSSIBLE
// through openai and the sandbox line agrees.
static void test_lumi_config_attaches_openai_sandbox() {
  std::vector<ConnectorInfo> cs = {mk("code_interpreter", "mistral", "builtin"),
                                   mk("gcal", "mistral", "connector")};
  applyCodeSandbox(cs, true);
  ProviderState ps;
  ps.openaiKeyed = ps.anthropicKeyed = ps.mistralKeyed = true;
  ps.currentHost = "openai";
  ps.fileStoreReady = true;
  TEST_ASSERT_TRUE(wireHasCodeInterpreter(cs, "openai"));
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("TO DELIVER A PDF (or other generated document): POSSIBLE on this device "
                          "through an openai sub") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("CODE SANDBOX: available on openai and mistral") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("not possible") == std::string::npos);
}

// The grid (critique B1): toggle x stored card (none, mistral, openai, both) x card
// enabled x card kind (built-in, empty-URL MCP) x keys x file store x capture x writer.
// For every cell: the PDF line says POSSIBLE exactly when a capture path exists
// (computed here from the WIRE the builders produce, not from the rule under test),
// names the route that exists, and the CODE SANDBOX line never contradicts it.
struct GridKeys { const char* name; bool oai, ant, mis; };
static const GridKeys kGridKeys[] = {{"openai", true, false, false},  {"mistral", false, false, true},
                                     {"anthropic", false, true, false}, {"cumulo-only", false, false, false},
                                     {"all", true, true, true},         {"openai+mistral", true, false, true}};
struct GridCell {
  int toggle, card, en, kind, keys, store, capture, writer;
  // Decode one cell number (mixed radix) into the dimensions above.
  explicit GridCell(int n) {
    int* dims[] = {&toggle, &card, &en, &kind, &keys, &store, &capture, &writer};
    const int radix[] = {2, 4, 2, 2, 6, 2, 2, 2};
    for (int i = 7; i >= 0; i--) { *dims[i] = n % radix[i]; n /= radix[i]; }
  }
};
static constexpr int kGridCells = 2 * 4 * 2 * 2 * 6 * 2 * 2 * 2;

static std::vector<ConnectorInfo> gridConnectors(const GridCell& g) {
  std::vector<ConnectorInfo> cs;
  const char* kd = g.kind ? "mcp" : "builtin";
  if (g.card == 1 || g.card == 3) cs.push_back(mk("code_interpreter", "mistral", kd, "", "", g.en != 0));
  if (g.card == 2 || g.card == 3) cs.push_back(mk("code_interpreter", "openai", kd, "", "", g.en != 0));
  applyCodeSandbox(cs, g.toggle != 0);
  return cs;
}

static ProviderState gridState(const GridCell& g) {
  const GridKeys& k = kGridKeys[g.keys];
  ProviderState ps;
  ps.openaiKeyed = k.oai;
  ps.anthropicKeyed = k.ant;
  ps.mistralKeyed = k.mis;
  ps.currentHost = k.oai ? "openai" : k.ant ? "anthropic" : k.mis ? "mistral" : "";
  ps.fileStoreReady = g.store != 0;
  ps.fileCapture = g.capture != 0;
  ps.pdfWriter = g.writer != 0;
  return ps;
}

static bool has(const std::string& t, const char* needle) { return t.find(needle) != std::string::npos; }

// The PDF line: POSSIBLE exactly when a route exists, naming the first that does.
static void checkGridPdfLine(const std::string& t, bool viaOai, bool viaAnt, bool viaDev,
                             const char* label) {
  const bool possible = has(t, "TO DELIVER A PDF (or other generated document): POSSIBLE");
  TEST_ASSERT_EQUAL_MESSAGE(viaOai || viaAnt || viaDev, possible, label);
  TEST_ASSERT_EQUAL_MESSAGE(!possible, has(t, "TO DELIVER A PDF: not possible right now"), label);
  if (viaOai) TEST_ASSERT_TRUE_MESSAGE(has(t, "through an openai sub"), label);
  else if (viaAnt) TEST_ASSERT_TRUE_MESSAGE(has(t, "through an anthropic sub"), label);
  else if (viaDev) TEST_ASSERT_TRUE_MESSAGE(has(t, "with its own PDF writer"), label);
}

// The sandbox and caps lines follow the wire and keys, and never contradict the PDF line.
static void checkGridSandboxLines(const std::string& t, bool sbx, bool anyWire, bool canCollect,
                                  const char* label) {
  TEST_ASSERT_EQUAL_MESSAGE(sbx, has(t, "CODE SANDBOX: available"), label);
  TEST_ASSERT_EQUAL_MESSAGE(!sbx, has(t, "CODE SANDBOX: the hosted code_interpreter is off"), label);
  if (has(t, "through an openai sub")) TEST_ASSERT_TRUE_MESSAGE(sbx, label);
  if (has(t, "finished files land under Files")) TEST_ASSERT_TRUE_MESSAGE(canCollect, label);
  const size_t c1 = t.find("  - code_interpreter:");
  TEST_ASSERT_EQUAL_MESSAGE(anyWire, c1 != std::string::npos, label);
  if (c1 != std::string::npos)
    TEST_ASSERT_TRUE_MESSAGE(t.find("  - code_interpreter:", c1 + 1) == std::string::npos, label);
}

static void checkGridCell(const GridCell& g) {
  const std::vector<ConnectorInfo> cs = gridConnectors(g);
  const ProviderState ps = gridState(g);
  const GridKeys& k = kGridKeys[g.keys];
  const bool oaiWire = wireHasCodeInterpreter(cs, "openai");
  const bool misWire = wireHasCodeInterpreter(cs, "mistral");
  const bool collect = g.store && g.capture;
  const bool viaOai = k.oai && oaiWire && collect;
  const bool viaAnt = k.ant && collect;
  const bool viaDev = g.writer && g.store;
  char label[160];
  std::snprintf(label, sizeof label, "toggle=%d card=%d en=%d kind=%d keys=%s store=%d cap=%d wr=%d",
                g.toggle, g.card, g.en, g.kind, k.name, g.store, g.capture, g.writer);
  const std::string t = catalogText(cs, ps);
  checkGridPdfLine(t, viaOai, viaAnt, viaDev, label);
  checkGridSandboxLines(t, (k.oai && oaiWire) || (k.mis && misWire), oaiWire || misWire,
                        viaOai || viaAnt, label);
  // pdfRoute agrees with the text (the web status line and spawn routing read it).
  const nimbus::orch::PdfRoute r = pdfRoute(cs, ps);
  TEST_ASSERT_EQUAL_MESSAGE(viaOai || viaAnt || viaDev, r.path != PdfPath::None, label);
  TEST_ASSERT_TRUE_MESSAGE(r.slug[0] != 0, label);
}

static void test_pdf_and_sandbox_lines_grid() {
  for (int n = 0; n < kGridCells; n++) checkGridCell(GridCell(n));
  TEST_MESSAGE(("grid: " + std::to_string(kGridCells) + " cells").c_str());
}

// The route's provider is what a file task's sub-agent runs on.
static void test_pdf_route_provider_and_slugs() {
  std::vector<ConnectorInfo> cs;
  applyCodeSandbox(cs, true);
  ProviderState ps;
  ps.fileStoreReady = true;
  ps.openaiKeyed = true;
  TEST_ASSERT_EQUAL_STRING("openai", nimbus::orch::pdfRouteProvider(pdfRoute(cs, ps)));
  ps.openaiKeyed = false;
  ps.anthropicKeyed = true;
  TEST_ASSERT_EQUAL_STRING("anthropic", nimbus::orch::pdfRouteProvider(pdfRoute(cs, ps)));
  ps.anthropicKeyed = false;
  ps.pdfWriter = true;
  TEST_ASSERT_EQUAL_STRING("", nimbus::orch::pdfRouteProvider(pdfRoute(cs, ps)));
  TEST_ASSERT_EQUAL_STRING("device", pdfRoute(cs, ps).slug);
  ps.fileStoreReady = false;
  TEST_ASSERT_EQUAL_STRING("nostore", pdfRoute(cs, ps).slug);
  ps.fileStoreReady = true;
  ps.pdfWriter = false;
  TEST_ASSERT_EQUAL_STRING("nokey", pdfRoute(cs, ps).slug);
  ps.openaiKeyed = true;
  std::vector<ConnectorInfo> none;
  TEST_ASSERT_EQUAL_STRING("sandboxoff", pdfRoute(none, ps).slug);
  ps.fileCapture = false;
  TEST_ASSERT_EQUAL_STRING("nocapture", pdfRoute(cs, ps).slug);
  TEST_ASSERT_TRUE(nimbus::orch::isFileSkill("code_interpreter"));
  TEST_ASSERT_TRUE(nimbus::orch::isFileSkill("deliver-pdf"));
  TEST_ASSERT_FALSE(nimbus::orch::isFileSkill("notion"));
}

// The catalog never advertises Code Interpreter as a card to add or re-enable: the
// Code sandbox switch is its control.
static void test_code_interpreter_is_never_a_card_to_add() {
  std::vector<ConnectorInfo> cs = {mk("web_search", "mistral", "builtin")};
  ProviderState ps;
  ps.openaiKeyed = ps.mistralKeyed = true;
  const std::string t = catalogText(cs, ps);
  const size_t nc = t.find("Not configured");
  TEST_ASSERT_TRUE(nc != std::string::npos);
  TEST_ASSERT_TRUE(t.substr(nc, t.find('\n', nc) - nc).find("code_interpreter") == std::string::npos);
}


// Empty-URL MCP entries (wf_plan 3): never on the OpenAI or Anthropic wire, refused
// at save with the next step; Mistral reads a non-built-in entry by name (exempt).
static void test_empty_url_mcp_entries_are_rejected() {
  const ConnectorInfo oai = mk("tool", "openai", "mcp");
  const ConnectorInfo any = mk("tool", "any", "mcp");
  const ConnectorInfo ant = mk("tool", "anthropic", "mcp");
  const ConnectorInfo mis = mk("notion", "mistral", "mcp");
  TEST_ASSERT_FALSE(forwardsToProviderHead(oai, "openai"));
  TEST_ASSERT_FALSE(forwardsToProviderHead(any, "openai"));
  TEST_ASSERT_FALSE(forwardsToProviderHead(ant, "anthropic"));
  TEST_ASSERT_TRUE(forwardsToProviderHead(mis, "mistral"));
  TEST_ASSERT_TRUE(connectorConfigError(oai).find("has no URL") != std::string::npos);
  TEST_ASSERT_TRUE(connectorConfigError(any).find("has no URL") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("", connectorConfigError(mis).c_str());
  TEST_ASSERT_EQUAL_STRING("", connectorConfigError(mk("web_search", "mistral", "builtin")).c_str());
  TEST_ASSERT_EQUAL_STRING("", connectorConfigError(mk("gmail", "openai", "connector", "", "connector_gmail")).c_str());
  JsonDocument d;
  attachOpenAIWire(d, {oai, any}, nullptr);
  TEST_ASSERT_EQUAL(0, (int)d["tools"].size());
}

// ---- CUM-821 / CUM-822: paused providers and public web facts ----------------

namespace hfc {
using nimbus::orch::HeadPause;
using nimbus::orch::ParkKind;

// Every way a provider is held off, with the reason and the "when it lifts" words the
// row must carry (the same words the per-turn [THIS TURN RUNS ON] line uses).
struct Cause {
  const char* name;
  HeadPause pause;
  const char* why;
  const char* until;
};
static std::vector<Cause> causes() {
  std::vector<Cause> v;
  HeadPause p;
  p = HeadPause(); p.causes = nimbus::orch::kPauseProviderLimit;
  v.push_back({"provider limit", p, "is paused by the owner's monthly limit", "when it lifts"});
  p = HeadPause(); p.causes = nimbus::orch::kPauseSpendCeiling;
  v.push_back({"overall ceiling frozen", p, "is paused by the owner's overall spending limit", "when it lifts"});
  p = HeadPause(); p.causes = nimbus::orch::kPauseOwner;
  v.push_back({"paused by the owner", p, "is paused by the owner", "when the owner resumes it"});
  p = HeadPause(); p.park = ParkKind::Billing;
  v.push_back({"parked: billing", p, "is out of credit", "once credit is added"});
  p = HeadPause(); p.park = ParkKind::Auth;
  v.push_back({"parked: key", p, "rejected its key", "once its key is replaced"});
  p = HeadPause(); p.overBudget = true;
  v.push_back({"over its budget", p, "is over its monthly budget", "when its budget resets"});
  p = HeadPause(); p.park = ParkKind::Auth; p.parkStatus = 403;
  v.push_back({"parked: 403 on the spawn seam", p, "refused a request (HTTP 403)", "when it is checked again"});
  return v;
}
static HeadPause& pauseOf(ProviderState& ps, const std::string& prov) {
  return prov == "openai" ? ps.openaiPause : prov == "anthropic" ? ps.anthropicPause : ps.mistralPause;
}
static std::string label(const std::string& prov) {
  return prov == "openai" ? "OpenAI" : prov == "anthropic" ? "Anthropic" : "Mistral";
}
// The catalog line that starts with `prefix` ("" when absent).
static std::string lineOf(const std::string& t, const std::string& prefix) {
  size_t at = t.rfind("\n" + prefix);
  if (at == std::string::npos) return std::string();
  at++;
  return t.substr(at, t.find('\n', at) - at);
}
static std::vector<ConnectorInfo> lumiConnectors() {
  return {mk("notion", "mistral", "connector"), mk("web_search", "mistral", "builtin"),
          mk("image_generation", "mistral", "builtin"), mk("code_interpreter", "mistral", "builtin"),
          mk("gmail", "openai", "connector", "", "connector_gmail")};
}
static ProviderState allKeyed(const char* host) {
  ProviderState ps;
  ps.openaiKeyed = ps.anthropicKeyed = ps.mistralKeyed = true;
  ps.openaiVerified = ps.anthropicVerified = ps.mistralVerified = 1;
  ps.currentHost = host;
  return ps;
}
}  // namespace hfc

// CUM-821 (Lumi, 27 Oct): Anthropic and OpenAI were paused by the owner's monthly
// limits, yet the block said "available, VERIFIED" and offered "spawn on openai" and
// "spawn on anthropic". Every cause, on every provider: the row says PAUSED with the
// reason and when it lifts, never "available", and no line routes work to it.
static void test_cum821_every_pause_cause_renders_paused_and_drops_the_spawn_target() {
  int checked = 0;
  for (const auto& c : hfc::causes()) {
    for (const std::string prov : {"openai", "anthropic", "mistral"}) {
      const std::string host = prov == "mistral" ? "openai" : "mistral";
      ProviderState ps = hfc::allKeyed(host.c_str());
      hfc::pauseOf(ps, prov) = c.pause;
      const std::string t = catalogText(hfc::lumiConnectors(), ps);
      const std::string msg = prov + " / " + c.name;
      const std::string row = hfc::lineOf(t, "- " + prov + ":");
      const char* names = prov == "openai" ? "gmail"
                          : prov == "mistral" ? "notion, web_search, image_generation, code_interpreter"
                                              : "";
      const std::string want = "- " + prov + ": PAUSED. " + hfc::label(prov) + " " + c.why +
                               " and returns automatically " + c.until +
                               ". Nothing on it runs until then: no sub-agents" +
                               (*names ? std::string("; its connectors (") + names + ") wait until it returns."
                                       : std::string("."));
      TEST_ASSERT_EQUAL_STRING_MESSAGE(want.c_str(), row.c_str(), msg.c_str());
      TEST_ASSERT_TRUE_MESSAGE(t.find("- spawn on " + prov + ":") == std::string::npos, msg.c_str());
      const std::string web = hfc::lineOf(t, "PUBLIC WEB FACTS");
      TEST_ASSERT_TRUE_MESSAGE(web.find("spawn on " + prov) == std::string::npos, msg.c_str());
      const std::string howLong = hfc::lineOf(t, "HOW LONG A SUB MAY RUN");
      if (prov != "mistral")
        TEST_ASSERT_TRUE_MESSAGE(howLong.find("spawn on " + prov) == std::string::npos &&
                                     howLong.find("or " + prov) == std::string::npos,
                                 msg.c_str());
      else
        TEST_ASSERT_TRUE_MESSAGE(howLong.empty(), msg.c_str());   // no mistral sub to cap
      // The open providers keep their rows and spawn lines.
      for (const std::string other : {"openai", "anthropic", "mistral"}) {
        if (other == prov) continue;
        TEST_ASSERT_TRUE_MESSAGE(hfc::lineOf(t, "- " + other).find("available, VERIFIED") != std::string::npos,
                                 msg.c_str());
        TEST_ASSERT_TRUE_MESSAGE(t.find("- spawn on " + other + ":") != std::string::npos, msg.c_str());
      }
      // The same reason words as the per-turn line (HFM headPauseFact).
      const std::string fact = nimbus::orch::headPauseFact(hfc::label(prov), c.pause);
      const std::string tail = fact.substr(fact.find(", the chosen head,") + 18);
      TEST_ASSERT_TRUE_MESSAGE(row.find(tail) != std::string::npos, msg.c_str());
      checked++;
    }
  }
  TEST_ASSERT_EQUAL(21, checked);
  // Counter-test: nothing held off, nothing PAUSED.
  const std::string open = catalogText(hfc::lumiConnectors(), hfc::allKeyed("mistral"));
  TEST_ASSERT_TRUE(open.find("PAUSED") == std::string::npos);
  TEST_ASSERT_TRUE(open.find("- spawn on openai:") != std::string::npos);
  TEST_ASSERT_TRUE(open.find("- spawn on anthropic:") != std::string::npos);
}

// The Lumi state itself: Mistral head, OpenAI and Anthropic paused by their monthly
// limits. The only spawn target and web route left is mistral's web_search.
static void test_cum821_lumi_state_routes_web_and_long_work_only_to_mistral() {
  ProviderState ps = hfc::allKeyed("mistral");
  ps.openaiPause.causes = nimbus::orch::kPauseProviderLimit;
  ps.anthropicPause.causes = nimbus::orch::kPauseProviderLimit;
  const std::string t = catalogText(hfc::lumiConnectors(), ps);
  TEST_ASSERT_TRUE(t.find("openai: available") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("anthropic: available") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("- mistral (YOU are here): available, VERIFIED.") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("hosted web_search on sub-agents") == std::string::npos);   // openai's tools
  // A paused provider's connector is named (so the head never denies having it), with no caps.
  TEST_ASSERT_TRUE(t.find("its connectors (gmail) wait until it returns.") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("  - gmail:") == std::string::npos);
  TEST_ASSERT_EQUAL_STRING(
      "PUBLIC WEB FACTS (weather, travel and train status, news, prices, opening hours) come from "
      "a fresh web search, not memory or earlier answers: spawn on mistral with skill web_search and write \"use the web_search tool and "
      "name the source of each fact\" in the task. Name the sources in your reply. Connectors "
      "(Notion, Gmail, Calendar, Drive) hold only the owner's own data: use one only for that data, "
      "never for public facts.",
      hfc::lineOf(t, "PUBLIC WEB FACTS").c_str());
  TEST_ASSERT_TRUE(t.find("- spawn on mistral: web_search + hosted tools") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("spawn on openai") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("spawn on anthropic") == std::string::npos);
  // Long work has nowhere else to go: split it into waves.
  TEST_ASSERT_TRUE(hfc::lineOf(t, "HOW LONG A SUB MAY RUN").find("waves") != std::string::npos);
}

// A paused chosen head: its turns run elsewhere (the per-turn [THIS TURN RUNS ON] line
// names where), so the block never says "You are currently running on" it.
static void test_cum821_paused_chosen_head_is_not_you_are_here() {
  ProviderState ps = hfc::allKeyed("anthropic");
  ps.anthropicPause.causes = nimbus::orch::kPauseProviderLimit;
  ps.hostPause = ps.anthropicPause;   // the device fills both (Spawn rows, Chat head)
  const std::string t = catalogText(hfc::lumiConnectors(), ps);
  TEST_ASSERT_TRUE(t.find("You are currently running on anthropic") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("YOU are here") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("Your chosen head, anthropic, is PAUSED for your own turns: Anthropic is paused by the "
                          "owner's monthly limit and returns automatically when it lifts. Each turn runs on "
                          "another provider, named in the turn's [THIS TURN RUNS ON] line.") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("- anthropic (your chosen head): PAUSED. Anthropic is paused by the owner's "
                          "monthly limit and returns automatically when it lifts.") != std::string::npos);
  // A paused mistral head never gets the mistral-head EXCEPTION line either.
  ProviderState m = hfc::allKeyed("mistral");
  m.mistralHeadCarriesStudio = false;
  m.mistralPause.overBudget = true;
  m.hostPause.overBudget = true;
  const std::string tm = catalogText(hfc::lumiConnectors(), m);
  TEST_ASSERT_TRUE(tm.find("EXCEPTION: Mistral Studio connectors") == std::string::npos);
  TEST_ASSERT_TRUE(tm.find("- mistral (your chosen head): PAUSED.") != std::string::npos);
  // Counter-test: an open head is still "here".
  const std::string open = catalogText(hfc::lumiConnectors(), hfc::allKeyed("anthropic"));
  TEST_ASSERT_TRUE(open.find("You are currently running on anthropic.") != std::string::npos);
  TEST_ASSERT_TRUE(open.find("- anthropic (YOU are here): available, VERIFIED.") != std::string::npos);
}

// CUM-822: the web-facts line names web search on each OPEN provider that has it, and
// the head's own web.search when Tavily is keyed; with none, it says so.
static void test_cum822_web_facts_line_names_web_search_on_open_providers() {
  const std::string head = "PUBLIC WEB FACTS (weather, travel and train status, news, prices, "
                           "opening hours) come from a fresh web search, not memory or earlier answers: ";
  const std::string tail = ". Connectors (Notion, Gmail, Calendar, Drive) hold only the owner's own "
                           "data: use one only for that data, never for public facts.";
  const std::string mis =
      "spawn on mistral with skill web_search and write \"use the web_search tool and name the source of each fact\" "
      "in the task";
  const std::string named = ". Name the sources in your reply";
  {
    ProviderState ps = hfc::allKeyed("mistral");
    ps.webSearchTool = true;
    const std::string t = catalogText(hfc::lumiConnectors(), ps);
    TEST_ASSERT_EQUAL_STRING((head + "call web.search on your own turn and keep its sources; or " + mis +
                              "; or spawn on openai (hosted web_search) and ask for the source of each fact; or "
                              "spawn on anthropic (web search/fetch) and ask for the source of each fact" +
                              named + tail).c_str(),
                             hfc::lineOf(t, "PUBLIC WEB FACTS").c_str());
  }
  {
    // Mistral's web_search built-in turned off: mistral is not a web route, and its
    // spawn line no longer promises web_search.
    std::vector<ConnectorInfo> cs = {mk("notion", "mistral", "connector"),
                                     mk("web_search", "mistral", "builtin", "", "", false)};
    ProviderState ps = hfc::allKeyed("mistral");
    ps.openaiPause.causes = nimbus::orch::kPauseOwner;
    const std::string t = catalogText(cs, ps);
    TEST_ASSERT_EQUAL_STRING(
        (head + "spawn on anthropic (web search/fetch) and ask for the source of each fact" + named + tail).c_str(),
                             hfc::lineOf(t, "PUBLIC WEB FACTS").c_str());
    TEST_ASSERT_TRUE(t.find("- spawn on mistral: hosted tools (its web_search is off)") != std::string::npos);
  }
  {
    // Every provider held off (the overall ceiling): no route, said plainly.
    ProviderState ps = hfc::allKeyed("mistral");
    for (nimbus::orch::HeadPause* p : {&ps.openaiPause, &ps.anthropicPause, &ps.mistralPause})
      p->causes = nimbus::orch::kPauseSpendCeiling;
    const std::string t = catalogText(hfc::lumiConnectors(), ps);
    TEST_ASSERT_EQUAL_STRING((head + "none is available right now, so say so plainly" + tail).c_str(),
                             hfc::lineOf(t, "PUBLIC WEB FACTS").c_str());
    TEST_ASSERT_TRUE(t.find("- spawn on") == std::string::npos);
  }
  {
    // Tavily alone (no provider keyed) is still a route.
    ProviderState ps;
    ps.webSearchTool = true;
    const std::string t = catalogText({}, ps);
    TEST_ASSERT_EQUAL_STRING((head + "call web.search on your own turn and keep its sources" + named + tail).c_str(),
                             hfc::lineOf(t, "PUBLIC WEB FACTS").c_str());
  }
}

// CUM-822, the class: no connector row note (every auth x workspace x probe x provider x
// kind state) and no connector capability blurb claims priority over web search for
// public facts. "always try it first" was read as "Notion first for anything". A new
// note that says "always", "first" or "prefer" must fail here.
static void test_cum822_no_connector_note_claims_priority_over_web_search() {
  const char* banned[] = {"always", "try it first", "use it first", " first ", "prefer",
                          "for anything", "any task", "instead of web"};
  const W states[] = {W::NotApplicable, W::Unprobed, W::NotListed, W::ListedNotSignedIn, W::ListedSignedIn};
  int checked = 0;
  for (const char* prov : {"mistral", "openai", "anthropic"})
    for (const char* kind : {"connector", "builtin", "mcp"})
      for (int auth = 0; auth <= 2; auth++)
        for (W w : states)
          for (int pending = 0; pending < 2; pending++) {
            ConnectorInfo c = mk("notion", prov, kind, std::strcmp(kind, "mcp") ? "" : "https://mcp.notion.com");
            c.auth = auth;
            c.workspace = w;
            ProviderState ps = hfc::allKeyed("anthropic");
            ps.mistralProbePending = pending != 0;
            const std::string row = hfc::lineOf(catalogText({c}, ps), std::string("- ") + prov);
            const size_t at = row.find("Enabled connectors: ");
            TEST_ASSERT_TRUE(at != std::string::npos);
            std::string note = row.substr(at);
            for (char& ch : note) ch = (char)std::tolower((unsigned char)ch);
            for (const char* b : banned) {
              char msg[160];
              std::snprintf(msg, sizeof msg, "%s/%s auth=%d ws=%d pending=%d says '%s': %s", prov, kind, auth,
                            (int)w, pending, b, note.c_str());
              TEST_ASSERT_TRUE_MESSAGE(note.find(b) == std::string::npos, msg);
            }
            // A note that tells the model to call a connector scopes it to the owner's data.
            if (note.find("call it") != std::string::npos)
              TEST_ASSERT_TRUE_MESSAGE(note.find("owner's notion data only") != std::string::npos, note.c_str());
            checked++;
          }
  TEST_ASSERT_EQUAL(270, checked);
  int kn = 0;
  const nimbus::orch::KnownConnector* kk = knownConnectors(kn);
  for (int i = 0; i < kn; i++) {
    std::string caps = std::string(kk[i].caps) + " " + kk[i].oneLine;
    for (char& ch : caps) ch = (char)std::tolower((unsigned char)ch);
    for (const char* b : {"always", "try it first", "use it first", "prefer", "for anything", "instead of web"})
      TEST_ASSERT_TRUE_MESSAGE(caps.find(b) == std::string::npos, kk[i].id);
  }
}

// Review of 4e9cf28f (HIGH): with OpenAI paused, the PDF line still sent work to an openai
// sub's code_interpreter and file-skill spawns were routed there. A held-off sandbox is no
// route: the next open one, else the device writer ("devicepaused"), else an honest
// "not possible right now" naming the pause and when it lifts. The CODE SANDBOX line and
// the coding line name only open providers.
static void test_pdf_route_skips_a_paused_provider() {
  std::vector<ConnectorInfo> cs = {mk("code_interpreter", "openai", "builtin"),
                                   mk("code_interpreter", "mistral", "builtin")};
  ProviderState ps = hfc::allKeyed("mistral");
  ps.fileStoreReady = true;
  ps.openaiPause.causes = nimbus::orch::kPauseProviderLimit;
  nimbus::orch::PdfRoute r = pdfRoute(cs, ps);
  TEST_ASSERT_EQUAL_STRING("anthropic", r.slug);
  TEST_ASSERT_EQUAL_STRING("anthropic", nimbus::orch::pdfRouteProvider(r));
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("TO DELIVER A PDF (or other generated document): POSSIBLE on this device through an "
                          "anthropic sub's sandbox") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("openai sub's code_interpreter") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("CODE SANDBOX: available on mistral sub-agents") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("For CODING tasks: an anthropic sub has a real sandbox") != std::string::npos);
  // Anthropic paused too: the device writer when registered, else none, saying why and until when.
  ps.anthropicPause.overBudget = true;
  ps.pdfWriter = true;
  r = pdfRoute(cs, ps);
  TEST_ASSERT_EQUAL_STRING("devicepaused", r.slug);
  TEST_ASSERT_EQUAL_STRING("", nimbus::orch::pdfRouteProvider(r));
  t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("POSSIBLE on this device with its own PDF writer") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("For CODING tasks: openai/mistral subs run Python") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("An anthropic sub always has its own sandbox") == std::string::npos);
  ps.pdfWriter = false;
  r = pdfRoute(cs, ps);
  TEST_ASSERT_EQUAL_STRING("paused", r.slug);
  TEST_ASSERT_EQUAL_STRING("OpenAI is paused by the owner's monthly limit and returns automatically when it lifts",
                           r.blocker.c_str());
  t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("TO DELIVER A PDF: not possible right now - OpenAI is paused by the owner's monthly "
                          "limit and returns automatically when it lifts. Offer markdown") != std::string::npos);
  // Counter-test: nothing paused, the openai route as before.
  ProviderState open = hfc::allKeyed("mistral");
  open.fileStoreReady = true;
  TEST_ASSERT_EQUAL_STRING("openai", pdfRoute(cs, open).slug);
}

// Check of c962b5d0: where the head runs reads its Chat seam. A Chat-only 403 on the head
// (its head model refused) moves every turn elsewhere, while its sub-agents still run: the
// intro says the head is paused for your own turns, its row and spawn line stay.
static void test_head_location_reads_the_chat_seam() {
  ProviderState ps = hfc::allKeyed("openai");
  ps.hostPause.park = nimbus::orch::ParkKind::Auth;
  ps.hostPause.parkStatus = 403;
  const std::string t = catalogText(hfc::lumiConnectors(), ps);
  TEST_ASSERT_TRUE(t.find("You are currently running on openai") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("Your chosen head, openai, is PAUSED for your own turns: OpenAI refused a request (HTTP "
                          "403) and returns automatically when it is checked again.") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("- openai (your chosen head): available, VERIFIED.") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("- spawn on openai:") != std::string::npos);
  // Counter-test: an open head is "here".
  TEST_ASSERT_TRUE(catalogText(hfc::lumiConnectors(), hfc::allKeyed("openai")).find("- openai (YOU are here)") !=
                   std::string::npos);
}

// Check of c962b5d0: with Code sandbox on and its providers paused, the line says so (never
// "turn on Code sandbox"); GitHub's clone/build/run work goes to an anthropic sandbox only
// while Anthropic is open.
static void test_sandbox_and_github_lines_follow_paused_providers() {
  std::vector<ConnectorInfo> cs = {mk("code_interpreter", "openai", "builtin"),
                                   mk("code_interpreter", "mistral", "builtin"),
                                   mk("github", "openai", "mcp", "https://api.githubcopilot.com/mcp/")};
  ProviderState ps = hfc::allKeyed("anthropic");
  ps.openaiPause.causes = nimbus::orch::kPauseProviderLimit;
  ps.mistralPause.causes = nimbus::orch::kPauseProviderLimit;
  std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("CODE SANDBOX: on, but the providers that run it are paused now (see their rows). An "
                          "anthropic sub always has its own sandbox.") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("turns on Code sandbox") == std::string::npos);
  ps.anthropicPause.causes = nimbus::orch::kPauseProviderLimit;
  ps.openaiPause = nimbus::orch::HeadPause();   // github rides openai: its caps line shows
  t = catalogText(cs, ps);
  // Check of abe4c6a8: OpenAI open with its code_interpreter (Lumi's state without Anthropic):
  // the line names that sub, never "no open provider can run code".
  TEST_ASSERT_TRUE(t.find("It cannot CLONE, BUILD, or RUN code - an openai/mistral code_interpreter sub runs Python "
                          "(see CODE SANDBOX) but cannot clone or build a repo.") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("CODE SANDBOX: available on openai sub-agents") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("spawn an anthropic sandbox sub") == std::string::npos);
  TEST_ASSERT_TRUE(t.find("no open provider can run code now") == std::string::npos);
  // No code_interpreter anywhere and Anthropic paused: nothing runs code.
  const std::vector<ConnectorInfo> gh = {mk("github", "openai", "mcp", "https://api.githubcopilot.com/mcp/")};
  TEST_ASSERT_TRUE(catalogText(gh, ps).find("It cannot CLONE, BUILD, or RUN code - and no open provider can run code "
                                            "now (see the rows).") != std::string::npos);
  ps.anthropicPause = nimbus::orch::HeadPause();
  t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("It cannot CLONE, BUILD, or RUN code - for that, spawn an anthropic sandbox sub.") !=
                   std::string::npos);
  // The switch really off: the "turn it on" wording.
  ProviderState off = hfc::allKeyed("anthropic");
  TEST_ASSERT_TRUE(catalogText({mk("github", "openai", "mcp", "https://api.githubcopilot.com/mcp/")}, off)
                       .find("CODE SANDBOX: the hosted code_interpreter is off. The owner turns on Code sandbox") !=
                   std::string::npos);
}

// ---- lane CONN: a head model that refuses connectors is never promised them ----

// mistral-large-4-0 refuses Mistral's built-in connectors (HTTP 400, code 3004,
// recorded 31 Oct; the wire drops them after one rebuilt retry). The catalog and
// the Capabilities scope must therefore say SubsessionsOnly for EVERY Mistral
// connector on such a head, never "callable on YOUR OWN turns": the head cannot
// run them, so promising them invites a guessed answer (CUM-536's class).
static void test_model_refuses_builtin_connectors_family() {
  TEST_ASSERT_TRUE(nimbus::orch::modelRefusesBuiltinConnectors("mistral-large-4-0"));
  TEST_ASSERT_TRUE(nimbus::orch::modelRefusesBuiltinConnectors("mistral-large-4-1"));
  TEST_ASSERT_FALSE(nimbus::orch::modelRefusesBuiltinConnectors("mistral-medium-latest"));
  TEST_ASSERT_FALSE(nimbus::orch::modelRefusesBuiltinConnectors("mistral-small-latest"));
  TEST_ASSERT_FALSE(nimbus::orch::modelRefusesBuiltinConnectors("magistral-medium-latest"));
  TEST_ASSERT_FALSE(nimbus::orch::modelRefusesBuiltinConnectors("glm-5.3"));
  TEST_ASSERT_FALSE(nimbus::orch::modelRefusesBuiltinConnectors("claude-sonnet-5"));
  TEST_ASSERT_FALSE(nimbus::orch::modelRefusesBuiltinConnectors(""));
}

// A workspace answer that lists exactly `id` (via the shared CUM-537 helper shape).
static MistralWorkspace wsListingOne(const char* id) {
  MistralWorkspace ws;
  ws.probed = true;
  ws.listed = std::string("\n") + id + "\n";
  return ws;
}

static void test_refusing_head_makes_mistral_connectors_sub_only() {
  std::vector<ConnectorInfo> cs = {studio("gcal"), mk("web_search", "mistral", "builtin")};
  nimbus::orch::applyConnectorAuth(cs, wsListingOne("google_calendar"));
  ProviderState ps;
  ps.mistralKeyed = true;
  ps.currentHost = "mistral";
  ps.headModel = "mistral-large-4-0";
  TEST_ASSERT_EQUAL(1, cs[0].auth);   // listed: usable, so the scope below is about the HEAD MODEL
  TEST_ASSERT_EQUAL((int)CapScope::SubsessionsOnly, (int)connectorScope(cs[0], ps));
  TEST_ASSERT_EQUAL((int)CapScope::SubsessionsOnly, (int)connectorScope(cs[1], ps));
  const std::string t = catalogText(cs, ps);
  TEST_ASSERT_TRUE(t.find("Connectors on mistral are callable on YOUR OWN turns") ==
                   std::string::npos);
  TEST_ASSERT_TRUE(t.find("refuses Mistral's built-in connectors") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("run ONLY on a sub-agent you spawn on mistral") != std::string::npos);
  // Control: a head model that accepts them keeps the direct promise.
  ps.headModel = "mistral-medium-latest";
  TEST_ASSERT_EQUAL((int)CapScope::OrchestratorDirect, (int)connectorScope(cs[0], ps));
  TEST_ASSERT_EQUAL((int)CapScope::OrchestratorDirect, (int)connectorScope(cs[1], ps));
  TEST_ASSERT_TRUE(catalogText(cs, ps).find(
                       "Connectors on mistral are callable on YOUR OWN turns") != std::string::npos);
  // An unknown head model ("" - an older build) keeps the historical claim: the
  // wire layer still guards the real request (one retry without the connectors).
  ps.headModel.clear();
  TEST_ASSERT_EQUAL((int)CapScope::OrchestratorDirect, (int)connectorScope(cs[0], ps));
}

// The class rule, not the instance: EVERY known catalog connector that can run on
// mistral is sub-only on a refusing mistral head, whatever its kind.
static void test_refusing_head_sub_only_for_every_mistral_connector() {
  int n = 0;
  const nimbus::orch::KnownConnector* k = knownConnectors(n);
  ProviderState ps;
  ps.mistralKeyed = true;
  ps.currentHost = "mistral";
  ps.headModel = "mistral-large-4-0";
  int checked = 0;
  for (int i = 0; i < n; i++) {
    if (std::string(k[i].providers).find("mistral") == std::string::npos) continue;
    ConnectorInfo c = mk(k[i].id, "mistral", k[i].kind);
    c.auth = 1;   // usable: the scope below is about the head model alone
    TEST_ASSERT_EQUAL_MESSAGE((int)CapScope::SubsessionsOnly, (int)connectorScope(c, ps), k[i].id);
    checked++;
  }
  TEST_ASSERT_TRUE(checked >= 6);   // gmail, gcal, gdrive, notion, github, slack, linear, builtins
}

// A Mistral client's Gmail is authorized in Mistral's console, then enabled on
// the device with Mistral as the provider (the owner's ask). The catalog's
// not-configured guidance must name the console FIRST for Mistral-reachable
// connectors, and must not promise it with no Mistral key.
static void test_catalog_mistral_client_setup_names_console_first() {
  ProviderState ps;
  ps.mistralKeyed = true;
  ps.currentHost = "mistral";
  ps.headModel = "mistral-large-4-0";
  const std::string t = catalogText({}, ps);
  TEST_ASSERT_TRUE(t.find("Not configured") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("gmail") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("Mistral's console") != std::string::npos);
  TEST_ASSERT_TRUE(t.find("then enables it on the device web page") != std::string::npos);
  ProviderState off = ps;
  off.mistralKeyed = false;   // no Mistral key: the console line would be a false promise
  TEST_ASSERT_TRUE(catalogText({}, off).find("Mistral's console") == std::string::npos);
}

// E2-Z32 (ruling 136 item 1): the not-set-up rule engine 1's catalog uses, shared with engine 2: catalog connectors a
// keyed provider could run, minus the ones the owner has and keeps on; one he turned off is Off.
static void test_e2z32_connector_setups_list_what_a_keyed_provider_could_run() {
  nimbus::orch::ProviderState ps;
  ps.anthropicKeyed = true;
  std::vector<nimbus::orch::ConnectorInfo> cs(2);
  cs[0].name = "github";
  cs[0].enabled = true;
  cs[1].name = "notion";
  cs[1].enabled = false;
  std::vector<std::string> notAdded, off;
  for (const auto& s : nimbus::orch::connectorSetups(cs, ps))
    (s.state == nimbus::orch::ConnectorSetup::Off ? off : notAdded).push_back(s.id);
  TEST_ASSERT_TRUE(std::find(notAdded.begin(), notAdded.end(), "linear") != notAdded.end());
  TEST_ASSERT_TRUE(std::find(notAdded.begin(), notAdded.end(), "github") == notAdded.end());   // set up and on
  TEST_ASSERT_TRUE(std::find(notAdded.begin(), notAdded.end(), "gmail") == notAdded.end());    // no keyed provider
  TEST_ASSERT_EQUAL(1, (int)off.size());
  TEST_ASSERT_EQUAL_STRING("notion", off[0].c_str());
  ps.openaiKeyed = true;
  bool gmail = false;
  for (const auto& s : nimbus::orch::connectorSetups(cs, ps)) gmail = gmail || s.id == "gmail";
  TEST_ASSERT_TRUE(gmail);
}

// Lane E2-ASK2 (design E2-ASK1 section 4, Y2): OpenAI and Anthropic run a server's tools themselves, past the owner's yes. They
// get the names of those that read and no other; with none of them, or while the device does not hold the list, no server at all.
void test_a_provider_gets_only_the_reading_tools_of_a_server() {
  using Tools = ConnectorInfo::Tools;
  const struct {
    const char* what;
    Tools tools;
    std::vector<std::string> readers;
    const char *openai, *toolset, *helper;   // "" = it is not in the request
  } cases[] = {
      {"two read", Tools::Held, {"find", "open"}, R"(["find","open"])",
       R"({"enabled":false}{"find":{"enabled":true},"open":{"enabled":true}})",
       R"({"enabled":false,"permission_policy":{"type":"always_allow"}}[{"name":"find","enabled":true,"permission_policy":{"type":"always_allow"}},)"
       R"({"name":"open","enabled":true,"permission_policy":{"type":"always_allow"}}])"},
      {"all of them change something", Tools::Held, {}, "", "", ""},
      {"its list was not read yet", Tools::NotHeld, {}, "", "", ""},
      {"nobody reads lists here", Tools::NotAsked, {}, "null", "nullnull", R"({"permission_policy":{"type":"always_allow"}}null)"},
  };
  for (const auto& c : cases) {
    ConnectorInfo s;
    s.name = s.type = "mail", s.kind = "mcp", s.url = "https://mail.example.test/mcp", s.enabled = true;
    s.tools = c.tools, s.readers = c.readers;
    JsonDocument oa, an;
    s.prov = "openai";
    attachOpenAIWire(oa, {s}, nullptr);
    std::string got;
    if (oa["tools"].size()) serializeJson(oa["tools"][0]["allowed_tools"], got);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.openai, got.c_str(), c.what);
    s.prov = "anthropic";
    for (const bool helper : {false, true}) {
      an.clear();
      attachAnthropicWire(an, {s}, nullptr);
      got.clear();
      if (an["mcp_servers"].size()) {
        JsonDocument set;
        nimbus::orch::anthropicToolset(an["mcp_servers"][0], set.to<JsonObject>(), helper);
        std::string part;
        serializeJson(set["default_config"], got);
        serializeJson(set["configs"], part);
        got += part, part.clear();
        serializeJson(an["mcp_servers"][0], part);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(R"({"type":"url","url":"https://mail.example.test/mcp","name":"mail"})", part.c_str(), c.what);
        TEST_ASSERT_EQUAL_STRING("mail", set["mcp_server_name"] | "");
      }
      TEST_ASSERT_EQUAL_STRING_MESSAGE(helper ? c.helper : c.toolset, got.c_str(), c.what);
    }
  }
}

// A card's save. The same address keeps everything that is not in the patch; another one is another service: no answer of the
// owner's, no pasted token and no sign-in of the one before stays with it, whatever the patch brings along unseen.
void test_another_address_is_another_service() {
  const char* const was = R"([{"name":"other","url":"https://o.example/mcp","tok":"O","appr":1},)"
                          R"({"name":"notes","kind":"mcp","url":"https://a.example/mcp","dev":1,"en":1,"appr":1,"free":["x"],"own":1,"tok":"T","oauth":{"rtok":"R"}}])";
  const struct {
    const char *what, *patch, *is;   // the entry then, without its name, kind and dev
  } cases[] = {
      {"switched off", R"({"name":"notes","en":0})", R"({"url":"https://a.example/mcp","en":0,"appr":1,"free":["x"],"own":1,"tok":"T","oauth":{"rtok":"R"}})"},
      {"the same address", R"({"name":"notes","url":"https://a.example/mcp","tok":""})",
       R"({"url":"https://a.example/mcp","en":1,"appr":1,"free":["x"],"own":1,"tok":"T","oauth":{"rtok":"R"}})"},
      {"another token", R"({"name":"notes","url":"https://a.example/mcp","tok":"N"})",
       R"({"url":"https://a.example/mcp","en":1,"appr":1,"free":["x"],"own":1,"tok":"N","oauth":{"rtok":"R"}})"},
      {"another address", R"({"name":"notes","url":"https://b.example/mcp"})", R"({"url":"https://b.example/mcp","en":1})"},
      {"another address, blank secrets", R"({"name":"notes","url":"https://b.example/mcp","tok":"","oauth":null})", R"({"url":"https://b.example/mcp","en":1})"},
      {"another address and its token", R"({"name":"notes","url":"https://b.example/mcp","tok":"N"})", R"({"url":"https://b.example/mcp","en":1,"tok":"N"})"},
      {"another address with the answers of the old one", R"({"name":"notes","url":"https://a.example/mcp2","appr":1,"free":["x"],"own":1})",
       R"({"url":"https://a.example/mcp2","en":1})"},
      {"no address any more", R"({"name":"notes","url":""})", R"({"url":"","en":1})"},
  };
  for (const auto& c : cases) {
    JsonDocument list, patch, want;
    (void)deserializeJson(list, was);
    (void)deserializeJson(patch, c.patch);
    (void)deserializeJson(want, c.is);
    nimbus::orch::patchConnector(list.as<JsonArray>(), patch.as<ArduinoJson::JsonObjectConst>());
    TEST_ASSERT_EQUAL_MESSAGE(2, list.size(), c.what);
    JsonObject e = list[1];
    for (const char* k : {"name", "kind", "dev"}) e.remove(k);
    std::string got;
    serializeJson(e, got);
    TEST_ASSERT_TRUE_MESSAGE(want.as<ArduinoJson::JsonVariantConst>() == e, (std::string(c.what) + ": " + got).c_str());
    got.clear();
    serializeJson(list[0], got);
    TEST_ASSERT_EQUAL_STRING(R"({"name":"other","url":"https://o.example/mcp","tok":"O","appr":1})", got.c_str());
  }
  JsonDocument list, patch;   // a new one stands as it was written
  (void)deserializeJson(patch, R"({"name":"new","url":"https://n.example/mcp","appr":1,"tok":"N"})");
  nimbus::orch::patchConnector(list.to<JsonArray>(), patch.as<ArduinoJson::JsonObjectConst>());
  TEST_ASSERT_TRUE(list.size() == 1 && list[0] == patch);
}

// A short-lived token is the one connector's at the one address, for its time.
void test_a_short_token_is_for_one_address() {
  nimbus::orch::TokenCache t;
  const char *a = "https://a.example/mcp", *b = "https://b.example/mcp";
  TEST_ASSERT_EQUAL_STRING("", t.get("notes", a, 0).c_str());
  t.put("notes", a, "A", 3600, 1000);
  TEST_ASSERT_EQUAL_STRING("A", t.get("notes", a, 2000).c_str());
  TEST_ASSERT_EQUAL_STRING("", t.get("notes", b, 2000).c_str());
  TEST_ASSERT_EQUAL_STRING("", t.get("mail", a, 2000).c_str());
  TEST_ASSERT_EQUAL_STRING("A", t.get("notes", a, 1000 + 3540000 - 1).c_str());
  TEST_ASSERT_EQUAL_STRING("", t.get("notes", a, 1000 + 3540000).c_str());   // a minute before its end
  t.put("notes", b, "B", 30, 2000);   // it takes its place: one a name
  TEST_ASSERT_TRUE(t.get("notes", a, 2001).empty() && t.get("notes", b, 2001) == "B" && t.get("notes", b, 2000 + 60000).empty());
  // Five share four places: the one that ends first goes. Also where the clock runs over.
  for (const uint32_t from : {5000u, 0xFFFFFFFFu - 1000u}) {
    nimbus::orch::TokenCache four;
    for (int i = 0; i < 4; ++i) four.put("c" + std::to_string(i), a, "t" + std::to_string(i), i == 2 ? 600 : 3600, from);
    four.put("c4", a, "t4", 3600, from);
    for (int i = 0; i < 5; ++i)
      TEST_ASSERT_EQUAL_STRING((i == 2 ? std::string() : "t" + std::to_string(i)).c_str(), four.get("c" + std::to_string(i), a, from + 2000).c_str());
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_another_address_is_another_service);
  RUN_TEST(test_a_short_token_is_for_one_address);
  RUN_TEST(test_mistral_connector_id_shared_map);
  RUN_TEST(test_workspace_listed_is_usable_even_when_not_signed_in);
  RUN_TEST(test_workspace_keeps_every_listed_item);
  RUN_TEST(test_workspace_unlisted_or_inactive_is_refused);
  RUN_TEST(test_workspace_unprobed_is_fail_closed);
  RUN_TEST(test_workspace_bad_body_is_no_signal);
  RUN_TEST(test_workspace_probe_is_full_replace);
  RUN_TEST(test_workspace_matches_uuid_and_rejects_newline_ids);
  RUN_TEST(test_workspace_signed_in_never_gates_class);
  RUN_TEST(test_catalog_hint_when_listed_but_not_signed_in);
  RUN_TEST(test_workspace_parses_any_depth_and_ignores_nested_names);
  RUN_TEST(test_workspace_scanner_structure);
  RUN_TEST(test_workspace_item_cap);
  RUN_TEST(test_resolve_head_host_matches_the_engine_rule);
  RUN_TEST(test_resolve_head_host_never_picks_a_keyless_host_when_one_is_keyed);
  RUN_TEST(test_studio_connectors_sub_only_when_the_head_cannot_carry_them);
  RUN_TEST(test_connector_auth_rule_table);
  RUN_TEST(test_who_answers_never_changes_by_itself);
  RUN_TEST(test_connector_patches);
  RUN_TEST(test_wants_probe_only_for_enabled_studio_connectors);
  RUN_TEST(test_parse_connectors_reads_past_eight);
  RUN_TEST(test_parse_connectors_caps_and_reports_drop);
  RUN_TEST(test_parse_connectors_skips_nameless_but_counts_it);
  RUN_TEST(test_parse_connectors_defaults_and_flags);
  RUN_TEST(test_parse_connectors_malformed_and_empty);
  RUN_TEST(test_a_mark_is_read_one_way);
  RUN_TEST(test_the_page_is_told_what_was_read);
  RUN_TEST(test_catalog_full_golden);
  RUN_TEST(test_mistral_60s_cap_is_disclosed_and_routes_elsewhere);
  RUN_TEST(test_pdf_recipe_is_stated_and_routed_to_openai);
  RUN_TEST(test_pdf_recipe_requires_an_openai_reachable_code_interpreter);
  RUN_TEST(test_openai_first_party_connector_id);
  RUN_TEST(test_openai_first_party_without_bearer_is_skipped);
  RUN_TEST(test_mistral_ids_map_to_the_mistral_namespace);
  RUN_TEST(test_mistral_document_library_bare_is_skipped);
  RUN_TEST(test_openai_remote_mcp_with_bearer);
  RUN_TEST(test_openai_prov_filtering);
  RUN_TEST(test_cum255_device_dialed_lan_not_forwarded_to_head);
  RUN_TEST(test_cum255_connector_kind_empty_cid_lan_blocked);
  RUN_TEST(test_url_routable_predicate);
  RUN_TEST(test_prov_routing_table_is_fail_closed);
  RUN_TEST(test_connector_config_error);
  RUN_TEST(test_a_name_stands_once_in_a_list);
  RUN_TEST(test_the_second_of_one_name_goes_without_a_token);
  RUN_TEST(test_mistral_builtin_and_studio_connector);
  RUN_TEST(test_anthropic_mcp_servers_with_token);
  RUN_TEST(test_anthropic_no_tools_key_polluted);
  RUN_TEST(test_catalog_marks_current_provider);
  RUN_TEST(test_catalog_no_connectors);
  RUN_TEST(test_catalog_never_names_files_send);
  RUN_TEST(test_catalog_mistral_studio_points_at_studio_not_device);
  RUN_TEST(test_known_catalog_json_shape);
  RUN_TEST(test_catalog_addresses);
  RUN_TEST(test_catalog_surfaces_connector_caps);
  RUN_TEST(test_github_caps_state_repo_creation);
  RUN_TEST(test_catalog_names_unconfigured_connectors);
  RUN_TEST(test_catalog_marks_verified_state);
  RUN_TEST(test_catalog_validation_off_makes_no_claim);
  RUN_TEST(test_openai_code_interpreter_builtin_attaches);
  RUN_TEST(test_code_sandbox_availability_key_gated);
  RUN_TEST(test_catalog_marks_connector_auth_problems);
  RUN_TEST(test_catalog_custom_mcp_gets_a_line);
  RUN_TEST(test_subagent_capabilities_block_is_generated);
  RUN_TEST(test_capscope_slugs_are_frozen);
  RUN_TEST(test_capscope_on_host_is_orchestrator_direct);
  RUN_TEST(test_capscope_off_host_is_subsessions_only);
  RUN_TEST(test_capscope_unkeyed_provider_is_unavailable);
  RUN_TEST(test_capscope_disabled_is_unavailable);
  RUN_TEST(test_capscope_auth_failed_is_unavailable);
  RUN_TEST(test_capscope_any_provider_rides_the_host);
  RUN_TEST(test_cumulo_route_advertises_builtins_only_openai);
  RUN_TEST(test_cumulo_route_advertises_builtins_only_mistral);
  RUN_TEST(test_cumulo_route_anthropic_drops_private_mcp);
  RUN_TEST(test_cum538_connector_provider_for_name);
  RUN_TEST(test_cum514_catalog_names_real_web_location);
  RUN_TEST(test_cum514_no_stale_web_location_in_sources);
  RUN_TEST(test_cum536_connector_asked_for);
  RUN_TEST(test_cum536_not_called_note_and_builtins);
  RUN_TEST(test_cum536_word_names_need_an_owner_data_phrase);
  RUN_TEST(test_cum536_every_catalog_connector_is_classified);
  RUN_TEST(test_cum536_one_rule_for_every_gate_string);
  RUN_TEST(test_cum536_from_slack_reads_on);
  RUN_TEST(test_cum536_custom_ids_resolve_through_the_device_list);
  RUN_TEST(test_cum537_save_queues_probe_only_when_stale);
  RUN_TEST(test_cum537_card_state_never_says_connect_while_unchecked);
  RUN_TEST(test_cum537_catalog_row_says_check_is_running);
  RUN_TEST(test_honesty_wire_matches_catalog_for_every_state);
  RUN_TEST(test_honesty_workspace_dump_round_trip);
  RUN_TEST(test_a_refused_token_shows_as_refused);
  RUN_TEST(test_the_apps_over_mistral_promise_reading_only);
  RUN_TEST(test_honesty_known_catalog_carries_the_mistral_id);
  RUN_TEST(test_honesty_mistral_tool_count);
  RUN_TEST(test_apply_code_sandbox_is_the_only_control);
  RUN_TEST(test_a_provider_gets_only_the_reading_tools_of_a_server);
  RUN_TEST(test_lumi_config_attaches_openai_sandbox);
  RUN_TEST(test_pdf_and_sandbox_lines_grid);
  RUN_TEST(test_pdf_route_provider_and_slugs);
  RUN_TEST(test_code_interpreter_is_never_a_card_to_add);
  RUN_TEST(test_empty_url_mcp_entries_are_rejected);
  RUN_TEST(test_cum821_every_pause_cause_renders_paused_and_drops_the_spawn_target);
  RUN_TEST(test_cum821_lumi_state_routes_web_and_long_work_only_to_mistral);
  RUN_TEST(test_cum821_paused_chosen_head_is_not_you_are_here);
  RUN_TEST(test_cum822_web_facts_line_names_web_search_on_open_providers);
  RUN_TEST(test_cum822_no_connector_note_claims_priority_over_web_search);
  RUN_TEST(test_pdf_route_skips_a_paused_provider);
  RUN_TEST(test_head_location_reads_the_chat_seam);
  RUN_TEST(test_sandbox_and_github_lines_follow_paused_providers);
  RUN_TEST(test_model_refuses_builtin_connectors_family);
  RUN_TEST(test_refusing_head_makes_mistral_connectors_sub_only);
  RUN_TEST(test_refusing_head_sub_only_for_every_mistral_connector);
  RUN_TEST(test_catalog_mistral_client_setup_names_console_first);
  RUN_TEST(test_e2z32_connector_setups_list_what_a_keyed_provider_could_run);
  return UNITY_END();
}
