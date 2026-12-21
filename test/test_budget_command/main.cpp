#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "nimbus/orch/budget_command.h"
#include "nimbus/orch/command.h"
#include "nimbus/orch/provider_caps.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/spend_ceiling.h"
#include "nimbus/orch/settings_table.h"   // E2-SET1: confirmWords

// The owner's spending commands (lane BUD, owner request 26 Oct 2026: with every
// provider paused the device was mute until the 1st unless the web page was in reach).
// The parse, the bounds (a raise of more than 10x or above 250 USD needs "force"), the
// confirm window (2 minutes, the same chat, anything else cancels), who may run them
// (owner chats, never a group, no change by voice), the plan's stated effects (the
// spend rules re-run on the changed limits), and the class rule behind every pause
// notice: the command it ends with, sent as written, is accepted and lifts that pause.

using namespace nimbus::orch;

void setUp() {
  setenv("TZ", "UTC0", 1);
  tzset();
  installBudgetCommands(true);   // the device build (src/agent/budget_command.cpp)
}
void tearDown() {}

namespace {
constexpr uint64_t kUsd = 1000000ULL;
constexpr uint64_t kCent = 10000ULL;

// Lumi's shape on 26 Oct: provider limits set, the overall ceiling off, Anthropic and
// OpenAI at their limits, Mistral uncapped.
LimitsView lumiView() {
  LimitsView v;
  v.loaded = true;
  v.limitMicro = 20 * kUsd;
  v.ownerSet = false;
  v.active = false;
  v.frozen = false;
  v.monthKey = 202610;
  v.resetsOn = "1 November";
  v.spentMicro = 37700 * kCent;
  v.dailyWarnMicro = 5 * kUsd;
  v.todayMicro = 120 * kCent;
  v.rows = {{"anthropic", 250 * kUsd, 29682 * kCent, true, "1 November"},
            {"openai", 75 * kUsd, 7705 * kCent, true, "1 November"},
            {"mistral", 0, 313 * kCent, false, "1 November"}};
  v.pauses = {{"anthropic", kPauseProviderLimit, 0}, {"openai", kPauseProviderLimit, 0}};
  return v;
}

// A new device: the default 20 USD ceiling, no provider limits.
LimitsView defaultView(uint64_t spentMicro) {
  LimitsView v;
  v.loaded = true;
  v.limitMicro = 20 * kUsd;
  v.active = true;
  v.monthKey = 202610;
  v.resetsOn = "1 November";
  v.spentMicro = spentMicro;
  v.frozen = spentMicro >= v.limitMicro;
  if (v.frozen) v.pauses = {{"*", kPauseSpendCeiling, 0}};
  return v;
}

BudgetRequest set(const char* target, uint64_t micro, bool force = false) {
  BudgetRequest r;
  r.verb = BudgetVerb::Set;
  r.target = target;
  r.micro = micro;
  r.force = force;
  return r;
}

// A plan the confirm window can hold: `req` with an Ok (or a refused) verdict.
BudgetPlan planOf(const BudgetRequest& req, bool ok = true) {
  BudgetPlan p;
  p.req = req;
  p.verdict = ok ? BudgetVerdict::Ok : BudgetVerdict::Refused;
  return p;
}

bool printable(const std::string& s) {
  for (char ch : s)
    if (!(ch == '\n' || (ch >= 0x20 && ch < 0x7f))) return false;
  return true;
}

std::string slurp(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
}  // namespace

// ---- the parse ---------------------------------------------------------------------

static void test_the_parse_reads_every_form() {
  TEST_ASSERT_TRUE(parseBudgetArgs("").verb == BudgetVerb::Show);
  TEST_ASSERT_TRUE(parseBudgetArgs("   ").verb == BudgetVerb::Show);
  TEST_ASSERT_TRUE(parseBudgetArgs("confirm").verb == BudgetVerb::Confirm);
  TEST_ASSERT_TRUE(parseBudgetArgs("CONFIRM").verb == BudgetVerb::Confirm);
  TEST_ASSERT_TRUE(parseBudgetArgs("cancel").verb == BudgetVerb::Cancel);
  TEST_ASSERT_TRUE(parseBudgetArgs("help").verb == BudgetVerb::Help);
  BudgetRequest r = parseBudgetArgs("anthropic 70");
  TEST_ASSERT_TRUE(r.verb == BudgetVerb::Set);
  TEST_ASSERT_EQUAL_STRING("anthropic", r.target.c_str());
  TEST_ASSERT_EQUAL_UINT64(70 * kUsd, r.micro);
  TEST_ASSERT_FALSE(r.force);
  r = parseBudgetArgs("  Anthropic   $70.5  usd  force ");
  TEST_ASSERT_TRUE(r.verb == BudgetVerb::Set);
  TEST_ASSERT_EQUAL_UINT64(70500000ULL, r.micro);
  TEST_ASSERT_TRUE(r.force);
  TEST_ASSERT_EQUAL_UINT64(1234500000ULL, parseBudgetArgs("all 1234.50usd").micro);
  TEST_ASSERT_EQUAL_STRING("zai", parseBudgetArgs("Z.ai 10").target.c_str());
  TEST_ASSERT_EQUAL_STRING("all", parseBudgetArgs("ALL 30").target.c_str());
  r = parseBudgetArgs("openai off");
  TEST_ASSERT_TRUE(r.verb == BudgetVerb::Off);
  TEST_ASSERT_EQUAL_STRING("openai", r.target.c_str());
  for (const char* t : {"cumulo", "openai", "anthropic", "mistral", "zai", "custom", "tavily"})
    TEST_ASSERT_EQUAL_STRING(t, budgetTargetSlug(t).c_str());
}

static void test_the_parse_refuses_with_plain_words() {
  struct Case { const char* args; const char* words; };
  const Case cases[] = {
      {"claude 70", "no AI service called \"claude\""},
      {"anthropic", "Add the new monthly limit"},
      {"anthropic 1,000", "without commas"},
      {"anthropic 70.123", "isn't an amount"},
      {"anthropic -5", "isn't an amount"},
      {"anthropic 70.", "isn't an amount"},
      {"anthropic seventy", "isn't an amount"},
      {"anthropic 70 please", "Only the word yes"},
      {"anthropic 70 force now", "Only the word yes"},
      {"anthropic off now", "To remove a limit, send /budget anthropic off"},
      {"all off", "only be turned off on the device's web page"},
      {"confirm now", "no AI service called"},
  };
  for (const Case& c : cases) {
    const BudgetRequest r = parseBudgetArgs(c.args);
    TEST_ASSERT_TRUE_MESSAGE(r.verb == BudgetVerb::Error, c.args);
    TEST_ASSERT_TRUE_MESSAGE(r.error.find(c.words) != std::string::npos, (std::string(c.args) + " -> " + r.error).c_str());
    TEST_ASSERT_TRUE(printable(r.error));
  }
  // A quoted word is cut and made printable: a control byte never reaches the reply.
  const BudgetRequest r = parseBudgetArgs("ab\x01" "cdefghijklmnopqrstuvwxyz 5");
  TEST_ASSERT_TRUE(printable(r.error));
  TEST_ASSERT_TRUE(r.error.find("klmnopqrstuvwxyz") == std::string::npos);
}

// Every amount in cents, written back the way a reply writes it, parses to itself.
static void test_every_amount_round_trips_through_the_command_text() {
  for (uint64_t cents = 1; cents <= 30000; cents += (cents < 300 ? 1 : 37)) {
    const BudgetRequest r = set("mistral", cents * kCent, (cents % 2) == 0);
    const std::string cmd = budgetCommandText(r);
    const Command c = parseCommand(cmd);
    TEST_ASSERT_EQUAL_STRING("budget", c.verb.c_str());
    const BudgetRequest back = parseBudgetArgs(c.args);
    TEST_ASSERT_TRUE_MESSAGE(back.verb == BudgetVerb::Set, cmd.c_str());
    TEST_ASSERT_EQUAL_UINT64(r.micro, back.micro);
    TEST_ASSERT_EQUAL(r.force, back.force);
  }
  uint64_t m = 0;
  TEST_ASSERT_TRUE(parseUsdAmount("99999999999999", m));   // saturates, refused by the plan
  TEST_ASSERT_TRUE(m > BudgetBounds::kMaxMicro);
}

// ---- the bounds ---------------------------------------------------------------------

// The rule over a grid: a raise needs "force" exactly when it is more than 10x the
// current limit or above 250 USD; a new limit, a lower one and an equal one never do.
static void test_force_is_needed_exactly_for_a_big_raise() {
  const uint64_t grid[] = {0, 1 * kUsd, 5 * kUsd, 20 * kUsd, 24999 * kCent, 25 * kUsd, 200 * kUsd,
                           250 * kUsd, 25001 * kCent, 251 * kUsd, 500 * kUsd, 2500 * kUsd, 100000 * kUsd};
  for (uint64_t from : grid) {
    for (uint64_t to : grid) {
      if (to == 0) continue;
      const bool expect = from > 0 && to > from && (to > 10 * from || to > 250 * kUsd);
      TEST_ASSERT_EQUAL_MESSAGE(expect, budgetNeedsForce(from, to), (std::to_string(from) + "->" + std::to_string(to)).c_str());
      LimitsView v = defaultView(0);
      v.ownerSet = true;   // an owner-set ceiling stays on: the bounds alone decide here
      v.rows = {{"anthropic", from, 0, false, "1 November"}};
      const BudgetPlan plain = planBudgetChange(set("anthropic", to), v);
      if (from == to) {
        TEST_ASSERT_TRUE(plain.verdict == BudgetVerdict::Unchanged);
        continue;
      }
      TEST_ASSERT_TRUE(plain.verdict == (expect ? BudgetVerdict::NeedsForce : BudgetVerdict::Ok));
      TEST_ASSERT_TRUE(planBudgetChange(set("anthropic", to, true), v).verdict == BudgetVerdict::Ok);
    }
  }
  // Exactly 10x is not "more than 10x".
  TEST_ASSERT_FALSE(budgetNeedsForce(7 * kUsd, 70 * kUsd));
  TEST_ASSERT_TRUE(budgetNeedsForce(7 * kUsd, 7001 * kCent));
}

static void test_the_bounds_hold_even_with_force() {
  LimitsView v = defaultView(0);
  BudgetPlan p = planBudgetChange(set("anthropic", 99 * kCent, true), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Refused);
  TEST_ASSERT_TRUE(p.why.find("lowest monthly limit you can set is $1.00") != std::string::npos);
  p = planBudgetChange(set("all", 100001 * kUsd, true), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Refused);
  TEST_ASSERT_TRUE(p.why.find("highest monthly limit you can set is $100000.00") != std::string::npos);
  p = planBudgetChange(set("all", 100000 * kUsd, true), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  // The force refusal names the exact command that would pass.
  v.rows = {{"anthropic", 50 * kUsd, 0, false, ""}};
  p = planBudgetChange(set("anthropic", 501 * kUsd), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::NeedsForce);
  TEST_ASSERT_TRUE(p.why.find("send /budget anthropic 501 yes.") != std::string::npos);
  // A device that is not loaded refuses every change.
  LimitsView cold;
  p = planBudgetChange(set("anthropic", 70 * kUsd), cold);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Refused);
  TEST_ASSERT_TRUE(p.why.find("can't be changed yet") != std::string::npos);
}

// ---- the plan's stated effects -------------------------------------------------------

static void test_raising_a_paused_provider_resumes_it() {
  const LimitsView v = lumiView();
  BudgetPlan p = planBudgetChange(set("anthropic", 400 * kUsd, true), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(p.targetFrozenBefore);
  TEST_ASSERT_FALSE(p.targetFrozenAfter);
  TEST_ASSERT_FALSE(p.overallActiveAfter);   // other limits remain: the ceiling stays off
  const std::string text = proposalText(p, v);
  TEST_ASSERT_TRUE(text.find("Change the Anthropic monthly limit from $250.00 to $400.00?") == 0);
  TEST_ASSERT_TRUE(text.find("Anthropic spend so far: $296.82.") != std::string::npos);
  TEST_ASSERT_TRUE(text.find("The assistant can use Anthropic again once you confirm.") != std::string::npos);
  TEST_ASSERT_TRUE(text.find("Send /budget confirm within 2 minutes") != std::string::npos);
  // Still under this month's spend: it says the pause stays.
  p = planBudgetChange(set("anthropic", 290 * kUsd, true), v);
  TEST_ASSERT_TRUE(p.targetFrozenAfter);
  TEST_ASSERT_TRUE(proposalText(p, v).find("stays paused: this month's spending is already over the new limit") !=
                   std::string::npos);
  // Out of credit as well: the limit is lifted but the other pause is named.
  LimitsView credit = v;
  credit.pauses[0].parkKind = (uint8_t)ParkKind::Billing;
  p = planBudgetChange(set("anthropic", 400 * kUsd, true), credit);
  // E2-COPYA: a billing park with no HTTP 402 is never "out of credit" (the one cause decision).
  TEST_ASSERT_TRUE_MESSAGE(proposalText(p, credit).find("stays paused for another reason: account refusing requests") !=
                               std::string::npos,
                           proposalText(p, credit).c_str());
}

static void test_lowering_a_limit_under_the_spend_pauses_it() {
  const LimitsView v = lumiView();
  const BudgetPlan p = planBudgetChange(set("mistral", 2 * kUsd), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_FALSE(p.targetFrozenBefore);
  TEST_ASSERT_TRUE(p.targetFrozenAfter);
  TEST_ASSERT_TRUE(proposalText(p, v).find("Set a monthly limit of $2.00 for Mistral?") == 0);
  TEST_ASSERT_TRUE(proposalText(p, v).find("The assistant stops using Mistral once you confirm.") != std::string::npos);
  TEST_ASSERT_TRUE(appliedText(p, v).find("The assistant stops using Mistral now.") != std::string::npos);
}

// Removing the last provider limit turns the default ceiling back on: with this month's
// spend over it, every provider pauses, and the proposal says so before the confirm.
static void test_removing_the_last_limit_says_the_ceiling_returns() {
  LimitsView v = lumiView();
  v.rows[1].capMicro = 0;
  v.rows[1].frozen = false;
  v.pauses.pop_back();
  const BudgetPlan p = planBudgetChange([] { BudgetRequest r; r.verb = BudgetVerb::Off; r.target = "anthropic"; return r; }(), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_FALSE(p.overallActiveBefore);
  TEST_ASSERT_TRUE(p.overallActiveAfter);
  TEST_ASSERT_TRUE(p.overallFrozenAfter);
  const std::string text = proposalText(p, v);
  TEST_ASSERT_TRUE(text.find("Remove the Anthropic monthly limit of $250.00?") == 0);
  TEST_ASSERT_TRUE(text.find("Anthropic stays paused: this month's limit for everything is reached.") != std::string::npos);
  TEST_ASSERT_TRUE(text.find("your $20.00 limit for everything applies again, and this month's spending is over it, "
                             "so the assistant pauses once you confirm.") != std::string::npos);
  // Off with no limit: nothing to change.
  BudgetRequest off;
  off.verb = BudgetVerb::Off;
  off.target = "mistral";
  TEST_ASSERT_TRUE(planBudgetChange(off, v).verdict == BudgetVerdict::Unchanged);
}

// Lane E2-SPD1: the daily cap through /budget day (and the assistant's proposal, which is the same plan): set,
// raised, lowered and removed, each with today's pause before and after; the monthly cap off stays web-only; the
// confirm applies only the effect shown; /usage names the cap and the stop.
static void test_the_daily_cap_plans() {
  TEST_ASSERT_EQUAL_STRING("day", budgetTargetSlug("Day").c_str());
  BudgetRequest r = parseBudgetArgs("day 10");
  TEST_ASSERT_TRUE(r.verb == BudgetVerb::Set && r.target == "day" && r.micro == 10 * kUsd);
  TEST_ASSERT_TRUE(parseBudgetArgs("day off").verb == BudgetVerb::Off);
  TEST_ASSERT_TRUE(parseBudgetArgs("all off").verb == BudgetVerb::Error);   // the monthly cap off: web only
  LimitsView v = defaultView(3 * kUsd);
  v.todayMicro = 12 * kUsd;
  v.dayCapMicro = 10 * kUsd;
  v.dayStop = true;
  // Raised over today's spend: paid calls resume once confirmed.
  BudgetPlan p = planBudgetChange(set("day", 15 * kUsd), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(p.day && !p.overall);
  TEST_ASSERT_TRUE(p.targetFrozenBefore && !p.targetFrozenAfter);
  TEST_ASSERT_EQUAL_STRING("Change the daily cap from $10.00 to $15.00?\nSpend so far today: $12.00.\nThe assistant "
                           "can answer again once you confirm.\nSend /budget confirm within 2 minutes to apply it. Any "
                           "other message cancels it.",
                           proposalText(p, v).c_str());
  TEST_ASSERT_EQUAL_STRING("Done. The daily cap is now $15.00 (it was $10.00).\nThe assistant can answer again now.",
                           appliedText(p, v).c_str());
  TEST_ASSERT_EQUAL_STRING("Daily cap changed from $10.00 to $15.00", changeSummary(p).c_str());
  TEST_ASSERT_TRUE(samePlannedEffect(p, planBudgetChange(set("day", 15 * kUsd), v)));
  // The same request on another state (today's spend passed it meanwhile) is not the effect shown.
  LimitsView later = v;
  later.todayMicro = 16 * kUsd;
  TEST_ASSERT_FALSE(samePlannedEffect(p, planBudgetChange(set("day", 15 * kUsd), later)));
  // Removed.
  BudgetRequest off = parseBudgetArgs("day off");
  p = planBudgetChange(off, v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_EQUAL_STRING("Daily cap of $10.00 removed", changeSummary(p).c_str());
  TEST_ASSERT_TRUE(proposalText(p, v).find("Remove the daily cap of $10.00?") == 0);
  // None to remove; the same value; under the floor; a big raise needs yes.
  LimitsView none = defaultView(0);
  TEST_ASSERT_TRUE(planBudgetChange(off, none).verdict == BudgetVerdict::Unchanged);
  TEST_ASSERT_TRUE(planBudgetChange(set("day", 10 * kUsd), v).verdict == BudgetVerdict::Unchanged);
  p = planBudgetChange(set("day", 50 * kCent), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Refused);
  TEST_ASSERT_EQUAL_STRING("The lowest daily cap you can set is $1.00.", p.why.c_str());
  TEST_ASSERT_TRUE(planBudgetChange(set("day", 300 * kUsd), v).verdict == BudgetVerdict::NeedsForce);
  // A new cap under today's spend pauses at once (once confirmed: the plan states it).
  LimitsView spent = none;
  spent.todayMicro = 3 * kUsd;
  p = planBudgetChange(set("day", 2 * kUsd), spent);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok && p.targetFrozenAfter);
  TEST_ASSERT_TRUE(proposalText(p, spent).find("Today's spending is already at or over it, so the assistant pauses "
                                               "until midnight once you confirm.") != std::string::npos);
  // The monthly cap removed from a chat: refused, the web page only.
  BudgetRequest allOff;
  allOff.verb = BudgetVerb::Off;
  allOff.target = "all";
  p = planBudgetChange(allOff, defaultView(0));
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Refused);
  // /usage names the cap and today's stop, and the command that lifts it.
  const std::string usage = usageText(v);
  TEST_ASSERT_TRUE(usage.find("Today: $12.00; your daily cap of $10.00 is reached until midnight.") != std::string::npos);
  TEST_ASSERT_TRUE(usage.find("Paused now: everything until midnight, because your daily cap is reached.") !=
                   std::string::npos);
  TEST_ASSERT_TRUE(usage.find("To raise today's cap, send /budget day 18 and then /budget confirm") != std::string::npos);
  // The state JSON carries the figures into the view.
  LimitsView j;
  TEST_ASSERT_TRUE(limitsViewFromJson("{\"loaded\":true,\"limitCents\":2000,\"dayCapCents\":1000,\"monthWarnCents\":700,"
                                      "\"stop\":\"day\",\"todayCents\":1200}",
                                      j));
  TEST_ASSERT_EQUAL_UINT64(10 * kUsd, j.dayCapMicro);
  TEST_ASSERT_EQUAL_UINT64(7 * kUsd, j.monthWarnMicro);
  TEST_ASSERT_TRUE(j.dayStop);
}

// Lane E2-SPD1: who may change a figure from a turn (the product rule the device binds), and the assistant's cap
// raise: the same plan /budget makes, waiting only for a typed confirm from that chat; a confirm with no proposal, or
// from another chat, applies nothing.
// Lane E2-SPD1: the device's order for the assistant's cap change: plan, send the proposal, then offer it (only when
// it was sent).
BudgetPlan offerFrom(BudgetConfirm& c, const BudgetRequest& req, const LimitsView& v, uint64_t ms, int64_t at,
                     bool sent = true) {
  const BudgetPlan p = planBudgetChange(req, v);
  offerAssistantCap(c, "1001", p, sent, ms, at);
  return p;
}

static void test_the_assistant_proposes_and_only_a_typed_confirm_applies() {
  TEST_ASSERT_TRUE(spendChangeAllowed("1001", false));
  TEST_ASSERT_TRUE(spendChangeAllowed("web", false));
  TEST_ASSERT_TRUE(spendChangeAllowed("serial", false));
  TEST_ASSERT_FALSE(spendChangeAllowed("1001", true));     // a Telegram voice note
  TEST_ASSERT_FALSE(spendChangeAllowed("voice", false));   // hold-to-talk
  TEST_ASSERT_FALSE(spendChangeAllowed("-100200", false)); // a group
  TEST_ASSERT_FALSE(spendChangeAllowed("", false));        // no chat
  // Spoken: a Telegram voice note's turn, or a Telegram chat outside a turn (the device cannot tell: refused).
  TEST_ASSERT_TRUE(spendTurnSpoken("1001", true, true));
  TEST_ASSERT_TRUE(spendTurnSpoken("1001", false, false));
  TEST_ASSERT_FALSE(spendTurnSpoken("1001", true, false));
  TEST_ASSERT_FALSE(spendTurnSpoken("web", false, false));
  TEST_ASSERT_FALSE(spendTurnSpoken("serial", false, false));
  // The web page's fields: 0 = none or the built-in warning; a cap from 1 USD, a warning from 1 cent; the rest refused.
  uint64_t m = 7;
  TEST_ASSERT_TRUE(parseFigureCents(true, "0", m) && m == 0);
  TEST_ASSERT_TRUE(parseFigureCents(true, "100", m) && m == 1 * kUsd);
  TEST_ASSERT_FALSE(parseFigureCents(true, "99", m));
  TEST_ASSERT_TRUE(parseFigureCents(false, "1", m) && m == 1 * kCent);
  for (const char* bad : {"", "1,5", "1.5", "-5", "abc"}) TEST_ASSERT_FALSE_MESSAGE(parseFigureCents(false, bad, m), bad);
  LimitsView v = defaultView(3 * kUsd);
  v.dayCapMicro = 10 * kUsd;
  v.todayMicro = 12 * kUsd;
  v.dayStop = true;
  BudgetConfirm c;
  BudgetPlan shown;
  BudgetConfirm::Ended why;
  TEST_ASSERT_FALSE(c.take("1001", 1000, 0, shown, why));   // nothing proposed: nothing applies
  BudgetPlan p = offerFrom(c, assistantCapRequest(/*day=*/true, 15 * kUsd), v, 1000, 0);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok && p.day && p.toMicro == 15 * kUsd);
  TEST_ASSERT_TRUE(c.waiting());
  TEST_ASSERT_TRUE(proposalText(p, v).find("Send /budget confirm within 2 minutes") != std::string::npos);
  TEST_ASSERT_FALSE(c.take("web", 2000, 0, shown, why));   // another chat: dropped
  TEST_ASSERT_FALSE(c.waiting());
  // Dated by the device as it sends the proposal: a Telegram confirm sent BEFORE it (already on its way in the same
  // poll page) applies nothing; one sent after it within the window applies.
  const int64_t sentAt = 1797877000;
  p = offerFrom(c, assistantCapRequest(true, 15 * kUsd), v, 3000, sentAt);
  TEST_ASSERT_FALSE(c.take("1001", 3500, sentAt - 5, shown, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::OutOfOrder);
  p = offerFrom(c, assistantCapRequest(true, 15 * kUsd), v, 3600, sentAt + 10);
  TEST_ASSERT_TRUE(c.take("1001", 4000, sentAt + 20, shown, why));
  // The day's re-plan refusal names the day, not the month.
  LimitsView moved = v;
  moved.todayMicro = 16 * kUsd;
  TEST_ASSERT_TRUE(replanRefusedText(planBudgetChange(shown.req, moved)).find("today's spending") != std::string::npos);
  TEST_ASSERT_TRUE(samePlannedEffect(shown, planBudgetChange(shown.req, v)));
  // The monthly ceiling off from the chat: refused, nothing waits.
  p = offerFrom(c, assistantCapRequest(false, 0), v, 5000, 0);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Refused);
  TEST_ASSERT_FALSE(c.waiting());
  // A big raise needs yes: refused as it stands, nothing waits (the owner can type it himself).
  p = offerFrom(c, assistantCapRequest(true, 300 * kUsd), v, 6000, 0);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::NeedsForce);
  TEST_ASSERT_TRUE(p.why.find("a day") != std::string::npos);
  TEST_ASSERT_FALSE(c.waiting());
  // A proposal that did not go out (the reply queue full, the line refused) leaves nothing to confirm, and cancels the
  // change that chat had waiting: a typed confirm applies nothing the owner never saw.
  offerFrom(c, assistantCapRequest(true, 15 * kUsd), v, 7000, sentAt + 100);
  TEST_ASSERT_TRUE(c.waiting());
  // One change at a time: the device sees this chat's change waiting and proposes no second one (another chat's
  // waiting change is not this chat's).
  TEST_ASSERT_TRUE(c.waitingFor("1001"));
  TEST_ASSERT_FALSE(c.waitingFor("web"));
  offerFrom(c, assistantCapRequest(true, 20 * kUsd), v, 7100, sentAt + 110, /*sent=*/false);
  TEST_ASSERT_FALSE(c.waiting());
  TEST_ASSERT_FALSE(c.take("1001", 7200, sentAt + 120, shown, why));
  offerFrom(c, assistantCapRequest(true, 20 * kUsd), v, 7300, 0, /*sent=*/false);
  TEST_ASSERT_FALSE(c.take("1001", 7400, 0, shown, why));
  // Raising the monthly limit for everything past this month's spend while today's cap is reached: the assistant stays
  // paused until midnight, never "can answer again" (the daily cap still holds).
  LimitsView both = defaultView(21 * kUsd);   // this month over the default 20 USD
  both.dayCapMicro = 10 * kUsd;
  both.todayMicro = 12 * kUsd;
  const BudgetPlan raise = planBudgetChange(set("all", 40 * kUsd), both);
  TEST_ASSERT_TRUE(raise.verdict == BudgetVerdict::Ok && raise.overallFrozenBefore && !raise.overallFrozenAfter);
  const std::string said = proposalText(raise, both);
  TEST_ASSERT_TRUE_MESSAGE(said.find("stays paused until midnight (today's cap)") != std::string::npos,
                           said.c_str());
  TEST_ASSERT_TRUE_MESSAGE(said.find("can answer again") == std::string::npos, said.c_str());
  both.todayMicro = 9 * kUsd;   // under the cap: the usual line
  TEST_ASSERT_TRUE(proposalText(planBudgetChange(set("all", 40 * kUsd), both), both).find("can answer again") !=
                   std::string::npos);
}

static void test_the_overall_ceiling_plans() {
  // Raised over the spend: paid calls resume.
  LimitsView v = defaultView(2013 * kCent);
  BudgetPlan p = planBudgetChange(set("all", 31 * kUsd), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(p.overallFrozenBefore);
  TEST_ASSERT_FALSE(p.overallFrozenAfter);
  TEST_ASSERT_TRUE(proposalText(p, v).find("Change the monthly limit for everything from $20.00 to $31.00?") == 0);
  TEST_ASSERT_TRUE(appliedText(p, v).find("Done. The monthly limit for everything is now $31.00 (it was $20.00).\n"
                                          "The assistant can answer again now.") == 0);
  // Turned on while provider limits keep it off: over the spend, every provider pauses.
  const LimitsView lumi = lumiView();
  p = planBudgetChange(set("all", 30 * kUsd), lumi);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);   // turning a ceiling on never needs force
  TEST_ASSERT_TRUE(p.overallFrozenAfter);
  const std::string text = proposalText(p, lumi);
  TEST_ASSERT_TRUE(text.find("Turn on a monthly limit of $30.00 for everything?") == 0);
  TEST_ASSERT_TRUE(text.find("so the assistant pauses once you confirm") != std::string::npos);
  TEST_ASSERT_TRUE(text.find("The limits you set for single AI services stay too.") != std::string::npos);
  // A provider raise while the overall ceiling holds says every provider stays paused.
  LimitsView both = defaultView(2013 * kCent);
  both.ownerSet = true;   // with provider limits set, only an owner-set ceiling stays on
  both.rows = {{"mistral", 5 * kUsd, 1 * kUsd, false, "1 November"}};
  p = planBudgetChange(set("mistral", 8 * kUsd), both);
  TEST_ASSERT_TRUE(proposalText(p, both).find("Everything stays paused: this month's limit for everything is reached. "
                                              "To raise it, send /budget all 31 and then /budget confirm.") !=
                   std::string::npos);
  // Same value: unchanged.
  LimitsView owner = defaultView(0);
  owner.ownerSet = true;
  TEST_ASSERT_TRUE(planBudgetChange(set("all", 20 * kUsd), owner).verdict == BudgetVerdict::Unchanged);
}

// ---- the class rule behind every pause notice ---------------------------------------

// For every pause shape (a cap and a count at or over it), the command the notice ends
// with parses to a Set of an amount over the count, passes the bounds without a second
// word unless the command carries it, and the plan on that state says the pause lifts.
static void test_every_pause_notice_ends_with_a_command_that_lifts_it() {
  const uint64_t caps[] = {1 * kUsd, 2 * kUsd, 10 * kUsd, 20 * kUsd, 50 * kUsd, 99 * kUsd, 100 * kUsd,
                           249 * kUsd, 250 * kUsd, 1000 * kUsd, 99999 * kUsd};
  const uint64_t overs[] = {0, 1 * kCent, 13 * kCent, 1 * kUsd, 7 * kUsd, 46 * kUsd, 300 * kUsd, 5000 * kUsd};
  for (uint64_t cap : caps) {
    for (uint64_t over : overs) {
      const uint64_t spent = cap + over;
      CapFacts f;
      f.provider = "anthropic";
      f.capMicro = cap;
      f.spentMicro = spent;
      f.periodKey = 2026 * 12 + 9;
      const std::string notice = providerFreezeText(f);
      std::smatch m;
      TEST_ASSERT_TRUE_MESSAGE(std::regex_search(notice, m, std::regex(R"re(Reply (/budget [^ ]+ [0-9.]+( yes)?) and then /budget confirm to raise its monthly limit to \$[0-9.]+\.$)re")),
                               notice.c_str());
      const Command c = parseCommand(m[1].str());
      const BudgetRequest r = parseBudgetArgs(c.args);
      TEST_ASSERT_TRUE(r.verb == BudgetVerb::Set);
      LimitsView v = defaultView(0);
      v.rows = {{"anthropic", cap, spent, true, "1 November"}};
      const BudgetPlan p = planBudgetChange(r, v);
      if (spent >= BudgetBounds::kMaxMicro) {
        TEST_ASSERT_TRUE(p.targetFrozenAfter);   // nothing within the bounds lifts it
        continue;
      }
      TEST_ASSERT_TRUE_MESSAGE(p.verdict == BudgetVerdict::Ok, notice.c_str());
      TEST_ASSERT_FALSE_MESSAGE(p.targetFrozenAfter, notice.c_str());
      // The overall ceiling's notice, the same rule.
      CeilingFacts cf;
      cf.limitMicro = cap;
      cf.spentMicro = spent;
      cf.monthKey = 202610;
      const std::string all = freezeNoticeText(cf);
      TEST_ASSERT_TRUE_MESSAGE(std::regex_search(all, m, std::regex(R"re(Reply (/budget all [0-9.]+( yes)?) and then /budget confirm to raise the limit to \$[0-9.]+\. Or raise it on the device's web page under Assistant > Usage\.$)re")),
                               all.c_str());
      LimitsView g = defaultView(0);
      g.ownerSet = true;
      g.limitMicro = cap;
      g.spentMicro = spent;
      g.frozen = true;
      const BudgetPlan pa = planBudgetChange(parseBudgetArgs(parseCommand(m[1].str()).args), g);
      TEST_ASSERT_TRUE_MESSAGE(pa.verdict == BudgetVerdict::Ok, all.c_str());
      TEST_ASSERT_FALSE_MESSAGE(pa.overallFrozenAfter, all.c_str());
    }
  }
  // A build that does not answer the commands (the hosted instance) names none.
  installBudgetCommands(false);
  CapFacts hf;
  hf.provider = "anthropic";
  hf.capMicro = 50 * kUsd;
  hf.spentMicro = 51 * kUsd;
  CeilingFacts hc;
  hc.limitMicro = 20 * kUsd;
  hc.spentMicro = 21 * kUsd;
  TEST_ASSERT_TRUE(providerFreezeText(hf).find("/budget") == std::string::npos);
  TEST_ASSERT_TRUE(freezeNoticeText(hc).find("/budget") == std::string::npos);
  TEST_ASSERT_TRUE(noticeText(SpendCeiling::Notice::Migration, hc).find("/budget") == std::string::npos);
  installBudgetCommands(true);
  // The first-boot notice names the command only when paid calls are paused by it.
  CeilingFacts mig;
  mig.limitMicro = 20 * kUsd;
  mig.spentMicro = 6320 * kCent;
  mig.monthKey = 202610;
  TEST_ASSERT_TRUE(noticeText(SpendCeiling::Notice::Migration, mig).find("Reply /budget all 95 and then /budget confirm to raise the limit") !=
                   std::string::npos);
  mig.spentMicro = 660 * kCent;
  TEST_ASSERT_TRUE(noticeText(SpendCeiling::Notice::Migration, mig).find("/budget") == std::string::npos);
}


// ---- the force cases beyond the bounds -------------------------------------------------

// On a default (not owner-set) ceiling the first provider limit turns the ceiling off:
// every provider without a limit of its own then has no monthly stop. A slip there needs
// the second word, and the proposal says what happens.
static void test_a_first_limit_that_turns_the_ceiling_off_needs_force() {
  const LimitsView paused = defaultView(25 * kUsd);
  BudgetPlan p = planBudgetChange(set("tavily", 1 * kUsd), paused);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::NeedsForce);
  TEST_ASSERT_TRUE(p.why.find("Heads-up: this turns off your $20.00 limit for everything, and only Tavily would have a limit.") == 0);
  TEST_ASSERT_TRUE(p.why.find("To go ahead, send /budget tavily 1 yes.") != std::string::npos);
  p = planBudgetChange(set("tavily", 1 * kUsd, true), paused);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(proposalText(p, paused).find("This turns off your $20.00 limit for everything: after it, only the AI "
                                                "services you give a limit have one, and the pause it caused ends once "
                                                "you confirm.") != std::string::npos);
  // An owner-set ceiling stays on: no force, nothing about the ceiling.
  LimitsView owner = defaultView(5 * kUsd);
  owner.ownerSet = true;
  p = planBudgetChange(set("tavily", 1 * kUsd), owner);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(proposalText(p, owner).find("overall") == std::string::npos);
}

// The overall ceiling's bounds are the same rule: a raise of an owner-set ceiling beyond
// 10x or above 250 USD needs force; turning a ceiling on (from off) never does.
static void test_the_overall_ceiling_needs_force_for_a_big_raise() {
  const uint64_t grid[] = {0, 1 * kUsd, 20 * kUsd, 25 * kUsd, 200 * kUsd, 250 * kUsd, 251 * kUsd, 5000 * kUsd};
  for (uint64_t from : grid)
    for (uint64_t to : grid) {
      if (to == 0) continue;
      LimitsView v = defaultView(0);
      v.ownerSet = true;
      v.limitMicro = from;
      v.active = from > 0;
      const BudgetPlan p = planBudgetChange(set("all", to), v);
      if (from == to) {
        TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Unchanged);
        continue;
      }
      const bool expect = from > 0 && to > from && (to > 10 * from || to > 250 * kUsd);
      TEST_ASSERT_TRUE_MESSAGE(p.verdict == (expect ? BudgetVerdict::NeedsForce : BudgetVerdict::Ok),
                               (std::to_string(from) + "->" + std::to_string(to)).c_str());
      TEST_ASSERT_TRUE(planBudgetChange(set("all", to, true), v).verdict == BudgetVerdict::Ok);
    }
  // The default ceiling raised to 5,000 USD in one step: the second word.
  TEST_ASSERT_TRUE(planBudgetChange(set("all", 5000 * kUsd), defaultView(0)).why.find("send /budget all 5000 yes.") !=
                   std::string::npos);
}

