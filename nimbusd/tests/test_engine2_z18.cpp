// test_engine2_z18 - lane E2-Z18, offline (scripted provider, no model call, no network): the hosted leftovers of
// the closure check of 30 Nov.
//   (a) G38: memory.edit reaches engine 1's memories on the owner's turn; a member is refused;
//   (b) G52: a voice send goes as text with the instance's own line, never naming device_control; no speak tool;
//   (c) G57: a turn writes its summary row and the answer's turn tag, and /api/trace's turn log answers for it;
//   (d) G95: a search in one project reads that project only;
//   (e) G96: the owner's own turn aims a routine at another approved chat; a chat not approved is refused;
//   (f) G97: web_search is hidden until a search key is there;
//   (g) G83: on an engine-2 instance a scratchpad change answers 410 with the export note, and the panel is marked.
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "http_control.h"
#include "reply_buffer.h"
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
std::string slurp(const std::string& path) {
  std::string s;
  nimbusd::fsutil::readFile(path, s);
  return s;
}

struct Row {
  std::string chat, role, text, tags;
};

struct Host {
  std::string dir;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<std::string> sent;
  std::vector<Row> rows;
  uint32_t seq = 0x100;
  std::unique_ptr<nimbusd::Engine2Host> host;

  explicit Host(const std::string& d) : dir(d), files(d + "/mem/files") {}

  nimbusd::Engine2Options options() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-e2z18"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.deliver = [this](const std::string&, const std::string& text) { sent.push_back(text); };
    o.captureRow = [this](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      char id[16];
      std::snprintf(id, sizeof id, "m%08x", (unsigned)++seq);
      rows.push_back({chat, role, text, tags});
      return std::string(id);
    };
    o.captureTurnEnd = [this](const std::string& chat, const std::string& json, const std::string& tags) {
      rows.push_back({chat, "turnend", json, tags});
    };
    o.transport = &model;
    return o;
  }
  std::string start(const nimbusd::Engine2Options& o) {
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
};

