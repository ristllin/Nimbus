// test_engine2_z30 - lane E2-Z30, offline (scripted provider, no model call, no network): the truth check on the
// hosted engine-2 chat keeps a flagged reply whole (the paid run of 1 Dec: the probe's receipt round replaced the
// reply, once a right answer).
//   (a) a flagged true claim (the write landed this turn): the reply goes out as written, nothing is added, and no
//       second head request is made;
//   (b) a flagged claim on a turn that changed nothing: the reply goes out whole and one true line follows it.
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "nimbus/harness/plain/deliver.h"   // mayOverstateLine, nothingSavedLine (E2-COPYA)
#include "nimbus/harness/plain/texts.h"
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

struct Host {
  std::string dir;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<std::string> sent;
  std::unique_ptr<nimbusd::Engine2Host> host;

  explicit Host(const std::string& d) : dir(d), files(d + "/mem/files") {}

  std::string start() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-e2z30"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.deliver = [this](const std::string&, const std::string& text) { sent.push_back(text); };
    o.spend = [](const nimbus::orch::TurnSpend&, const std::string&) {};
    o.truthKey = [](const std::string& provider) { return provider.empty() ? std::string() : std::string("sk-fake-probe"); };
    o.transport = &model;
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
  size_t probes() const {
    size_t n = 0;
    for (const auto& r : model.requests()) n += has(r.body, "effects_this_turn") ? 1 : 0;
    return n;
  }
  std::string all() const {
    std::string a;
    for (const std::string& s : sent) a += s + "\n";
    return a;
  }
};

const char kFlag[] = "{\"claims_unbacked_action\": true}";

void caseTrueClaim(ndtest::Ctx& c) {
  std::printf("  (a) a flagged true claim goes out as written\n");
  const std::string dir = ndtest::scratchDir("e2z30true");
  Host h(dir);
  c.eq(h.start(), "", "the host starts on a keyed direct head");
  h.model.push(sp::call("write_file", R"({"path":"notes/a.md","content":"milk"})"));
  h.model.push(sp::say("Saved milk to notes/a.md."));
  h.model.push(sp::say(kFlag));   // the probe flags it
  h.model.push(sp::say("A restated reply that must not replace it."));
  (void)h.host->say("owner", "save milk to notes/a.md", "web");
  c.eqi((long)h.probes(), 1, "the probe was asked");
  c.ok(has(h.all(), "Saved milk to notes/a.md."), "the reply goes out as written");
  c.ok(!has(h.all(), "restated"), "nothing replaces it");
  c.ok(has(h.all(), agent::plain::mayOverstateLine()) && !has(h.all(), "write_file"),   // the owner's copy pass
       "E2-Z36: the flagged reply gets the line of what landed");
  c.eqi((long)h.model.requests().size(), 3, "two head requests and the probe, no receipt round");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseNothingChanged(ndtest::Ctx& c) {
  std::printf("  (b) a flagged claim on a turn that changed nothing keeps the reply and adds the truth\n");
  const std::string dir = ndtest::scratchDir("e2z30none");
  Host h(dir);
  c.eq(h.start(), "", "the host starts on a keyed direct head");
  h.model.push(sp::say("Noted: the party now starts at 5pm, and you need 12 chairs."));
  h.model.push(sp::say(kFlag));
  h.model.push(sp::say("Nothing new came through from you on that one."));
  (void)h.host->say("owner", "the party starts at 5pm now, keep that in mind", "web");
  c.ok(has(h.all(), "Noted: the party now starts at 5pm, and you need 12 chairs."), "the reply goes out whole");
  c.ok(has(h.all(), agent::plain::nothingSavedLine()), "the one true line follows it");
  c.ok(!has(h.all(), "Nothing new came through"), "no answer to a receipt replaces it");
  h.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z30\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseTrueClaim(c);
  caseNothingChanged(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