// Token and call budgets are their own pause: counted from the ledger's counters, named
// beside a dollar limit, never read as "resume" when a dollar raise leaves them in place.
static void test_token_and_call_budgets_are_named() {
  TEST_ASSERT_FALSE(usageBudgetReached(10, 0, 5, 0));        // no limits
  TEST_ASSERT_TRUE(usageBudgetReached(1000, 1000, 0, 0));    // tokens at the limit
  TEST_ASSERT_FALSE(usageBudgetReached(999, 1000, 0, 0));
  TEST_ASSERT_TRUE(usageBudgetReached(0, 0, 50, 50));        // calls at the limit
  LimitsView v = lumiView();
  v.pauses.push_back({"anthropic", 0, 0, true});
  TEST_ASSERT_TRUE(usageText(v).find("Anthropic (monthly limit is reached and the usage limit you set is reached)") !=
                   std::string::npos);
  TEST_ASSERT_TRUE(usageText(v).find("Anthropic: raise the usage limit you set for it under Assistant > Usage, or wait for "
                                     "it to reset.") != std::string::npos);
  const BudgetPlan p = planBudgetChange(set("anthropic", 400 * kUsd, true), v);
  TEST_ASSERT_TRUE(proposalText(p, v).find("Anthropic stays paused for another reason: the usage limit you set is reached.") !=
                   std::string::npos);
}

