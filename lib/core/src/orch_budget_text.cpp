#include <string>
#include <vector>

#include "nimbus/orch/budget_command.h"
#include "nimbus/orch/provider_caps.h"   // providerName
#include "nimbus/orch/billing_refusal.h"   // refusalWordsFor: the one cause decision
#include "nimbus/orch/provider_park.h"   // PauseCause, ParkKind
#if NIMBUS_SPEND_FIGURES
#include "nimbus/orch/settings_table.h"   // confirmWords: a setting's words (lane E2-SET1)
#include "nimbus/orch/place_text.h"   // placed (E2-FIX650, 52)
#endif

// The words of the owner's spending commands and /model (budget_command.h): plain,
// ASCII, one fact per line so a reply reads well aloud. Pinned by
// test/golden/budget_command_copy.txt. Lane E2-COPYB (the owner's copy pass of 15 Dec 2026):
// "AI service" for a provider, "limit" for every cap, and commands shown with real values.
namespace nimbus {
namespace orch {

namespace {

// A provider inside a sentence ("Anthropic", "your custom endpoint").
std::string nameOf(const std::string& slug) { return providerName(slug); }
// A provider starting a sentence or a line ("Your custom endpoint").
std::string titleName(const std::string& slug) { return capitalFirst(providerName(slug)); }
// A provider as a noun before "limit" or "spend" ("custom endpoint", never "your ...").
std::string nounOf(const std::string& slug) {
  const std::string n = providerName(slug);
  return n.rfind("your ", 0) == 0 ? n.substr(5) : n;
}

std::string minutesText() {
  const uint32_t m = BudgetBounds::kConfirmWindowMs / 60000;
  return std::to_string(m) + (m == 1 ? " minute" : " minutes");
}

std::string joinList(const std::vector<std::string>& items) {
  std::string s;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i) s += (i + 1 == items.size()) ? " and " : ", ";
    s += items[i];
  }
  return s;
}

// A parked provider's reason by the one cause decision (billing_refusal.h refusalWordsFor, lane E2-COPYA): "out of
// credit" only at HTTP 402 or the router's typed reason.
RefusalWords parkedWords(const std::string& provider, ParkKind kind) {
  ParkEntry e[ProviderPark::kMaxProviders];
  const size_t n = providerPark().snapshot(e, ProviderPark::kMaxProviders, 0);
  int status = 0;
  for (size_t i = 0; i < n; ++i)
    if (provider == e[i].provider) status = e[i].httpStatus;
  return refusalWordsFor(kind, providerPark().causeOf(provider.c_str()), status, false);
}
std::string parkedReason(const std::string& provider, ParkKind kind) {
  switch (parkedWords(provider, kind)) {
    case RefusalWords::Credit:
    case RefusalWords::RouterCredit: return "out of credit";
    case RefusalWords::Limit: return "account refusing requests";
    case RefusalWords::KeyOrModel: return "access key or model refused";
    case RefusalWords::RouterPlan: return "needs credits or a plan";
    case RefusalWords::RouterLimit: return placed("this device's limit in your Cumulo account reached");   // E2-COPYB's words
    case RefusalWords::RouterHold: return "account on hold";
    default: return "access key not working";
  }
}

// Why `provider` is paused, besides the overall ceiling ("" when it is not); without
// its own dollar limit when `withLimit` is false.
std::string pauseReason(const LimitsView& v, const std::string& provider, bool withLimit = true) {
  std::vector<std::string> why;
  const LimitRow* r = v.row(provider);
  const uint8_t bits = v.pausedBy(provider);
  if (withLimit && ((r && r->atLimit()) || (bits & kPauseProviderLimit)))
    why.push_back("monthly limit is reached");
  if (v.usageLimited(provider)) why.push_back("the usage limit you set is reached");
  if (bits & kPauseOwner) why.push_back("paused by you");
  const uint8_t kind = v.parkKindOf(provider);
  if (kind == (uint8_t)ParkKind::Billing || kind == (uint8_t)ParkKind::Auth ||
      providerPark().causeOf(provider.c_str()) != ParkCause::Unspecified)
    why.push_back(parkedReason(provider, (ParkKind)kind));
  return joinList(why);
}

// Every provider with a pause of its own, in the order first seen: the limit rows,
// then the other records.
std::vector<std::string> pausedProviders(const LimitsView& v) {
  std::vector<std::string> out;
  auto add = [&](const std::string& p) {
    if (p.empty() || p == "*") return;
    for (const std::string& q : out)
      if (q == p) return;
    if (!pauseReason(v, p).empty()) out.push_back(p);
  };
  for (const LimitRow& r : v.rows) add(r.provider);
  for (const PauseFact& f : v.pauses) add(f.provider);
  return out;
}

// "Anthropic (paused by you)" for every provider paused on its own.
std::vector<std::string> pausedItems(const LimitsView& v) {
  std::vector<std::string> items;
  for (const std::string& p : pausedProviders(v)) items.push_back(nameOf(p) + " (" + pauseReason(v, p) + ")");
  return items;
}

std::string pausedLine(const LimitsView& v) {
  const std::vector<std::string> items = pausedItems(v);
  if (v.frozen)
    return "Paused now: everything, because your limit for everything is reached." +
           (items.empty() ? std::string() : " Also paused: " + joinList(items) + ".");
#if NIMBUS_SPEND_FIGURES
  if (isDayStop(v))
    return "Paused now: everything until midnight, because your daily cap is reached." +
           (items.empty() ? std::string() : " Also paused: " + joinList(items) + ".");
#endif
  return items.empty() ? std::string("Everything is running.") : "Paused now: " + joinList(items) + ".";
}

std::string overallLine(const LimitsView& v) {
  if (v.active) return "Monthly limit for everything: " + formatUsd(v.limitMicro) + (v.frozen ? " (reached)." : ".");
  return v.ownerSet ? std::string("Monthly limit for everything: off.")
                    : std::string("Monthly limit for everything: off, because each AI service below has its own.");
}

std::string rowLine(const LimitsView& v, const LimitRow& r) {
  std::string s = titleName(r.provider) + (r.provider == "tavily" ? " (web search): " : " (AI service): ") +
                  formatUsd(r.spentMicro);
  s += r.capMicro ? " of your " + formatUsd(r.capMicro) + " limit" : std::string(", no limit");
  if (r.capMicro && !r.resetsOn.empty() && r.resetsOn != v.resetsOn) s += ", resets on " + r.resetsOn;
  return s + ".";
}

std::string todayLine(const LimitsView& v) {
  return "Today: " + formatUsd(v.todayMicro) +
         (v.dailyWarnMicro ? "; you're alerted at " + formatUsd(v.dailyWarnMicro) : std::string()) +
#if NIMBUS_SPEND_FIGURES
         (dayCapOf(v) ? dayCapClause(v.dayCapMicro, isDayStop(v)) : std::string()) +
#endif
         ".";
}

std::string hintLine(const LimitsView& v) {
  if (v.frozen)
    return "To raise the limit for everything, send " + liftCommand(kBudgetAll, v.limitMicro, v.spentMicro) +
           " and then /budget confirm, or change it under Spending on the web page.";
#if NIMBUS_SPEND_FIGURES
  if (isDayStop(v))
    return "To raise today's cap, send " + liftCommand(kBudgetDay, v.dayCapMicro, v.todayMicro) +
           " and then /budget confirm, or change it under Spending on the web page.";
#endif
  for (const LimitRow& r : v.rows)
    if (r.atLimit())
      return "To raise the " + nounOf(r.provider) + " limit, send " + liftCommand(r.provider, r.capMicro, r.spentMicro) +
             " and then /budget confirm, or change it under Spending on the web page.";
  return "To change a limit, send for example /budget all 30 for everything, or /budget and an AI service's name "
         "from the list above, then the amount.";
}

// What fixes a pause the limits do not (an access key, credit, an account): one line each, after the hint.
std::string causeLines(const LimitsView& v) {
  std::string out;
  for (const std::string& p : pausedProviders(v)) {
    const std::string name = titleName(p);
    const uint8_t kind = v.parkKindOf(p);
    const ParkCause cause = providerPark().causeOf(p.c_str());
    if (v.usageLimited(p))
      out += "\n" + name + ": raise the usage limit you set for it under Spending on the web page, or wait for it to reset.";
    if (kind == (uint8_t)ParkKind::Billing || kind == (uint8_t)ParkKind::Auth || cause != ParkCause::Unspecified) {
      // The one cause decision's step (E2-COPYA): "add credit" only at HTTP 402 or the router's typed reason.
      std::string fix = refusalFix(parkedWords(p, (ParkKind)kind));
      if (!fix.empty() && fix[0] >= 'A' && fix[0] <= 'Z') fix[0] = static_cast<char>(fix[0] - 'A' + 'a');
      out += "\n" + name + ": " + fix + ".";
    }
  }
  return out;
}

// Lane E2-SPD1: the daily cap stops paid calls today whatever the monthly change does.
bool dayCapHolds(const LimitsView& v) {
#if NIMBUS_SPEND_FIGURES
  return dayCapOf(v) && v.todayMicro >= dayCapOf(v);
#else
  (void)v;
  return false;
#endif
}
const char kDayHolds[] = " stays paused until midnight (today's cap).";

// The target provider's own pause before and after its limit changes ("" when neither).
std::string targetEffect(const BudgetPlan& p, const LimitsView& v, const std::string& when) {
  const std::string name = titleName(p.req.target);
  if (p.targetFrozenBefore && !p.targetFrozenAfter) {
    const std::string other = pauseReason(v, p.req.target, /*withLimit=*/false);
    if (p.overallFrozenAfter) return name + " stays paused: this month's limit for everything is reached.";
    if (!other.empty()) return name + " stays paused for another reason: " + other + ".";
    if (dayCapHolds(v)) return name + kDayHolds;
    return "The assistant can use " + nameOf(p.req.target) + " again" + when;
  }
  if (!p.targetFrozenBefore && p.targetFrozenAfter)
    return "The assistant stops using " + nameOf(p.req.target) + when +
           " This month's spending is already at or over the new limit.";
  if (p.targetFrozenAfter) return name + " stays paused: this month's spending is already over the new limit.";
  return std::string();
}

// What the overall ceiling does around a provider change ("" when nothing to say).
std::string overallAroundProvider(const BudgetPlan& p, const LimitsView& v, const std::string& when) {
  if (p.overallActiveBefore && !p.overallActiveAfter)
    return "This turns off your " + formatUsd(v.limitMicro) + " limit for everything: after it, only the AI services you "
           "give a limit have one" + (p.overallFrozenBefore ? ", and the pause it caused ends" + when : std::string("."));
  if (!p.overallActiveBefore && p.overallActiveAfter)
    return "With no limits for single AI services left, your " + formatUsd(v.limitMicro) +
           " limit for everything applies again" +
           (p.overallFrozenAfter ? ", and this month's spending is over it, so the assistant pauses" + when
                                 : std::string("."));
  // The overall ceiling holds before and after: say so (unless the target's line did).
  const bool toldOverall = p.targetFrozenBefore && !p.targetFrozenAfter;
  if (p.overallFrozenBefore && p.overallFrozenAfter && !toldOverall)
    return "Everything stays paused: this month's limit for everything is reached. To raise it, send " +
           liftCommand(kBudgetAll, v.limitMicro, v.spentMicro) + " and then /budget confirm.";
  return std::string();
}

std::vector<std::string> providerEffects(const BudgetPlan& p, const LimitsView& v, bool now) {
  const std::string when = now ? " now." : " once you confirm.";
  std::vector<std::string> out;
  if (p.req.verb == BudgetVerb::Off)
    out.push_back(titleName(p.req.target) + (now ? " has" : " will have") + " no monthly limit" +
                  (p.overallActiveAfter ? "; your " + formatUsd(p.overallLimitAfter) + " limit for everything still applies."
                                        : std::string(", and nothing else limits it: there's no limit for everything.")));
  for (const std::string& line : {targetEffect(p, v, when), overallAroundProvider(p, v, when)})
    if (!line.empty()) out.push_back(line);
  return out;
}

#if NIMBUS_SPEND_FIGURES
// Lane E2-SPD1: what the daily cap's change does today ("" nothing to say).
std::string dayEffect(const BudgetPlan& p, bool now) {
  if (p.overallFrozenAfter) return "The assistant stays paused: this month's limit for everything is reached.";
  if (p.targetFrozenAfter && p.targetFrozenBefore)
    return "The assistant stays paused until midnight: today's spending is over the new cap.";
  if (p.targetFrozenAfter) return std::string("Today's spending is already at or over it, so the assistant pauses until midnight") + (now ? " now." : " once you confirm.");
  return p.targetFrozenBefore ? std::string("The assistant can answer again") + (now ? " now." : " once you confirm.") : std::string();
}
#endif

std::vector<std::string> overallEffects(const BudgetPlan& p, const LimitsView& v, bool now) {
  std::vector<std::string> out;
  const std::string when = now ? " now." : " once you confirm.";
  if (p.overallFrozenBefore && !p.overallFrozenAfter) {
    std::vector<std::string> still;
    for (const std::string& q : pausedProviders(v)) still.push_back(nameOf(q));
    out.push_back(dayCapHolds(v) ? std::string("The assistant") + kDayHolds : "The assistant can answer again" + when);
    if (!still.empty()) out.push_back("Still paused for their own reasons: " + joinList(still) + ".");
  } else if (!p.overallFrozenBefore && p.overallFrozenAfter) {
    out.push_back("This month's spending is already at or over it, so the assistant pauses" + when);
  } else if (p.overallFrozenAfter) {
    out.push_back("The assistant stays paused: this month's spending is already over the new limit.");
  }
  if (!p.overallActiveBefore && !v.ownerSet && v.anyLimit())
    out.push_back("The limits you set for single AI services stay too.");
  return out;
}

// Every effect line of a change, each on its own line.
std::string effects(const BudgetPlan& p, const LimitsView& v, bool now) {
#if NIMBUS_SPEND_FIGURES
  if (isDay(p)) {
    const std::string line = dayEffect(p, now);
    return line.empty() ? line : "\n" + line;
  }
#endif
  const std::vector<std::string> lines = p.overall ? overallEffects(p, v, now) : providerEffects(p, v, now);
  std::string s;
  for (const std::string& l : lines) s += "\n" + l;
  return s;
}

std::string questionLine(const BudgetPlan& p) {
  const std::string noun = nounOf(p.req.target);
  if (p.overall)
    return p.overallActiveBefore ? "Change the monthly limit for everything from " + formatUsd(p.fromMicro) + " to " +
                                       formatUsd(p.toMicro) + "?"
                                 : "Turn on a monthly limit of " + formatUsd(p.toMicro) + " for everything?";
#if NIMBUS_SPEND_FIGURES
  if (isDay(p)) return dayPlanText(DayText::Question, p);
#endif
  if (p.req.verb == BudgetVerb::Off) return "Remove the " + noun + " monthly limit of " + formatUsd(p.fromMicro) + "?";
  return p.fromMicro ? "Change the " + noun + " monthly limit from " + formatUsd(p.fromMicro) + " to " +
                           formatUsd(p.toMicro) + "?"
                     : "Set a monthly limit of " + formatUsd(p.toMicro) + " for " + nameOf(p.req.target) + "?";
}

std::string doneLine(const BudgetPlan& p) {
  const std::string noun = nounOf(p.req.target);
  if (p.overall)
    return "Done. The monthly limit for everything is now " + formatUsd(p.toMicro) +
           (p.overallActiveBefore ? " (it was " + formatUsd(p.fromMicro) + ")." : std::string(" (it was off)."));
#if NIMBUS_SPEND_FIGURES
  if (isDay(p)) return dayPlanText(DayText::Done, p);
#endif
  if (p.req.verb == BudgetVerb::Off)
    return "Done. The " + noun + " monthly limit of " + formatUsd(p.fromMicro) + " is removed.";
  return "Done. The " + noun + " monthly limit is now " + formatUsd(p.toMicro) +
         (p.fromMicro ? " (it was " + formatUsd(p.fromMicro) + ")." : std::string(" (it had none)."));
}

std::string agoText(uint32_t s) {
  if (s < 60) return "just now";
  if (s < 3600) return std::to_string(s / 60) + " min ago";
  if (s < 86400) return std::to_string(s / 3600) + " h ago";
  return std::to_string(s / 86400) + (s < 2 * 86400 ? " day ago" : " days ago");
}

std::string choiceLine(const ModelFacts& f) {
  if (f.runsOnHost.empty())
    return placed("No AI service is set up yet, so the assistant can't answer. Get an access key from an AI service's website "
                  "(for example Anthropic or OpenAI) and paste it on the device's web page under AI.");
  // The service by its name; the model id only after it (review: the customer reader, "(model: <id>)").
  const std::string model = f.runsOnModel.empty() ? std::string() : " (model: " + f.runsOnModel + ")";
  const std::string runs = nameOf(f.runsOnHost);
  if (f.chosenHost.empty()) return "The assistant answers with " + runs + ", the first AI service in your order" + model + ".";
  if (f.chosenHost == f.runsOnHost) return "The assistant answers with " + runs + ", your choice" + model + ".";
  return "You chose " + nameOf(f.chosenHost) + ", but it has no access key, so the assistant answers with " + runs + model +
         ". Add " + nameOf(f.chosenHost) + "'s key under AI on the web page to use it.";
}

std::string lastLine(const ModelFacts& f) {
  const LastTurnFacts& t = f.last;
  if (!t.known) return placed("No replies yet since the device started.");
  const std::string model = !t.concreteModel.empty() ? t.concreteModel : t.model;
  std::string s = "Last reply (" + agoText(t.agoS) + ")";
  s += t.ok ? ": " + nameOf(t.host) + (model.empty() ? std::string() : " (model: " + model + ")") + "."
            : " didn't go through on " + nameOf(t.host) + ".";
  if (!t.requestedHost.empty() && t.requestedHost != t.host)
    s += " It switched from " + nameOf(t.requestedHost) + " to " + nameOf(t.host) + " partway.";
  return s;
}

std::string modelPausedLine(const ModelFacts& f) {
  const LimitsView& v = f.limits;
  const std::string line = pausedLine(v);
  const bool headPaused = v.frozen || !pauseReason(v, f.runsOnHost).empty();
  if (!headPaused || f.runsOnHost.empty() || v.frozen) return line;
  return line + " A backup is answering while your usual AI service (" + nameOf(f.runsOnHost) + ") is paused. It "
         "switches back by itself when " + nameOf(f.runsOnHost) + " is available again.";
}

}  // namespace