void caseMemoryEdit(ndtest::Ctx& c) {
  std::printf("  (a) G38: memory.edit on hosted\n");
  const std::string dir = ndtest::scratchDir("e2z18mem");
  Host h(dir);
  nimbusd::Engine2Options o = h.options();
  std::vector<std::string> edits;
  o.memoryEdit = [&edits](const nimbus::orch::Principal&, const std::string& op, const std::string& id,
                          const std::string& text, std::string& out) {
    edits.push_back(op + ":" + id + ":" + text);
    out = "memory " + id + " updated";
    return true;
  };
  o.roleOf = [](const std::string& chat) { return chat == "777" ? nimbus::orch::Role::User : nimbus::orch::Role::Admin; };
  c.eq(h.start(o), "", "the host starts");
  c.ok(h.host->registry().has("memory.edit"), "memory.edit is on engine 2's registry");
  h.model.push(sp::call("memory.edit", R"({"op":"replace","id":"mem42","text":"the bike is called Orca"})"));
  h.model.push(sp::say("Corrected."));
  (void)h.host->say("owner", "the bike is called Orca, fix that memory", "web");
  c.ok(edits.size() == 1 && edits[0] == "replace:mem42:the bike is called Orca", "the owner's turn edits the memory");
  c.ok(has(h.model.last().body, "memory mem42 updated"), "...and the model reads the handler's answer");
  h.model.push(sp::call("memory.edit", R"({"op":"delete","id":"mem42"})"));
  h.model.push(sp::say("No."));
  (void)h.host->say("777", "delete that memory", "tg");
  c.eqi((long)edits.size(), 1, "a member's memory.edit is refused");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseVoice(ndtest::Ctx& c) {
  std::printf("  (b) G52: voice on an instance\n");
  const std::string dir = ndtest::scratchDir("e2z18voice");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  c.ok(!h.host->registry().has("speak"), "no speak tool: the instance has no speaker");
  h.model.push(sp::call("send", R"({"kind":"voice","text":"Said aloud."})"));
  h.model.push(sp::say("Done."));
  (void)h.host->say("owner", "say it aloud", "web");
  const std::string body = h.model.last().body;
  c.ok(has(body, "this instance has no speech: sent as text"), "the voice send goes as text with the instance's line");
  c.ok(!has(body, "device_control"), "...never naming device_control");
  bool arrived = false;
  for (const std::string& s : h.sent) arrived = arrived || s == "Said aloud.";
  c.ok(arrived, "...and the words arrive");
  h.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-LAT2: the reply goes out before its check, so on the web page the check's line comes after the page has its
// answer. The line has its own row in the history, after the reply's; a turn without one has none.
void caseStatusLineRow(ndtest::Ctx& c) {
  std::printf("  (c2) the status line of an answered turn is in the history\n");
  const std::string dir = ndtest::scratchDir("e2z18line");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  h.model.push(sp::call("write_file", R"({"path":"../outside.md","text":"milk"})"));   // refused: a write that failed
  h.model.push(sp::say("Saved it."));
  (void)h.host->say("owner", "save milk", "web");
  c.eqi((long)h.sent.size(), 2, "the reply, then the line");
  int reply = -1, line = -1;
  for (size_t i = 0; i < h.rows.size(); ++i) {
    if (h.rows[i].role == "assistant" && h.rows[i].text == "Saved it.") reply = (int)i;
    if (h.rows[i].role == "system" && has(h.rows[i].text, "did not go through")) line = (int)i;
  }
  c.ok(reply >= 0 && line == reply + 1, "both rows, in the order they were sent");
  const size_t before = h.rows.size();
  h.model.push(sp::say("Hello."));
  (void)h.host->say("owner", "hi", "web");
  int lines = 0;
  for (size_t i = before; i < h.rows.size(); ++i) lines += h.rows[i].role == "system";
  c.eqi(lines, 0, "a turn with no line has no such row");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseTurnEnd(ndtest::Ctx& c) {
  std::printf("  (c) G57: the turn's summary row and its turn tag\n");
  const std::string dir = ndtest::scratchDir("e2z18turnend");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  h.model.push(sp::call("calc", R"({"expression":"2+2"})"));
  h.model.push(sp::say("Four."));
  (void)h.host->say("owner", "what is two and two", "web");
  std::string endTags, answerTags;
  for (const Row& r : h.rows) {
    if (r.role == "turnend") endTags = r.tags;
    if (r.role == "assistant") answerTags = r.tags;
  }
  char want[24];
  std::snprintf(want, sizeof want, "turn:m%08x", 0x101u);   // the message's row, the first the host wrote
  c.ok(has(endTags, "ev:turnend") && has(endTags, want), "the summary row is written with the turn's tag (" + endTags + ")");
  c.ok(has(answerTags, "e2") && has(answerTags, want), "the answer row carries the turn tag (" + answerTags + ")");
  const std::string log = h.host->webAsk(int(agent::plain::surface::Ask::Trace), std::string(), 0x101, 0);
  const std::string none = h.host->webAsk(int(agent::plain::surface::Ask::Trace), std::string(), 0xdead, 0);
  c.ok(has(log, "calc") && log != none, "/api/trace's turn log answers for that turn");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseProjectSearch(ndtest::Ctx& c) {
  std::printf("  (d) G95: search in one project\n");
  const std::string dir = ndtest::scratchDir("e2z18project");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  std::string err;
  c.ok(h.files.put("alpha", "a.txt", "the zebra eats grass", err) && h.files.put("beta", "b.txt", "the zebra sleeps", err),
       "two projects hold the word");
  h.model.push(sp::call("search", R"({"query":"zebra","scope":"files","project":"alpha"})"));
  h.model.push(sp::say("Found it."));
  (void)h.host->say("owner", "find zebra in alpha", "web");
  const std::string body = h.model.last().body;
  const size_t at = body.rfind("tool_result");
  const std::string res = at == std::string::npos ? body : body.substr(at, 1200);
  // (the recent-files list of the request names both files; the search's own result is what counts)
  c.ok(has(res, "alpha/a.txt") && !has(res, "beta/b.txt"), "the search reads that project only");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseOtherChat(ndtest::Ctx& c) {
  std::printf("  (e) G96: a routine for another approved chat\n");
  for (bool approved : {true, false}) {
    const std::string dir = ndtest::scratchDir(approved ? "e2z18chat1" : "e2z18chat0");
    Host h(dir);
    nimbusd::HostedLoops loops;
    nimbusd::HostedLoopHooks hooks;
    hooks.world = [] { return nimbus::orch::deliveryWorld("", "", ""); };
    hooks.chatAllowed = [](const std::string& chat) { return chat == "777"; };
    loops.begin(dir, hooks);
    nimbusd::Engine2Options o = h.options();
    o.loops = &loops;
    c.eq(h.start(o), "", "the host starts with the routines table");
    const std::string chat = approved ? "777" : "999";
    h.model.push(sp::call("schedule", "{\"op\":\"create\",\"kind\":\"routine\",\"every\":\"every 5 min\",\"text\":\"say hi\","
                                      "\"chat\":\"" + chat + "\"}"));
    h.model.push(sp::say("Set."));
    (void)h.host->say("owner", "every five minutes say hi in that chat", "web");
    const bool stored = has(slurp(dir + "/loops.json"), "\"" + chat + "\"");
    c.ok(stored == approved, approved ? "the owner's turn aims a routine at an approved chat"
                                      : "a chat not approved is refused");
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

void caseWebSearchGate(ndtest::Ctx& c) {
  std::printf("  (f) G97: web_search hidden with no key\n");
  for (bool open : {false, true}) {
    const std::string dir = ndtest::scratchDir(open ? "e2z18web1" : "e2z18web0");
    Host h(dir);
    nimbusd::Engine2Options o = h.options();
    o.webSearch.search = [](const std::string&, int) { return agent::websearch::Result{}; };
    o.webSearchOpen = [open] { return open; };
    c.eq(h.start(o), "", "the host starts");
    h.model.push(sp::say("Hi."));
    (void)h.host->say("owner", "hello", "web");
    c.ok(has(h.model.last().body, "\"name\":\"web_search\"") == open,
         open ? "with a key web_search is offered" : "with no key web_search is not offered");
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

struct Resp {
  int status = 0;
  std::string body;
};
Resp req(nimbusd::DaemonHttpTransport& cl, int port, const std::string& method, const std::string& path) {
  agent::HttpRequest r;
  r.method = method;
  r.host = "127.0.0.1";
  r.port = port;
  r.tls = false;
  r.path = path;
  r.timeoutMs = 8000;
  r.headers.push_back({"X-Nimbus-Token", "e2z18-token"});
  if (method != "GET") {
    r.headers.push_back({"Content-Type", "application/json"});
    r.body = R"({"action":"add","tier":"short","text":"x"})";
  }
  agent::HttpResponse out;
  std::string err;
  Resp res;
  if (cl.exec(r, out, err)) {
    res.status = out.status;
    res.body = out.body;
  }
  return res;
}

void caseScratchpad(ndtest::Ctx& c) {
  std::printf("  (g) G83: the scratchpad on an engine-2 instance\n");
  for (int engine : {2, 1}) {
    const std::string dir = ndtest::scratchDir("e2z18scratch" + std::to_string(engine));
    nimbusd::Config cfg;
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = engine;
    nimbusd::NimbusdRig rig(cfg, opt);
    nimbusd::EngineThread eng(&rig);
    eng.start();
    nimbusd::ReplyBuffer replies;
    nimbusd::HttpControl http(&eng, "127.0.0.1", 0, "e2z18-token", &replies, &rig);
    const int port = http.start();
    nimbusd::DaemonHttpTransport cl;
    const Resp post = req(cl, port, "POST", "/api/mem/scratchpad");
    const Resp get = req(cl, port, "GET", "/api/mem/scratchpad");
    const Resp orch = req(cl, port, "GET", "/api/orch");
    if (engine == 2) {
      // Lane E2-Z26 (review item 12): the hosted daemon writes no export, so the answer names none.
      c.ok(post.status == 410 && has(post.body, "can no longer be changed") && !has(post.body, "export-pre-v2"),
           "a change answers 410: readable, no longer changed, and no export it never wrote");
      c.ok(get.status == 200, "...the earlier engine's scratchpad stays readable");
      c.ok(has(orch.body, "[\"scratchview\","), "...and the panel is marked as not used by the new engine");
    } else {
      c.ok(post.status != 410 && !has(orch.body, "[\"scratchview\","), "engine 1 keeps its scratchpad route as it was");
    }
    http.stop();
    eng.stop();
    ndtest::rmTree(dir);
  }
}

// E2-Z21 (G38): main.cpp's binding of memory.edit to the rig (bindEngine2Memory -> NimbusdRig::editMemoryFor ->
// orch::editMemory over the instance's memories): an op reaches engine 1's handler (its own answer for an unknown
// id), the archive op answers that the instance keeps no cold archive, and a member is refused by the handler.
void caseMemoryEditOnTheRig(ndtest::Ctx& c) {
  std::printf("  (h) G38: memory.edit bound to the rig\n");
  const std::string dir = ndtest::scratchDir("e2z21mem");
  {
    nimbusd::Config cfg;
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = 2;
    nimbusd::NimbusdRig rig(cfg, opt);
    nimbusd::Engine2Options o;
    nimbusd::bindEngine2Memory(rig, o);
    c.ok((bool)o.memoryEdit && (bool)o.memories, "the binding sets memory.edit and scope memories");
    const auto owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
    std::string out;
    const bool pinned = o.memoryEdit(owner, "pin", "no-such-id", "", out);
    c.ok(!pinned && !out.empty() && out != agent::plain::texts::tool_results::kMemBadArgs,
         "a pin of an unknown id is engine 1's handler's answer");
    out.clear();
    c.ok(!o.memoryEdit(owner, "archive", "", "", out) && out == "memory archive unavailable",
         "the archive op says the instance keeps no cold archive");
    out.clear();
    c.ok(!o.memoryEdit(owner, "wipe", "x", "", out) && out == agent::plain::texts::tool_results::kMemBadArgs,
         "an op engine 1 has no handler for is memory.edit's own refusal");
  }
  ndtest::rmTree(dir);
}

// E2-Z32 (ruling 136 item 1): the hosted request names the connectors the owner can still set up (the rig's
// connectorSetups, bound in main.cpp as o.connectorsToAdd), on his turn.
void caseConnectorsToAdd(ndtest::Ctx& c) {
  std::printf("  (i) E2-Z32: connectors to set up on hosted\n");
  const std::string dir = ndtest::scratchDir("e2z32conn");
  Host h(dir);
  nimbusd::Engine2Options o = h.options();
  o.connectorsToAdd = [] { return std::vector<std::string>{"github", "linear"}; };
  c.eq(h.start(o), "", "the host starts");
  h.model.push(sp::say("No, but GitHub can be added as a connector."));
  (void)h.host->say("owner", "can you reach my GitHub?", "web");
  c.ok(has(h.model.last().body, "Assistant > Connectors): github, linear."), "the owner's request names them");
  h.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z18\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseMemoryEdit(c);
  caseVoice(c);
  caseTurnEnd(c);
  caseStatusLineRow(c);
  caseProjectSearch(c);
  caseOtherChat(c);
  caseWebSearchGate(c);
  caseScratchpad(c);
  caseConnectorsToAdd(c);
  caseMemoryEditOnTheRig(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