// "off" with the overall ceiling off leaves the provider with no stop at all.
static void test_off_with_nothing_else_limiting_needs_force() {
  const LimitsView v = lumiView();   // ceiling off, Anthropic keeps its limit
  BudgetPlan p = planBudgetChange(parseBudgetArgs("openai off"), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::NeedsForce);
  TEST_ASSERT_EQUAL_STRING("This removes OpenAI's limit, and you have no limit for everything, so nothing would stop its spending. To go ahead, send /budget openai off yes.",
                           p.why.c_str());
  p = planBudgetChange(parseBudgetArgs("openai off force"), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(proposalText(p, v).find("OpenAI will have no monthly limit, and nothing else limits it: there's no "
                                           "limit for everything.") != std::string::npos);
  // The overall ceiling is never turned off by command, whatever reaches the plan.
  BudgetRequest allOff;
  allOff.verb = BudgetVerb::Off;
  allOff.target = "all";
  allOff.force = true;
  TEST_ASSERT_TRUE(planBudgetChange(allOff, v).verdict == BudgetVerdict::Refused);
  TEST_ASSERT_EQUAL_STRING("The lowest monthly limit you can set is $1.00.",
                           planBudgetChange(set("all", 50 * kCent, true), v).why.c_str());
}

// ---- which messages keep a waiting change ----------------------------------------------

static void test_only_a_confirm_cancel_or_new_change_keeps_a_waiting_one() {
  struct Case { std::string text; bool keeps; };
  const Case cases[] = {
      {"/budget confirm", true},       {"/budget@NimbusBot confirm", true}, {"/budget cancel", true},
      {"/budget anthropic 70", true},  {"/budget anthropic 7000", true},    {"/budget openai off", true},
      {"/budget", false},              {"/budget help", false},             {"/budget bogus 5", false},
      {"/budget confirm now", false},  {"/usage", false},                   {"/model", false},
      {"/help", false},                {"/clear yes", false},               {"hello there", false},
      {forwardedText("/budget confirm"), false},
  };
  for (const Case& c : cases)
    TEST_ASSERT_EQUAL_MESSAGE(c.keeps, budgetKeepsWaiting(parseCommand(c.text)), c.text.c_str());
}

// The paused web chat lets through exactly the commands that never call a model.
static void test_the_paused_web_chat_runs_only_model_free_commands() {
  for (const char* t : {"/usage", "/budget anthropic 70", "/budget confirm", "/model", "/help", "/start", " /usage"})
    TEST_ASSERT_TRUE_MESSAGE(runsWhilePaused(t), t);
  for (const char* t : {"/compact", "/remind 5m tea", "/loops", "/zzz", "hello", "usage"})
    TEST_ASSERT_FALSE_MESSAGE(runsWhilePaused(t), t);
}

// ---- every provider, every line ----------------------------------------------------------

static void checkWording(const std::string& text, const std::string& where) {
  TEST_ASSERT_TRUE_MESSAGE(printable(text), where.c_str());
  for (const char* bad : {"the your", "The your", "s your custom", " Your ", "estimated your"})
    TEST_ASSERT_TRUE_MESSAGE(text.find(bad) == std::string::npos, (where + ": " + text).c_str());
}

// The provider list is the registry plus the custom endpoint and Tavily, and every one
// reads right in every line that names it (the custom endpoint's name starts "your").
static void test_every_provider_reads_right_in_every_line() {
  std::vector<std::string> want;
  for (const ProviderSlot& slot : kProviderSlots) want.push_back(slot.slug);
  want.push_back("custom");
  want.push_back("tavily");
  TEST_ASSERT_TRUE(budgetProviders() == want);
  const std::string doc = slurp("docs/spend-ceiling.md");
  const size_t from = doc.find("## Commands");
  const std::string commands = doc.substr(from, doc.find("\n## ", from + 3) - from);
  for (const std::string& t : want) {
    TEST_ASSERT_EQUAL_STRING(t.c_str(), budgetTargetSlug(t).c_str());
    TEST_ASSERT_TRUE_MESSAGE(budgetHelpText().find(t) != std::string::npos, t.c_str());
    TEST_ASSERT_TRUE_MESSAGE(commands.find("`" + t + "`") != std::string::npos, t.c_str());
    LimitsView v = lumiView();
    v.rows.push_back({t, 5 * kUsd, 6 * kUsd, true, "1 November"});
    v.pauses.push_back({t, kPauseProviderLimit, (uint8_t)ParkKind::Billing, true});
    checkWording(usageText(v), t + " usage");
    for (const char* args : {" 7", " 5", " off force", " 2"}) {
      const BudgetPlan p = planBudgetChange(parseBudgetArgs(t + args), v);
      checkWording(proposalText(p, v), t + args);
      if (p.verdict == BudgetVerdict::Ok) checkWording(appliedText(p, v) + "\n" + changeSummary(p), t + args);
    }
    LimitsView fresh = lumiView();
    const BudgetPlan first = planBudgetChange(set(t.c_str(), 4 * kUsd), fresh);
    checkWording(proposalText(first, fresh), t + " first");
    CapFacts cf;
    cf.provider = t;
    cf.capMicro = 5 * kUsd;
    cf.spentMicro = 6 * kUsd;
    cf.periodKey = 2026 * 12 + 9;
    const std::string notice = providerFreezeText(cf);
    checkWording(notice + "\n" + providerWarnText(cf), t + " notices");
    const size_t at = notice.find("Reply /budget ");
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, notice.c_str());
    const BudgetRequest r = parseBudgetArgs(parseCommand(notice.substr(at + 6)).args.substr(0, notice.substr(at + 6).find(" and then") - 8));
    TEST_ASSERT_TRUE_MESSAGE(r.verb == BudgetVerb::Set && r.target == t, notice.c_str());
    ModelFacts m;
    m.chosenHost = t;
    m.runsOnHost = t;
    m.runsOnModel = "some-model";
    m.limits = v;
    m.last.known = true;
    m.last.host = t;
    m.last.requestedHost = "anthropic";
    checkWording(modelText(m), t + " model");
  }
}

