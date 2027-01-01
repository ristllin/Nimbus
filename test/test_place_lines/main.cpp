// Lane E2-FIX650, item 52: a Virtual Nimbus has no Wi-Fi, no device page and is no device. On 23 Dec 2026 a failed request
// there said "Check the device's Wi-Fi." The line builders ask nimbus/orch/place_text.h now. Two rules:
//   - no line a person gets on an instance names a device or Wi-Fi (the lines built here, and by their source every text of
//     the files that build them);
//   - on a device nothing changes (here, and the copy goldens of test_provider_caps, test_budget_command and the others).
#include <unity.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "nimbus/harness/plain/deliver.h"
#include "nimbus/harness/plain/head_gate.h"
#include "nimbus/orch/budget_command.h"
#include "nimbus/orch/place_text.h"
#include "nimbus/orch/provider_caps.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/spend_ceiling.h"
#include "nimbus/orch/spend_guard.h"
#include "nimbus/orch/voice_route.h"

using namespace nimbus::orch;
namespace plain = agent::plain;
namespace lines = agent::plain::person_lines;

void setUp() {}
void tearDown() { setPlace(Place::Device); }

namespace {
constexpr RefusalWords kWords[] = {RefusalWords::Credit,       RefusalWords::Limit,       RefusalWords::Model,
                                   RefusalWords::KeyOrModel,   RefusalWords::RouterCredit, RefusalWords::RouterPlan,
                                   RefusalWords::RouterLimit,  RefusalWords::RouterHold,  RefusalWords::RouterClamp,
                                   RefusalWords::Key};

void exchangeLines(std::vector<std::string>& out) {
  const std::string who = plain::servicePhraseOf("anthropic");
  for (const bool landed : {false, true}) {
    out.insert(out.end(), {lines::unreachable(who, landed), lines::timedOut(who, landed), lines::serverError(who, 500, landed),
                           lines::busy(who, 429, landed), lines::tooLarge(landed), lines::unreadable(landed),
                           lines::tooLong(landed), lines::blocked(landed), lines::other(who, 418, std::string(), landed),
                           lines::memberOther(who, landed), plain::tooLongLine(landed)});
  }
  for (const RefusalWords w : kWords) {
    out.insert(out.end(), {lines::refused(who, w, 403), lines::standIn(who, w, 403), plain::parkedShortLine("anthropic", w),
                           std::string(refusalWhy(w)), std::string(refusalFix(w))});
  }
  out.insert(out.end(), {lines::cut(), lines::clampLanded(402), lines::memberRefused(who), lines::modelGone(who),
                         plain::noMemoryLine(), plain::noMemoryLandedLine(), plain::messageTooLongLine(),
                         plain::tooManyPartsLine(), plain::nothingSavedLine(), plain::mayOverstateLine(),
                         plain::landedNoteLine(), plain::overBudgetLine("openai"), plain::storageLostLine()});
}

void spendLines(std::vector<std::string>& out) {
  for (const uint32_t month : {uint32_t(0), uint32_t(202612)}) {
    CeilingFacts f;
    f.monthKey = month;
    f.limitMicro = 20000000;
    f.spentMicro = 21000000;
    for (const auto n : {SpendCeiling::Notice::Migration, SpendCeiling::Notice::Freeze, SpendCeiling::Notice::Warn})
      out.push_back(noticeText(n, f));
    out.insert(out.end(), {setupDefaultsText(f.limitMicro), frozenReplyText(f), freezeScreenDetail(f)});
    f.dayStop = true;
    out.push_back(frozenReplyText(f));
  }
  CapFacts c;
  c.provider = "openai";
  c.capMicro = 10000000;
  c.spentMicro = 11000000;
  out.insert(out.end(), {frozenReplyTextOther(), helperNotStartedTextOther(), helperStoppedTextOther(), providerFreezeText(c),
                         providerWarnText(c), dailyWarnText(6000000, 5000000), dayCapText(6000000, 5000000),
                         monthWarnText(6000000, 5000000), std::string(dayStopLine()), std::string(figuresUnreadText()),
                         capsMigrationText({{"openai", 10000000, 1}}, true, 20000000), keyShortAnswer("OpenAI"),
                         keyOrModelShortAnswer("OpenAI")});
  for (const uint8_t paused : {uint8_t(kPauseSpendCeiling), uint8_t(kPauseProviderLimit), uint8_t(kPauseOwner)})
    out.push_back(plain::pausedLine("openai", paused));
  for (const auto s : {plain::AccountStop::NoKey, plain::AccountStop::DayCap, plain::AccountStop::MonthCap})
    out.push_back(plain::accountStopLine(s, true));
  for (const auto cause : {ParkCause::WalletEmpty, ParkCause::NeedsPlan, ParkCause::KeyBudget, ParkCause::Suspended})
    out.insert(out.end(), {std::string(parkCauseWhy(cause)), std::string(parkCauseFix(cause))});
}

void budgetLines(std::vector<std::string>& out) {
  for (const auto a : {BudgetAccess::Group, BudgetAccess::NotOwner, BudgetAccess::ReadOnly}) out.push_back(budgetAccessText(a));
  LimitsView v;
  out.insert(out.end(), {budgetTimingRefusal(0, 0), usageText(v), budgetHelpText(), modelText(ModelFacts{})});
  ModelFacts m;
  m.runsOnHost = "openai";
  out.push_back(modelText(m));
}

// Why a voice note was not heard or a reply not spoken: an instance places these where it says them (lane E2-DAY1).
void voiceLines(std::vector<std::string>& out) {
  const char* const kCodes[] = {"funding_cap_reached", "rate_limited", "credits_held_in_flight", "insufficient_credits",
                                "credits_or_subscription_required", "budget_exceeded", "account_suspended",
                                "insufficient_credits_for_call", "audio_duration_unknown", "upstream_error"};
  for (const char* code : kCodes) {
    out.push_back(placed(voiceRefusalStatus(code).c_str()));
    out.push_back(placed(voiceRefusalWhy(402, code, "").c_str()));
  }
}

std::vector<std::string> everyLine() {
  std::vector<std::string> out;
  exchangeLines(out);
  voiceLines(out);
  spendLines(out);
  budgetLines(out);
  return out;
}

// "device" as a word, "Wi-Fi", or a plug to pull: nothing an instance has.
bool namesADevice(const std::string& s) {
  for (const char* w : {"device", "Device"}) {
    for (size_t at = s.find(w); at != std::string::npos; at = s.find(w, at + 1)) {
      const char after = at + 6 < s.size() ? s[at + 6] : ' ', ahead = at ? s[at - 1] : ' ';
      if (!std::isalnum((unsigned char)after) && after != '_' && !std::isalnum((unsigned char)ahead) && ahead != '_') return true;
    }
  }
  return s.find("Wi-Fi") != std::string::npos || s.find("plug") != std::string::npos;
}

std::string readFile(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path.c_str());
  std::string out;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  std::fclose(f);
  return out;
}