std::string usageText(const LimitsView& v) {
  if (!v.loaded)
    return placed("Spending isn't ready yet because the device is still starting up. Try again in a minute.");
  std::string s = "You've spent about " + formatUsd(v.spentMicro) + " on AI this month.";
  s += "\n" + overallLine(v);
  for (const LimitRow& r : v.rows)
    if (r.capMicro || r.spentMicro) s += "\n" + rowLine(v, r);
  s += "\n" + todayLine(v) + "\n" + pausedLine(v);
  if (!v.resetsOn.empty()) s += "\nMonthly totals reset on " + v.resetsOn + ".";
  return s + "\n" + hintLine(v) + causeLines(v);
}

#if NIMBUS_SPEND_FIGURES
namespace {
// Lane E2-SET1: a setting's change in the owner's words: "the price of gpt-x (openai)", "$3.00 in and ...".
bool settingPlan(const BudgetPlan& p, std::string& what, std::string& to) {
  return p.req.verb == BudgetVerb::Setting && settings::confirmWords(p.req.target, p.req.value, what, to);
}
}  // namespace
#endif

std::string proposalText(const BudgetPlan& p, const LimitsView& v) {
  if (p.verdict != BudgetVerdict::Ok) return p.why;
#if NIMBUS_SPEND_FIGURES
  std::string what, to;
  if (settingPlan(p, what, to))
    return "Change " + what + " to " + to + "?\nSend /budget confirm within " + minutesText() +
           " to apply it. Any other message cancels it.";
#endif
  const std::string spent = p.overall ? "Spend so far this month: " + formatUsd(p.spentMicro) + "."
#if NIMBUS_SPEND_FIGURES
                            : isDay(p)   ? dayPlanText(DayText::Spent, p)
#endif
                                      : capitalFirst(nounOf(p.req.target)) + " spend so far: " + formatUsd(p.spentMicro) +
                                            ".";
  return questionLine(p) + "\n" + spent + effects(p, v, false) + "\nSend /budget confirm within " + minutesText() +
         " to apply it. Any other message cancels it.";
}