// ---- the plan against the real rules -------------------------------------------------------

namespace {
const LocalDate kToday{2026, 10, 22};

// The real counters for one grid point: Anthropic's limit `cap` (0 = none) and count
// `spent`, OpenAI limited too when `otherCap`, the ceiling owner-set at 20 USD or the
// default, and the month's count a dollar over Anthropic's.
struct Real {
  std::vector<CapRule> rules;
  ProviderCaps pc;
  SpendCeiling c;
};
Real realOf(bool ownerSet, bool otherCap, uint64_t cap, uint64_t spent) {
  Real r;
  if (cap) r.rules.push_back({"anthropic", cap, 1});
  if (otherCap) r.rules.push_back({"openai", 10 * kUsd, 1});
  r.pc.seed("anthropic", spent, kToday);
  r.pc.setRules(r.rules, kToday);
  if (ownerSet) r.c.setLimit(20 * kUsd);
  r.c.add(spent + 1 * kUsd, 202610);
  r.c.setProviderCaps(r.pc.anyCap());
  return r;
}

LimitsView viewOf(const Real& r) {
  LimitsView v;
  v.loaded = true;
  v.limitMicro = r.c.limitMicro;
  v.spentMicro = r.c.spentMicro;
  v.ownerSet = r.c.ownerSet;
  v.active = r.c.active();
  v.frozen = r.c.frozenWith(0);
  v.monthKey = 202610;
  for (int i = 0; i < (int)r.pc.n; ++i)
    v.rows.push_back({r.pc.rows[i].provider, r.pc.rows[i].capMicro, r.pc.rows[i].spentMicro, r.pc.rows[i].frozen, ""});
  return v;
}

// The same change on the real counters: Anthropic's limit becomes `to` (0 = removed).
void applyReal(Real& r, uint64_t to) {
  bool found = false;
  for (CapRule& rule : r.rules)
    if (rule.provider == "anthropic") { rule.capMicro = to; found = true; }
  if (to && !found) r.rules.push_back({"anthropic", to, 1});
  r.pc.setRules(r.rules, kToday);
  r.c.setProviderCaps(r.pc.anyCap());
}
}  // namespace