struct Literal {
  std::string text;    // adjacent literals joined, as the compiler joins them
  std::string before;  // the code right before it, no space
};

// Where the comment, #include or character literal that begins at `i` ends (its last character); `i - 1` when none does.
size_t skipped(const std::string& s, size_t i) {
  size_t end = i - 1;
  if (s.compare(i, 2, "//") == 0 || s.compare(i, 8, "#include") == 0) end = s.find('\n', i);
  if (s[i] == '\'') end = s.find('\'', s[i + 1] == '\\' ? i + 3 : i + 2);
  return end == std::string::npos ? s.size() : end;
}

// The literal that opens at `i`, its closing quote left in `i`.
std::string literalAt(const std::string& s, size_t& i) {
  std::string text;
  for (++i; i < s.size() && s[i] != '"'; ++i) {
    if (s[i] == '\\') text += s[i++];
    text += s[i];
  }
  return text;
}

// The string literals of a source file.
std::vector<Literal> literalsOf(const std::string& src) {
  std::vector<Literal> out;
  std::string code;
  bool joined = false;
  for (size_t i = 0; i < src.size(); ++i) {
    const size_t end = skipped(src, i);
    if (end != i - 1) {
      i = end;
    } else if (src[i] == '"') {
      const std::string text = literalAt(src, i);
      if (joined) out.back().text += text;
      else out.push_back({text, code.substr(code.size() > 32 ? code.size() - 32 : 0)});
      joined = true;
    } else if (!std::isspace((unsigned char)src[i]) && src[i] != '\\') {
      joined = false;
      code += src[i];
    }
  }
  return out;
}
}  // namespace