std::string appliedText(const BudgetPlan& p, const LimitsView& v) {
#if NIMBUS_SPEND_FIGURES
  std::string what, to;
  if (settingPlan(p, what, to)) return "Done. " + capitalFirst(what) + " is now " + to + ".";
#endif
  return doneLine(p) + effects(p, v, true);
}

std::string replanRefusedText(const BudgetPlan& p) {
  if (p.notReady) return p.why;   // the plan's own flag, never its words (lane E2-COPYB)
#if NIMBUS_SPEND_FIGURES
  if (p.req.verb == BudgetVerb::Setting) return "The setting changed since the assistant asked, so your change wasn't made.";
#endif
  // Review copyb-05: the plan differs because a limit changed or because this month's spending crossed one.
  std::string lead = "Something changed since you asked (your limits, or this month's spending passed a limit), "
                     "so your change wasn't made.";
#if NIMBUS_SPEND_FIGURES
  if (isDay(p)) lead = "Something changed since you asked (your cap, or today's spending passed it), so your change "
                       "wasn't made.";
#endif
  if (p.verdict == BudgetVerdict::Ok)   // the same command now states other effects: show them first
    return lead + " Send " + budgetCommandText(p.req) + " again to see what it would do now.";
  return lead + " " + p.why;
}

std::string storeFailedText(const BudgetRequest& req) {
#if NIMBUS_SPEND_FIGURES
  if (req.verb == BudgetVerb::Setting) return "Couldn't save the change, so nothing changed. (ref B01)";
#endif
  return "Couldn't save the change, so nothing changed. To try again, send " + budgetCommandText(req) + ". (ref B01)";
}

