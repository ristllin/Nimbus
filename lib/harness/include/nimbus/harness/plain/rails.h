#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/hooks.h"
#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/digest.h"   // DigestEntry
#include "nimbus/orch/tx/item.h"
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/unattended_policy.h"   // ToolUse, toolUseFor: the one tool classification (RB-Q2a)

// plain/rails.h - the safety rails on the plain engine (PRD section 8.1). None reads the
// reply for words.
//
// Outside-content taint is a property of each item (itemOutside): a result of class
// Outside (the web, a fetched page, a connector, an unknown tool, a device-written path), a
// document the owner sent (a File part of his message) or a message he forwarded (its words stand in the fence,
// plain/forwarded.h; his own typed text never taints), a
// sub-agent's report (the Agent device note), a routine's reply after outside content (a Routine
// device note the device fenced with jobs.h fenceOutsideContent). A turn is tainted while its
// request carries an outside result whole, and when it is the first turn whose request carries an
// outside note (a report, a fenced routine reply; TurnCtx::tainted, set by the engine when it
// stores the turn's input, when an outside item was stored since the last closed turn, and when it
// stores an outside result; a resumed turn keeps it). A note is kept whole (ruling 81): later
// turns read it inside its fence, as data. An outside result shows whole only inside its own turn:
// from the next turn on the request carries its stub, which names it and how to view it
// (tx::showResult), never its bytes; owner and assistant text are never removed (ruling 81).
//
// A call written after outside content arrived (afterOutside) is judged by ONE named table, kTaintExemptions (read with
// taintExemptions): the call's class is RB-Q2a's toolUseFor (a `more` call is the tool it
// reaches), the first row that matches decides, and a call no row names is refused (fail
// closed). Note, skill_save, agent_start, a routine create or update (any schedule update), and since lane E2-ASK2 a changing
// tool of an app, a send to another chat and share_file go to pending (the binding keeps them for the owner's approval, a tap on
// a button; the tool does not run now); device configuration, tenant changes, agent_stop and anything unnamed
// are refused with the reason; a new fixed-text reminder to the same chat is allowed. What was written before any outside
// content arrived is not touched here (the unattended policy, HookSlot::Policy, and the access rules decide it), with two
// exceptions: RailsDeps::app and dropped. Registered in HookSlot::Rails, before Suppression: a rail's answer
// is never suppressed.
//
// Seam declared by lane RB-B0a; the body (plain_rails.cpp) is lane RB-RL's.
namespace agent {
namespace plain {

// What a rail does with one call in a tainted turn.
enum class RailVerdict : uint8_t { Allow = 0, Pending = 1, Refuse = 2 };
const char* railVerdictSlug(RailVerdict v);   // "allow" | "pending" | "refuse"

// How a row of the table reads the call's arguments (JSON object).
enum class RailArgs : uint8_t {
  Any = 0,             // every call of the row's class
  Listing = 1,         // a `more` listing: no `name` (a call whose target is unknown is not one)
  ThisChat = 2,        // a send to the turn's own chat: no `chat_id` but its own, and only the
                       // keys kind, path, ref, text, caption, ask, chat, chat_id
  ScheduleList = 3,    // schedule op=list
  FixedReminder = 4,   // a new schedule kind=reminder (op create or absent), a non-empty text, only
                       // the keys op, kind, when, text, chat_id, and this chat (an update names an id
                       // the rail cannot see: it goes to pending)
  ScheduleChange = 5,  // schedule op create or update (a routine, or a reminder beyond fixed
                       // text), to this chat
  Connector = 6,       // a remote tool server's tool (mcp.<server>.<tool>), whatever its class: the
                       // row's use is not read (lane E2-P-CONN1)
  ReportTurn = 7,      // any call of a sub-agent report turn (Trigger::AgentResult): its spawns are a
                       // wave the JobEngine bounds (runAdmits: 2 waves, 16 sub-agents, 2 hours; G48)
  AppReads = 8,        // Connector, and its server says that it only reads, or the owner lets it run (AppTool)
  OtherChat = 9,       // a send that names another chat in `chat`, with ThisChat's keys and no `chat_id`
};

// One row of the table. `tool` null: every tool of `use`; else that tool only.
struct RailRow {
  nimbus::orch::ToolUse use;
  const char* tool;
  RailArgs args;
  RailVerdict verdict;
};

// The one named table, kTaintExemptions in plain_rails.cpp: what a tainted turn may still do,
// in order. A call no row matches is refused.
const RailRow* taintExemptions(size_t& count);

// ---- taint, one rule for every item ------------------------------------------------------
// Is this stored item outside content: a Result of class Outside, a User item with a File
// part (a document the owner sent) or the fence in its text (a message he forwarded, plain/forwarded.h:
// E2-SML2 W1), an Agent device note (a sub-agent's report), a Routine
// device note carrying the outside-content fence (a routine's reply after outside content), an assistant's text sent here
// from a conversation that held outside content (class Outside, lane E2-SML3)?
bool itemOutside(const nimbus::orch::tx::Item& it);
// Does this item say that its turn, a closed one, held outside content: the rule above, or the end of a turn that read
// some ("change:outside")? A connector that ran at the provider left no result item before lane E2-MCT1: in such a turn
// its end is the only trace (E2-SML3 N1). One reading for the mark of a sent text and for the summary's slice. The answer keeps its class.
bool turnItemOutside(const nimbus::orch::tx::Item& it);
// Is an item stored after `q` outside content? `results`: a tool's results count too, and what a turn's end says
// (turnItemOutside). `it`: the caller's buffer.
bool holdsOutside(const nimbus::orch::tx::TxArena& arena, uint64_t q, bool results, nimbus::orch::tx::Item& it);
// Does a turn's input taint it from the start: a sub-agent's report (Trigger::AgentResult)
// a document part in the owner's message, or the fence in its text (a forwarded message, caption or voice
// note)? His own photos and voice do not; typed text never does.
bool inputOutside(Trigger trigger, const std::string& text, const std::vector<nimbus::orch::tx::Part>& parts);
// Is a store path in a folder that the device fills with what came from outside (inbox/, chat/, agents/)?
bool outsideFolder(const std::string& path);
// Is the result of this call outside content because of what it reads: a path (path, name)
// or a list prefix under a device-written folder whose content came from outside (inbox/* and
// chat/*, the files people send; agents/*, the sub-agents' reports; any letter case)? The four tools that
// write a file read none, so their results are not; every other tool with such a path counts as a read.
// Arguments that are not a JSON object read as outside (fail closed); an empty string is no arguments.
bool readsOutsidePath(const std::string& tool, const std::string& argsJson);
// Is the turn tainted: TurnCtx::tainted, or a sub-agent report turn.
bool turnTainted(const TurnCtx& turn);
// Had outside content arrived when the call now judged was written (TurnCtx::outsideBefore, or a sub-agent report turn)? What an
// order of the same answer brought does not count: it was written before.
bool afterOutside(const TurnCtx& turn);

// Lane E2-SET1: the turn whose call the binding runs now is tainted (turnTainted), for a tool that judges each of its
// own fields by it (device.control's settings: a Your-message setting never changes after outside content). Set by
// ChatBinding::dispatchCall around the registry's call and put back after it; false outside a dispatch. One task
// dispatches (no concurrency on the device): a plain flag, no thread-local.
bool dispatchTainted();
// Lane E2-ASK1: that turn had read outside content before the call now run was written (TurnCtx::outsideBefore). What an earlier
// call of the same answer brought came after: it taints the turn, and did not lead to this call. False outside a dispatch.
bool dispatchAfterOutside();
// Lane E2-SML3: what the turn whose call runs now was shown (`shown`, `summaries`) holds outside content, read in this
// turn or an earlier one: a text it sends to another person may carry it there (notices.h sentRowTags). A turn is tainted by
// what came since the last one only, and the person's next message sends it on. False outside a dispatch.
bool dispatchShowsOutside();
class DispatchTaint {
 public:
  explicit DispatchTaint(bool tainted, const nimbus::orch::tx::TxArena* shown = nullptr,
                         const std::vector<nimbus::orch::tx::DigestEntry>* summaries = nullptr, bool before = false);
  ~DispatchTaint();
  DispatchTaint(const DispatchTaint&) = delete;
  DispatchTaint& operator=(const DispatchTaint&) = delete;
  struct Of {
    bool tainted = false, before = false;
    const nimbus::orch::tx::TxArena* shown = nullptr;
    const std::vector<nimbus::orch::tx::DigestEntry>* summaries = nullptr;
  };