void test_no_line_of_an_instance_names_a_device_or_its_wifi() {
  setPlace(Place::Instance);
  std::string all;
  for (const std::string& s : everyLine()) {
    TEST_ASSERT_FALSE_MESSAGE(namesADevice(s), s.c_str());
    if (all.find(s + "\n") == std::string::npos) all += s + "\n";
  }
  const char* golden = "test/golden/place_lines_instance.txt";
  if (std::getenv("GOLDEN_UPDATE")) {
    FILE* f = std::fopen(golden, "wb");
    std::fwrite(all.data(), 1, all.size(), f);
    std::fclose(f);
  }
  TEST_ASSERT_EQUAL_STRING(readFile(golden).c_str(), all.c_str());
  TEST_ASSERT_EQUAL_STRING("Couldn't reach the AI service (OpenAI). Send your message again in a minute. (ref A01)",
                           lines::unreachable(plain::servicePhraseOf("openai")).c_str());
  TEST_ASSERT_EQUAL_STRING("Couldn't reach the AI service (OpenAI). Try again in a minute. Some of it was done before it stopped: ask "
                           "\"what changed?\" before you send it again. (ref A01)",
                           lines::unreachable(plain::servicePhraseOf("openai"), true).c_str());
  TEST_ASSERT_EQUAL_STRING("Not answered: the access key for OpenAI still needs replacing on your Nimbus page under Assistant > Models.",
                           keyShortAnswer("OpenAI").c_str());
  TEST_ASSERT_EQUAL_STRING("Only the owner can see or change spending limits.", budgetAccessText(BudgetAccess::NotOwner).c_str());
}

// The device's lines are what they were, also after an instance's words were made in the same process.
void test_a_device_keeps_its_words() {
  const std::vector<std::string> first = everyLine();
  setPlace(Place::Instance);
  const std::vector<std::string> other = everyLine();
  setPlace(Place::Device);
  TEST_ASSERT_TRUE(everyLine() == first);
  TEST_ASSERT_EQUAL(first.size(), other.size());
  TEST_ASSERT_EQUAL_STRING("Couldn't reach the AI service (OpenAI). Check the device's Wi-Fi, then send your message again. (ref A01)",
                           lines::unreachable(plain::servicePhraseOf("openai")).c_str());
}

// The class: in the files that build these lines, a text that names a device is always given through placed() (or through a
// function that places its words). A new line cannot forget it. orch_degraded.cpp is not among them: its lines are the
// status card's of a device (radio, plug, card), and no instance builds them.
void test_every_text_that_names_a_device_asks_for_the_place() {
  const std::string core = "lib/core/src/", plainDir = "lib/harness/include/nimbus/harness/plain/";
  for (const std::string& path :
       {plainDir + "deliver.h", plainDir + "head_gate.h", std::string("lib/harness/src/plain_exchange.cpp"),
        std::string("lib/core/include/nimbus/orch/billing_refusal.h"), core + "orch_spend_ceiling.cpp",
        core + "orch_spend_figures.cpp", core + "orch_spend_guard.cpp", core + "orch_provider_caps.cpp",
        core + "orch_provider_park.cpp", core + "orch_budget_command.cpp", core + "orch_budget_text.cpp"}) {
    for (const Literal& l : literalsOf(readFile(path))) {
      if (!namesADevice(l.text)) continue;
      const auto endsWith = [&](const char* with) {
        const std::string w = with;
        return l.before.size() >= w.size() && l.before.compare(l.before.size() - w.size(), w.size(), w) == 0;
      };
      const bool asks = endsWith("placed(") || endsWith("fillLine(") || endsWith("stepped(") || endsWith("stepped(,") ||
                        endsWith("kModelsPlace[]=") || endsWith("kMemberRefusedWords[]=");
      TEST_ASSERT_TRUE_MESSAGE(asks, (path + ": " + l.text).c_str());
    }
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_no_line_of_an_instance_names_a_device_or_its_wifi);
  RUN_TEST(test_a_device_keeps_its_words);
  RUN_TEST(test_every_text_that_names_a_device_asks_for_the_place);
  return UNITY_END();
}
