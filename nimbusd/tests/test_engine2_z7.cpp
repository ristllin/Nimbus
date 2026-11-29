// test_engine2_z7 - lane E2-Z7, offline (scripted provider, no model call): the hosted half of the parity gaps
// of wave 2 on an engine-2 Virtual Nimbus.
//   (a) G48: a person's message starts its chat's run and the turn's spawn counts in it; a report turn's
//       agent_start is a wave of that run, two waves pass and the third is refused with the one-line notice;
//       the next message starts a new run.
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

struct Out {
  std::string chat, text;
};

struct Host {
  std::string dir;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<Out> sent;
  std::unique_ptr<nimbusd::Engine2Host> host;
  agent::JobEngine* jobs = nullptr;
  nimbusd::Engine2Stats stats;

  explicit Host(const std::string& d) : dir(d), files(d + "/mem/files") {}

  nimbusd::Engine2Options options() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-e2z7"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.deliver = [this](const std::string& chat, const std::string& text) { sent.push_back({chat, text}); };
    o.transport = &model;
    o.jobs = jobs;
    o.stats = &stats;
    return o;
  }
  std::string start() { return start(options()); }
  std::string start(const nimbusd::Engine2Options& o) {
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
};

// The last tool result the head was sent for `tool` (its body carries every earlier one).
const char kCapped[] = "this run reached its limit for automatic follow-ups";

void caseRuns(ndtest::Ctx& c) {
  std::printf("  (a) G48: runs and report waves\n");
  const std::string dir = ndtest::scratchDir("e2z7runs");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = dir + "/rig";
  opt.embeddings = false;
  opt.embedDims = 64;
  opt.engine = 2;
  nimbusd::NimbusdRig rig(cfg, opt);
  Host h(dir);
  h.jobs = &rig.jobs();
  c.eq(h.start(), "", "the host starts with the job engine");
  c.ok(rig.jobs().chatRun("owner") == 0, "no run is open before a message");
  h.model.push(sp::call("agent_start", R"({"name":"w0","task":"step 0"})"));
  h.model.push(sp::say("Started."));
  (void)h.host->say("owner", "look into it", "web");
  const uint32_t run = rig.jobs().chatRun("owner");
  c.ok(run != 0, "a person's message starts its chat's run");
  c.ok(!has(h.model.last().body, kCapped), "...and its agent_start is inside the run's caps");
  // Two report waves of that run (deliverReports' origin), then the third is refused.
  for (int wave = 1; wave <= 3; ++wave) {
    rig.jobs().setSpawnOrigin(agent::JobEngine::SpawnOrigin{true, true, false, run});
    const std::string name = "w" + std::to_string(wave);
    h.model.push(sp::call("agent_start", "{\"name\":\"" + name + "\",\"task\":\"step " + std::to_string(wave) + "\"}"));
    h.model.push(sp::say("Next."));
    h.sent.clear();
    (void)h.host->reportTurn("owner", "Agent w finished: step done.");
    rig.jobs().setSpawnOrigin(agent::JobEngine::SpawnOrigin{});
    // this wave's own result names its job: refused by the caps, or past them (no key in this test: the fabric's line)
    const bool refused = has(h.model.last().body, "'" + name + "' did not start: " + kCapped);
    if (wave < 3) {
      c.ok(!refused, "report wave " + std::to_string(wave) + " starts its sub-agent");
    } else {
      c.ok(refused, "the third report wave is refused by the run's caps");
    }
  }
  h.model.push(sp::say("Fine."));
  (void)h.host->say("owner", "go on", "web");
  c.ok(rig.jobs().chatRun("owner") > run, "the next message starts a new run");
  h.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z7\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  caseRuns(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
