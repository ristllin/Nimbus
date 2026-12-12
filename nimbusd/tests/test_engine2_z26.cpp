// test_engine2_z26 - lane E2-Z26, offline (scripted provider, no model call, no network): review repairs of the
// hosted engine 2.
//   (a) item 10: memory.edit's change is on the volume at once: a rig started on the same data dir (no flush, no
//       destructor of the first) no longer has the deleted memory;
//   (b) item 11: a routine the owner aimed at another approved Admin chat delivers there, not in his web chat.
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

void caseMemoryFlush(ndtest::Ctx& c) {
  std::printf("  (a) item 10: memory.edit reaches the volume\n");
  const std::string dir = ndtest::scratchDir("e2z26mem");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = dir;
  opt.embeddings = false;
  opt.embedDims = 64;
  opt.engine = 2;
  std::unique_ptr<nimbusd::NimbusdRig> first(new nimbusd::NimbusdRig(cfg, opt));
  nimbus::orch::VecEntry e;
  e.id = "memz26";
  e.content = "the alarm code is 4417";
  e.vec.assign(64, 3);
  c.ok(first->vectors().add(e, false), "a memory is stored");
  first->flush();   // the memory is on the volume before the edit
  std::string out;
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("owner", nimbus::orch::Role::Admin);
  c.ok(first->editMemoryFor(owner, "delete", "memz26", "", out), "memory.edit deletes it (" + out + ")");
  // The daemon dies with no flush: a second rig reads what is on the volume now.
  nimbusd::NimbusdRig second(cfg, opt);
  bool still = false;
  for (const auto& v : second.vectors().getAll()) still = still || v.id == "memz26";
  c.ok(!still, "after a hard stop the deleted memory stays deleted");
  first.release();   // never flushed: the point of the case (the test process leaks it)
  ndtest::rmTree(dir);
}

struct Out {
  std::string chat, text;
};

void caseOtherAdminChat(ndtest::Ctx& c) {
  std::printf("  (b) item 11: a routine for another Admin chat\n");
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  const std::string dir = ndtest::scratchDir("e2z26admin");
  nimbusd::PosixFiles files(dir + "/mem/files");
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<Out> sent;
  std::unique_ptr<nimbusd::Engine2Host> host;
  nimbusd::HostedLoops loops;
  nimbusd::HostedLoopHooks hooks;
  hooks.fire = [&host](const nimbus::orch::LoopFireRequest& r) { return host->fire(r); };
  hooks.world = [] { return nimbus::orch::deliveryWorld("bot-token-fake", "1001,4242", "1001"); };
  hooks.chatAllowed = [](const std::string& chat) { return chat == "4242"; };
  loops.begin(dir, hooks);
  nimbusd::Engine2Options o;
  o.dataDir = dir;
  o.files = &files;
  o.head = [] { return std::string("anthropic"); };
  o.model = [] { return std::string("claude-haiku-5-5"); };
  o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
  o.key = [] { return std::string("sk-fake-e2z26"); };
  o.utcOffsetMin = [](uint32_t) { return 0; };
  o.dayStartMin = [] { return uint16_t(240); };
  o.deliver = [&sent](const std::string& chat, const std::string& text) { sent.push_back({chat, text}); };
  o.transport = &model;
  o.roleOf = [](const std::string&) { return nimbus::orch::Role::Admin; };   // 4242 is a second owner chat
  o.loops = &loops;
  host.reset(new nimbusd::Engine2Host(o));
  c.eq(host->start(), "", "the host starts with the routines table");
  const uint64_t have = nimbusd::vclock::epoch() % 86400;
  nimbusd::vclock::advance(have <= 12 * 3600 ? 12 * 3600 - have : 86400 - (have - 12 * 3600));
  JsonDocument every;
  deserializeJson(every, R"({"kind":"interval","every_seconds":300})");
  c.ok(loops.create("comet", "say the word COMET", "4242", every.as<JsonObjectConst>(), false, false).ok,
       "the owner's routine aimed at the Admin chat 4242 is stored");
  std::vector<nimbus::orch::LoopRecord> back;
  std::string blob;
  (void)nimbusd::fsutil::readFile(dir + "/loops.json", blob);
  c.ok(nimbus::orch::loadLoops(blob, back) && back.size() == 1 && loops.approve(back[0].id), "...and approved");
  loops.tick(false, nullptr);
  model.push(sp::say("COMET"));
  sent.clear();
  nimbusd::vclock::advance(400);
  loops.tick(false, nullptr);
  bool there = false, home = false;
  for (const Out& s : sent) {
    there = there || (s.chat == "4242" && has(s.text, "COMET"));
    home = home || (s.chat == "owner" && has(s.text, "COMET"));
  }
  c.ok(there && !home, "it delivers in the named chat, not in the owner's web chat");
  host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z26\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  caseMemoryFlush(c);
  caseOtherAdminChat(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