// The plan's simulation over a grid of states and changes agrees with the real counters:
// ProviderCaps (the rules, the seed, the freeze) and SpendCeiling (on, off, frozen).
static void test_the_plan_matches_the_real_counters() {
  const uint64_t caps[] = {0, 5 * kUsd, 50 * kUsd};
  const uint64_t spends[] = {0, 3 * kUsd, 50 * kUsd, 60 * kUsd};
  const uint64_t news[] = {0, 2 * kUsd, 50 * kUsd, 100 * kUsd};   // 0 = off
  int checked = 0;
  for (int k = 0; k < 2 * 2 * 3 * 4 * 4; ++k) {
    const bool ownerSet = k & 1, otherCap = (k >> 1) & 1;
    const uint64_t cap = caps[(k >> 2) % 3], spent = spends[(k / 12) % 4], to = news[(k / 48) % 4];
    Real r = realOf(ownerSet, otherCap, cap, spent);
    const BudgetPlan p =
        planBudgetChange(to ? set("anthropic", to, true) : parseBudgetArgs("anthropic off force"), viewOf(r));
    if (p.verdict != BudgetVerdict::Ok) continue;
    applyReal(r, to);
    TEST_ASSERT_EQUAL(r.pc.frozenWith("anthropic", 0), p.targetFrozenAfter);
    TEST_ASSERT_EQUAL(r.c.active(), p.overallActiveAfter);
    TEST_ASSERT_EQUAL(r.c.frozenWith(0), p.overallFrozenAfter);
    ++checked;
  }
  TEST_ASSERT_TRUE(checked > 40);
}

// ---- replay, timing and voice (merge review 27 Oct) -----------------------------------

