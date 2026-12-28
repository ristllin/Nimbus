#pragma once
#include <ArduinoJson.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/loops.h"                 // LoopRecord, SchedSpec, CivilTime, FireOutcome
#include "nimbus/orch/notes.h"                 // notes::Origin: the same origin rule as the note tool
#include "nimbus/orch/tool_registry.h"         // ToolResult

// schedule_tool.h - engine 2's `schedule` tool (lane RB-U1b; PRD sections 4 and 6), shared by the
// device (src/agent/schedule_device.cpp) and nimbusd (nimbusd/src/hosted_loops.h).
//
// Storage. Every entry is a record of /data/loops.json, written by v5.1.1's dumpLoops and read by
// its loadLoops (orch_loops.cpp is not touched): engine 1 lists and fires what engine 2 made. The
// fields engine 1 does not know live in the sidecar /data/loops2.json, keyed by loop id (the old
// writer drops unknown fields). The sidecar format, version 1 ("loops2"):
//   {"v":1,"loops":[{"id":"lp1a2b3c","kind":"reminder"|"routine"|"wakeup","tools":["..."],"paths":["..."],
//                    "holdS":0,"outsideAt":[<epoch>,...],"hops":0,"setAt":<epoch>}]}
// An id with no sidecar entry is an old record (kindOf). An entry whose id is not in loops.json
// is an orphan: ignored on load, dropped on the next write. Write order: a create or update writes
// the sidecar first and loops.json second; a delete writes loops.json first. A cut between the two
// leaves an orphan entry or an old record, never a record that reads wrong.
//
// Nothing the owner sent is cut (ruling 81): a text over kLoopPromptMax is refused with the limit
// named. The derived name (nameFor) is a label, not the owner's text.
//
// Fires (nimbus/harness/schedule_fire.h, lib/harness: they need the plain engine's types). A reminder
// delivers its fixed text through the owner's sink with no model call; a routine runs through
// plain::runRoutine (its own transcript, tools and ceiling) and its state file
// /mem/routines/<id>.state is RB-U1a's codec, written by temp and rename.
namespace nimbus {
namespace orch {
struct StandingBlock;   // owner_prefs.h
namespace schedule {

// Wakeup (lane E2-P-MEM, engine 1's wakeup.set): a one-time model run the assistant sets for itself at
// `when`, its text the instruction; it fires through runRoutine under the policy row TurnClass::Wakeup,
// at most kWakeupMaxPending at once, auto-approved unless the owner's "Wake-ups: ask me first" is on.
enum class Kind : uint8_t { Reminder = 0, Routine = 1, Wakeup = 2 };

// Storage words no model reads: the sidecar's own keys (beside "id" and "kind", which the tool's
// arguments share), the state file's extensions and the e item event of a fire that read outside
// content (plain_unattended.cpp). The tool's words and result lines live in orch_schedule_tool.cpp.
namespace store {
inline constexpr char kV[] = "v", kLoops[] = "loops", kTools[] = "tools", kPaths[] = "paths", kHoldS[] = "holdS",
                      kOutsideAt[] = "outsideAt", kHops[] = "hops",
                      kSetAt[] = "setAt", kOutside[] = "outside";
inline constexpr char kStateExt[] = ".state", kTmpExt[] = ".tmp";
inline constexpr char kOutsideEvent[] = "change:outside";
inline constexpr char kNoCard[] = "no card";   // a routine's lastErr when it could not run for want of a card
// A routine's lastErr when its chat could not start (no Claude head or key, lane E2-FIX2B finding P15).
inline constexpr char kNoChat[] = "chat could not start";
// An entry's lastErr while one of the owner's standing rules holds it back (lane E2-SAY1, holdByRule): for good, or by days.
inline constexpr char kRuleHeld[] = "a standing rule stops it";
inline constexpr char kRuleHeldDays[] = "a standing rule stops it on some days";   // it goes ahead by itself on the others
inline bool ruleHeld(const std::string& lastErr) { return lastErr.rfind(kRuleHeld, 0) == 0; }
}  // namespace store

// One sidecar entry: what engine 2 knows about a loop beyond loops.json.
struct Extra {
  std::string id;
  Kind kind = Kind::Routine;
  std::vector<std::string> tools;    // a routine's tools; empty: every tool its policy row allows (G06)
  std::vector<std::string> paths;    // the files it may write (none by default)
  uint32_t holdS = 0;                // a held note's expiry; 0: plain::kHeldNoteExpiryS
  std::vector<uint64_t> outsideAt;   // fire times of state outputs from a fire that read outside content
  uint8_t hops = 0;                  // a wake-up set by a wake-up's turn: that turn's hop (G07); 0 from an attended turn
  uint64_t setAt = 0;                // lane E2-Z28: when it was set (a message from the owner after it ends its chain)
  bool outside = false;              // lane E2-SML3: for another person's chat, and its text may come from outside content
};

std::string dumpSidecar(const std::vector<Extra>& extras);
// "" is an empty sidecar (true). False on JSON that is not a version-1 sidecar; `out` is then empty.
bool loadSidecar(const std::string& json, std::vector<Extra>& out);
const Extra* findExtra(const std::vector<Extra>& extras, const std::string& id);
// The entries whose id is a loop of `loops`, in sidecar order.
std::vector<Extra> prunedSidecar(const std::vector<Extra>& extras, const std::vector<LoopRecord>& loops);
// A record's kind: its entry's; with none (an old record), a one-time record the owner made (the
// old /remind) is a reminder, every other record a routine.
Kind kindOf(const LoopRecord& l, const Extra* e);

// ---- arguments -------------------------------------------------------------------------------
// "YYYY-MM-DD HH:MM" (local wall clock). False on any other shape or an impossible date or time.
bool parseWhen(const std::string& s, CivilTime& out);
// "daily HH:MM", "weekly mon,thu HH:MM" (sun..sat), "every N min" or "every N h". An interval under
// `minIntervalSec` is refused.
bool parseEvery(const std::string& s, uint32_t minIntervalSec, SchedSpec& out);
// The cadence in the form parseEvery reads.
std::string everyText(const SchedSpec& s);
// The first words of `text`, at most kLoopNameMax bytes, cut at a space or a character boundary.
std::string nameFor(const std::string& text);

// ---- the binding ------------------------------------------------------------------------------
struct Clock {
  bool valid = false;   // the wall clock is real (synced)
  uint64_t now = 0;     // epoch seconds
};

// What the host does with an entry when it comes up (lane E2-SAY1, rulings 693 and 695): the facts the answer of a
// create or an update states beside the entry's line, each only where it holds.
struct HostRules {
  int quietEnd = -1;            // the minute of the day quiet hours end (they start at kQuietHoursStart); -1: none known
  bool wakeupsWait = false;     // a wake-up in quiet hours runs when they end (a device); false: at its own time
  bool grants = false;          // "/loop grants on"
  int runsPerDay = kLoopMaxFiresPerDay;   // LoopCaps::maxFiresPerDay
  std::vector<std::string> standing;      // the owner's standing rules (standingBlocksFire)
};

// What the device and nimbusd give the tool: the loop table and its two files, the clock, the ids.
class Host {
 public:
  virtual ~Host() = default;
  // Run `fn` over the live loop table with the host's lock held: nothing else writes it meanwhile.
  virtual void withTable(const std::function<void(std::vector<LoopRecord>&)>& fn) = 0;
  // loops.json from `loops` (dumpLoops, atomic); called inside withTable.
  virtual bool saveLoops(const std::vector<LoopRecord>& loops) = 0;
  // loops2.json: a missing file reads true and empty; the write is atomic.
  virtual bool readSidecar(std::string& out) = 0;
  virtual bool writeSidecar(const std::string& json) = 0;
  virtual Clock clock() = 0;
  virtual bool localToEpoch(const CivilTime& local, uint64_t& out) = 0;
  virtual CivilTime epochToLocal(uint64_t epoch) = 0;
  // The first fire of a recurring record from `now` (the host's own clock math).
  virtual uint64_t nextRun(const LoopRecord& l, uint64_t now) = 0;
  virtual std::string newId(const std::vector<LoopRecord>& loops) = 0;
  virtual bool askFirst() = 0;   // the owner's "Wake-ups: ask me first"
  virtual bool reserved(const std::string& id) = 0;
  virtual int maxCount() = 0;    // LoopCaps::maxCount (the owner may only lower it), of the entries that are not reserved
  virtual uint32_t minIntervalSec() { return (uint32_t)kLoopMinIntervalSec; }
  // A deleted routine's state file goes (a later entry never inherits it). Default: no files.
  virtual void forgetState(const std::string& id) { (void)id; }
  // G96 (E2-Z8): may an entry deliver to `chatId` (the device's allow-list)? Default: no other chat.
  virtual bool chatAllowed(const std::string& chatId) { (void)chatId; return false; }
  // Lane E2-SML3: are two chats one person's? The mark of outside content goes with a text to another person's chat alone.
  // Default: a chat is its own person.
  virtual bool samePerson(const std::string& a, const std::string& b) { return a == b; }
  // E2-PAR1 (v5.2.1 loops::createLoop's alert): a record the assistant created, or changed back to waiting, that waits
  // for the owner's approval; the device tells the owner how to approve or deny it. Called once per change, after
  // withTable returned (never under the table's lock). Default: nobody to tell.
  virtual void waitsForOwner(const LoopRecord& l) { (void)l; }
  // Read before a create or an update takes the table (withTable), so it may take locks of its own.
  virtual HostRules rules() { return HostRules{}; }
};

// Who calls: the origin of the turn (notes.h rule: a tainted turn's change never reaches the tool,
// the rails keep it) and the chat the turn answers in (where an entry delivers).
struct CallCtx {
  notes::Origin origin = notes::Origin::Unattended;
  std::string chatId;
  // The owner's own command (/remind, lane E2-SCHED): the record is createdBy Owner and approved,
  // as engine 1's /remind makes it. Only an attended call may set it.
  bool owner = false;
  // E2-Z15 item 8: the turn is the owner's own message (the principal is the owner's). With an attended origin
  // it may aim an entry at another allowed chat; it does not make the record the owner's (createdBy, approval). With a
  // tainted one it may aim it at another chat of the owner's own (Host::samePerson; lane E2-HST1).
  bool ownerTurn = false;
  // G07: the hop of the wake-up turn that calls (UnattendedFacts::hops; 0 outside one). An unattended
  // turn may set a wake-up only from a wake-up's own turn, below kMaxWakeHops and with no outside content.
  uint8_t hops = 0;
  // Lane E2-SML3: what the turn was shown holds outside content, from an earlier turn too (plain/rails.h
  // dispatchShowsOutside): what counts for an entry of another person's chat.
  bool outside = false;
};

// One `schedule` call: op create | update | delete | list; kind reminder | routine | wakeup; id, when, text,
// every. An attended turn may do all of it; any other origin may list and create a reminder, and a
// wake-up's own turn its next wake-up (CallCtx::hops).
ToolResult call(Host& host, ArduinoJson::JsonObjectConst args, const CallCtx& ctx);

// ---- a due entry (lane E2-SAY1; the loops tick of the device and of nimbusd) --------------------------
// Is `l` due now and a reminder? A repeating entry never is. The side entries are read for it: unreadable, an entry reads
// as an old record (kindOf).
bool dueReminder(Host& host, const LoopRecord& l, uint64_t now);
// Ruling 695 c: a reminder is the person's own words. The number of runs a day, the rate window and the daily tokens
// bound what the assistant does by itself, so none of them holds a reminder back.
FireDecision reminderDecision(FireDecision d);
// The claim of a due entry (claimFire); a reminder's counts as no run, of its own or of the device.
void claimDue(LoopRecord& l, DeviceCounters& dev, uint64_t now, uint64_t nextRun, bool reminder);
// The rule that holds the due entry `l` back: by the day it is (`today`, 0 Sunday, -1 no clock), and for a daily or weekly
// entry by the day of its slot too (`slotDay`), which may be over by the time anything is checked.
StandingBlock ruleHolds(const LoopRecord& l, const std::vector<std::string>& standing, int today, int slotDay);
// One of the owner's `standing` rules holds `l` back until `retryAt`: no counter moves. True when the owner is to be told
// (heldByRuleLine, nimbus/harness/schedule_fire.h): the first time since it last ran or got a new text, and only where the
// rules leave it no day of the week to go ahead by itself (a hold on some days alone, before it, counts as none).
bool holdByRule(LoopRecord& l, uint64_t retryAt, const std::vector<std::string>& standing);
// The entries that count against maxCount: a record the host keeps for itself takes no place.
int countedEntries(Host& host, const std::vector<LoopRecord>& loops);
// A change of the time zone moves the next run of a wall-clock schedule alone: an interval and an entry set for one
// moment stay where they are, and one already due keeps its slot.
bool movesWithTimeZone(const LoopRecord& l, uint64_t now);

// ---- fires (nimbus/harness/schedule_fire.h) --------------------------------------------------------
inline constexpr char kStateDir[] = "/mem/routines";
std::string statePath(const std::string& id);   // /mem/routines/<id>.state

// The lines the tool and the fires share (model text: defined in orch_schedule_tool.cpp).
namespace words {
extern const char kNoEntry[];      // "no entry " + id
extern const char kUnreadable[];   // loops2.json could not be read
}  // namespace words
}  // namespace schedule
}  // namespace orch
}  // namespace nimbus