 private:
  Of prev_;
};

// ---- the gate ------------------------------------------------------------------------------
// Lane E2-ASK2: what the rig knows of one tool of an app (mcp.<server>.<tool>).
struct AppTool {
  bool reads = false;   // its server says that it only reads
  bool free = false;    // the owner's tick "Runs without asking"
  bool asks = false;    // a change asks whatever came before it: the app asked within the last hour, or the owner dropped an action
  std::string away;     // asked of a tool the registry has not: why no tool of that app can be called now ("": its list is read, or no such app)
};

// The verdict for one call (the tool a `more` call reaches, with its arguments) in `turn`:
// Allow whenever it was not written after outside content; else the first matching row of the table, Refuse
// when none matches or the arguments are not a JSON object (an empty string is {}).
// `declaredEffect` is the registry's class of the tool: a name no static table knows (no
// action, class or taint row: a tool the device declared at runtime) that the registry
// declares pure or read reads as Read, as toolUseFor's own contract says; every other name
// keeps toolUseFor's class. `row`, when given, gets the index of the deciding row (count when
// none decided).

Status railFor(const TurnCtx& turn, const ToolCall& call, bool declaredEffect, RailVerdict& out,
               size_t* row = nullptr, const AppTool& app = AppTool{});

// The binding's approval store for a Pending verdict: keep `call` (the tool a `more` call
// reaches, with its arguments) for the owner's approval; it must not run the tool. Not ok:
// nothing was kept and the call is refused.
using RailPendingFn = std::function<Status(const TurnCtx& turn, const ToolCall& call)>;
// From inside one that keeps nothing: why, in the words the tool itself has for it (a skill too long to be stored). The refusal
// reads them instead of kRailNoPending.
void notKeptFor(const std::string& why);

// Lane E2-P-SURF: told once for each call the gate did not run: `kept` true when the call went to the
// approval shelf (Pending answered), false when it was refused. The device files it on the Safety tab.
using RailNotedFn = std::function<void(const TurnCtx& turn, const ToolCall& call, bool kept)>;

// Lane E2-HST1: are two chats one person's (plain::samePerson over the owner's chat; on an instance the web chat and every
// Admin chat)? In a guarded turn the owner wrote, a call may name another chat of his own: nobody else is shown anything.
using SamePersonFn = std::function<bool(const std::string& a, const std::string& b)>;

struct RailsDeps {
  RailPendingFn pending;   // null: a Pending verdict is refused (nothing is kept, nothing runs)
  RailNotedFn noted;       // null: nothing is told
  // Lane E2-CCH2: whose access rules a call must pass before it may wait for approval: what they refuse in this turn is
  // refused with their words, never kept. A call refused here anyway reads them too (lane E2-SML4). Nor is one kept that its own
  // tool would refuse whatever he says (an argument of another type). Null: nothing is asked
  // (a rig with no rules).
  const nimbus::orch::ToolRegistry* registry = nullptr;
  SamePersonFn samePerson;   // null: a call may name the turn's own chat alone
  std::function<AppTool(const std::string& tool)> app;   // null: nothing is known, so each counts as a change
  std::function<bool()> dropped;   // the owner dropped an action within the last hour: a send to another chat asks
  std::function<bool()> marked;    // the request itself holds text from outside: an app's tool list that is another than he approved
};

// Registers the gate in HookSlot::Rails on beforeDispatch: Allow is Run, Pending is Answer
// with texts::tool_results::kRailPending once `pending` kept the call (kRailNoPending as a
// refusal otherwise), Refuse is Refuse with the access rules' words where they close the call too,
// else with kRailRefused. Err::Busy when the slot is taken.
Status installRails(PlainHooks& hooks, const RailsDeps& deps);

}  // namespace plain
}  // namespace agent
