// test_owner_notices - lane E2-MOV1, offline: what the instance itself has to tell its owner (the monthly limit, a pause,
// a warning, a changed rule) counts as told on Telegram when it went out, not when it was written.
//   (a) the bot is not reached at the start: the page has the notice at once, Telegram as soon as the bot answers, once;
//   (b) a bot that never answers: the page has it once, over every start, and Telegram is not asked at every step;
//   (c) no bot: the page alone, and nothing waits;
//   (d) the pause at the limit goes to the page and to Telegram, once each; the warning before it to the page (lib/core:
//       once, on the first channel);
//   (e) a line of the assistant's own keeps its place in the order, and has its row when it went out;
//   (f) a routine's line (a standing rule holds it) goes to the page and to Telegram;
//   (g) a start at night: the page has the notice at once, Telegram at the end of the owner's quiet hours, and a pause at the limit
//       waits for nothing (E2-CURF).
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "rig.h"
#include "test_util.h"

using namespace nimbusd;

namespace {

const char kTg[] = "424242";
const char kLimit[] = "monthly limit";

void toHour(int hour) {   // on the full hour of this machine's clock
  const std::string now = hosted::localTime((time_t)vclock::epoch(), "%H");
  (void)vclock::advance(((24 + hour - std::atoi(now.c_str())) * 3600 - vclock::epoch() % 3600) % 86400);
}

struct Instance {
  Config cfg;
  std::unique_ptr<NimbusdRig> rig;
  std::vector<std::pair<std::string, std::string>> out;   // what arrived, "owner" the page's
  bool up;
  int tries = 0;

