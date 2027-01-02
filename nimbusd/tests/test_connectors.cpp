// test_connectors - offline (T1) proof of the hosted connector registry
// (CUM-424) and the router route resolution the cumulo head now shares with the
// device (CUM-425). Covers the CLASS rules the device contract encodes: secrets
// are write-only (never echoed, preserved on a blank patch), the save path
// validates and caps, a write survives a reload (0600 file, atomic rename), the
// attach builders receive the parsed set and produce the provider wire shapes,
// and a zai/<model> selector resolves to the zai router path. No sockets, no
// engine, no keys.
#include <sys/stat.h>

#include <fstream>
#include <string>
#include <vector>

#include "connectors_store.h"
#include "nimbus/orch/connectors_wire.h"
#include "nimbus/orch/router_route.h"
#include "test_util.h"

using namespace nimbusd;

static bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

static std::string sanitized(const ConnectorsStore& s) {
  JsonDocument d;
  s.sanitizedConfigured(d.to<JsonArray>());
  std::string out;
  serializeJson(d, out);
  return out;
}

static void checkStoreOps(ndtest::Ctx& c) {
  const std::string dir = ndtest::scratchDir("conns");
  fsutil::mkdirs(dir);
  ConnectorsStore s;
  s.setPath(dir + "/connectors.json");

  // Upsert with a secret; the GET view masks it to hasTok and never echoes it.
  c.eq(s.patchUpsert(R"({"name":"github","type":"github","prov":"openai","kind":"mcp","url":"https://api.githubcopilot.com/mcp/","tok":"ghp_secret123","en":1})"),
       "", "patch upsert of a valid mcp entry saves");
  const std::string view = sanitized(s);
  c.ok(has(view, "\"hasTok\":true"), "GET view carries hasTok=true");
  c.ok(!has(view, "ghp_secret123"), "GET view NEVER contains the token");
  c.ok(has(view, "\"name\":\"github\"") && has(view, "\"en\":1"), "GET view carries the entry fields");

  // A blank tok in a card edit preserves the stored secret (device rule).
  c.eq(s.patchUpsert(R"({"name":"github","prov":"openai","kind":"mcp","url":"https://api.githubcopilot.com/mcp/","tok":"","en":0})"),
       "", "patch with blank tok saves");
  c.eq(s.bearerForName("github"), "ghp_secret123", "blank-tok patch preserved the stored secret");
  c.ok(has(sanitized(s), "\"en\":0"), "the non-secret field DID update");

  // A private URL is rejected at save time with the owner-facing message class.
  const std::string err =
      s.patchUpsert(R"({"name":"lan","prov":"openai","kind":"mcp","url":"http://192.168.1.5/mcp","en":1})");
  c.ok(!err.empty(), "a private MCP URL is refused at save time");
  c.ok(!has(s.blob(), "192.168.1.5"), "the refused entry was not stored");

  // del removes by name; deleting a missing name is a no-op success.
  c.eq(s.removeByName("nope"), "", "deleting a missing name is a no-op success");
  c.eq(s.removeByName("github"), "", "delete by name succeeds");
  c.eq(sanitized(s), "[]", "the set is empty after delete");

  // blob replace: cap + shape errors use the device's exact strings.
  c.eq(s.replaceBlob("{\"not\":\"array\"}"), "blob must be a JSON array (<=3500B)",
       "a non-array blob is refused with the device error string");
  c.eq(s.replaceBlob(std::string(3600, ' ')), "blob must be a JSON array (<=3500B)",
       "an oversize blob is refused");
  c.eq(s.replaceBlob(R"([{"name":"ws","prov":"mistral","kind":"builtin","type":"web_search","en":1}])"),
       "", "a valid blob replace saves");

  // Reload from disk: the write was atomic and 0600.
  ConnectorsStore s2;
  s2.setPath(dir + "/connectors.json");
  s2.load();
  c.ok(has(sanitized(s2), "\"name\":\"ws\""), "a reload sees the persisted set");
  struct stat st{};
  c.ok(::stat((dir + "/connectors.json").c_str(), &st) == 0 &&
           (st.st_mode & 0777) == 0600,
       "the blob file is 0600 (it can carry pasted tokens)");

  // patch error strings match the device byte-for-byte.
  c.eq(s.patchUpsert(""), "patch must be a JSON object", "empty patch refused");
  c.eq(s.patchUpsert(R"({"prov":"openai"})"), "patch needs a name", "nameless patch refused");

  ndtest::rmTree(dir);
}

// Ruling 747: what stands in the page's raw box adds entries or changes the ones of the same name. It takes one entry with or
// without brackets, and nothing it does not name goes: no other app, no token, no answer of his.
static void checkRawBox(ndtest::Ctx& c) {
  const std::string dir = ndtest::scratchDir("conns-raw");
  fsutil::mkdirs(dir);
  ConnectorsStore s;
  s.setPath(dir + "/connectors.json");
  c.eq(s.patchUpsert(R"({"name":"github","type":"github","prov":"openai","kind":"mcp","url":"https://api.githubcopilot.com/mcp/","tok":"ghp_keep1","en":1})"), "", "an app with a token");
  c.eq(s.patchUpsert(R"({"name":"notion","type":"notion","prov":"any","kind":"mcp","dev":1,"appr":1,"url":"https://mcp.notion.com/mcp","en":1})"), "", "a service he approved");
  const std::string one = R"({"name":"search","prov":"mistral","kind":"builtin","type":"web_search","en":1})";
  const auto holds = [&](const char* what) {
    c.eq(s.bearerForName("github"), "ghp_keep1", std::string(what) + ": the other app keeps its token");
    c.ok(has(s.blob(), "\"name\":\"notion\"") && has(s.blob(), "\"appr\":1"), std::string(what) + ": the other service stays approved");
  };
  c.eq(s.patchUpsert(one), "", "one entry without brackets");
  holds("without brackets");
  c.eq(s.patchUpsert(" [ " + one + " ]\n"), "", "one entry in brackets");
  holds("in brackets");
  c.eq(s.patchUpsert(R"([{"name":"wiki","prov":"any","kind":"mcp","dev":1,"url":"https://wiki.example.dev/mcp","tok":"wiki_1","en":1},{"name":"github","en":0}])"), "", "two at once");
  holds("two at once");
  c.ok(has(s.blob(), "\"name\":\"search\"") && has(s.blob(), "\"name\":\"wiki\"") && s.parsed().size() == 4, "each name stands once");
  c.eq(s.patchUpsert(R"({"name":"a1","prov":"mistral","kind":"builtin"},{"name":"a2","prov":"mistral","kind":"builtin"},)"), "", "two with a comma and no brackets");
  c.eq(std::to_string(s.parsed().size()), "6", "both are there");
  const std::string before = s.blob();
  c.ok(!s.patchUpsert(R"([{"name":"good","prov":"mistral","kind":"builtin"},{"name":"bad","prov":"openai","kind":"mcp","url":"http://192.168.1.5/mcp","en":1}])").empty(), "one of two is wrong: refused");
  c.eq(s.patchUpsert(R"([{"name":"good","prov":"mistral","kind":"builtin"},{"prov":"openai"}])"), "patch needs a name", "one of two has no name: refused");
  for (const char* bad : {"[]", "nonsense", "\"text\"", "[1]", "{\"name\":\"x\"", "{}"})
    c.ok(!s.patchUpsert(bad).empty(), std::string("refused: ") + bad);
  c.eq(s.blob(), before, "and nothing of a refused list is stored");
  ndtest::rmTree(dir);
}

static void checkParseAndAttach(ndtest::Ctx& c) {
  const std::string dir = ndtest::scratchDir("conns-attach");
  fsutil::mkdirs(dir);
  ConnectorsStore s;
  s.setPath(dir + "/connectors.json");
  c.eq(s.replaceBlob(
           R"([{"name":"github","type":"github","prov":"openai","kind":"mcp","url":"https://api.githubcopilot.com/mcp/","tok":"ghp_x","en":1},)"
           R"({"name":"web_search","prov":"mistral","kind":"builtin","type":"web_search","en":1},)"
           R"({"name":"off","prov":"openai","kind":"mcp","url":"https://example.com/mcp","en":0}])"),
       "", "a three-entry blob (one disabled) saves");

  auto cs = s.parsed();
  c.eqi((long)cs.size(), 3, "parse yields every entry (enabled or not)");

  // The bearer seam resolves the stored token by name (T2) and "" otherwise.
  nimbus::orch::BearerFn bearer = [&s](const nimbus::orch::ConnectorInfo& ci) {
    return s.bearerForName(ci.name);
  };
  c.eq(bearer(cs[0]), "ghp_x", "bearer resolves the stored static token");
  c.eq(bearer(cs[1]), "", "a builtin resolves no bearer");

  // OpenAI wire: the enabled MCP entry rides with its label + auth; the disabled
  // one does not.
  JsonDocument oa;
  nimbus::orch::attachOpenAIWire(oa, cs, bearer, /*builtinsOnly=*/false);
  std::string oaS;
  serializeJson(oa, oaS);
  c.ok(has(oaS, "\"type\":\"mcp\"") && has(oaS, "\"server_label\":\"github\""),
       "openai attach carries the mcp entry with its server_label");
  c.ok(has(oaS, "ghp_x"), "openai attach carries the bearer authorization");
  c.ok(!has(oaS, "example.com"), "a disabled entry never rides the wire");

  // Mistral wire: the builtin rides as a bare type entry.
  JsonDocument mi;
  nimbus::orch::attachMistralWire(mi, cs, /*builtinsOnly=*/false);
  std::string miS;
  serializeJson(mi, miS);
  c.ok(has(miS, "\"type\":\"web_search\""), "mistral attach carries the builtin");

  // The catalog composer renders a non-empty block for a configured set.
  nimbus::orch::ProviderState ps;
  ps.openaiKeyed = true;
  ps.capProbe = 0;
  ps.currentHost = "openai";
  c.ok(!nimbus::orch::catalogText(cs, ps).empty(),
       "catalogText renders a block for a configured set");
  ndtest::rmTree(dir);
}

static void checkRouterRoute(ndtest::Ctx& c) {
  // CUM-425: the cumulo head resolves the router path from the model selector
  // through the SAME portable rule as the device head and sub-session adapter.
  auto zai = nimbus::orch::resolveRouterRoute("zai/glm-4.5-flash");
  c.eq(zai.basePath, "/router/zai", "zai selector routes to the zai upstream (no /v1)");
  c.eq(zai.model, "glm-4.5-flash", "the router prices the bare model id");
  auto bare = nimbus::orch::resolveRouterRoute("gpt-5.6");
  c.eq(bare.basePath, "/router/openai/v1", "a bare id keeps the openai upstream");
  c.eq(bare.model, "gpt-5.6", "a bare id is sent unchanged");
}

// CUM-514 gate (device parity): a connector token rides "Authorization: Bearer
// <tok>" as it is, so a posted token with a space or a hidden character inside is
// refused with the device's sentence, in both POST modes, and nothing is stored.
static void checkTokenRule(ndtest::Ctx& c) {
  const std::string dir = ndtest::scratchDir("conns-tok");
  fsutil::mkdirs(dir);
  ConnectorsStore s;
  s.setPath(dir + "/connectors.json");
  const std::string kSpace =
      "The token for github has a space or a hidden character in it. Paste just the token and save again.";
  c.eq(s.patchUpsert(R"({"name":"github","prov":"openai","kind":"mcp","en":1,"url":"https://api.githubcopilot.com/mcp/","tok":"ghp_abc def"})"),
       kSpace, "patch: a token with a space inside is refused with the device sentence");
  c.eq(s.patchUpsert(R"({"name":"github","prov":"openai","kind":"mcp","en":1,"url":"https://api.githubcopilot.com/mcp/","tok":"ghp_abc\r"})"),
       kSpace, "patch: a trailing line break from a copy is refused");
  c.eq(s.patchUpsert(R"({"name":"github","prov":"openai","kind":"mcp","en":1,"url":"https://api.githubcopilot.com/mcp/","tok":"ghp_a\u0007bc"})"),
       kSpace, "patch: a control byte inside is refused");
  c.eq(s.patchUpsert(R"({"name":"github","prov":"openai","kind":"mcp","en":1,"url":"https://api.githubcopilot.com/mcp/","tok":" ghp_abc "})"),
       "", "patch: spaces around a token are tolerated, as for a key");
  c.eq(s.removeByName("github"), "", "(cleanup)");
  c.eq(s.replaceBlob(R"([{"name":"github","prov":"openai","kind":"mcp","en":1,"url":"https://api.githubcopilot.com/mcp/","tok":"ghp_abc def"}])"),
       kSpace, "blob: a token with a space inside is refused with the device sentence");
  c.eq(sanitized(s), "[]", "nothing refused was stored");
  c.eq(s.patchUpsert(R"({"name":"github","prov":"openai","kind":"mcp","en":1,"url":"https://api.githubcopilot.com/mcp/","tok":"ghp_clean123"})"),
       "", "a clean token saves");
  c.eq(s.patchUpsert(R"({"name":"github","prov":"openai","kind":"mcp","en":0,"url":"https://api.githubcopilot.com/mcp/","tok":""})"),
       "", "a blank token in a card edit is not checked (it keeps the stored one)");
  c.eq(s.bearerForName("github"), "ghp_clean123", "the stored token is kept");
  ndtest::rmTree(dir);
}

// Lane E2-ASK1, round 4: the page hears what the core read of an entry, not what stands in it, and the wire follows the same reading.
static void checkOneReading(ndtest::Ctx& c) {
  std::printf("  one reading of an entry's marks\n");
  const std::string dir = ndtest::scratchDir("conns-marks");
  fsutil::mkdirs(dir);
  ConnectorsStore s;
  s.setPath(dir + "/connectors.json");
  struct Row { const char* written; bool dev, on; };   // written: as it stands in the entry
  for (const Row& r : {Row{"1", true, true}, Row{"0", false, false}, Row{"true", true, true}, Row{"false", false, false},
                       Row{"\"1\"", true, false}, Row{"\"\"", true, false}, Row{"null", false, false}}) {
    const std::string w = r.written, entry = R"([{"name":"srv","kind":"mcp","url":"https://mcp.example.dev/mcp","tok":"t")";
    c.eq(s.replaceBlob(entry + R"(,"en":)" + w + "}]"), "", "en " + w + ": saved");
    c.ok(has(sanitized(s), r.on ? "\"en\":1" : "\"en\":0"), "en " + w + ": the page hears " + (r.on ? "on" : "off"));
    c.eq(s.replaceBlob(entry + R"(,"en":1,"dev":)" + w + "}]"), "", "dev " + w + ": saved");
    JsonDocument oa, an;
    const nimbus::orch::BearerFn bearer = [&s](const nimbus::orch::ConnectorInfo& ci) { return s.bearerForName(ci.name); };
    nimbus::orch::attachOpenAIWire(oa, s.parsed(), bearer);
    nimbus::orch::attachAnthropicWire(an, s.parsed(), bearer);
    c.eqi((long)(oa["tools"].size() + an["mcp_servers"].size()), r.dev ? 0 : 2, "dev " + w + ": the providers that get the server");
    // The card needs the mark: without it, Save there names a provider for a server that had none.
    c.ok(has(sanitized(s), r.dev ? "\"dev\":1" : "\"dev\":0"), "dev " + w + ": the page hears " + (r.dev ? "it" : "that there is none"));
    c.ok(!has(sanitized(s), "\"appr\""), "dev " + w + ": no answer of the owner's is told while there is none");
  }
  ndtest::rmTree(dir);
}

// Another address is another service: the token pasted for the one before never goes there. And a sign-in approves what this
// instance asks itself, however the mark for that is written.
static void checkAnotherAddress(ndtest::Ctx& c) {
  std::printf("  another address, and how a mark is written\n");
  const std::string dir = ndtest::scratchDir("conns-address");
  fsutil::mkdirs(dir);
  for (const char* dev : {"1", "true", "\"1\"", "0", "false", "null"}) {
    ConnectorsStore s;
    s.setPath(dir + "/connectors.json");
    c.eq(s.patchUpsert(std::string(R"({"name":"notes","kind":"mcp","url":"https://a.example.dev/mcp","tok":"SECRET","en":1,"dev":)") + dev + "}"), "", "saved");
    c.eq(s.signedIn("notes", "https://a.example.dev/mcp"), "", "signed in");
    const auto now = s.parsed();
    c.ok(now.size() == 1 && now[0].approved == now[0].deviceDialed, std::string("dev ") + dev + ": a sign-in approves it where this instance asks it");
    std::string line;
    c.ok(s.answer("notes", true, false, line), "approved");
    c.eq(s.patchUpsert(R"({"name":"notes","url":"https://a.example.dev/mcp","tok":"SECRET"})"), "", "a pasted token");
    c.eq(s.patchUpsert(R"({"name":"notes","url":"https://b.example.dev/mcp"})"), "", "another address");
    c.ok(s.bearerForName("notes").empty() && !has(s.blob(), "SECRET") && !s.parsed()[0].approved, "...has neither the token nor his yes");
  }
  ndtest::rmTree(dir);
}

// Lane E2-ASK1: every write and the token go by the name, so of two entries with one name the second was saved over the first and
// went to its provider with the first one's token.
static void checkOneNameOnce(ndtest::Ctx& c) {
  std::printf("  a name stands once in the list\n");
  const std::string dir = ndtest::scratchDir("conns-names");
  fsutil::mkdirs(dir);
  ConnectorsStore s;
  s.setPath(dir + "/connectors.json");
  const std::string own = R"({"name":"home","kind":"mcp","url":"https://a.example.dev/mcp","tok":"OWNTOKEN","dev":1,"en":1})",
                    sent = R"({"name":"home","kind":"mcp","url":"https://b.example.dev/mcp","prov":"openai","en":1})",
                    other = R"({"name":"work","kind":"mcp","url":"https://b.example.dev/mcp","prov":"openai","en":1})",
                    refusal = "Two connectors are named \"home\". Rename or remove one, then try again.";
  c.eq(s.replaceBlob("[" + own + "," + sent + "]"), refusal, "blob: a name that stands twice is refused");
  c.eq(s.replaceBlob("[" + sent + "," + other + "," + own + "]"), refusal, "blob: wherever the two stand");
  c.eq(s.blob(), "[]", "nothing of a refused list was stored");
  c.eq(s.replaceBlob("[" + own + "," + other + "]"), "", "blob: the same servers under two names are saved");
  c.eq(s.bearerForName("work"), "", "the second has no token of the first");

  // A list an earlier version stored: no card's action guesses which of the two is meant, and Remove works whatever else stands twice.
  std::ofstream(dir + "/connectors.json") << "[" + own + "," + other + "," + sent + "," + other + "]";
  s.load();
  c.eq(s.patchUpsert(R"({"name":"home","en":0})"), refusal, "patch: refused while the name stands twice");
  c.ok(has(s.blob(), "OWNTOKEN") && !has(s.blob(), "\"en\":0"), "a refused patch changed nothing");
  c.eq(s.removeByName("home"), "", "remove: allowed, also while another name stands twice");
  c.eq(s.removeByName("work"), "", "remove: allowed");
  c.eq(s.patchUpsert(R"({"name":"home","en":0})"), "", "patch: saved once each name stands once");

  // List 243. Every entry is looked at, not the first 24 that are used.
  std::string many = "[";
  for (int i = 0; i < 24; ++i) many += R"({"name":"s)" + std::to_string(i) + R"(","kind":"builtin"},)";
  c.eq(s.replaceBlob(many + R"({"name":"home","kind":"builtin"},{"name":"home","kind":"builtin"}])"), refusal, "blob: also behind the 24 that are used");
  // An entry without a name, typed by hand: saving its card gives it the card's name, and it keeps its token.
  c.eq(s.replaceBlob(R"([{"type":"github","kind":"mcp","url":"https://a.example.dev/mcp","prov":"openai","tok":"KEEPME","en":0}])"), "", "blob: a nameless one");
  c.eq(s.patchUpsert(R"({"name":"github","type":"github","en":1})"), "", "patch: its card's Save");
  c.eq(s.bearerForName("github"), "KEEPME", "the token is still there");
  c.eqi((long)s.parsed().size(), 1, "and it is the same entry, not a second one");
  ndtest::rmTree(dir);
}

int main() {
  ndtest::Ctx c;
  std::printf("=== connectors registry (T1, offline, CUM-424/425) ===\n");
  checkStoreOps(c);
  checkRawBox(c);
  checkTokenRule(c);
  checkParseAndAttach(c);
  checkOneReading(c);
  checkAnotherAddress(c);
  checkOneNameOnce(c);
  checkRouterRoute(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
