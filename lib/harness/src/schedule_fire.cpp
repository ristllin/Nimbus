// schedule_fire.cpp - the fires of engine 2's schedule entries (lane RB-U1b;
// nimbus/harness/schedule_fire.h): a reminder's fixed text through the routine delivery, a routine
// through runRoutine with its state file and its outside mark. Engine 2 only. No model text here:
// the lines it records are the tool's (orch_schedule_tool.cpp, schedule::words).
#include "nimbus/harness/schedule_fire.h"

#include <algorithm>
#include <memory>
#include <new>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/file_aids.h"   // detail::join, quoteCut

namespace nimbus {
namespace orch {
namespace schedule {

namespace {

using namespace store;
using namespace words;

// A fire that could not run now is tried again this soon (a deferred fire keeps its advanced slot
// otherwise: a reminder's is its whole delay).
constexpr uint32_t kRetrySec = kWakeupRetrySec;

// ---- fires --------------------------------------------------------------------------------------
bool readWhole(tx::TxFiles& f, const std::string& path, std::string& out) {
  out.clear();
  size_t n = 0;
  if (!f.size(path, n)) return false;
  out.resize(n);
  size_t got = 0;
  if (n && (!f.readAt(path, 0, &out[0], n, got) || got != n)) return false;
  return true;
}

bool hasOutside(const plain::FireReport& r) {
  const auto& ev = r.outcome.end.events;
  return std::find(ev.begin(), ev.end(), kOutsideEvent) != ev.end();
}

// What the routine used, for its daily tokens (lane E2-UNA2): not what was estimated for requests nobody answered. Those are
// money (filed with the fire's spend), but no use of the routine: a bad day of its provider does not switch it off.
TokenUsage tokensOf(const plain::FireReport& r) {
  TokenUsage t;
  t.promptTokens = r.outcome.end.promptTokens - r.outcome.lost.prompt;
  t.completionTokens = r.outcome.end.outputTokens - r.outcome.lost.output;
  t.cacheReadTokens = r.outcome.end.cacheReadTokens;
  t.cacheWriteTokens = r.outcome.end.cacheWriteTokens;
  t.cacheWrite1hTokens = r.outcome.end.cacheWrite1hTokens;
  return t;
}

std::string statusText(const plain::Status& st) { return std::string(tx::errSlug(st.err)) + ' ' + st.where; }

// The entry's outside marks after a fire: this fire's output when the fire read outside content or
// opened tainted (its input held such an output), and only the marks whose output is still in the
// state. True when they changed.
bool markOutside(Extra& e, const std::vector<plain::RoutineOutput>& next, bool outside, const plain::RoutineOutput& out) {
  std::vector<uint64_t> marks = e.outsideAt;
  if (outside && !out.text.empty()) marks.push_back(out.at);
  std::vector<uint64_t> kept;
  for (uint64_t at : marks) {
    const bool inState = std::any_of(next.begin(), next.end(), [at](const plain::RoutineOutput& o) { return o.at == at; });
    if (inState && std::find(kept.begin(), kept.end(), at) == kept.end()) kept.push_back(at);
  }
  if (kept == e.outsideAt) return false;
  e.outsideAt = kept;
  return true;
}

enum class Found : uint8_t { Yes, NoRecord, Unreadable };

// The record and the sidecar as they are now (a copy). An unreadable sidecar is never guessed past:
// a reminder would read as a routine.
Found snapshot(Host& host, const std::string& id, LoopRecord& rec, std::vector<Extra>& extras) {
  Found f = Found::NoRecord;
  host.withTable([&](std::vector<LoopRecord>& t) {
    for (const LoopRecord& l : t)
      if (l.id == id) rec = l, f = Found::Yes;
    std::string side;
    if (f == Found::Yes && (!host.readSidecar(side) || !loadSidecar(side, extras))) f = Found::Unreadable;
  });
  return f;
}

// A fire that cannot run now: not counted, tried again soon (Skipped with its reason on the record
// when `mark` is set).
FireOutcome notNow(Host& host, const std::string& id, const char* why, bool mark) {
  if (mark)
    host.withTable([&](std::vector<LoopRecord>& t) {
      for (LoopRecord& l : t)
        if (l.id == id) l.lastResult = LastResult::Skipped, l.lastErr = why;
      (void)host.saveLoops(t);
    });
  FireOutcome o;
  o.deferred = true;
  o.retryAfterSec = kRetrySec;
  o.error = why;
  return o;
}

// The outside marks against the state the fire leaves; false when they could not be stored.
bool storeMarks(Host& host, const std::string& id, const std::vector<plain::RoutineOutput>& next, bool outside,
                const plain::RoutineOutput& out) {
  bool ok = false;
  host.withTable([&](std::vector<LoopRecord>& t) {
    std::string side;
    std::vector<Extra> extras;
    if (!host.readSidecar(side) || !loadSidecar(side, extras)) return;
    auto it = std::find_if(extras.begin(), extras.end(), [&](const Extra& e) { return e.id == id; });
    if (it == extras.end()) {
      Extra e;
      e.id = id;
      extras.push_back(e);
      it = extras.end() - 1;
    }
    ok = !markOutside(*it, next, outside, out) || host.writeSidecar(dumpSidecar(prunedSidecar(extras, t)));
  });
  return ok;
}

FireOutcome outcomeOf(const plain::Status& st, const plain::FireReport& rep, uint64_t now) {
  const bool held = rep.result == plain::FireResult::Held;   // in the outbox: it goes when it can
  FireOutcome o;
  o.ok = st.ok() && rep.result != plain::FireResult::Failed && (rep.status.ok() || held);
  o.answered = rep.result == plain::FireResult::Sent || held;
  // A silent fire is not "the same result again" (the repeat breaker hashes this).
  o.detail = rep.output.text.empty() ? std::to_string(now) : rep.output.text;
  o.tokens = tokensOf(rep);
  // E2-UNA2: nor did one work that its provider never answered. No failure of the routine's: three would switch it off.
  o.cut = o.ok && (!rep.ownerLine.empty() || (!rep.outcome.rounds && rep.outcome.end.cause.rfind("provider:", 0) == 0));
  if (!o.ok) o.error = statusText(st.ok() ? rep.status : st);
  else if (o.cut) o.error = rep.refusal;   // E2-CURA: why it did not run
  // E2-BIG1 (review B8): an answer that is too long for the device is as long, and paid, at every fire: the routine has failed.
  if (rep.outcome.end.cause == "provider:too-long") {
    o.ok = o.cut = false;
    o.error = plain::texts::device_notes::kAnswerTooLong + plain::texts::device_notes::kTagBytes;
  }
  return o;
}

FireOutcome fireRoutine(Host& host, const LoopRecord& rec, const Extra* e, const FireBinding& b, uint64_t now) {
  std::vector<plain::RoutineOutput> last;
  if (!b.files || !loadState(*b.files, rec.id, last)) return notNow(host, rec.id, kNoCard, true);
  if (!b.run) return notNow(host, rec.id, kNoChat, true);   // P15: its real reason, not "no card"
  const bool tainted = opensTainted(e, last) || (e && e->outside);
  // The fire and its report on the heap (lane E2-FIX2B): the tg_poll stack keeps its floor on the
  // routine path (tools/release_gate/check_tg_poll_stack.py). A refused allocation waits, as no card.
  std::unique_ptr<plain::RoutineFire> fp(new (std::nothrow) plain::RoutineFire(routineFire(rec, e, last, now, b.grants)));
  std::unique_ptr<plain::FireReport> rp(new (std::nothrow) plain::FireReport());
  if (!fp || !rp) return notNow(host, rec.id, kNoCard, false);
  plain::FireReport& rep = *rp;
  const plain::Status st = b.run(*fp, tainted, rep);
  const FireOutcome o = outcomeOf(st, rep, now);
  if (!st.ok() || rep.result == plain::FireResult::Failed) return o;
  std::vector<plain::RoutineOutput> both = last;   // the state on the card until the save lands
  plain::nextRoutineState(last, rep.output);
  both.insert(both.end(), last.begin(), last.end());
  // The mark first: an output from outside content never sits in the state unmarked. Lane E2-FIX2B
  // (finding P13): the marks of the state still on the card stay until the new state has landed,
  // then they are pruned to it; a refused save or a cut never leaves a marked output unmarked.
  const bool outside = tainted || hasOutside(rep);
  if ((storeMarks(host, rec.id, both, outside, rep.output) || !outside) && saveState(*b.files, rec.id, last))
    (void)storeMarks(host, rec.id, last, outside, rep.output);
  return o;
}

// G07, G50: the turn of a wake-up or an owner's reminder in its chat.
ChatFire chatFire(const LoopRecord& rec, const Extra* e, Kind kind, const std::string& chatId, const FireBinding& b,
                  uint64_t now) {
  ChatFire f;
  f.id = rec.id;
  f.chatId = chatId;
  f.text = plain::routineInputText(routineFire(rec, e, {}, now, false), b.tzMinutes, b.dayStartMin);
  f.outside = e && e->outside;
  f.cls = kind == Kind::Wakeup ? TurnClass::Wakeup : TurnClass::Reminder;
  // Engine 1's count (engine.cpp wakeHops_): the wake-up fires since the owner last wrote. Hop 1 for one set by an
  // attended turn or set before his newest message; the third fire may set no fourth (kMaxWakeHops).
  const bool fresh = !e || (b.ownerWroteAt && b.ownerWroteAt >= e->setAt);
  f.hops = kind == Kind::Wakeup ? (uint8_t)((fresh ? 0 : e->hops) + 1) : 0;
  f.at = now;
  return f;
}

}  // namespace

// ---- the in-chat turn's outcome ------------------------------------------------------------------
FireOutcome chatTurnOutcome(const plain::Status& st, bool replied, uint64_t now) {
  FireOutcome o;
  o.detail = std::to_string(now);
  if (!st.ok() && st.err == tx::Err::Busy) {   // the turn never started: nothing stored, nothing sent
    o.deferred = true;
    o.retryAfterSec = kRetrySec;
    o.error = statusText(st);
    return o;
  }
  o.ok = st.ok();
  o.answered = replied;
  if (!o.ok) o.error = statusText(st);
  return o;
}

// ---- state --------------------------------------------------------------------------------------

bool loadState(tx::TxFiles& files, const std::string& id, std::vector<plain::RoutineOutput>& out) {
  out.clear();
  const std::string path = statePath(id), tmp = path + kTmpExt;
  size_t n = 0;
  std::string text;
  if (files.size(path, n)) {
    if (!readWhole(files, path, text)) return false;
  } else if (files.size(tmp, n)) {
    if (!readWhole(files, tmp, text)) return false;   // its rename was stopped: it is the newer, whole
  }
  out = plain::decodeRoutineState(text);
  return true;
}

bool saveState(tx::TxFiles& files, const std::string& id, const std::vector<plain::RoutineOutput>& last) {
  const std::string path = statePath(id), tmp = path + kTmpExt;
  if (!files.writeWhole(tmp, plain::encodeRoutineState(last))) return false;
  return files.rename(tmp, path);
}

// ---- fires --------------------------------------------------------------------------------------
plain::RoutineFire routineFire(const LoopRecord& l, const Extra* e, const std::vector<plain::RoutineOutput>& last,
                               uint64_t fireAt, bool grants) {
  plain::RoutineFire f;
  f.def.id = l.id;
  f.def.name = l.name;
  f.def.instruction = l.prompt;
  if (e) {
    f.def.tools = e->tools;
    f.def.paths = e->paths;
    f.def.holdS = e->holdS;
    f.def.wakeup = e->kind == Kind::Wakeup;
  }
  f.fireAt = fireAt;
  f.last = last;
  // Lane E2-CCH2: a marked entry (set for another person's chat after outside content): the owner's switch counts as off for
  // it, so neither the run nor a sub-agent of it carries his connectors. What it read last time takes nothing from it.
  f.grants = grants && !(e && e->outside);
  return f;
}

bool opensTainted(const Extra* e, const std::vector<plain::RoutineOutput>& last) {
  if (!e) return false;
  for (const plain::RoutineOutput& o : last)
    if (std::find(e->outsideAt.begin(), e->outsideAt.end(), o.at) != e->outsideAt.end()) return true;
  return false;
}

FireOutcome fireReminder(const FireBinding& b, const LoopRecord& l, const std::string& chatId, uint64_t now, bool outside) {
  plain::HeldStore once(plain::HeldFile{[] { return std::string(); }, [](const std::string&) { return true; }});
  plain::HeldNote n;
  n.id = l.id + '-' + std::to_string(now);
  n.routine = l.id;
  n.name = l.name;
  n.chatId = chatId;
  n.at = now;
  n.expires = now + plain::kHeldNoteExpiryS;
  n.text = l.prompt;
  n.outside = outside;
  n.state = plain::HeldState::Ready;
  FireOutcome o;
  o.detail = l.prompt;
  plain::Status st = once.put(n);
  if (st.ok()) st = plain::deliverHeld(once, b.owner, n.id, now, b.tzMinutes, b.dayStartMin);
  const plain::HeldNote* left = once.find(n.id);
  o.ok = st.ok();
  o.answered = st.ok() || (left && left->state == plain::HeldState::Sent);
  if (!o.ok) o.error = statusText(st);
  return o;
}

std::string heldByRuleLine(const LoopRecord& l, const std::string& rule, uint32_t id) {
  const bool once = l.sched.kind == SchedKind::Once;
  aids::detail::Txt t;
  t << aids::detail::join({once ? "The assistant planned to get back to you about \"" : "Your routine \"", l.name,
                           once ? "\", but your rule \"" : "\" didn't run: your rule \"", aids::detail::quoteCut(rule, 200),
                           "\" stops it. To let it go ahead, "});
  if (id) t << "send /prefs remove p" << uint64_t(id) << ", or ";
  t << "remove the rule under Standing rules in the Library.";
  return std::move(t.s);
}

bool entryKind(Host& host, const std::string& id, Kind& out) {
  LoopRecord rec;
  std::vector<Extra> extras;
  if (snapshot(host, id, rec, extras) != Found::Yes) return false;
  out = kindOf(rec, findExtra(extras, rec.id));
  return true;
}

// E2-Z17 (B1): a wake-up in quiet hours runs in its chat once they end: deferred, not counted. E2-Z21 (item 5):
// it looks again at least every kRetrySec, so it follows the quiet hours as they are then (an end moved earlier,
// quiet hours switched off), never the end it saw first.
static FireOutcome waitForQuietEnd(const FireBinding& b) {
  FireOutcome o;
  o.deferred = true;
  o.retryAfterSec = b.quietLeftS && b.quietLeftS < kRetrySec ? b.quietLeftS : kRetrySec;
  o.error = "quiet hours: the wake-up runs in its chat when they end";
  return o;
}

// G07, G50: a wake-up's or an owner reminder's turn in its chat; true when `out` is the fire's outcome (a
// reminder the turn did not answer sends its stored text). In quiet hours a reminder sends its stored text and
// a wake-up waits for their end (E2-Z17 B1).
static bool inChatFire(const FireBinding& b, Kind kind, bool ownerReminder, const std::function<FireOutcome()>& turn,
                       FireOutcome& out) {
  if (!b.inChat || (kind != Kind::Wakeup && !ownerReminder)) return false;
  if (b.quiet) {
    if (kind == Kind::Wakeup) out = waitForQuietEnd(b);
    return kind == Kind::Wakeup;
  }
  out = turn();
  return kind == Kind::Wakeup || out.answered;
}

FireOutcome fire(Host& host, const LoopFireRequest& req, const FireBinding& b, uint64_t now) {
  std::unique_ptr<LoopRecord> rp(new (std::nothrow) LoopRecord());   // off the tg_poll stack (E2-FIX2B)
  if (!rp) return notNow(host, req.id, kNoCard, false);
  LoopRecord& rec = *rp;
  std::vector<Extra> extras;
  const Found found = snapshot(host, req.id, rec, extras);
  if (found == Found::Unreadable) return notNow(host, req.id, kUnreadable, false);
  if (found == Found::NoRecord) {
    FireOutcome o;
    o.error = kNoEntry + req.id;
    return o;
  }
  const Extra* e = findExtra(extras, rec.id);
  const Kind kind = kindOf(rec, e);
  const std::string chatId = req.chatId.empty() ? rec.chatId : req.chatId;
  const bool ownerReminder = kind == Kind::Reminder && rec.createdBy == CreatedBy::Owner;
  FireOutcome inChat;
  if (inChatFire(b, kind, ownerReminder, [&] { return b.inChat(chatFire(rec, e, kind, chatId, b, now)); }, inChat))
    return inChat;
  if (kind == Kind::Reminder) return fireReminder(b, rec, chatId, now, e && e->outside);
  return fireRoutine(host, rec, e, b, now);
}

}  // namespace schedule
}  // namespace orch
}  // namespace nimbus