// A page Telegram serves again after a power-on can never re-apply an old change: no
// change while the clock is unset, none from a message sent more than the window before
// it arrived, and a confirm counts only when its message was sent after the proposal's
// and within the window (the device's own clock restarts at boot).
static void test_a_replayed_pair_never_applies() {
  constexpr int64_t kNow = 1793124000;   // a set clock (Oct 2026)
  TEST_ASSERT_TRUE(budgetTimingRefusal(0, kNow).find("until the device has set its clock") != std::string::npos);
  TEST_ASSERT_TRUE(budgetTimingRefusal(1500000000, 0).find("until the device has set its clock") != std::string::npos);
  TEST_ASSERT_TRUE(budgetTimingRefusal(kNow, 0).empty());          // the web chat, serial
  TEST_ASSERT_TRUE(budgetTimingRefusal(kNow, kNow - 120).empty());
  TEST_ASSERT_TRUE(budgetTimingRefusal(kNow, kNow - 121).find("That message was sent more than 2 minutes before it arrived") == 0);
  BudgetConfirm w;
  BudgetPlan got;
  BudgetConfirm::Ended why;
  const BudgetPlan rp = planOf(set("anthropic", 500 * kUsd, true));
  // Replayed: both messages land milliseconds apart by the device's clock, but the
  // confirm's message is older than the proposal's (a stale pair mixed with a new one).
  w.offer("111", rp, 1000, kNow);
  TEST_ASSERT_FALSE(w.take("111", 1005, kNow - 30, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::OutOfOrder);
  TEST_ASSERT_TRUE(confirmMissText(why, got.req).find("Nothing changed. Send your /budget change again, then /budget confirm.") == 0);
  // Sent more than the window after the proposal: expired, whatever the device's clock says.
  w.offer("111", rp, 1000, kNow);
  TEST_ASSERT_FALSE(w.take("111", 1005, kNow + 121, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::Expired);
  // In order and in time by both clocks: applied.
  w.offer("111", rp, 1000, kNow);
  TEST_ASSERT_TRUE(w.take("111", 1005, kNow + 120, got, why));
  TEST_ASSERT_EQUAL_UINT64(500 * kUsd, got.req.micro);
  // The device's clock still bounds a dated pair.
  w.offer("111", rp, 1000, kNow);
  TEST_ASSERT_FALSE(w.take("111", 1000 + BudgetBounds::kConfirmWindowMs + 1, kNow + 5, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::Expired);
}

// A Telegram voice note's transcript reads but never changes a limit (speech can be
// misheard), like hold-to-talk.
static void test_a_voice_note_is_read_only() {
  TEST_ASSERT_TRUE(budgetAccessFor("123456789", true, /*voiceNote=*/true) == BudgetAccess::ReadOnly);
  TEST_ASSERT_TRUE(budgetAccessFor("123456789", true, false) == BudgetAccess::Full);
  TEST_ASSERT_TRUE(budgetAccessFor("-100123", true, true) == BudgetAccess::Group);
  TEST_ASSERT_TRUE(budgetAccessFor("123456789", false, true) == BudgetAccess::NotOwner);
}

// "off" is a raise to whatever stops the provider afterwards: under an overall ceiling
// that is more than 10x the limit, or above 250 USD, it needs the second word.
static void test_off_under_a_ceiling_is_held_to_the_force_rule() {
  LimitsView v = defaultView(10 * kUsd);
  v.ownerSet = true;
  v.limitMicro = 5000 * kUsd;
  v.rows = {{"anthropic", 10 * kUsd, 2 * kUsd, false, "1 November"}};
  BudgetPlan p = planBudgetChange(parseBudgetArgs("anthropic off"), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::NeedsForce);
  TEST_ASSERT_EQUAL_STRING("This removes Anthropic's limit, so only your $5000.00 limit for everything would stop it. To "
                           "go ahead, send /budget anthropic off yes.",
                           p.why.c_str());
  p = planBudgetChange(parseBudgetArgs("anthropic off force"), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(proposalText(p, v).find("Anthropic will have no monthly limit; your $5000.00 limit for "
                                           "everything still applies.") != std::string::npos);
  // The ceiling a removal brings back counts the same way: 1 USD -> the 20 USD default.
  LimitsView one = defaultView(5 * kCent);
  one.rows = {{"anthropic", 1 * kUsd, 5 * kCent, false, "1 November"}};
  p = planBudgetChange(parseBudgetArgs("anthropic off"), one);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::NeedsForce);
  TEST_ASSERT_TRUE(p.why.find("so only your $20.00 limit for everything would stop it.") != std::string::npos);
  // Within the rule: a 30 USD limit under a 200 USD ceiling needs nothing.
  v.limitMicro = 200 * kUsd;
  v.rows = {{"anthropic", 30 * kUsd, 2 * kUsd, false, "1 November"}};
  TEST_ASSERT_TRUE(planBudgetChange(parseBudgetArgs("anthropic off"), v).verdict == BudgetVerdict::Ok);
}

// The confirm applies exactly the effect the owner was shown: a change made meanwhile
// that would make the same command turn the overall ceiling off is refused.
static void test_the_confirm_applies_only_the_effect_shown() {
  LimitsView v = lumiView();   // the ceiling is off: other providers have limits
  v.rows.push_back({"tavily", 0, 0, false, "1 November"});
  const BudgetRequest req = parseBudgetArgs("tavily 300 force");
  const BudgetPlan shown = planBudgetChange(req, v);
  TEST_ASSERT_TRUE(shown.verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(proposalText(shown, v).find("overall") == std::string::npos);
  TEST_ASSERT_TRUE(samePlannedEffect(shown, planBudgetChange(req, v)));
  // Meanwhile the web page removed every other limit: the default ceiling is on again.
  LimitsView now = defaultView(v.spentMicro);
  const BudgetPlan replan = planBudgetChange(req, now);
  TEST_ASSERT_TRUE(replan.verdict == BudgetVerdict::Ok);   // force was typed: the bounds alone pass it
  TEST_ASSERT_FALSE(samePlannedEffect(shown, replan));     // ...but it now turns the ceiling off
  TEST_ASSERT_TRUE(replanRefusedText(replan).find("Something changed since you asked (your limits, or this month's "
                                                  "spending passed a limit), so your change wasn't made. Send /budget "
                                                  "tavily 300 yes again to see what it would do now.") ==
                   0);
}

// The device wiring the host suite cannot run: the pause notices go to the owner chat
// (never the first allowlisted one), a web-chat message the pause answers still cancels
// a waiting change, and the dispatcher passes the message's date and voice flag.
static void test_the_device_wiring_of_the_merge_fixes() {
  const std::string mainSrc = slurp("src/main.cpp");
  const size_t pump = mainSrc.find("static void spendNoticePump()");
  TEST_ASSERT_TRUE(pump != std::string::npos);
  const std::string pumpBody = mainSrc.substr(pump, mainSrc.find("\n}\n", pump) - pump);
  // E2-NTC1: the one route's resolver (engine 2: the owner rule; engine 1 keeps telegram::ownerChat).
  TEST_ASSERT_TRUE(pumpBody.find("agent::notice::ownerOr(agent::telegram::ownerChat)") != std::string::npos);
  TEST_ASSERT_TRUE(pumpBody.find("firstAllowedChat") == std::string::npos);
  const std::string web = slurp("src/net/webui.cpp");
  const size_t gate = web.find("runsWhilePaused(std::string(text.c_str()))");
  TEST_ASSERT_TRUE(gate != std::string::npos);
  TEST_ASSERT_TRUE(web.substr(gate, 400).find("agent::budget::noteMessage(\"web\"") != std::string::npos);
  const std::string orch = slurp("src/agent/orchestrator_e1.cpp");
  TEST_ASSERT_TRUE(orch.find("facts.date = agent::telegram::turnMessageDate();") != std::string::npos);
  TEST_ASSERT_TRUE(orch.find("facts.voiceNote = agent::telegram::turnIsVoiceNote();") != std::string::npos);
  TEST_ASSERT_TRUE(orch.find("budget::handle(v, cmd.args, chatId, owner, facts)") != std::string::npos);
}

// ---- the confirm window ---------------------------------------------------------------

static void test_the_confirm_window_is_two_minutes_and_one_chat() {
  BudgetConfirm w;
  BudgetPlan got;
  BudgetConfirm::Ended why;
  const BudgetRequest r = set("anthropic", 70 * kUsd);
  const BudgetPlan rp = planOf(r);
  TEST_ASSERT_FALSE(w.take("111", 0, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::None);
  // On the last millisecond of the window: applied, once.
  w.offer("111", rp, 5000);
  TEST_ASSERT_TRUE(w.take("111", 5000 + BudgetBounds::kConfirmWindowMs, 0, got, why));
  TEST_ASSERT_EQUAL_UINT64(70 * kUsd, got.req.micro);
  TEST_ASSERT_FALSE(w.take("111", 5001 + BudgetBounds::kConfirmWindowMs, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::Confirmed);
  // One millisecond late: expired, and the reply offers the command again.
  w.offer("111", rp, 5000);
  TEST_ASSERT_FALSE(w.take("111", 5001 + BudgetBounds::kConfirmWindowMs, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::Expired);
  TEST_ASSERT_TRUE(confirmMissText(why, got.req).find("To try again, send /budget anthropic 70.") != std::string::npos);
  // The clock is 64-bit: 50 days later (a 32-bit millisecond clock would have wrapped
  // back into the window) the change is long expired.
  w.offer("111", rp, 1000);
  TEST_ASSERT_FALSE(w.take("111", 1000 + 50ULL * 86400000ULL, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::Expired);
  // A confirm from another chat applies nothing and drops the waiting change; the
  // proposer then reads why.
  w.offer("111", rp, 0);
  TEST_ASSERT_FALSE(w.take("222", 10, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::OtherChat);
  TEST_ASSERT_FALSE(w.waiting());
  TEST_ASSERT_FALSE(w.take("111", 20, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::ConfirmedElsewhere);
  TEST_ASSERT_TRUE(confirmMissText(why, got.req).find("a confirmation came from another chat") != std::string::npos);
  // Any other message from the same chat cancels; from another chat it changes nothing.
  w.offer("111", rp, 0);
  TEST_ASSERT_FALSE(w.noteOther("222"));
  TEST_ASSERT_TRUE(w.waiting());
  TEST_ASSERT_TRUE(w.noteOther("111"));
  TEST_ASSERT_FALSE(w.take("111", 10, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::OtherMessage);
  TEST_ASSERT_TRUE(confirmMissText(why, got.req).find("cancelled by your next message") != std::string::npos);
  // /budget cancel, and a newer proposal replaces an older one.
  w.offer("111", rp, 0);
  TEST_ASSERT_FALSE(w.cancel("222"));
  TEST_ASSERT_TRUE(w.cancel("111"));
  TEST_ASSERT_FALSE(w.take("111", 10, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::Cancelled);
  w.offer("111", rp, 0);
  w.offer("111", planOf(set("anthropic", 80 * kUsd)), 10);
  TEST_ASSERT_TRUE(w.take("111", 20, 0, got, why));
  TEST_ASSERT_EQUAL_UINT64(80 * kUsd, got.req.micro);
  w.offer("111", rp, 0);
  w.offer("web", planOf(set("openai", 9 * kUsd)), 10);
  TEST_ASSERT_FALSE(w.take("111", 20, 0, got, why));   // drops the web chat's change too (fail closed)
  TEST_ASSERT_FALSE(w.waiting());
  // A refused proposal cancels the chat's waiting change ("anything else cancels").
  w.offer("111", rp, 0);
  w.offer("111", planOf(set("anthropic", 900 * kUsd), false), 10);
  TEST_ASSERT_FALSE(w.waiting());
  TEST_ASSERT_FALSE(w.take("111", 20, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::OtherMessage);
  // A confirmed change that could not be applied says so on the next confirm, never
  // "already applied".
  w.offer("111", rp, 0);
  TEST_ASSERT_TRUE(w.take("111", 10, 0, got, why));
  w.failed("111");
  TEST_ASSERT_FALSE(w.take("111", 20, 0, got, why));
  TEST_ASSERT_TRUE(why == BudgetConfirm::Ended::Failed);
  TEST_ASSERT_TRUE(confirmMissText(why, got.req).find("The last change didn't go through. To try again, send /budget "
                                                  "anthropic 70.") == 0);
  for (int e = 0; e <= (int)BudgetConfirm::Ended::OutOfOrder; ++e)
    TEST_ASSERT_TRUE(printable(confirmMissText((BudgetConfirm::Ended)e, r)));
}

// ---- who may run them -------------------------------------------------------------------

static void test_owner_chats_only_never_a_group() {
  TEST_ASSERT_TRUE(budgetAccessFor("123456789", true) == BudgetAccess::Full);
  TEST_ASSERT_TRUE(budgetAccessFor("web", true) == BudgetAccess::Full);
  TEST_ASSERT_TRUE(budgetAccessFor("serial", true) == BudgetAccess::Full);
  TEST_ASSERT_TRUE(budgetAccessFor("voice", true) == BudgetAccess::ReadOnly);
  TEST_ASSERT_TRUE(budgetAccessFor("123456789", false) == BudgetAccess::NotOwner);
  // A group or a channel is refused even when it is on the owner list.
  TEST_ASSERT_TRUE(budgetAccessFor("-1001234567890", true) == BudgetAccess::Group);
  TEST_ASSERT_TRUE(budgetAccessFor("-42", false) == BudgetAccess::Group);
  for (BudgetAccess a : {BudgetAccess::ReadOnly, BudgetAccess::NotOwner, BudgetAccess::Group})
    TEST_ASSERT_FALSE(budgetAccessText(a).empty());
  TEST_ASSERT_TRUE(budgetAccessText(BudgetAccess::Full).empty());
}

// The device's dispatcher runs the access rule before every spending verb, and the
// verbs are owner-only in the one table.
static void test_the_dispatcher_wires_the_verbs() {
  for (const char* v : {"usage", "budget", "model"}) TEST_ASSERT_TRUE(isOwnerVerb(v));
  const std::string src = slurp("src/agent/orchestrator_e1.cpp");
  const size_t help = src.find("if (v == \"help\" || v == \"start\")");
  TEST_ASSERT_TRUE(help != std::string::npos);
  const std::string helpBlock = src.substr(help, src.find("return;", help) - help);
  for (const char* line : {"/usage - ", "/budget <provider|all> <USD>", "/model - "})
    TEST_ASSERT_TRUE_MESSAGE(helpBlock.find(line) != std::string::npos, line);
  const std::string dev = slurp("src/agent/budget_command.cpp");
  TEST_ASSERT_TRUE(dev.find("budgetAccessFor(") != std::string::npos);
}

// ---- the state JSON and the copy --------------------------------------------------------

static void test_the_state_json_reads_into_the_view() {
  LimitsView v;
  TEST_ASSERT_TRUE(limitsViewFromJson(
      "{\"limitCents\":2000,\"spentCents\":37700,\"frozen\":false,\"ownerSet\":false,\"active\":false,"
      "\"month\":202610,\"resetsOn\":\"1 November\",\"saved\":true,\"loaded\":true,\"dailyWarnCents\":500,"
      "\"todayCents\":120,\"providers\":[{\"p\":\"anthropic\",\"capCents\":25000,\"spentCents\":29682,"
      "\"frozen\":true,\"resetsOn\":\"1 November\"},{\"p\":\"\",\"capCents\":1}]}",
      v));
  TEST_ASSERT_TRUE(v.loaded);
  TEST_ASSERT_FALSE(v.active);
  TEST_ASSERT_EQUAL_UINT64(377 * kUsd, v.spentMicro);
  TEST_ASSERT_EQUAL(1, (int)v.rows.size());   // a row with no provider is skipped
  TEST_ASSERT_EQUAL_UINT64(250 * kUsd, v.rows[0].capMicro);
  TEST_ASSERT_TRUE(v.rows[0].frozen);
  LimitsView bad;
  TEST_ASSERT_FALSE(limitsViewFromJson("not json", bad));
  TEST_ASSERT_FALSE(bad.loaded);
}

static void test_copy_goldens() {
  std::string out;
  const LimitsView lumi = lumiView();
  out += "[usage, provider limits, two paused]\n" + usageText(lumi) + "\n";
  LimitsView fresh = defaultView(0);
  out += "[usage, new device]\n" + usageText(fresh) + "\n";
  LimitsView frozen = defaultView(2013 * kCent);
  out += "[usage, overall ceiling reached]\n" + usageText(frozen) + "\n";
  LimitsView credit = lumi;
  credit.pauses.push_back({"zai", 0, (uint8_t)ParkKind::Billing});
  credit.rows.push_back({"zai", 15 * kUsd, 2 * kUsd, false, "15 November"});
  out += "[usage, out of credit, a reset day]\n" + usageText(credit) + "\n";
  out += "[usage, not loaded]\n" + usageText(LimitsView()) + "\n";
  LimitsView bothPaused = frozen;
  bothPaused.ownerSet = true;
  bothPaused.rows = {{"anthropic", 10 * kUsd, 12 * kUsd, true, "1 November"}};
  out += "[usage, overall and a provider limit]\n" + usageText(bothPaused) + "\n";
  BudgetPlan p = planBudgetChange(set("anthropic", 400 * kUsd, true), lumi);
  out += "[proposal, provider raise]\n" + proposalText(p, lumi) + "\n";
  out += "[applied, provider raise]\n" + appliedText(p, lumi) + "\n";
  out += "[record, provider raise]\n" + changeSummary(p) + "\n";
  out += "[refusal, force]\n" + proposalText(planBudgetChange(set("anthropic", 400 * kUsd), lumi), lumi) + "\n";
  p = planBudgetChange(set("all", 31 * kUsd), frozen);
  out += "[proposal, overall raise]\n" + proposalText(p, frozen) + "\n";
  out += "[applied, overall raise]\n" + appliedText(p, frozen) + "\n";
  out += "[record, overall raise]\n" + changeSummary(p) + "\n";
  p = planBudgetChange(parseBudgetArgs("openai off"), lumi);
  out += "[refusal, off with nothing else limiting]\n" + proposalText(p, lumi) + "\n";
  p = planBudgetChange(parseBudgetArgs("openai off force"), lumi);
  out += "[proposal, provider off force]\n" + proposalText(p, lumi) + "\n";
  out += "[record, provider off]\n" + changeSummary(p) + "\n";
  const LimitsView dflt = defaultView(25 * kUsd);
  out += "[refusal, a first limit turns the ceiling off]\n" +
         proposalText(planBudgetChange(set("anthropic", 10 * kUsd), dflt), dflt) + "\n";
  p = planBudgetChange(set("anthropic", 10 * kUsd, true), dflt);
  out += "[proposal, a first limit with force]\n" + proposalText(p, dflt) + "\n";
  LimitsView ceil5k = defaultView(10 * kUsd);
  ceil5k.ownerSet = true;
  ceil5k.limitMicro = 5000 * kUsd;
  ceil5k.rows = {{"anthropic", 10 * kUsd, 2 * kUsd, false, "1 November"}};
  out += "[refusal, off under a ceiling]\n" + proposalText(planBudgetChange(parseBudgetArgs("anthropic off"), ceil5k), ceil5k) + "\n";
  p = planBudgetChange(parseBudgetArgs("anthropic off force"), ceil5k);
  out += "[proposal, off under a ceiling with force]\n" + proposalText(p, ceil5k) + "\n";
  out += "[replies, timing]\n" + budgetTimingRefusal(0, 0) + "\n" + budgetTimingRefusal(1793124000, 1793123000) +
         "\n" + confirmMissText(BudgetConfirm::Ended::OutOfOrder, set("anthropic", 70 * kUsd)) + "\n";
  out += "[replies, confirm paths]\n" + storeFailedText(set("anthropic", 70 * kUsd)) + "\n" +
         replanRefusedText(planBudgetChange(set("anthropic", 900 * kUsd), lumi)) + "\n" + cancelText(true) +
         "\n" + cancelText(false) + "\n";
  out += "[help]\n" + budgetHelpText() + "\n";
  CapFacts cf;
  cf.provider = "anthropic";
  cf.capMicro = 250 * kUsd;
  cf.spentMicro = 29682 * kCent;
  cf.periodKey = 2026 * 12 + 9;
  out += "[notice, provider limit, a raise that needs force]\n" + providerFreezeText(cf) + "\n";
  cf.capMicro = 50 * kUsd;
  cf.spentMicro = 5012 * kCent;
  out += "[notice, provider limit]\n" + providerFreezeText(cf) + "\n";
  CeilingFacts gf;
  gf.limitMicro = 20 * kUsd;
  gf.spentMicro = 2013 * kCent;
  gf.monthKey = 202610;
  out += "[notice, overall ceiling]\n" + freezeNoticeText(gf) + "\n";
  ModelFacts m;
  m.chosenHost = "anthropic";
  m.runsOnHost = "anthropic";
  m.runsOnModel = "claude-opus-5";
  m.limits = lumi;
  m.last.known = true;
  m.last.ok = true;
  m.last.host = "mistral";
  m.last.model = "mistral-medium-latest";
  m.last.requestedHost = "anthropic";
  m.last.agoS = 180;
  out += "[model, head paused, failover]\n" + modelText(m) + "\n";
  m.limits = defaultView(0);
  m.last.host = "anthropic";
  m.last.model = "claude-opus-5";
  m.last.concreteModel = "claude-opus-5-20261001";
  m.last.requestedHost = "anthropic";
  out += "[model, nothing paused, exact id recorded]\n" + modelText(m) + "\n";
  ModelFacts none;
  none.runsOnHost = "openai";
  none.runsOnModel = "gpt-5.6-luna";
  out += "[model, first boot]\n" + modelText(none) + "\n";
  ModelFacts keyless;
  keyless.chosenHost = "openai";
  keyless.runsOnHost = "anthropic";
  keyless.runsOnModel = "claude-sonnet-5";
  out += "[model, chosen provider has no key]\n" + modelText(keyless) + "\n";
  TEST_ASSERT_TRUE_MESSAGE(printable(out), "printable ASCII");
  TEST_ASSERT_TRUE(out.find("\xE2\x80\x94") == std::string::npos);
  const char* path = "test/golden/budget_command_copy.txt";
  if (getenv("GOLDEN_UPDATE")) {
    std::ofstream(path, std::ios::binary) << out;
    TEST_PASS_MESSAGE("golden written");
    return;
  }
  TEST_ASSERT_EQUAL_STRING(slurp(path).c_str(), out.c_str());
}

// Lane E2-COPYB (the coordinator's ruling): "yes" confirms a big change, "force" stays a silent alias, and every
// command the device suggests says "yes".
static void test_e2copyb_yes_confirms_a_big_change_and_force_stays_an_alias() {
  for (const char* args : {"anthropic 500 yes", "anthropic 500 YES", "anthropic $500 usd yes", "anthropic 500 force"}) {
    const BudgetRequest r = parseBudgetArgs(args);
    TEST_ASSERT_TRUE_MESSAGE(r.verb == BudgetVerb::Set && r.force, args);
  }
  for (const char* args : {"openai off yes", "openai off force"}) {
    const BudgetRequest r = parseBudgetArgs(args);
    TEST_ASSERT_TRUE_MESSAGE(r.verb == BudgetVerb::Off && r.force, args);
  }
  TEST_ASSERT_TRUE(parseBudgetArgs("anthropic 500 yes please").verb == BudgetVerb::Error);
  TEST_ASSERT_EQUAL_STRING("/budget anthropic 500 yes", budgetCommandText(parseBudgetArgs("anthropic 500 force")).c_str());
  LimitsView v = defaultView(0);
  v.rows = {{"anthropic", 50 * kUsd, 0, false, ""}};
  const BudgetPlan p = planBudgetChange(parseBudgetArgs("anthropic 501"), v);
  TEST_ASSERT_TRUE(p.verdict == BudgetVerdict::NeedsForce);
  TEST_ASSERT_TRUE_MESSAGE(p.why.find("force") == std::string::npos, p.why.c_str());
  TEST_ASSERT_TRUE(planBudgetChange(parseBudgetArgs("anthropic 501 yes"), v).verdict == BudgetVerdict::Ok);
  TEST_ASSERT_TRUE(budgetHelpText().find("force") == std::string::npos);
  TEST_ASSERT_TRUE(budgetHelpText().find("the word yes") != std::string::npos);
  // Review copyb-15: a valid name followed by more words is not called unknown.
  TEST_ASSERT_EQUAL_STRING("Send /budget profile and one name, for example /budget profile small.",
                           parseBudgetArgs("profile small now").error.c_str());
}

// Lane E2-SET1: a You-confirm setting the assistant asked for rides /budget's own window: a plan that states the change
// in the owner's words, waits for his typed confirm in that chat, and at confirm time applies only when the value in
// force is the one it was planned on (a change on the page meanwhile refuses it); the same value is no change.
static BudgetRequest settingRequest(const char* key, const char* value, const char* from) {
  BudgetRequest r;
  r.verb = BudgetVerb::Setting;
  r.target = key;
  r.value = value;
  r.from = from;
  return r;
}

static void test_e2set1_a_setting_rides_the_budget_window() {
  LimitsView v;   // a setting needs no limits loaded
  const BudgetPlan p = planBudgetChange(settingRequest("loopDeadline", "900", "600"), v);
  TEST_ASSERT_EQUAL(int(BudgetVerdict::Ok), int(p.verdict));
  TEST_ASSERT_EQUAL_STRING("Change the time limit of one turn to 900 seconds?\nSend /budget confirm within 2 minutes to "
                           "apply it. Any other message cancels it.",
                           proposalText(p, v).c_str());
  TEST_ASSERT_EQUAL_STRING("Done. The time limit of one turn is now 900 seconds.", appliedText(p, v).c_str());
  TEST_ASSERT_EQUAL_STRING("The time limit of one turn changed to 900 seconds", changeSummary(p).c_str());
  TEST_ASSERT_EQUAL_STRING("", budgetCommandText(p.req).c_str());   // no command of its own: never "send ... again"
  TEST_ASSERT_TRUE(confirmMissText(BudgetConfirm::Ended::Expired, p.req).find("send") == std::string::npos);
  TEST_ASSERT_EQUAL(int(BudgetVerdict::Unchanged),
                    int(planBudgetChange(settingRequest("loopDeadline", "600", "600"), v).verdict));
  // The window: offered once the device's line went out, taken by the owner's confirm in that chat.
  BudgetConfirm c;
  offerAssistantCap(c, "1001", p, true, 1000, 0);
  BudgetPlan shown;
  BudgetConfirm::Ended why = BudgetConfirm::Ended::None;
  TEST_ASSERT_FALSE(c.take("2002", 2000, 0, shown, why));   // another chat: dropped
  offerAssistantCap(c, "1001", p, true, 3000, 0);
  TEST_ASSERT_TRUE(c.take("1001", 4000, 0, shown, why));
  // The re-plan at confirm: the same value in force applies; a value changed meanwhile does not.
  TEST_ASSERT_TRUE(samePlannedEffect(shown, planBudgetChange(settingRequest("loopDeadline", "900", "600"), v)));
  TEST_ASSERT_FALSE(samePlannedEffect(shown, planBudgetChange(settingRequest("loopDeadline", "900", "300"), v)));
  TEST_ASSERT_FALSE(samePlannedEffect(shown, planBudgetChange(settingRequest("loopDeadline", "901", "600"), v)));
  // A proposal that did not go out never waits.
  BudgetConfirm none;
  offerAssistantCap(none, "1001", p, false, 1000, 0);
  TEST_ASSERT_FALSE(none.waiting());
}

// The owner's words for every You-confirm setting the table reads (and none for another key or a value that does not
// read): a model's price, a provider's other models, the turn time limit.
static void test_e2set1_confirm_words() {
  std::string what, to;
  TEST_ASSERT_TRUE(settings::confirmWords("mrate2", "anthropic:3000000:15000000:300000:3750000:6000000:claude-x", what, to));
  TEST_ASSERT_EQUAL_STRING("the price of claude-x (anthropic)", what.c_str());
  // Every figure the write stores, the cache prices too (0: the provider's usual share of the input price).
  TEST_ASSERT_EQUAL_STRING("$3.00 in and $15.00 out per million tokens, cache read $0.30, cache write $3.75 (5 minutes) "
                           "and $6.00 (1 hour)",
                           to.c_str());
  TEST_ASSERT_TRUE(settings::confirmWords("mrate2", "anthropic:3000000:15000000:0:0:0:claude-x", what, to));
  TEST_ASSERT_EQUAL_STRING("$3.00 in and $15.00 out per million tokens, cache read the usual share, cache write the "
                           "usual share (5 minutes) and the usual share (1 hour)",
                           to.c_str());
  TEST_ASSERT_TRUE(settings::confirmWords("mrate", "anthropic:3000000:15000000:claude-x", what, to));
  TEST_ASSERT_EQUAL_STRING("$3.00 in and $15.00 out per million tokens", to.c_str());   // mrate stores these two only
  TEST_ASSERT_TRUE(settings::confirmWords("rates", "openai:300:1500:10", what, to));
  TEST_ASSERT_EQUAL_STRING("the price of other openai models", what.c_str());
  TEST_ASSERT_EQUAL_STRING("$3.00 in and $15.00 out per million tokens and $0.10 per 1,000 calls", to.c_str());
  for (const auto& kv : {std::make_pair("sfxVol", "5"), std::make_pair("rates", "x"), std::make_pair("loopDeadline", "x"),
                         std::make_pair("mrate", "bad")})
    TEST_ASSERT_FALSE_MESSAGE(settings::confirmWords(kv.first, kv.second, what, to), kv.first);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_e2copyb_yes_confirms_a_big_change_and_force_stays_an_alias);
  RUN_TEST(test_the_parse_reads_every_form);
  RUN_TEST(test_the_parse_refuses_with_plain_words);
  RUN_TEST(test_every_amount_round_trips_through_the_command_text);
  RUN_TEST(test_force_is_needed_exactly_for_a_big_raise);
  RUN_TEST(test_the_bounds_hold_even_with_force);
  RUN_TEST(test_raising_a_paused_provider_resumes_it);
  RUN_TEST(test_lowering_a_limit_under_the_spend_pauses_it);
  RUN_TEST(test_removing_the_last_limit_says_the_ceiling_returns);
  RUN_TEST(test_the_overall_ceiling_plans);
  RUN_TEST(test_the_daily_cap_plans);
  RUN_TEST(test_the_assistant_proposes_and_only_a_typed_confirm_applies);
  RUN_TEST(test_every_pause_notice_ends_with_a_command_that_lifts_it);
  RUN_TEST(test_a_first_limit_that_turns_the_ceiling_off_needs_force);
  RUN_TEST(test_off_with_nothing_else_limiting_needs_force);
  RUN_TEST(test_the_overall_ceiling_needs_force_for_a_big_raise);
  RUN_TEST(test_token_and_call_budgets_are_named);
  RUN_TEST(test_only_a_confirm_cancel_or_new_change_keeps_a_waiting_one);
  RUN_TEST(test_the_paused_web_chat_runs_only_model_free_commands);
  RUN_TEST(test_every_provider_reads_right_in_every_line);
  RUN_TEST(test_the_plan_matches_the_real_counters);
  RUN_TEST(test_the_confirm_window_is_two_minutes_and_one_chat);
  RUN_TEST(test_a_replayed_pair_never_applies);
  RUN_TEST(test_a_voice_note_is_read_only);
  RUN_TEST(test_off_under_a_ceiling_is_held_to_the_force_rule);
  RUN_TEST(test_the_confirm_applies_only_the_effect_shown);
  RUN_TEST(test_the_device_wiring_of_the_merge_fixes);
  RUN_TEST(test_owner_chats_only_never_a_group);
  RUN_TEST(test_the_dispatcher_wires_the_verbs);
  RUN_TEST(test_the_state_json_reads_into_the_view);
  RUN_TEST(test_copy_goldens);
  RUN_TEST(test_e2set1_a_setting_rides_the_budget_window);
  RUN_TEST(test_e2set1_confirm_words);
  return UNITY_END();
}