  Instance(const std::string& dir, bool botUp) : up(botUp) {
    NimbusdRig::Options o;
    o.dataDir = dir;
    o.embeddings = false;
    o.embedDims = 64;
    rig.reset(new NimbusdRig(cfg, o));
    rig->setDeliver([this](const std::string& chat, const std::string& t) { out.push_back({chat, t}); });
    rig->setTelegramOut([this](const std::string& chat, const std::string& t) {
      ++tries;
      if (up) out.push_back({chat, t});
      return up;
    });
  }
  void ticks(int n, int seconds) {
    for (int i = 0; i < n; ++i) {
      rig->spendTick();
      (void)vclock::advance(seconds);
    }
  }
  int told(const std::string& chat, const std::string& what) const {
    int n = 0;
    for (const auto& s : out) n += s.first == chat && s.second.find(what) != std::string::npos;
    return n;
  }
  int rows(const std::string& chat, const std::string& what) {
    nimbus::orch::MsgQuery q;
    q.sessionId = chat;
    q.limit = 100;
    int n = 0;
    for (const auto& m : rig->episodic().query(q)) n += m.text.find(what) != std::string::npos;
    return n;
  }
};

// A data folder an earlier release ran on: it owes the notice about the limit.
std::string olderDir(const std::string& tag) {
  const std::string dir = ndtest::scratchDir("notices-" + tag);
  ndtest::rmTree(dir);
  fsutil::mkdirs(dir + "/mem");
  return dir;
}

void caseLater(ndtest::Ctx& c) {
  std::printf("  (a) the bot is reached a while after the start\n");
  const std::string dir = olderDir("later");
  {
    Instance in(dir, false);
    in.ticks(3, 1);
    c.eqi(in.told(kWebChatId, kLimit), 1, "the page has it at once");
    c.eqi(in.told(kTg, kLimit) + in.rows(kTg, kLimit), 0, "Telegram not yet, and its history does not say so");
    in.up = true;
    in.ticks(20, 1);
    c.eqi(in.told(kTg, kLimit), 1, "Telegram once the bot answers");
    c.eqi(in.rows(kTg, kLimit), 1, "with its row");
  }
  {
    Instance in(dir, true);
    in.ticks(20, 30);
    c.ok(in.out.empty(), "a restart tells it to nobody again");
  }
  const std::string cut = olderDir("cut");
  { Instance in(cut, false); in.ticks(3, 1); }
  Instance in(cut, true);
  in.ticks(3, 1);
  c.ok(in.told(kTg, kLimit) == 1 && in.told(kWebChatId, kLimit) == 0, "a restart before the bot answered: Telegram has it from the next start, the page not twice");
  ndtest::rmTree(dir);
  ndtest::rmTree(cut);
}

void caseNever(ndtest::Ctx& c) {
  std::printf("  (b) a bot that never answers\n");
  const std::string dir = olderDir("never");
  int page = 0, tries = 0;
  for (int start = 0; start < 3; ++start) {
    Instance in(dir, false);
    in.ticks(600, 1);
    page += in.told(kWebChatId, kLimit);
    tries = in.tries;
  }
  c.eqi(page, 1, "the page has it, once over three starts");
  c.ok(tries >= 3 && tries <= 12, "ten minutes ask Telegram a few times: " + std::to_string(tries));
  ndtest::rmTree(dir);
}

void caseNoBot(ndtest::Ctx& c) {
  std::printf("  (c) no bot\n");
  unsetenv("TELEGRAM_BOT_TOKEN");
  const std::string dir = olderDir("nobot");
  {
    Instance in(dir, true);
    in.rig->notifyOwnerWords("A rule changed.");
    in.ticks(5, 30);
    c.eqi(in.told(kWebChatId, kLimit) + in.told(kWebChatId, "A rule changed."), 2, "the page has both");
    c.eqi(in.tries, 0, "nothing waits for a Telegram chat");
  }
  setenv("TELEGRAM_BOT_TOKEN", "7001:made-up", 1);
  ndtest::rmTree(dir);
}

void caseLimit(ndtest::Ctx& c) {
  std::printf("  (d) the warning and the pause\n");
  const std::string dir = olderDir("limit");
  Instance in(dir, true);
  in.ticks(2, 1);
  in.out.clear();
  in.up = false;
  in.rig->spendCeiling().commitMicro(17000000);   // 17 of 20 USD
  in.ticks(2, 1);
  c.ok(in.out.size() == 1 && in.out[0].first == kWebChatId, "the page has the warning");
  in.out.clear();
  in.up = false;
  in.rig->spendCeiling().commitMicro(5000000);
  in.ticks(2, 1);
  in.up = true;
  in.ticks(30, 1);
  c.eqi(in.told(kWebChatId, "The assistant is paused"), 1, "the page has the pause once");
  c.eqi(in.told(kTg, "The assistant is paused"), 1, "and Telegram once");
  c.eqi((long)in.out.size(), 2, "and nothing else");
  ndtest::rmTree(dir);
}

void caseOrder(ndtest::Ctx& c) {
  std::printf("  (e) lines of the instance's own\n");
  const std::string dir = olderDir("order");
  Instance in(dir, true);
  in.ticks(2, 1);
  in.out.clear();
  in.up = false;
  in.rig->notifyOwnerWords("First.");
  in.rig->tellTelegram("Second.", /*row=*/false);
  c.eqi(in.told(kWebChatId, "First."), 1, "the page at once");
  in.up = true;
  in.ticks(30, 1);
  c.ok(in.out.size() == 3 && in.out[1] == std::make_pair(std::string(kTg), std::string("First.")) && in.out[2].second == "Second.",
       "Telegram has both, in order, once");
  c.ok(in.rows(kTg, "First.") == 1 && in.rows(kTg, "Second.") == 0, "a row for the one that has one");
  in.tries = 0;
  in.rig->sendOnly(kTg, "Third.");
  c.eqi(in.tries, 1, "a line that is said once goes out once");
  in.up = false;
  in.rig->sendOnly(kTg, "Fourth.");
  c.eqi(in.tries, 3, "and is tried twice when it does not go out");
  ndtest::rmTree(dir);
}

// Lane E2-SAY1: the line is said once, so it goes where the owner is.
void caseRoutine(ndtest::Ctx& c) {
  std::printf("  (f) a routine that a standing rule holds\n");
  const std::string dir = olderDir("routine");
  Instance in(dir, true);
  in.ticks(2, 1);
  in.out.clear();
  (void)nimbus::orch::prefsCommand(in.rig->prefsContext(), "add Never ask about swimming");
  JsonDocument s;
  deserializeJson(s, R"({"kind":"interval","every_seconds":3600})");
  c.ok(in.rig->routines().create("swimming", "Ask about swimming", kWebChatId, s.as<JsonObjectConst>(), false, false).ok, "a routine");
  in.out.clear();
  for (int i = 0; i < 60; ++i) {
    (void)vclock::advance(300);
    in.rig->loopsTick([](bool) {});
    in.ticks(1, 1);
  }
  const std::string line = "Your routine \"swimming\" didn't run";
  c.eqi(in.told(kWebChatId, line), 1, "the page has the line once");
  c.eqi(in.told(kTg, line), 1, "and Telegram once");
  c.eqi(in.told(kTg, "/prefs remove p1"), 1, "with the command that removes the rule");
  ndtest::rmTree(dir);
}

// Lane E2-CURF. The pause is no notice of a start: who reads it knows why nothing answers.
void caseNight(ndtest::Ctx& c) {
  std::printf("  (g) a start at night\n");
  for (const char* ends : {"", "06:30"}) {
    const std::string dir = olderDir("night");
    toHour(2);
    Instance in(dir, true);
    if (*ends) (void)in.rig->updateSettings([ends](HostedSettings& s) { s.quietEnd = ends; });
    in.ticks(8, 1800);   // six o'clock
    c.ok(in.told(kWebChatId, kLimit) == 1 && in.told(kTg, kLimit) == 0, "the page has it, Telegram not yet");
    in.ticks(2, 1800);   // seven
    in.ticks(1, 1);
    c.eqi(in.told(kTg, kLimit), *ends ? 1 : 0, *ends ? "his quiet hours end at half past six: it came" : "at seven neither");
    in.ticks(5, 1800);
    in.ticks(20, 1);
    c.ok(in.told(kTg, kLimit) == 1 && in.rows(kTg, kLimit) == 1, "after nine it is there, once");
    ndtest::rmTree(dir);
  }
  const std::string dir = olderDir("night-pause");
  toHour(12);
  Instance in(dir, true);
  in.ticks(2, 1);
  toHour(2);
  in.rig->spendCeiling().commitMicro(25000000);
  in.ticks(3, 1);
  c.eqi(in.told(kTg, "The assistant is paused"), 1, "a pause at the limit is told at night too");
  ndtest::rmTree(dir);
  // The first night, and the month's limit is reached before the morning: the message that waits holds no pause back.
  const std::string first = olderDir("night-first");
  toHour(2);
  Instance moved(first, true);
  moved.ticks(3, 1);
  c.eqi(moved.told(kTg, ""), 0, "started at night: nothing came yet");
  moved.rig->spendCeiling().commitMicro(25000000);
  moved.ticks(4, 1);
  c.ok(moved.told(kTg, "paused") >= 1 && moved.told(kWebChatId, "paused") >= 1, "the limit is reached in that night: he reads at once that the assistant is paused");
  const int told = moved.told(kTg, "");
  moved.ticks(20, 1800);
  c.eqi(moved.told(kTg, ""), told, "and in the morning nothing of it again");
  ndtest::rmTree(first);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_owner_notices\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "CUMULO_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  setenv("TELEGRAM_BOT_TOKEN", "7001:made-up", 1);
  setenv("NIMBUSD_TG_CHAT_ID", kTg, 1);
  toHour(12);   // at night a notice waits on Telegram
  caseLater(c);
  caseNever(c);
  caseNoBot(c);
  caseLimit(c);
  caseOrder(c);
  caseRoutine(c);
  caseNight(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
