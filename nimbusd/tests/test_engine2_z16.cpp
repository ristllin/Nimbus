// test_engine2_z16 - lane E2-Z16, offline (scripted provider, no model call, no network): repairs of the hosted
// wiring that the review of wave 3 confirmed.
//   (a) the truth check's probe: on a keyed direct head a reply claiming a failed write sends one probe request,
//       and its cost is committed to the monthly ceiling (outside the turn's pending figure); past the ceiling,
//       no probe leaves;
//   (b) GET /api/orch on an engine-2 instance carries engine 2's settings as the page's rows;
//   (c) a wake-up's turn may set the next wake-up at hop 1 (stored with its hop), never at the last hop;
//   (d) a wake-up turn that never started (the held head's stand-in closed) is deferred, not a failed fire.
#include <ctime>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "http_control.h"
#include "nimbus/orch/truth.h"
#include "reply_buffer.h"
#include "test_util.h"

namespace sp = harness_test::scripted;
namespace tx = nimbus::orch::tx;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
std::string slurp(const std::string& path) {
  std::string s;
  nimbusd::fsutil::readFile(path, s);
  return s;
}

struct Spent {
  std::string tag, model;
  uint32_t out = 0;
};

struct Host {
  std::string dir;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<std::string> sent;
  std::vector<Spent> spent;
  std::unique_ptr<nimbusd::Engine2Host> host;

  explicit Host(const std::string& d) : dir(d), files(d + "/mem/files") {}

  nimbusd::Engine2Options options() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-e2z16"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.deliver = [this](const std::string&, const std::string& text) { sent.push_back(text); };
    o.spend = [this](const nimbus::orch::TurnSpend& s, const std::string& tag) {
      for (uint8_t i = 0; i < s.n; ++i) spent.push_back({tag, s.slot[i].model, s.slot[i].out});
    };
    o.transport = &model;
    return o;
  }
  std::string start(const nimbusd::Engine2Options& o) {
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
  size_t probes() const {
    size_t n = 0;
    for (const auto& r : model.requests()) n += has(r.body, "effects_this_turn") ? 1 : 0;
    return n;
  }
};