std::string confirmMissText(BudgetConfirm::Ended why, const BudgetRequest& last) {
  using E = BudgetConfirm::Ended;
#if NIMBUS_SPEND_FIGURES
  // A setting the assistant asked for has no command of its own (budgetCommandText is ""): never "send ... again".
  const std::string cmd = last.target.empty() ? std::string() : budgetCommandText(last);
  const std::string again = cmd.empty() ? std::string() : " To try again, send " + cmd + ".";
#else
  const std::string again = last.target.empty() ? std::string() : " To try again, send " + budgetCommandText(last) + ".";
#endif
  switch (why) {
    case E::Expired:
      return "That change waited more than " + minutesText() + ", so nothing changed." + again;
    case E::Cancelled:
      return "That change was cancelled, so nothing changed.";
    case E::OtherMessage:
      return "That change was cancelled by your next message, so nothing changed." + again;
    case E::OtherChat:
      return "There's no change to confirm. Send your /budget change first, then /budget confirm.";
    case E::ConfirmedElsewhere:
      return "That change was cancelled because a confirmation came from another chat, so nothing changed." + again;
    case E::Failed:
      return "The last change didn't go through." + again;
    case E::OutOfOrder:
      return "Nothing changed. Send your /budget change again, then /budget confirm.";
    case E::Confirmed:
      return "Nothing is waiting: the last change is already applied.";
    case E::None:
      break;
  }
  return "There's no change to confirm. Send your /budget change first, then /budget confirm.";
}

