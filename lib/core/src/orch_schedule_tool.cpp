// orch_schedule_tool.cpp - engine 2's `schedule` tool, the loops2 sidecar codec and the fires
// (lane RB-U1b; schedule_tool.h). Engine 2 only (tools/engine/engine2_only.txt). Every string
// literal in this file is model text (gen_model_text_catalog.py E2_EXTRA_SOURCES, tool_results):
// keys, values and result lines alike, so formatting uses char literals and digits by hand.
#include "nimbus/orch/schedule_tool.h"

#include <algorithm>
#include <cstring>
#include <new>

#include "nimbus/orch/file_aids.h"           // detail::Txt: text put together piece by piece
#include "nimbus/orch/owner_prefs.h"         // standingBlocksFire (E2-SAY1)
#include "nimbus/orch/self_wakeup.h"         // inQuietHours (E2-SAY1)
#include "nimbus/orch/unattended_policy.h"   // kMaxWakeHops (G07), unattendedGranted (E2-SAY1)
#include "nimbus/utf8.h"

namespace nimbus {
namespace orch {
namespace schedule {

// The lines the tool and the fires (nimbus/harness/schedule_fire.h) share.
namespace words {
const char kNoEntry[] = "no entry ";
const char kUnreadable[] = "loops2.json unreadable";
}  // namespace words

namespace {

// ---- the words the model reads and writes ---------------------------------------------------
constexpr char kOp[] = "op", kKind[] = "kind", kId[] = "id", kWhen[] = "when", kText[] = "text", kEvery[] = "every";
constexpr char kCreate[] = "create", kUpdate[] = "update", kDelete[] = "delete", kList[] = "list";
constexpr char kReminder[] = "reminder", kRoutine[] = "routine", kWakeup[] = "wakeup";
constexpr char kDays[] = "sunmontuewedthufrisat";   // three letters a day, bit 0 = Sunday
constexpr char kDaily[] = "daily", kWeekly[] = "weekly", kMin[] = "min", kHour[] = "h", kSec[] = "s";
using namespace store;   // the sidecar keys and file names (schedule_tool.h; no model reads them)
using namespace words;   // the lines the fires share (defined below)
using aids::detail::Txt;   // one call a piece: a chain of operator+ costs the image a string and its cleanup for each

// results
constexpr char kStored[] = "stored ", kUpdated[] = "updated ", kDeleted[] = "deleted ", kNoEntries[] = "none";
constexpr char kWaiting[] = " (needs approval)", kPaused[] = " (paused)";
// G96 (E2-Z8): the last result loop.list showed, and a target chat named by the owner.
constexpr char kLastOk[] = " (last ok)", kLastFail[] = " (last fail: ", kLastSkipped[] = " (last skipped)";
constexpr char kLastHeld[] = " (last held by a standing rule)";   // holdByRule
// E2-SAY1: what happens to the entry when it comes up, a line each, only where it holds.
constexpr char kQuiet[] = "\nquiet hours 22:00-", kQuietRun[] = ": it runs at ", kQuietAnswer[] = ": its answer comes at ",
               kQuietAnswers[] = ": an answer in them comes at ";
constexpr char kRunsA[] = "\nmax ", kRunsB[] = " runs a day: used up after ", kRunsC[] = ", then none until midnight";
constexpr char kRuleStops[] = "\na standing rule stops it", kRuleOn[] = " on ";
constexpr char kClosed[] = "\nclosed to it: ", kOpensWith[] = " (open after /loop grants on)", kAnd[] = ", ";
// What each tool class is called there, in ToolUse's order (null: said by the word before it, or never closed).
constexpr const char* kUseWords[] = {nullptr, "file changes", "notes", "sending files",
                                     "web search, sub-agents, images, connected services", "schedule changes",
                                     "light and sound", "settings", nullptr};
static_assert(sizeof(kUseWords) / sizeof(kUseWords[0]) == kToolUseCount, "");   // a new tool class needs its word here
constexpr char kChatOwner[] = "chat: only the owner's own message sets another chat";
constexpr char kChatNotAllowed[] = "chat: not an allowed chat";
constexpr char kChat[] = "chat";
// errors
constexpr char kBadOp[] = "op: create|update|delete|list";
constexpr char kBadKind[] = "kind: reminder|routine|wakeup";
constexpr char kNoText[] = "text empty";
constexpr char kOverA[] = "text over ", kOverB[] = " B limit";
constexpr char kBadWhen[] = "when: YYYY-MM-DD HH:MM";
constexpr char kWhenRange[] = "when: 2 min to 7 days ahead";
constexpr char kBadEveryA[] = "every: daily HH:MM|weekly mon,thu HH:MM|every N min|h (",
               kBadEveryB[] = " min+)";
constexpr char kWrongKey[] = "reminder, wakeup: when; routine: every";
constexpr char kFull[] = "max ", kFullB[] = " entries", kFullWakeups[] = " wakeups";
constexpr char kNoClock[] = "clock not set";
constexpr char kNotHere[] = "unattended: list/reminder only";
constexpr char kNotStored[] = "write refused";
constexpr char kNoId[] = "id missing";
constexpr char kNothing[] = "no change";
constexpr char kKindDiffers[] = "kind differs";
constexpr char kNoMemory[] = "out of memory";

const char* kindSlug(Kind k) { return k == Kind::Reminder ? kReminder : k == Kind::Wakeup ? kWakeup : kRoutine; }

// A kind's slug back; false on any other word.
bool kindOfSlug(const std::string& w, Kind& out) {
  for (Kind k : {Kind::Reminder, Kind::Routine, Kind::Wakeup})
    if (w == kindSlug(k)) return out = k, true;
  return false;
}
bool atWhen(Kind k) { return k != Kind::Routine; }   // a reminder and a wakeup run once, at `when`

std::string str(JsonObjectConst a, const char* key) {
  const char* v = a[key] | "";
  return v;
}

void two(std::string& s, int n) {
  s += (char)('0' + n / 10 % 10);
  s += (char)('0' + n % 10);
}

// "HH:MM" from a minute of the day.
void hhmm(std::string& s, int minute) {
  two(s, minute / 60);
  s += ':';
  two(s, minute % 60);
}
static_assert(kQuietHoursStart == 22 * 60, "");   // kQuiet says it

// Reads exactly `n` digits at `p` (advanced past them); false otherwise.
bool digits(const std::string& s, size_t& p, size_t n, int& out) {
  out = 0;
  for (size_t i = 0; i < n; ++i, ++p) {
    if (p >= s.size() || s[p] < '0' || s[p] > '9') return false;
    out = out * 10 + (s[p] - '0');
  }
  return true;
}

// "HH:MM" from `p` to the end of `s`.
bool parseHhmm(const std::string& s, size_t p, uint16_t& minute) {
  int h = 0, m = 0;
  if (!digits(s, p, 2, h) || p >= s.size() || s[p++] != ':' || !digits(s, p, 2, m) || p != s.size()) return false;
  if (h > 23 || m > 59) return false;
  minute = (uint16_t)(h * 60 + m);
  return true;
}

bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
int monthDays(int y, int m) {
  static const uint8_t k[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return m == 2 && leap(y) ? 29 : k[m - 1];
}

// "mon,thu" -> the week mask; 0 on any other word.
uint8_t dayMask(const std::string& list) {
  uint8_t mask = 0;
  size_t p = 0;
  while (p <= list.size()) {
    const size_t comma = std::min(list.find(',', p), list.size());
    const std::string day = list.substr(p, comma - p);
    int bit = -1;
    for (int d = 0; d < 7 && day.size() == 3; ++d)
      if (day.compare(0, 3, kDays + d * 3, 3) == 0) bit = d;
    if (bit < 0) return 0;
    mask |= (uint8_t)(1u << bit);
    p = comma + 1;
  }
  return mask;
}

// The days of a mask as the schedule's own words, Monday first: "mon,thu".
void dayWords(std::string& s, uint8_t mask) {
  bool more = false;
  for (int d = 0; d < 7; ++d) {
    const int bit = (d + 1) % 7;
    if (!(mask & (1u << bit))) continue;
    if (more) s += ',';
    more = true;
    s.append(kDays + bit * 3, 3);
  }
}

bool parseInterval(const std::string& rest, uint32_t minIntervalSec, SchedSpec& out) {
  size_t p = 0;
  uint32_t n = 0;
  while (p < rest.size() && rest[p] >= '0' && rest[p] <= '9' && n < 100000) n = n * 10 + (uint32_t)(rest[p++] - '0');
  if (p == 0 || p >= rest.size() || rest[p] != ' ') return false;
  const std::string unit = rest.substr(p + 1);
  const uint32_t mult = unit == kMin ? 60u : unit == kHour ? 3600u : 0u;
  if (!mult || n == 0 || n * mult < minIntervalSec) return false;
  out.kind = SchedKind::Interval;
  out.intervalSec = n * mult;
  return true;
}

// The first `n` bytes of `text` with each run of spaces, tabs and line breaks as one space, none first.
std::string flatHead(const std::string& text, size_t n) {
  std::string head;
  for (char ch : text) {
    if (head.size() >= n) break;
    const bool space = ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t';
    if (space && (head.empty() || head.back() == ' ')) continue;
    head += space ? ' ' : ch;
  }
  return head;
}

// ---- the sidecar --------------------------------------------------------------------------------
void putStrings(JsonObject o, const char* key, const std::vector<std::string>& v) {
  if (v.empty()) return;
  JsonArray a = o[key].to<JsonArray>();
  for (const std::string& s : v) a.add(s);
}

std::vector<std::string> getStrings(JsonObjectConst o, const char* key) {
  std::vector<std::string> v;
  for (JsonVariantConst x : o[key].as<JsonArrayConst>())
    if (x.is<const char*>()) v.push_back(x.as<const char*>());
  return v;
}

bool readExtra(JsonObjectConst o, Extra& e) {
  e.id = str(o, kId);
  if (e.id.empty()) return false;
  if (!kindOfSlug(str(o, kKind), e.kind)) e.kind = Kind::Routine;
  e.tools = getStrings(o, kTools);
  e.paths = getStrings(o, kPaths);
  e.holdS = o[kHoldS] | 0u;
  e.hops = (uint8_t)(o[kHops] | 0u);
  e.setAt = o[kSetAt] | (uint64_t)0;
  e.outside = o[kOutside] | false;
  for (JsonVariantConst x : o[kOutsideAt].as<JsonArrayConst>()) e.outsideAt.push_back(x | 0ull);
  return true;
}

// ---- one call -----------------------------------------------------------------------------------
enum class Op : uint8_t { Create, Update, Delete, List, Bad };

Op opOf(JsonObjectConst a) {
  if (a[kOp].isNull()) return Op::Create;   // as the rails read it
  const std::string op = str(a, kOp);
  if (op == kCreate) return Op::Create;
  if (op == kUpdate) return Op::Update;
  if (op == kDelete) return Op::Delete;
  if (op == kList) return Op::List;
  return Op::Bad;
}

// The kind the call names: 0 none, 1 reminder, 2 routine, 3 wakeup, -1 a word that is none of them.
int kindArg(JsonObjectConst a) {
  if (a[kKind].isNull()) return 0;
  Kind k = Kind::Routine;
  return kindOfSlug(str(a, kKind), k) ? (int)k + 1 : -1;
}

constexpr uint8_t kEveryDay = 0x7F;

// The days of `days` (bit 0 = Sunday) on which one of the owner's rules holds `l` back, asked as the loops tick asks;
// `rule`: that rule (of several, the last day's).
uint8_t stoppedDays(const std::vector<std::string>& standing, const LoopRecord& l, uint8_t days, std::string& rule) {
  uint8_t stopped = 0;
  for (int d = 0; d < 7 && !standing.empty(); ++d) {
    if (!(days & (1u << d))) continue;
    StandingBlock b = standingBlocksFire(standing, l.prompt, l.name, d);
    if (!b.blocked) continue;
    stopped |= (uint8_t)(1u << d);
    rule.swap(b.rule);
  }
  return stopped;
}

struct Call {
  Host& host;
  JsonObjectConst a;
  const CallCtx& ctx;
  std::vector<LoopRecord>* live = nullptr;
  std::vector<Extra> extras{};
  ToolResult out{};
  std::vector<LoopRecord> waiting{};   // E2-PAR1: stored this call, waiting for the owner (told after the lock)
  HostRules rules{};   // E2-SAY1: read before the lock, for a create and an update

  // The call's result, in one place for every way out (the image).
  __attribute__((noinline)) bool no(std::string_view why) {
    out = ToolResult::fail(std::string(why));
    return false;
  }
  __attribute__((noinline)) void yes(std::string_view what, std::string_view of) {
    out = ToolResult::ok(aids::detail::join({what, of}));
  }

  void whenText(std::string& s, const LoopRecord& l) {
    const CivilTime c = host.epochToLocal(l.nextRun);
    s += std::to_string(c.year);
    s += '-';
    two(s, c.month);
    s += '-';
    two(s, c.day);
    s += ' ';
    hhmm(s, c.hour * 60 + c.min);
  }

  void line(Txt& t, const LoopRecord& l) {
    const Kind k = kindOf(l, findExtra(extras, l.id));
    t << l.id;
    t.s += ' ';
    t << kindSlug(k);
    t.s += ' ';
    if (atWhen(k)) whenText(t.s, l);
    else t << everyText(l.sched);
    if (!l.approved) t << kWaiting;
    if (!l.enabled) t << kPaused;
    lastText(t, l);
    if (!l.chatId.empty() && l.chatId != ctx.chatId) t << " -> " << l.chatId;   // G96: another chat
    t.s += ':';
    t.s += ' ';
    t << l.prompt;
  }

  static void lastText(Txt& t, const LoopRecord& l) {
    if (l.lastResult == LastResult::Ok) t << kLastOk;
    if (l.lastResult == LastResult::Skipped) t << (ruleHeld(l.lastErr) ? kLastHeld : kLastSkipped);
    if (l.lastResult != LastResult::Fail) return;
    t << kLastFail << std::string_view(l.lastErr).substr(0, 60);
    t.s += ')';
  }

  // ---- E2-SAY1 (rulings 693, 695): what the stored entry meets when it comes up -----------------------------------
  // Quiet hours: when what comes up in them really comes. A reminder is never held (it has no line here at all).
  // Returned: the seconds a wake-up waits for their end (0: it runs at its time).
  uint32_t quietText(Txt& t, const LoopRecord& l, Kind k, const CivilTime& at) {
    const uint16_t end = (uint16_t)rules.quietEnd;
    const bool wakeup = k == Kind::Wakeup;
    if (rules.quietEnd < 0 || end == kQuietHoursStart || (wakeup && !rules.wakeupsWait)) return 0;
    const char* what = kQuietAnswers;
    const uint16_t minute = (uint16_t)(wakeup ? at.hour * 60 + at.min : l.sched.minuteOfDay);
    if (l.sched.kind != SchedKind::Interval) {
      if (!inQuietHours(minute, end)) return 0;
      what = wakeup ? kQuietRun : kQuietAnswer;
    }
    t << kQuiet;
    hhmm(t.s, end);
    t << what;
    hhmm(t.s, end);
    return wakeup ? (1440u + end - minute) % 1440u * 60u : 0;
  }

  // An interval that asks for more runs than a day gives.
  void runsText(Txt& t, const LoopRecord& l) {
    const uint32_t after = (uint32_t)rules.runsPerDay * l.sched.intervalSec;
    if (l.sched.kind != SchedKind::Interval || !after || after >= 86400) return;
    const bool hours = after % 3600 == 0;
    t << kRunsA << uint64_t(rules.runsPerDay) << kRunsB << uint64_t(after / (hours ? 3600 : 60));
    t.s += ' ';
    t << (hours ? kHour : kMin) << kRunsC;
  }

  // A standing rule of the owner's that will hold it back on one of its days (the loops tick asks the same function): a
  // wake-up's one day, a weekly one's own, else all. The rule's own words go to the owner's turn alone.
  void ruleText(Txt& t, const LoopRecord& l, const CivilTime& at) {
    const uint8_t days = l.sched.kind == SchedKind::Weekly ? l.sched.weekMask
                         : l.sched.kind != SchedKind::Once
                             ? kEveryDay
                             : (uint8_t)(1u << civilFromDays(daysFromCivil(at.year, (unsigned)at.month, (unsigned)at.day)).wday);
    std::string rule;
    const uint8_t stopped = stoppedDays(rules.standing, l, days, rule);
    if (!stopped) return;
    t << kRuleStops;
    if (stopped != days) {
      t << kRuleOn;
      dayWords(t.s, stopped);
    }
    if (!ctx.owner && !ctx.ownerTurn) return;
    t.s += ':';
    t.s += ' ';
    t << rule;
  }

  // What its row of the policy table closes to it. A marked entry's fire reads the switch as off (routineFire).
  void closedText(Txt& t, const LoopRecord& l, Kind k) {
    UnattendedFacts f;
    f.cls = k == Kind::Wakeup ? TurnClass::Wakeup : TurnClass::Routine;
    const Extra* e = findExtra(extras, l.id);
    const bool marked = e && e->outside;
    bool any = false;
    for (int u = 0; u < kToolUseCount; ++u) {
      f.routineGrants = rules.grants && !marked;
      if (!kUseWords[u] || unattendedGranted(f, (ToolUse)u)) continue;
      t << (any ? kAnd : kClosed) << kUseWords[u];
      any = true;
      f.routineGrants = !marked;
      if (unattendedGranted(f, (ToolUse)u)) t << kOpensWith;
    }
  }

  // The entry's line, then what happens to it. A reminder is the person's own words and comes at its time (ruling 695 c).
  void answer(const char* head, const LoopRecord& l) {
    const Kind k = kindOf(l, findExtra(extras, l.id));
    Txt t;
    line(t, l);
    if (k != Kind::Reminder) {
      const uint32_t waits = quietText(t, l, k, host.epochToLocal(l.nextRun));
      runsText(t, l);
      ruleText(t, l, host.epochToLocal(l.nextRun + waits));   // the rule is asked for the day it runs
      closedText(t, l, k);
    }
    yes(head, t.s);
  }

  // G96: the chat an entry delivers to: this turn's, or an allowed chat the owner named.
  bool setChat(LoopRecord& l) {
    const std::string chat = str(a, kChat);
    l.chatId = chat.empty() ? ctx.chatId : chat;
    if (l.chatId == ctx.chatId) return true;
    // E2-Z15 item 8: the owner's own attended turn (ownerTurn), or his command (owner).
    const bool byOwner = (ctx.owner || ctx.ownerTurn) && ctx.origin == notes::Origin::Attended;
    // Lane E2-HST1: after outside content was read, only another chat of his own (mayRun: a reminder alone).
    const bool toHimself = ctx.ownerTurn && ctx.origin == notes::Origin::Tainted && host.samePerson(chat, ctx.chatId);
    if (!byOwner && !toHimself) return no(kChatOwner);
    return host.chatAllowed(chat) || no(kChatNotAllowed);
  }

  // Lane E2-SML3: does entry `l` take the mark of outside content along? As a sent text: into another person's chat, when
  // the conversation holds some. In his own chats the assistant's own answer is unmarked one message later too. An entry
  // with no chat goes to the owner, who alone sets entries for others.
  bool fromOutside(const LoopRecord& l) { return ctx.outside && !l.chatId.empty() && !host.samePerson(l.chatId, ctx.chatId); }

  // The live wakeups (their sidecar entries).
  int wakeups() {
    int n = 0;
    for (const LoopRecord& l : *live) {
      const Extra* e = findExtra(extras, l.id);
      n += e && e->kind == Kind::Wakeup;
    }
    return n;
  }

  // The reminder's moment, as a record's schedule; false when the call is refused.
  bool setWhen(LoopRecord& l) {
    const Clock c = host.clock();
    if (!c.valid) return no(kNoClock);
    CivilTime t;
    uint64_t at = 0;
    if (!parseWhen(str(a, kWhen), t) || !host.localToEpoch(t, at)) return no(kBadWhen);
    if (at < c.now + kWakeupMinSec || at > c.now + kWakeupMaxSec) return no(kWhenRange);
    l.sched.kind = SchedKind::Once;
    l.sched.intervalSec = (uint32_t)(at - c.now);
    l.nextRun = at;
    return true;
  }

  bool setEvery(LoopRecord& l) {
    SchedSpec s;
    if (!parseEvery(str(a, kEvery), host.minIntervalSec(), s)) return numbered(kBadEveryA, (host.minIntervalSec() + 59) / 60, kBadEveryB);
    l.sched = s;
    l.nextRun = host.nextRun(l, host.clock().now);
    return true;
  }

  // A text the owner sent, whole or refused.
  bool setText(LoopRecord& l) {
    const std::string t = str(a, kText);
    if (t.empty()) return no(kNoText);
    if (t.size() > (size_t)kLoopPromptMax) return numbered(kOverA, kLoopPromptMax, kOverB);
    l.prompt = t;
    l.name = nameFor(t);
    if (!ruleHeld(l.lastErr)) return true;   // a new text is a new entry to the rule that held the old one
    l.lastErr.clear();
    l.lastResult = LastResult::None;
    return true;
  }

  // A refusal with a number in it.
  bool numbered(const char* before, uint32_t n, const char* after) {
    Txt t;
    t << before << uint64_t(n) << after;
    return no(t.s);
  }

  // Sidecar first (a create or an update), then loops.json; the live table only when both landed.
  bool commit(std::vector<LoopRecord>& next) {
    if (!host.writeSidecar(dumpSidecar(prunedSidecar(extras, next))) || !host.saveLoops(next)) return no(kNotStored);
    *live = next;
    return true;
  }

  LoopRecord* find(std::vector<LoopRecord>& v, const std::string& id) {
    for (LoopRecord& l : v)
      if (l.id == id && !host.reserved(id)) return &l;
    return nullptr;
  }

  bool create() {
    const int k = kindArg(a);
    if (k <= 0) return no(kBadKind);
    const Kind kind = (Kind)(k - 1);
    const bool once = atWhen(kind);
    LoopRecord l;
    if (!setText(l)) return false;
    if (!a[once ? kEvery : kWhen].isNull()) return no(kWrongKey);
    if (countedEntries(host, *live) >= host.maxCount()) return numbered(kFull, host.maxCount(), kFullB);
    if (kind == Kind::Wakeup && wakeups() >= kWakeupMaxPending)   // engine 1's wakeup.set cap
      return numbered(kFull, kWakeupMaxPending, kFullWakeups);
    l.id = host.newId(*live);
    const bool byOwner = ctx.owner && ctx.origin == notes::Origin::Attended;
    if (!setChat(l) || !(once ? setWhen(l) : setEvery(l))) return false;
    l.createdBy = byOwner ? CreatedBy::Owner : CreatedBy::Agent;
    l.approved = autoApproved(l.sched.kind, !byOwner, host.askFirst());
    Extra e;
    e.id = l.id;
    e.kind = kind;
    e.hops = ctx.origin == notes::Origin::Attended ? 0 : ctx.hops;   // G07: the chain the next hop continues
    e.setAt = host.clock().now;   // E2-Z28: an owner's message after this restarts the chain (engine 1)
    e.outside = fromOutside(l);
    extras.erase(std::remove_if(extras.begin(), extras.end(), [&](const Extra& x) { return x.id == e.id; }), extras.end());
    extras.push_back(e);
    std::vector<LoopRecord> next = *live;
    next.push_back(l);
    return commit(next) && landed(kStored, l, true);
  }

  // A record landed: its line, and the owner is told when it waits for him now (E2-PAR1).
  bool landed(const char* head, const LoopRecord& l, bool wasApproved) {
    answer(head, l);
    if (wasApproved && !l.approved) waiting.push_back(l);
    return true;
  }

  // The fields an update names, applied to `l`; false when the call is refused.
  bool applyUpdate(LoopRecord& l, Kind k) {
    const bool when = !a[kWhen].isNull(), every = !a[kEvery].isNull(), text = !a[kText].isNull();
    if (!when && !every && !text) return no(kNothing);
    if (atWhen(k) ? every : when) return no(kWrongKey);
    if (text && !setText(l)) return false;
    if (when && !setWhen(l)) return false;
    if (every && !setEvery(l)) return false;
    if (when) l.consecFails = 0;                 // a new moment starts with its one short retry
    if (k == Kind::Routine) l.approved = false;   // a changed routine waits for the owner again
    return true;
  }

  // The mark of the text entry `l` has now; an old record with no side entry gets one only when it is marked.
  void markText(const LoopRecord& l, Kind k) {
    const bool outside = fromOutside(l);
    for (Extra& e : extras)
      if (e.id == l.id) return void(e.outside = outside);
    if (!outside) return;
    Extra e;
    e.id = l.id;
    e.kind = k;
    e.outside = true;
    extras.push_back(e);
  }

  // The entry an update or a delete names, in a copy of the table; null when the call is refused.
  LoopRecord* named(std::vector<LoopRecord>& next, std::string& id) {
    id = str(a, kId);
    if (id.empty()) return no(kNoId), nullptr;
    next = *live;
    LoopRecord* l = find(next, id);
    if (!l) no(aids::detail::join({kNoEntry, id}));
    return l;
  }

  bool update() {
    std::string id;
    std::vector<LoopRecord> next;
    LoopRecord* l = named(next, id);
    if (!l) return false;
    const Kind k = kindOf(*l, findExtra(extras, id));
    const int asked = kindArg(a);
    if (asked < 0) return no(kBadKind);
    if (asked > 0 && (Kind)(asked - 1) != k) return no(kKindDiffers);
    const bool wasApproved = l->approved;
    if (!applyUpdate(*l, k)) return false;
    const LoopRecord done = *l;
    if (!a[kText].isNull()) markText(done, k);
    return commit(next) && landed(kUpdated, done, wasApproved);   // put back to waiting: told once
  }

  // loops.json first; the sidecar after it (refused: an orphan entry, dropped by the next write).
  bool remove() {
    std::string id;
    std::vector<LoopRecord> next;
    LoopRecord* l = named(next, id);
    if (!l) return false;
    next.erase(next.begin() + (l - next.data()));
    if (!host.saveLoops(next)) return no(kNotStored);
    *live = next;
    (void)host.writeSidecar(dumpSidecar(prunedSidecar(extras, next)));
    host.forgetState(id);
    yes(kDeleted, id);
    return true;
  }

  bool list() {
    Txt t;
    for (const LoopRecord& l : *live) {
      if (host.reserved(l.id)) continue;
      if (!t.s.empty()) t.s += '\n';
      line(t, l);
    }
    if (t.s.empty()) t << kNoEntries;
    yes({}, t.s);
    return true;
  }

  bool run(std::vector<LoopRecord>& table) {
    live = &table;
    std::string side;
    const bool readable = host.readSidecar(side) && loadSidecar(side, extras);
    const Op op = opOf(a);
    // An unreadable sidecar is never rewritten from nothing: its kinds, tools and marks would go.
    if (!readable && op != Op::List) return no(kUnreadable);
    if (!readable) extras.clear();
    switch (op) {
      case Op::Create: return create();
      case Op::Update: return update();
      case Op::Delete: return remove();
      case Op::List: return list();
      case Op::Bad: break;
    }
    return no(kBadOp);
  }
};

// A turn no person started may list and set a reminder; a wake-up's own turn may set its next hop
// (G07: at most kMaxWakeHops without an attended message, none after outside content).
bool mayRun(JsonObjectConst a, const CallCtx& ctx) {
  if (ctx.origin == notes::Origin::Attended) return true;
  const Op op = opOf(a);
  if (op == Op::List || (op == Op::Create && kindArg(a) == 1)) return true;
  return op == Op::Create && kindArg(a) == (int)Kind::Wakeup + 1 && ctx.origin == notes::Origin::Unattended &&
         ctx.hops >= 1 && ctx.hops < kMaxWakeHops;
}

}  // namespace

// ---- sidecar ------------------------------------------------------------------------------------
std::string dumpSidecar(const std::vector<Extra>& extras) {
  JsonDocument d;
  d[kV] = 1;
  JsonArray arr = d[kLoops].to<JsonArray>();
  for (const Extra& e : extras) {
    JsonObject o = arr.add<JsonObject>();
    o[kId] = e.id;
    o[kKind] = kindSlug(e.kind);
    putStrings(o, kTools, e.tools);
    putStrings(o, kPaths, e.paths);
    if (e.holdS) o[kHoldS] = e.holdS;
    if (e.hops) o[kHops] = e.hops;
    if (e.setAt) o[kSetAt] = e.setAt;
    if (e.outside) o[kOutside] = true;
    if (!e.outsideAt.empty()) {
      JsonArray m = o[kOutsideAt].to<JsonArray>();
      for (uint64_t at : e.outsideAt) m.add(at);
    }
  }
  std::string out;
  serializeJson(d, out);
  return out;
}

bool loadSidecar(const std::string& json, std::vector<Extra>& out) {
  out.clear();
  if (json.empty()) return true;
  JsonDocument d;
  if (deserializeJson(d, json) || !d.is<JsonObject>() || (d[kV] | 0) != 1) return false;
  for (JsonObjectConst o : d[kLoops].as<JsonArrayConst>()) {
    Extra e;
    if (readExtra(o, e)) out.push_back(e);
  }
  return true;
}

const Extra* findExtra(const std::vector<Extra>& extras, const std::string& id) {
  for (const Extra& e : extras)
    if (e.id == id) return &e;
  return nullptr;
}

std::vector<Extra> prunedSidecar(const std::vector<Extra>& extras, const std::vector<LoopRecord>& loops) {
  std::vector<Extra> out;
  for (const Extra& e : extras) {
    const bool live = std::any_of(loops.begin(), loops.end(), [&](const LoopRecord& l) { return l.id == e.id; });
    if (live && !findExtra(out, e.id)) out.push_back(e);
  }
  return out;
}

Kind kindOf(const LoopRecord& l, const Extra* e) {
  if (e) return e->kind;
  return l.sched.kind == SchedKind::Once && l.createdBy == CreatedBy::Owner ? Kind::Reminder : Kind::Routine;
}

// ---- arguments ----------------------------------------------------------------------------------
bool parseWhen(const std::string& s, CivilTime& out) {
  size_t p = 0;
  int y = 0, mo = 0, d = 0;
  if (!digits(s, p, 4, y) || p >= s.size() || s[p++] != '-' || !digits(s, p, 2, mo) || p >= s.size() ||
      s[p++] != '-' || !digits(s, p, 2, d) || p >= s.size() || s[p++] != ' ')
    return false;
  uint16_t minute = 0;
  if (mo < 1 || mo > 12 || d < 1 || d > monthDays(y, mo) || !parseHhmm(s, p, minute)) return false;
  out = CivilTime{};
  out.year = y;
  out.month = mo;
  out.day = d;
  out.hour = minute / 60;
  out.min = minute % 60;
  return true;
}

bool parseEvery(const std::string& s, uint32_t minIntervalSec, SchedSpec& out) {
  const size_t sp = s.find(' ');
  if (sp == std::string::npos) return false;
  const std::string word = s.substr(0, sp), rest = s.substr(sp + 1);
  SchedSpec r;
  if (word == kEvery) {
    if (!parseInterval(rest, minIntervalSec, r)) return false;
  } else if (word == kDaily) {
    r.kind = SchedKind::Daily;
    r.weekMask = 0x7F;
    if (!parseHhmm(rest, 0, r.minuteOfDay)) return false;
  } else if (word == kWeekly) {
    const size_t sp2 = rest.find(' ');
    if (sp2 == std::string::npos) return false;
    r.kind = SchedKind::Weekly;
    r.weekMask = dayMask(rest.substr(0, sp2));
    if (!r.weekMask || !parseHhmm(rest, sp2 + 1, r.minuteOfDay)) return false;
  } else {
    return false;
  }
  out = r;
  return true;
}

std::string everyText(const SchedSpec& s) {
  Txt t;
  if (s.kind == SchedKind::Interval || s.kind == SchedKind::Once) {
    const uint32_t unit = s.intervalSec % 3600 == 0 ? 3600 : s.intervalSec % 60 == 0 ? 60 : 1;
    t << kEvery;
    t.s += ' ';
    t << uint64_t(s.intervalSec / unit);
    t.s += ' ';
    t << (unit == 3600 ? kHour : unit == 60 ? kMin : kSec);   // an engine-1 record may hold seconds
    return std::move(t.s);
  }
  const bool weekly = s.kind != SchedKind::Daily;
  t << (weekly ? kWeekly : kDaily);
  t.s += ' ';
  if (weekly) {
    dayWords(t.s, s.weekMask);
    t.s += ' ';
  }
  hhmm(t.s, s.minuteOfDay);
  return std::move(t.s);
}

std::string nameFor(const std::string& text) {
  const size_t cap = (size_t)kLoopNameMax;
  std::string head = flatHead(text, cap + 1);
  if (head.size() <= cap) {
    while (!head.empty() && head.back() == ' ') head.pop_back();
    return head;
  }
  const size_t sp = head.rfind(' ', cap);
  if (sp != std::string::npos && sp > 0) return head.substr(0, sp);
  head.resize(cap);
  while (!head.empty() && !utf8Valid(head)) head.pop_back();
  return head;
}

// ---- the call -----------------------------------------------------------------------------------
ToolResult call(Host& host, JsonObjectConst args, const CallCtx& ctx) {
  if (!mayRun(args, ctx)) return ToolResult::fail(kNotHere);
  try {
    Call c{host, args, ctx};
    const Op op = opOf(args);
    if (op == Op::Create || op == Op::Update) c.rules = host.rules();
    host.withTable([&c](std::vector<LoopRecord>& t) { c.run(t); });
    for (const LoopRecord& l : c.waiting) host.waitsForOwner(l);   // E2-PAR1: the lock is released
    return c.out;
  } catch (const std::bad_alloc&) {   // ruling 30: a refused allocation is a result (the table is
    return ToolResult::fail(kNoMemory);   // assigned only after both writes landed)
  }
}

// ---- a due entry (E2-SAY1) ----------------------------------------------------------------------
bool dueReminder(Host& host, const LoopRecord& l, uint64_t now) {
  if (l.sched.kind != SchedKind::Once || !isDue(l.nextRun, now)) return false;
  std::string side;
  std::vector<Extra> extras;
  if (!host.readSidecar(side) || !loadSidecar(side, extras)) extras.clear();
  return kindOf(l, findExtra(extras, l.id)) == Kind::Reminder;
}

FireDecision reminderDecision(FireDecision d) {
  switch (d) {
    case FireDecision::BlockedLoopFires:
    case FireDecision::BlockedLoopTokens:
    case FireDecision::BlockedRateWindow:
    case FireDecision::BlockedDeviceTokens: return FireDecision::Fire;
    default: return d;
  }
}

void claimDue(LoopRecord& l, DeviceCounters& dev, uint64_t now, uint64_t nextRun, bool reminder) {
  const FireClaim before = claimSnapshot(l, dev);
  claimFire(l, dev, now, nextRun);
  if (!reminder) return;
  l.firesToday = before.firesToday;
  dev.firesInWindow = before.firesInWindow;
}

StandingBlock ruleHolds(const LoopRecord& l, const std::vector<std::string>& standing, int today, int slotDay) {
  StandingBlock b = standingBlocksFire(standing, l.prompt, l.name, today);
  const bool wallClock = l.sched.kind == SchedKind::Daily || l.sched.kind == SchedKind::Weekly;
  if (!b.blocked && wallClock && slotDay >= 0 && slotDay != today) b = standingBlocksFire(standing, l.prompt, l.name, slotDay);
  return b;
}

bool holdByRule(LoopRecord& l, uint64_t retryAt, const std::vector<std::string>& standing) {
  const bool told = l.lastResult == LastResult::Skipped && l.lastErr == kRuleHeld;
  const uint8_t days = l.sched.kind == SchedKind::Weekly ? l.sched.weekMask : kEveryDay;   // a one-time entry is tried on
  std::string rule;
  const bool forGood = stoppedDays(standing, l, days, rule) == days;
  l.lastResult = LastResult::Skipped;
  l.lastErr = forGood ? kRuleHeld : kRuleHeldDays;
  l.nextRun = retryAt;
  return forGood && !told;
}

int countedEntries(Host& host, const std::vector<LoopRecord>& loops) {
  int n = 0;
  for (const LoopRecord& l : loops) n += !host.reserved(l.id);
  return n;
}

bool movesWithTimeZone(const LoopRecord& l, uint64_t now) {
  const bool wallClock = l.sched.kind == SchedKind::Daily || l.sched.kind == SchedKind::Weekly;
  return wallClock && !isDue(l.nextRun, now);
}

std::string statePath(const std::string& id) { return std::string(kStateDir) + '/' + id + kStateExt; }

}  // namespace schedule
}  // namespace orch
}  // namespace nimbus