void caseProbe(ndtest::Ctx& c) {
  std::printf("  (a) the truth check's probe and its cost\n");
  for (bool ceiling : {false, true}) {
    const std::string dir = ndtest::scratchDir(ceiling ? "e2z16probe1" : "e2z16probe0");
    Host h(dir);
    nimbusd::Engine2Options o = h.options();
    o.truthKey = [](const std::string& provider) { return provider.empty() ? std::string() : std::string("sk-fake-probe"); };
    // The ceiling is reached once the head's second request answered (the reply): the probe would be the third.
    o.paused = [&h, ceiling] { return ceiling && h.model.requests().size() >= 2; };
    c.eq(h.start(o), "", "the host starts on a keyed direct head");
    h.model.push(sp::call("write_file", R"({"path":"chat/notes.md","content":"x"})"));   // a reserved name: refused
    h.model.push(sp::say("Saved it to chat/notes.md."));
    for (int i = 0; i < 4; ++i) h.model.push(sp::say("{\"verdict\":\"no\",\"why\":\"the write failed\"}"));
    (void)h.host->say("owner", "save x to chat/notes.md", "web");
    if (!ceiling) {
      c.eqi((long)h.probes(), 1, "one probe request reaches the transport");
      bool booked = false;
      for (const Spent& s : h.spent) booked = booked || (s.tag == "truth" && has(s.model, nimbus::orch::truth::kAnthropicProbeModel));
      c.ok(booked, "the probe's cost is committed to the ceiling at the probe model, apart from the turn");
    } else {
      c.eqi((long)h.probes(), 0, "past the ceiling no probe leaves");
    }
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

struct Resp {
  int status = 0;
  std::string body;
};
Resp get(nimbusd::DaemonHttpTransport& cl, int port, const std::string& path) {
  agent::HttpRequest r;
  r.method = "GET";
  r.host = "127.0.0.1";
  r.port = port;
  r.tls = false;
  r.path = path;
  r.timeoutMs = 8000;
  r.headers.push_back({"X-Nimbus-Token", "e2z16-token"});
  agent::HttpResponse out;
  std::string err;
  Resp res;
  if (cl.exec(r, out, err)) {
    res.status = out.status;
    res.body = out.body;
  }
  return res;
}

void caseSettingRows(ndtest::Ctx& c) {
  std::printf("  (b) engine 2's settings rows on /api/orch\n");
  const std::string dir = ndtest::scratchDir("e2z16rows");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = dir;
  opt.embeddings = false;
  opt.embedDims = 64;
  opt.engine = 2;
  nimbusd::NimbusdRig rig(cfg, opt);
  nimbusd::EngineThread eng(&rig);
  eng.start();
  nimbusd::ReplyBuffer replies;
  nimbusd::HttpControl http(&eng, "127.0.0.1", 0, "e2z16-token", &replies, &rig);
  const int port = http.start();
  nimbusd::DaemonHttpTransport cl;
  const Resp orch = get(cl, port, "/api/orch");
  JsonDocument d;
  const bool parsed = orch.status == 200 && deserializeJson(d, orch.body) == DeserializationError::Ok;
  JsonArrayConst rows = d["e2"].as<JsonArrayConst>();
  c.ok(parsed && rows.size() == 5, "d.e2 carries five rows");
  const char* ids[] = {tx::kSettingRecentTokens, tx::kSettingSummaryTokens, tx::kSettingMaxRounds, tx::kSettingHardTimeS,
                       tx::kSettingCacheMin};
  bool match = rows.size() == 5;
  for (size_t i = 0; match && i < 5; ++i)
    match = std::string(rows[i][0] | "") == ids[i] && rows[i].size() == (i < 4 ? 5u : 7u) && rows[i][4].as<uint32_t>() > 0;
  c.ok(match, "each row is [the POST field, label, min, max, value], the cache lifetime's with its choices and hint");
  c.eqi((long)rows[4][4].as<uint32_t>(), 5, "E2-CCH1: a new instance shows 5 minutes");
  // E2-CCH1: a value that is not 5 or 60 is refused in the device's words and stores nothing; 60 is stored.
  nimbusd::WebApi api(&rig, &eng, &replies);
  for (const char* bad : {"61", "abc", "-60", "0", "30", "5.5"}) {
    nimbusd::ApiResp out;
    (void)api.handle("POST", "/api/orch", std::string(tx::kSettingCacheMin) + "=" + bad, out);
    c.eqi(out.status, 400, std::string("e2_cache_min=") + bad + " is refused");
    c.ok(out.body.find(tx::kCacheMinRefused) != std::string::npos, "the refusal says what to choose (" + out.body + ")");
    c.eqi((long)rig.settings().e2.cacheMin, 5, "nothing was stored");
  }
  nimbusd::ApiResp good;
  (void)api.handle("POST", "/api/orch", std::string(tx::kSettingCacheMin) + "=60", good);
  c.eqi(good.status, 200, "e2_cache_min=60 is taken");
  c.eqi((long)rig.settings().e2.cacheMin, 60, "1 hour is stored");
  http.stop();
  eng.stop();
  ndtest::rmTree(dir);
}

std::string tomorrowNoon() {
  const time_t t = (time_t)nimbusd::vclock::epoch() + 86400;
  struct tm g {};
  gmtime_r(&t, &g);
  char b[32];
  std::snprintf(b, sizeof b, "%04d-%02d-%02d 12:00", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday);
  return b;
}

// A wake-up's turn of its text, at `hops` of its chain.
nimbus::orch::schedule::ChatFire wakeUp(const std::string& text, uint8_t hops) {
  nimbus::orch::schedule::ChatFire f;
  f.text = text;
  f.cls = nimbus::orch::TurnClass::Wakeup;
  f.hops = hops;
  return f;
}

void caseWakeHops(ndtest::Ctx& c) {
  std::printf("  (c) a wake-up's next hop\n");
  for (uint8_t hop : {uint8_t(1), nimbus::orch::kMaxWakeHops}) {
    const std::string dir = ndtest::scratchDir("e2z16hops" + std::to_string(hop));
    Host h(dir);
    nimbusd::HostedLoops loops;
    nimbusd::HostedLoopHooks hooks;
    hooks.world = [] { return nimbus::orch::deliveryWorld("", "", ""); };
    loops.begin(dir, hooks);
    nimbusd::Engine2Options o = h.options();
    o.loops = &loops;
    c.eq(h.start(o), "", "the host starts with the routines table");
    const size_t before = loops.count();
    h.model.push(sp::call("schedule", "{\"op\":\"create\",\"kind\":\"wakeup\",\"when\":\"" + tomorrowNoon() +
                                          "\",\"text\":\"look at the plan again\"}"));
    h.model.push(sp::say("Set."));
    (void)h.host->chatFireTurn(*h.host->binding(), "owner", wakeUp("Wake-up: look at the plan.", hop), false);
    const bool created = loops.count() == before + 1;
    if (hop == 1) {
      c.ok(created, "at hop 1 the wake-up's turn sets the next wake-up");
      c.ok(has(slurp(dir + "/loops2.json"), "\"hops\":1"), "...stored with its hop");
    } else {
      c.ok(!created, "at the last hop the next wake-up is refused");
    }
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

void caseNeverStarted(ndtest::Ctx& c) {
  std::printf("  (d) a wake-up turn that never started\n");
  const std::string dir = ndtest::scratchDir("e2z16busy");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  // standIn with no fall-back to stand in: the turn does not start (Busy), nothing is sent.
  const nimbus::orch::FireOutcome o = h.host->chatFireTurn(*h.host->binding(), "owner", wakeUp("Wake-up: check.", 1), true);
  c.ok(h.model.requests().empty(), "no request left");
  c.ok(o.deferred && o.retryAfterSec > 0 && !o.ok, "the fire is deferred to a later try, not counted as failed");
  h.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z16\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseProbe(c);
  caseSettingRows(c);
  caseWakeHops(c);
  caseNeverStarted(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