std::string cancelText(bool cancelled) {
  return cancelled ? std::string("Cancelled. Nothing changed.") : std::string("No change is waiting.");
}

std::string budgetHelpText() {
  std::string providers;
  for (const std::string& p : budgetProviders()) providers += (providers.empty() ? "" : ", ") + p;
  return "Spending commands:\n"
         "/usage - this month's spending and limits\n"
         "/budget and a service name from /usage, then the amount (for example /budget openai 30) - a monthly limit "
         "for one AI service\n"
         "/budget all 30 - set one $30 limit for everything\n"
         "/budget and a service name, then off (for example /budget openai off) - remove that AI service's limit\n"
         "/budget confirm - apply the change you just asked for (within " + minutesText() + "); /budget cancel drops it\n"
         "/budget profile small - replies remember less of the chat and cost less (choices: tiny, small, medium, large, "
         "full; full is the default)\n"
         "AI services: " + providers + placed(". For a big raise the device asks you to add the word yes.");
}

std::string modelText(const ModelFacts& f) {
  return choiceLine(f) + "\n" + lastLine(f) + "\n" + modelPausedLine(f);
}

std::string changeSummary(const BudgetPlan& p) {
#if NIMBUS_SPEND_FIGURES
  if (isDay(p)) return dayPlanText(DayText::Summary, p);
  std::string what, to;
  if (settingPlan(p, what, to)) return capitalFirst(what) + " changed to " + to;
#endif
  if (p.overall)
    return "Monthly limit for everything changed from " + (p.overallActiveBefore ? formatUsd(p.fromMicro) : std::string("off")) +
           " to " + formatUsd(p.toMicro);
  const std::string name = capitalFirst(nounOf(p.req.target));
  if (p.req.verb == BudgetVerb::Off) return name + " monthly limit of " + formatUsd(p.fromMicro) + " removed";
  return name + " monthly limit changed from " + (p.fromMicro ? formatUsd(p.fromMicro) : std::string("none")) +
         " to " + formatUsd(p.toMicro);
}

}  // namespace orch
}  // namespace nimbus
