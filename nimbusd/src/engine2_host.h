#pragma once
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>

#include <dirent.h>

#include <map>
#include <set>
#include <vector>

#include "daemon_http.h"
#include "engine2_parity.h"   // lane E2-P-HOST2: the outside mark, scope files, the counters, the owner lines
#include "hosted_e2_device.h"   // lane E2-REP3: the docs group and device_status
#include "hosted_file_tools.h"
#include "hosted_fold.h"   // hostedTextIO
#include "hosted_code.h"   // run_code (lane E2-HAB1)
#include "hosted_image.h"   // image_generate's one picture (lane E2-HST1)
#include "hosted_loops.h"   // the schedule tool and its fires (lane E2-SCHED)
#include "hosted_notes.h"
#include "hosted_pdf.h"   // pdf_write (lane E2-HAB1)
#include "hosted_send.h"   // lane E2-REP3: send over the daemon's delivery
#include "hosted_speech.h"   // a reply as a voice note (lane E2-HST1)
#include "telegram.h"        // lastMediaId: which message that note became
#include "hosted_truth.h"   // lane E2-Z9 (G35): the truth check's probe and state
#include "hosted_tx.h"
#include "hosted_web_search.h"   // web_search (lane E2-P-HOST1)
#include <cstdlib>   // malloc, free - the web panel's render (lane E2-Z7)
#include "nimbus/harness/conversation.h"   // kClearBoundaryText, kClearBoundaryTag (lane E2-Z9, G74)
#include "nimbus/harness/plain/connectors.h"   // lane E2-C2
#include "nimbus/harness/plain/surface.h"   // lane E2-Z7 (G24): the web panels
#include "nimbus/harness/plain/chat_binding.h"   // the device's binding (lane E2-P-HOST1)
#include "nimbus/harness/plain/kept_calls.h"     // KeptRun (E2-ASK2)
#include "nimbus/harness/plain/notices.h"        // sentRowTags (E2-SML3)
#include "nimbus/harness/plain/photo_copies.h"   // E2-FIX610: /clear deletes the photo copies
#include "nimbus/harness/plain/chat_commands.h"   // /clear's generation
#include "nimbus/harness/plain/chat_photos.h"
#include "nimbus/harness/plain/chat_skill_tools.h"   // skill_list, skill_save, skill_delete (lane E2-Z2, G03)
#include "nimbus/harness/plain/chat_skills.h"
#include "nimbus/harness/plain/head_gate.h"   // gateMessage, headHeld: the provider park (lane E2-REP3)
#include "nimbus/harness/plain/history.h"   // search and view (lane E2-SRCH)
#include "nimbus/harness/plain/openq.h"   // bindOpenQ (lane E2-Z9, G04)
#include "nimbus/harness/plain/schedule_binding.h"   // heldFileOn, heldPathFor, drainHeld (lane E2-SCHED)
#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/turn_inbox.h"   // what the person sent with photos (lane E2-HST1)
#include "nimbus/harness/providers.h"   // photoHomeOf, TurnPhotoIds, the kept uploads (lane E2-Z2, G104)
#include "nimbus/harness/websearch.h"
#include "nimbus/orch/blob_store.h"
#include "nimbus/orch/calc_tool.h"
#include "nimbus/orch/episodic.h"
#include "nimbus/orch/action_rules.h"   // who may call what (lane E2-REP3)
#include "nimbus/orch/media_label.h"   // validRef
#include "nimbus/orch/router_route.h"  // resolveRouterRoute
#include "nimbus/orch/spend_ceiling.h"   // kSpendFrozenError (lane E2-FIX7)
#include "nimbus/orch/turn_images.h"
#include "nimbus/orch/turn_spend.h"   // TurnSpend (lane E2-CMP)
#include "nimbus/orch/token_usage_json.h"   // lane E2-REP3: each answer's usage
#include "nimbus/orch/tx/old_engine.h"   // EpisodicRowSource, oldFoldOf (the history import)
#include "plain_rig.h"   // PlainTurn, settleEnding
#include "tg_access.h"   // TelegramAccess::isChatId (lane E2-Z26)
#include "tool_servers.h"   // lane E2-SIGN1
#include "posix_files.h"
#include "posix_fs.h"   // fsutil::readFile
#include "posix_platform.h"
#include "reply_buffer.h"   // replyPictures (lane E2-HST1)

// engine2_host - the owner chat of a Virtual Nimbus on engine 2 (lane E2-HOST). Started once at
// boot when the instance's startup switch says engine 2 (NIMBUSD_ENGINE=2); engine 1 stays the
// default and is untouched when the switch is off.
//
// Lane E2-P-HOST1: the owner's conversation runs through the device's own binding
// (plain::ChatBinding, chat_binding.h), so what the device's engine 2 does a hosted owner turn does:
// the arena sized for the head, compaction, the suppression seam, the safety rails, the money guard,
// the crash resume at boot, the progress line, the earlier engine's conversation imported before the
// log opens, photos and skills. The transcript key is "owner" (<data>/mem/tx/owner/), or "owner_c<n>"
// after /clear (the number in <data>/mem/tx/owner.gen). The host gives the binding the daemon's
// platform, a libcurl transport of its own (the engine thread is the only caller), its one tool
// registry and these parts:
//   * compaction's control record <data>/mem/compact_ctl.txt (no v5.1.1 chatsum mirror);
//   * notes (hosted_notes.h): <data>/mem/notes/owner.md, the pinned block in every request; a tainted
//     turn's note change goes to the pending shelf (the rails);
//   * calc; the five file tools and delete_file behind more (hosted_file_tools.h) over the daemon's
//     one file store, skills/<id>.md read from the skill store;
//   * search and view over the turn's own conversation (lane E2-SRCH);
//   * web_search over the old engine's web.search handler (Tavily, else the provider's own), whose
//     results are outside content;
//   * the owner's approved skills from <data>/mem/skills/<id>/SKILL.md;
//   * photos (lane E2-P-PHOTO, folded in here): the set engine 1's channel offered under the turn's
//     text (hosted_photos.h offerTurn: each photo kept by its hash in Engine2Options::photoDir, its row
//     written, an album of up to ten whole) becomes the message's image parts, as on the device; a head
//     that cannot see gets each photo's one description (the set's caption walk) and a blind turn; an
//     earlier photo in view is read back from photoDir;
//   * the earlier engine's owner rows (Engine2Options::oldRows) and fold record for the import;
//   * lane E2-SCHED: `schedule` over the instance's routines table (hosted_loops.h, loops.json with
//     loops2.json beside it) when Engine2Options::loops is set, and its fires (fire(), the routines
//     tick's hook while engine 2 runs): a reminder's text with no model request, a routine isolated on
//     the sub-agent model through plain::runRoutine, its state and outbox in <data>/mem/routines/.
// Replies leave through the host's deliver function (the web chat ring and Telegram), to the
// chat the running turn came from.
// Lane E2-R8b: the head is the instance's head slot and model, read on every turn: a provider slot
// direct on its own key, or the Cumulo router on the instance's router key, whose selector names the
// upstream (Engine2Head). The summarizer rungs and routines run on the same route. Spend is booked to
// the head's provider in the ledger's own counts. A head no route serves is refused in one plain line.
// The monthly ceiling stops a running turn: no request leaves while paid calls are paused (CeilingGate).
namespace nimbusd {

// Lane E2-Z64: the gate of the test-only device photo caps (NIMBUSD_TEST_DEVICE_CAPS=1): the test clock's own (the
// flag, a web token and the 127.0.0.1 bind). `line` is what startup prints ("" when the flag is not set).
inline bool deviceCapsGate(const std::string& flag, bool testClock, const std::string& token, const std::string& addr,
                           std::string& line) {
  line.clear();
  if (flag != "1") return false;
  if (!testClock || token.empty() || addr != "127.0.0.1") {
    line = "NIMBUSD_TEST_DEVICE_CAPS=1 ignored: it needs the test clock, a web token and the 127.0.0.1 bind";
    return false;
  }
  line = "TEST DEVICE CAPS ON (NIMBUSD_TEST_DEVICE_CAPS=1): photos in view 4 / 600000 B, views 10 / 600000 B";
  return true;
}

struct Engine2Options {
  std::string dataDir;
  PosixFiles* files = nullptr;                       // the daemon's file store (engine 1's, shared)
  std::function<std::string()> head;                 // the head slot now (a provider slug, or "cumulo")
  std::function<std::string()> model;                // the head model now (a router selector on "cumulo")
  std::function<std::string()> summarizerModel;      // the compaction and routine model (the sub-agent pick)
  std::function<std::string()> key;                  // the head slot's key, read at render time
  // Lane E2-REP3: the key of one slot ("cumulo": the router's); null: `key`. A chat kept on its earlier head
  // (turns held in RAM, below) sends that head's key, never the new one's.
  std::function<std::string(const std::string& slot)> keyFor;
  std::string routerHost = "app.cumulo-nimbus.ai";   // lane E2-R8b: the Cumulo router's host
  std::function<int32_t(uint32_t)> utcOffsetMin;     // minutes east of UTC at an instant
  std::function<uint16_t()> dayStartMin;
  std::string timeZone;                              // IANA name for the system block ("" = none)
  nimbus::orch::tx::Profile profile = nimbus::orch::tx::kDefaultProfile;   // the owner's pinned profile
  // Lane E2-P-PHOTO: where the instance keeps each photo by its hash (hosted_photos.h, <hash>.bin), read
  // back while an earlier photo is still in view. "": an earlier photo renders as its line.
  std::string photoDir;
  uint32_t bodyCapLimit = 0;   // lane E2-FIX9: a test rig's smaller request body cap (NIMBUSD_E2_BODY_CAP); 0: none
  bool deviceCaps = false;     // lane E2-Z64: a test rig's device photo caps (NIMBUSD_TEST_DEVICE_CAPS, main.cpp)
  // A reply of the running turn, to the chat it came from (the web ring, Telegram).
  std::function<void(const std::string& chat, const std::string& text)> deliver;
  agent::HttpTransport* transport = nullptr;         // null: the host's own libcurl transport (tests script one)
  std::string chatKey = "owner";                     // /mem/tx/<chatKey>
  std::string chatId = "owner";                      // the engine's routing chat (the web chat id)
  HostedLoops* loops = nullptr;                      // lane E2-SCHED: the routines table; null: no schedule tool
  // Lane E2-CMP: every paid request for the instance's monthly ceiling: each turn's spend ("turn") and
  // each summarizer request of the compaction ("compact"). Null: not counted.
  std::function<void(const nimbus::orch::TurnSpend& spend, const std::string& tag)> spend;
  // Lane E2-MOV1: a line of the instance's own to the owner's Telegram chat (rig.h tellTelegram); null: `deliver`.
  std::function<void(const std::string& line)> tellTelegram;
  // Lane E2-FIX7: the instance's monthly ceiling is reached. Then no engine-2 path makes a paid request: a
  // person's turn on any channel gets kPausedLine, routines wait (reminders still go), and the idle step runs
  // no compaction. Null: never paused.
  std::function<bool()> paused;
  // Lane E2-P-HOST1. The earlier engine's rows of the owner's conversation (every owner chat, never a
  // member's), the store's forward query; null: no import. Its fold record of the owner chat.
  std::function<std::vector<nimbus::orch::EpisodicMessage>(const nimbus::orch::MsgQuery&, nimbus::orch::EpiQueryInfo&)>
      oldRows;
  std::function<nimbus::orch::ChatFold()> oldFold;
  std::function<void(const std::string& row)> clearOld;   // lane E2-MOV1: /clear, for the earlier engine; `row`: the page's boundary row
  bool oldFoldByRow = false;   // lane E2-MOV1 (old_chats.h): oldRows marks the rows of that record's chat
  bool oldRowsWait = false;    // lane E2-MOV1 (move_in.h): a file of theirs could not be read: no import at this start
  // Lane E2-Z2 (G02): engine 1's rules file (<data>/mem/prefs.txt), copied into the owner's notes at start and after
  // each change (tx::importRules, the device's importRulesOnce); "": none.
  std::string prefsPath;
  // Lane E2-Z2 (G03): the instance's skill store (engine 1's HostedSkills), for skill_list, skill_save and
  // skill_delete with engine 1's approval rule; null: no skill tools.
  agent::SkillStore* skills = nullptr;
  // web_search: the old engine's handler deps (search unset: no web_search), and whether a search key is there
  // now (null: always).
  agent::websearch::WebSearchToolDeps webSearch;
  std::function<bool()> webSearchOpen;
  // Lane E2-HST1: whether an ability can be used now (NimbusdRig::abilityState). Null: webSearchOpen alone.
  std::function<nimbus::orch::AbilityState(nimbus::orch::Ability)> abilityState;
  // Who speaks a reply (NimbusdRig::mouth). Null: replies are text.
  std::function<HostedMouth(const std::string& signTo)> mouth;
  // One picture, made and stored (NimbusdRig::makePicture). `signTo`: the Telegram chat that shows typing meanwhile, ""
  // for none. Null: no image_generate.
  std::function<HostedImage::Made(const HostedImage::Ask&, const nimbus::orch::Principal&, const std::string& signTo)> makePicture;
  // Lane E2-HAB1: code in Cumulo's sandbox (NimbusdRig::codeState, runCode), whether `bytes` more fit in what a person may
  // keep (roomFor), and the line that says what is not there now (closedHere). Null: none of it.
  std::function<nimbus::orch::AbilityState()> codeState;
  std::function<CodeRan(const CodeAsk&, const std::string& signTo)> runCode;
  std::function<bool(const nimbus::orch::Principal&, size_t bytes, std::string& err)> roomFor;
  std::function<std::string()> closedHere;
  std::function<bool(const std::string& chat)> speaksAll;   // E2-DAY1: every reply of this chat is spoken too
  // A running turn's round signals on its chat: a typing keep-alive (keepAlive) or the one progress line (line).
  // Called for a Telegram chat only (the web chat shows its own spinner). Null: none.
  std::function<void(const std::string& chat, bool keepAlive, const std::string& line)> turnProgress;
  std::string deviceName;   // the plain crash notice's name ("": Nimbus)
  // Lane E2-P-HOST2.
  // The role of a chat (null: every chat is the owner's). Admin: the owner's conversation; anyone else gets
  // a conversation of their own (<data>/mem/tx/<chat>), on their role and principal, one resident at a time.
  std::function<nimbus::orch::Role(const std::string& chat)> roleOf;
  // A member's own earlier-engine rows (their chat only), for the import at that chat's first start; null: none.
  std::function<std::vector<nimbus::orch::EpisodicMessage>(const std::string& chat, const nimbus::orch::MsgQuery&,
                                                           nimbus::orch::EpiQueryInfo&)>
      memberRows;
  // A row of engine 1's day stream (the web chat's history and the way back to engine 1): the person's message
  // and the answer of each engine-2 turn, tagged e2 so engine 2's own import never takes them. Null: none.
  // Lane E2-Z18 (G57): it answers the row's id ("m<hex>"), so a person's message carries it into the turn (msg.m) and the
  // answer's turn tag; "" when it wrote none.
  std::function<std::string(const std::string& chat, const char* role, const std::string& text, const std::string& tags)>
      captureRow;
  // G57: the turn's summary row (engine 1's ev:turnend Log row: the web chat's chip and Turn anatomy). Null: none.
  std::function<void(const std::string& chat, const std::string& json, const std::string& tags)> captureTurnEnd;
  // G38: memory.edit over engine 1's long-term memories (orch::editMemory, its own handlers); null: no memory.edit.
  std::function<bool(const nimbus::orch::Principal& who, const std::string& op, const std::string& id,
                     const std::string& text, std::string& out)>
      memoryEdit;
  // search scope memories: the earlier engine's long-term memories, read only (its memory.search). Null: not valid.
  std::function<bool(const nimbus::orch::Principal& who, const std::string& query, std::string& out)> memories;
  agent::JobEngine* jobs = nullptr;   // sub-agents (agent_start, agent_list, agent_stop); null: none
  // Lane E2-Z38; lane E2-SAY1 (ruling 695 a, as on the device): a sub-agent's report waits through quiet hours, unless a
  // person asked for it who is there (they wrote in that chat within the hour). The job engine holds it (no synthesis,
  // no raw fallback) until quiet hours end, never past the point where the ring of finished jobs would drop one. The
  // daemon sets it; quietNow (null: the instance's quiet hours now) for a test.
  bool reportsWaitForQuiet = false;
  std::function<bool()> quietNow;
  // Lane E2-Z38 (ruling 137 item 3): the instance's monthly spend ceiling now (micro-USD; 0 or null: none), which
  // bounds a turn's spend cap at 5% of it.
  std::function<uint64_t()> monthCeilingMicro;
  Engine2Stats* stats = nullptr;      // the counters /api/state reads; null: none
  // Lane E2-REP3.
  // The instance's connectors (its connector store's view, NimbusdRig::connectorsView) and a connector's
  // stored bearer: the device's provider-side attach (plain_plan.h providerTools) on a direct Anthropic or
  // OpenAI head. Null: none ride.
  std::function<std::vector<nimbus::orch::ConnectorInfo>()> connectors;
  std::function<std::string(const nimbus::orch::ConnectorInfo&)> bearer;
  // Lane E2-SIGN1: the owner's tool servers this instance calls itself (tool_servers.h; `attended` is the host's own).
  // No `connectors` there: none.
  ToolServers::Deps toolServers;
  // send's delivery beyond deliver (the approved chats, the owner's Telegram chat, Telegram uploads); its
  // turnChat, deliver, files, photoDir and webChat are the host's own.
  HostedSendParts send;
  // The docs group: engine 1's registry, whose docs.search and docs.read engine 2 calls; null: no docs tools.
  const nimbus::orch::ToolRegistry* e1Tools = nullptr;
  // Lane E2-KNOW1: docs.online's GET of the public repository; null: no docs.online.
  nimbus::docs::OnlineGet docsGet;
  // device.status: the instance's live state as JSON for the head the chats run on; null: no device.status.
  std::function<std::string(const std::string& provider, const std::string& model)> status;
  // One answered request of a running turn, priced as a pending spend of the monthly ceiling (engine 1's
  // notePendingUsage), so `paused` holds before the turn's next request. Null: counted at the turn's end only.
  std::function<void(const nimbus::orch::TurnSpend& spend)> pendingSpend;
  // Lane E2-Z2 (G01): the instance's provider order for fail-over and the stand-in (the settings' priority, then
  // the router keys Cumulo and Z.ai, as engine 1's routerFallbackHost) and each provider's head model. Null: no
  // fail-over, and a held head waits as before.
  std::function<std::vector<std::string>()> priority;
  std::function<std::string(const std::string& provider)> modelFor;
  // Lane E2-Z7 (G85): the summarizer ladder (the device's summarizerLadder, engine 1's foldRungs): after the head,
  // the providers the owner named for sub-agents (rig.subPriority) that have a key, each on its sub-agent model.
  // Null: one rung, the head's.
  std::function<std::vector<std::string>()> summarizerOrder;
  std::function<std::string(const std::string& provider)> subModelFor;
  std::string zaiHost;   // G105: the Z.ai host (NIMBUSD_ZAI_BASE as a bare host); "": the table's
  // G106: the head refused its key or credit (the park's facts), and a head that answered; null: none.
  std::function<void(const std::string& slot, int status, bool billing, const std::string& body)> headRefused;
  std::function<void(const std::string& slot)> headWorked;
  // G104: on a head whose photo copies have a home (providers::photoHomeOf: a direct Anthropic or OpenAI key) a photo goes
  // by its copy or as bytes as providers::TurnPhotoIds says (E2-PHO3, as the device): this uploads one, `status` its HTTP
  // status (providers::uploadTurnPhotos over the instance's head deps). The idle step makes one copy or deletes one a pass.
  // Null: photos ride inline.
  std::function<int(nimbus::orch::TurnImages& set, int& status)> uploadPhotos;
  std::function<bool(uint32_t nowMs)> deleteUploads;   // settled (false: a failed delete, kept for later)
  // Lane E2-Z9: the hosted halves of lane E2-Z6's binding deps, each read when the binding reads it.
  std::function<std::string()> directive;   // G05: settings.json directive ("" = the shipped default); null: none
  // E2-Z32 (ruling 136 item 1): the catalog connectors not set up on this instance (orch::connectorSetups' ids).
  std::function<std::vector<std::string>()> connectorsToAdd;
  // Lane E2-C2 (rulings 152, 153): the connectors a key found and the working cards (the head's line), the two
  // connector tools' deps over the daemon's own client (null: no tools), and the owner's switch.
  std::function<agent::plain::ConnectorFacts()> connectorFacts;
  std::function<agent::plain::ConnectorToolDeps()> connectorToolDeps;
  std::function<bool(const std::string& connectorProvider)> connectorShare;
  // G04: the owner's open questions (the rig's openq_ under its lock): the band, the raise-once check after each
  // delivered owner turn, and openq.edit on engine 2's registry (withOpenQ unset: no tool).
  std::function<std::string()> openQuestions;
  std::function<void(const std::string& ownerText, const std::string& reply)> observeOpenQ;
  nimbus::orch::OpenQToolContext openQ;
  std::function<nimbus::orch::tx::EngineSettings()> e2Settings;   // G12: settings.json e2_* fields; null: defaults
  // G35: the truth check's probe key for a provider slug (the probe goes through the ceiling gate, its cost tagged
  // "truth" in `spend`); null or "": every head is receipt-only. The state is <data>/truth_state.json.
  std::function<std::string(const std::string& provider)> truthKey;
  std::function<nimbus::orch::Principal(const std::string& chat)> principalFor;   // G60: the Members page's principal
  // G30: the router default selector ("" = no ladder) and the owner's router pick moved to the model that answered.
  std::string routerDefault;
  std::function<void(const std::string& used)> routerPickMoved;
  // G59: the zone name now (settings devTz, else the operator's TZ); null: timeZone. G58: the owner's history profile
  // now (null: profile). A change reaches the next turn: the binding is booted again over its stored transcript.
  std::function<std::string()> timeZoneNow;
  std::function<nimbus::orch::tx::Profile()> profileNow;
  // Addendum b: the approved members whose held notes the Rules page lists for the owner; null: the owner's only.
  std::function<std::vector<plain::HeldMember>()> heldMembers;
};

// The owner's line of /clear (owner-facing only).
inline constexpr char kClearAskLine[] =
    "Start a new conversation? The current one stays saved on this instance, but the assistant won't remember it in the "
    "new one. Send /clear yes to go ahead.";
inline constexpr char kClearDoneLine[] = "Done. New conversation started. The earlier one stays saved on this instance.";
inline constexpr char kClearNotStoredLine[] =
    "The new conversation was not started: the volume did not store it. This conversation goes on; send /clear "
    "again later.";
inline constexpr char kNoStartLine[] = "The assistant could not start. Check the instance log and restart it.";
inline constexpr char kNoHeadLine[] =
    "This assistant cannot run on the chosen provider. Pick a provider with a key under AI on the web page and try "
    "again.";

// Lane E2-REP3: the owner changed the model while the conversation is held in RAM (the volume did not store it):
// the chat stays on the earlier model until those turns are stored, so none is dropped.
inline constexpr char kHeadWaitsLine[] =
    "The new model takes over once this conversation can be stored again. Until then the earlier model answers.";
// /clear stored the new conversation's number, but the turns held in RAM are not stored in it yet.
inline constexpr char kClearHeldLine[] =
    "Started a new conversation. Your latest messages are kept in memory only, and stored at its start once the "
    "instance disk answers again.";

// What a person's message gets while paid calls are paused (the web chat's own refusal, lane DEF).
// The device's line for the same pause (plain/head_gate.h pausedLine, the owner's copy pass of 15 Dec 2026, lane
// E2-COPYA), naming the instance's page rather than a device.
inline constexpr char kPausedLine[] =
    "Not answered: this month's spending limit is reached. Raise it on the web page under Spending.";

// Lane E2-R8b: the head engine 2 runs on, from the instance's head slot and model, as the device's binding resolves
// it (plain::headSlotFor, lane E2-R8a): a provider slot goes direct to its host in its own request format;
// "cumulo" goes to the router, under the path of the upstream its selector names, in that upstream's format.
// Not ok: no route serves it (a custom slot, which the instance has no base for; an unknown name; no model).
struct Engine2Head {
  plain::HeadSlot slot;   // provider (the slot's name), model, dialect and endpoint
  std::string upstream;   // the provider the request reaches (its effort and photo rows)
  std::string bare;       // the model the upstream is asked for
  bool found = false;
  bool ok() const { return found; }
  bool operator==(const Engine2Head& o) const { return slot.provider == o.slot.provider && slot.model == o.slot.model; }
};
inline Engine2Head engine2Head(const std::string& slot, const std::string& model, const std::string& routerHost,
                               const std::string& zaiHost = std::string()) {
  Engine2Head h;
  h.slot.provider = slot;
  h.slot.model = model;
  plain::SlotSettings st;
  st.routerHost = routerHost;
  st.zaiHost = zaiHost;   // lane E2-Z2 (G105): NIMBUSD_ZAI_BASE, as engine 1's pointAtZai
  plain::HeadSlot hs;
  h.found = plain::headSlotFor(st, slot, model, hs).ok();
  if (h.found) h.slot = hs;
  const bool routed = h.found && hs.endpoint.routed;
  const nimbus::orch::RouterRoute rr = nimbus::orch::resolveRouterRoute(model);
  h.upstream = routed ? rr.upstream : slot;
  h.bare = routed ? rr.model : model;
  return h;
}

// The one plain line a refused switch logs (and /api/state shows while engine 1 runs that boot, lane E2-Z2 G33).
inline std::string engine2HeadRefusal(const std::string& head, const std::string& model) {
  return "engine 2 has no route for this instance's head " + (head.empty() ? std::string("(none)") : head) +
         (model.empty() ? std::string() : " " + model) +
         ": set NIMBUSD_ORCH_HOST to a keyed provider (or the Cumulo router) or turn NIMBUSD_ENGINE off";
}

// Lane E2-R8b: the monthly ceiling stops a running turn as engine 1's does: while paid calls are paused no
// request of engine 2 leaves (the next one is refused here, before a byte is sent), and the person gets the
// pause line in place of the failure line.
class CeilingGate : public agent::HttpTransport {
 public:
  CeilingGate(std::function<agent::HttpTransport*()> inner, std::function<bool()> paused,
              std::function<void(const agent::HttpResponse&)> answered = nullptr)
      : inner_(std::move(inner)), paused_(std::move(paused)), answered_(std::move(answered)) {}
  bool exec(const agent::HttpRequest& req, agent::HttpResponse& out, std::string& err) override {
    if (paused_ && paused_()) {
      ++refused_;
      agent::plain::connectorWatch.hold = true;   // deliverPart: the pause line, and nothing after it (lane E2-CON1)
      out.status = 0;
      err = nimbus::orch::kSpendFrozenError;
      return false;
    }
    const bool ok = inner_()->exec(req, out, err);
    if (ok && answered_) answered_(out);   // lane E2-REP3: the answer's spend counts before the next request
    return ok;
  }
  uint32_t refused() const { return refused_; }

 private:
  std::function<agent::HttpTransport*()> inner_;
  std::function<bool()> paused_;
  std::function<void(const agent::HttpResponse&)> answered_;
  uint32_t refused_ = 0;
};

using UploadDeleteBackoff = agent::providers::UploadDeleteBackoff;   // lane E2-Z7; the device shares it (E2-FIX610)

class Engine2Host {
 public:
  explicit Engine2Host(Engine2Options o)
      : o_(std::move(o)), platform_(makePosixPlatform(&mem_)), txFiles_(o_.dataDir), notes_(o_.dataDir + "/mem"),
        fileTools_(*o_.files, HostedFileTools::Deps{o_.utcOffsetMin,
                                                    [this](const std::string& id, std::string& out) {
                                                      return plain::skillBody(skillFiles(), id, out);
                                                    }}),
        routineFiles_(o_.dataDir, nimbus::orch::schedule::kStateDir),
        held_(plain::heldFileOn(routineFiles_, plain::heldPathFor(o_.chatId))), history_(historyDeps()) {
    // No retry waits while paid calls are paused: the gate refuses the retry too (lane E2-R8b).
    platform_.delayMs = [this, wait = platform_.delayMs](uint32_t ms) {
      if (!paused()) wait(ms);
    };
    notes_.attach(reg_);
    nimbus::orch::registerCalcTool(reg_);
    fileTools_.attach(reg_);
    history_.registerInto(reg_);
    startToolServers();
    registerConnectorTools();   // lane E2-C2: answered through the turn (turnTool); their registry handlers refuse
    registerHostedWebSearch(reg_, webInner_, o_.webSearch, o_.webSearchOpen, stateOf(nimbus::orch::Ability::Search));
    registerPictures();
    registerMaking();
    if (o_.loops) {
      o_.loops->attachSchedule(reg_);
      o_.loops->setStateFiles(&routineFiles_);
      o_.loops->setSamePerson(samePersonFn());   // E2-SML3
    }
    if (o_.jobs) registerAgents();
    // Lane E2-REP3: send over the daemon's delivery; the docs group and device_status.
    HostedSendParts sp = o_.send;
    sp.turnChat = [this] { return curChat_; };
    sp.webChat = o_.chatId;
    sp.deliver = [this](const std::string& chat, const std::string& text) { return deliverSent(chat, text); };
    sp.sent = [this](const std::string& chat, const std::string& text) {
      textSent_ = textSent_ || chat == curChat_;
      sentRow(chat, text);
    };
    sp.files = o_.files;
    sp.photoDir = o_.photoDir;
    if (o_.mouth && o_.abilityState && o_.send.media) {   // lane E2-HST1
      sp.voice = [this] { return paused() ? nimbus::orch::AbilityState::Paused : o_.abilityState(nimbus::orch::Ability::VoiceOut); };
      sp.sendVoice = [this](const std::string& chat, const std::string& text) { return sendVoice(chat, text); };
    }
    (void)registerHostedSend(reg_, sp);
    std::function<std::string()> status;
    if (o_.status) status = [this] { return o_.status(head_.slot.provider, head_.slot.model); };
    registerHostedDeviceTools(reg_, o_.e1Tools, status, o_.docsGet);
    if (o_.skills) {   // lane E2-Z2 (G03): the device's skill tools over the instance's store
      skillDeps_.save = [this](const std::string& id, const std::string& md, const agent::SkillCaller& who) {
        return o_.skills->save(id, md, who, /*selfApprove=*/false);
      };
      skillDeps_.remove = [this](const std::string& id, const agent::SkillCaller& who) { return o_.skills->remove(id, who); };
      skillDeps_.list = [this] { return o_.skills->list(); };
      skillDeps_.unattended = [] { return HostedNotes::origin() == nimbus::orch::notes::Origin::Unattended; };
      skillDeps_.tainted = [] { return HostedNotes::origin() == nimbus::orch::notes::Origin::Tainted; };
      skillDeps_.tellOwner = [this](const std::string& text) {
        if (o_.deliver) o_.deliver(o_.chatId, text);
      };
      plain::registerSkillTools(reg_, skillDeps_);
    }
    if (o_.openQ.withOpenQ) {   // lane E2-Z9 (G04): openq.edit behind more, owner only; its origin is engine 2's turn
      nimbus::orch::OpenQToolContext q = o_.openQ;
      q.inScheduledTurn = [this] { return inTurn_ && !attended_; };
      q.externalContentSeen = [] { return HostedNotes::origin() == nimbus::orch::notes::Origin::Tainted; };
      (void)plain::bindOpenQ(reg_, q);
    }
    installAccess();
  }
  Engine2Host(const Engine2Host&) = delete;
  Engine2Host& operator=(const Engine2Host&) = delete;

  // Boots the owner's binding over the stored transcript of the conversation /clear last started
  // (the earlier engine's conversation imported first, a turn a restart cut resumed). "" on
  // success, else the one plain line that says why engine 2 cannot run.
  std::string start() {
    const Engine2Head head = headNow();
    if (!head.ok()) return engine2HeadRefusal(head.slot.provider, head.slot.model);
    head_ = head;
    importRulesNow();   // lane E2-Z2 (G02): the owner's standing rules ride the first request
    binding_.reset();   // a reboot: the old arena goes back before the new one is taken
    std::string key;
    if (!conversationKey(o_.chatKey, key))
      return "engine 2 did not start: the number of the owner's conversation (mem/tx/" + o_.chatKey +
             ".gen) could not be read";
    ownerSpeaks_ = speaks();
    std::unique_ptr<plain::ChatBinding> b(
        new plain::ChatBinding(chatConfig(key, o_.chatId, nimbus::orch::Role::Admin), bindingDeps(o_.chatId, true)));
    (void)held_.load();
    const plain::Status st = bootAttended(*b);
    if (b->migrationRan()) logImport(*b);
    if (!st.ok())
      return std::string("engine 2 did not start: ") + nimbus::orch::tx::errSlug(st.err) + "@" + (st.where ? st.where : "");
    binding_ = std::move(b);
    return std::string();
  }

  // One owner message from `chat` (the web chat or an owner's Telegram chat). Its photos, when it has any,
  // are the set engine 1's channel offered under `text` (NimbusdRig::offerPhotoTurn), taken here.
  // Logs every ending that is not a reply.
  // A head model the owner changed since boot boots the chat again over its stored transcript, so the
  // budget and the compaction marks are the new head's; a model engine 2 cannot run is said in one line.
  // Lane E2-P-HOST2: a chat whose person is not the owner (roleOf) runs in a conversation of its own.
  // Lane E2-Z46: a photo message's intake (the channel's offer: each photo kept, its row written, the set in the
  // shared slot) runs here, where the turn is really taken: with "e2" when an engine-2 turn takes it, untagged when
  // a device line answers it (not started, paused, held), so engine 2's import brings that one in once. It answers
  // the routed text. Null: no photos.
  using PhotoOffer = std::function<std::string(const std::string& rowTags)>;
  PlainTurn say(const std::string& chat, const std::string& text, const char* ch, const PhotoOffer& offer = nullptr) {
    importRulesNow();   // lane E2-Z2 (G02): a rule saved since (the Rules page, /prefs, a rail) reaches this turn
    const nimbus::orch::Role role = roleOf(chat);
    const auto untaken = [&](const char* stated) {
      if (offer) (void)offer(std::string());
      // E2-Z48 (claim 27): the text row as typed, untagged, as heldByPark writes it: the import then brings the
      // message in once with its photos, whatever engine-2 turn runs before the next start.
      if (offer && o_.captureRow) (void)o_.captureRow(chat, "user", text, plain::ownerRowTags(std::string(), false));
      PlainTurn t;
      t.stated = stated;
      return t;
    };
    const char* stated = "";
    plain::ChatBinding* b = sayBinding(chat, role, stated);
    if (!b) return untaken(stated);
    // Lane E2-REP3: the provider park (the device's gateMessage): a refused key or credit holds the head; the
    // person gets engine 1's notice, then its short answer, then silence, and the message is left to the import.
    const plain::MessageGate gate = plain::gateMessage(gateDeps(), chat, text, /*personWrote=*/true);
    if (gate.verdict == plain::GateVerdict::Held) {   // E2-Z46: its photo rows untagged, its text row as typed
      if (offer) (void)offer(std::string());
      return heldByPark(chat, text, gate);
    }
    const std::string routed = offer ? offer("e2") : text;
    plain::ChatMessage msg;
    msg.ch = ch;
    msg.tzMinutes = tzNow();
    msg.probe = gate.probe;
    msg.standIn = gate.verdict == plain::GateVerdict::StandIn;   // lane E2-Z2 (G01): start on the fall-back
    takeMessage(chat, routed, msg);
    PlainTurn t = runTurn(*b, chat, msg);
    if (msg.standIn && t.status.err == nimbus::orch::tx::Err::Busy) return heldAfterAll(chat, routed);   // G01
    if (gate.probe && !t.status.ok() && t.out.headRequests == 0)   // the re-check sent nothing: it goes back
      nimbus::orch::providerPark().releaseProbe(head_.slot.provider.c_str());
    dropPhotos();
    return t;
  }

  // The binding a person's message runs on, or null with why not (`stated`) and the person told: the head could not
  // start, paid calls are paused, the chat could not start (lane E2-Z46: out of say for its size).
  plain::ChatBinding* sayBinding(const std::string& chat, nimbus::orch::Role role, const char*& stated) {
    if (role == nimbus::orch::Role::Admin && !ownerOnModel(chat)) {
      stated = "plain-rig:failed:head";
      return nullptr;
    }
    if (paused()) {   // fail closed: no head or summarizer request past the ceiling, on any channel
      if (o_.deliver) o_.deliver(chat, pausedLineFor(chat));
      stated = "plain-rig:paused";
      return nullptr;
    }
    std::string line = kNoStartLine;
    plain::ChatBinding* b = role == nimbus::orch::Role::Admin ? binding_.get() : memberFor(chat, role, line);
    if (!b) {
      if (o_.deliver) o_.deliver(chat, line);
      stated = "plain-rig:not-booted";
    }
    return b;
  }

  // The message's photos and its row (lane E2-Z2: out of say for its size). The device's photo path
  // (orchestrator_plain.cpp): parts for every photo, and for a head that cannot see, each one's description and the
  // text without the "attached" words. The way back: the person's message in engine 1's day stream.
  void takeMessage(const std::string& chat, const std::string& text, plain::ChatMessage& msg) {
    photoSet_ = nimbus::orch::takeTurnImages(chat, text);
    // Over Cumulo "cumulo" and the whole choice, never the upstream: Cumulo's own list says who sees (ruling 710).
    const std::string &host = head_.slot.provider, &model = head_.slot.model;
    msg.photosBlind = photoSet_ && !plain::seesPhotos(host, model);
    msg.text = plain::photoText(photoSet_.get(), host, model, text);
    msg.parts = plain::photoParts(photoSet_.get(), host, model, msg.text);
    if (o_.captureRow) msg.m = rowNumber(messageRow(chat, text));
  }

  // The row of a person's message, tagged e2 so engine 2's own import never takes it. With photos (their rows are
  // written by the offer in say) it is the release before's row (TurnEngine::captureOwnerRow): what the person sent,
  // each stored photo as its label alone ("[image 1/1 ref=...]"), the photos named in att:. The page draws its bubble
  // from it, and the release before reads the words after a way back (lane E2-HST1).
  std::string messageRow(const std::string& chat, const std::string& text) {
    agent::history::Inbound sent;
    const bool noted = agent::history::takeInbound(chat, text, sent);
    std::string refs;
    for (const std::string& ref : sent.refs) refs += (refs.empty() ? agent::kAttTag : ".") + ref;
    const std::string tags = plain::ownerRowTags(std::string(), true);
    return o_.captureRow(chat, "user", noted && !sent.said.empty() ? sent.said : text, refs.empty() ? tags : refs + "," + tags);
  }

  // A head (slot or model) the owner changed since boot boots the owner's chat again; false (the owner told in
  // one line) when it could not start.
  bool ownerOnModel(const std::string& chat) {
    const Engine2Head now = headNow();
    const bool sameHead = now == head_;
    if (sameHead && !(binding_ && settingsStale(binding_->config(), ownerSpeaks_))) return true;   // E2-Z9 (G58, G59)
    if (heldOnOldHead()) {   // lane E2-REP3: never drop the turns held in RAM (ruling 81); the old head answers
      if (!sameHead && o_.deliver) o_.deliver(chat, kHeadWaitsLine);
      return true;
    }
    const std::string why = start();
    if (why.empty()) return true;
    std::fprintf(stderr, "[nimbusd] engine2: %s\n", why.c_str());
    if (o_.deliver) o_.deliver(chat, now.ok() ? kNoStartLine : kNoHeadLine);
    return false;
  }

  // Lane E2-P-HOST2: one sub-agent's report as its own turn in the chat that started it (plain::deliverReports,
  // after the job pump, between turns). Busy, nothing stored, when no turn can run for that chat now.
  plain::Status reportTurn(const std::string& chat, std::vector<agent::JobEngine::FreshResult>& results) {
    const plain::Status busy = plain::Status::fail(nimbus::orch::tx::Err::Busy, "nimbusd::Engine2Host::reportTurn");
    const nimbus::orch::Role role = roleOf(chat);
    std::string line;
    std::string held;
    const bool standIn = !paused() && headHeldNow(held) && standInNow();   // lane E2-Z2 (G01): on the stand-in
    plain::ChatBinding* b = role == nimbus::orch::Role::Admin ? binding_.get() : memberFor(chat, role, line);
    if (!b) return busy;
    if (paused() || (!standIn && headHeldNow(held))) {   // lane E2-REP3: the report waits while the park holds the head
      std::fprintf(stderr, "[nimbusd] engine2: an agent report for %s waits: %s\n", chat.c_str(), paused() ? "paused" : held.c_str());
      b->judgeReports(results);   // lane E2-RPT2: one told before a restart waits for nothing
      return busy;
    }
    plain::ChatMessage msg;
    msg.trigger = plain::Trigger::AgentResult;
    msg.standIn = standIn;
    msg.reports = &results;
    msg.ch = chat == o_.chatId ? "web" : "tg";
    msg.tzMinutes = tzNow();
    textSent_ = false;
    PlainTurn t = runTurn(*b, chat, msg);
    t.out.delivered = t.out.delivered || textSent_;   // a report may send its words itself here
    return plain::reportTurnEnd(t.status, t.out, b->replyWithheld());     // lane E2-UNA2, as the device's (a chat turn here has no limit inside it yet)
  }

  // The owner's /clear (the device's two steps): "yes" or "confirm" starts a new conversation under the
  // next free number; the stored one stays as it is. Returns the owner's one line.
  std::string clearCommand(const std::string& args) {
    cleared_ = false;
    std::string a = args;
    a.erase(0, a.find_first_not_of(" \t"));
    a.erase(a.find_last_not_of(" \t") + 1);
    for (char& ch : a) ch = char(std::tolower((unsigned char)ch));
    if (a != "yes" && a != "confirm") return kClearAskLine;
    // A binding whose turns are held only in RAM keeps them (ruling 81): only a history import that
    // cannot finish lets /clear store them as the start of the new conversation (E2-FIX3). reload(), here and wherever a
    // binding is let go (E2-SML3 N3): items the volume refused while the conversation is open are written first too.
    const bool held = binding_ && !binding_->reload();
    if (held && !binding_->importStuck()) return kClearNotStoredLine;
    uint32_t now = 0, next = 0;
    const bool read = plain::readGeneration(txFiles_, o_.chatKey, now) != plain::GenRead::Unknown;
    if (!plain::freeGeneration(txFiles_, o_.chatKey, read ? now : 0, next) ||
        !plain::storeGeneration(txFiles_, o_.chatKey, next)) {
      std::fprintf(stderr, "[nimbusd] engine2: /clear refused: conversation number %u not stored\n", unsigned(next));
      return kClearNotStoredLine;
    }
    const std::string key = o_.chatKey + "_c" + std::to_string(next);
    endCopiesOf(read, now);
    if (held && !binding_->storeHeldAs(key).ok()) {
      // Still held: every later turn stores them into `key` first (ChatBinding::reload).
      std::fprintf(stderr, "[nimbusd] engine2: /clear: the turns held in RAM are not stored in %s yet\n", key.c_str());
      return kClearHeldLine;   // lane E2-REP3: the true line, not "the earlier one stays stored"
    }
    const std::string why = start();
    std::fprintf(stderr, "[nimbusd] engine2: /clear: conversation %s%s%s\n", key.c_str(), why.empty() ? "" : ": ",
                 why.c_str());
    // Lane E2-Z9 (G74): engine 1's boundary row in the day stream once the new conversation is stored and running:
    // the web chat draws its divider, and engine 1 after the way back stops its history there. Tagged e2, so engine
    // 2's own import never takes it as conversation.
    if (!why.empty()) return kNoStartLine;
    clearBoundaryRow();
    cleared_ = true;
    return kClearDoneLine;
  }
  bool cleared() const { return cleared_; }   // the last clearCommand started a new conversation

  // Lane E2-MOV1: what a start answered to a turn that a restart had cut. It went to the page (or to the member's own
  // chat); its row goes into the history here, as the device's onResumed. The owner's is handed on once for the
  // Telegram chat that asked (EngineThread::resume).
  void onResumed(const std::string& chat, bool owner, const plain::ResumeReport& r) {
    using nimbus::orch::intents::BootAction;
    const bool answered = r.action == BootAction::Resume ? r.outcome.delivered : r.action == BootAction::SendStored;
    const std::string& text = r.action == BootAction::Resume ? r.outcome.text : r.text;
    if (text.empty()) {   // the service refused it: why, as captureEnding keeps it after a turn
      if (owner) bootRefused_ = r.outcome.statusText;
      if (o_.captureRow && !r.outcome.statusStored.empty()) (void)o_.captureRow(chat, "system", r.outcome.statusStored, "e2");
      return;
    }
    if (answered && o_.captureRow) (void)o_.captureRow(chat, "assistant", text, "e2");
    if (owner) bootAnswer_ = text;
  }
  std::string takeBootAnswer() { return std::exchange(bootAnswer_, std::string()); }
  std::string takeBootRefused() { return std::exchange(bootRefused_, std::string()); }
  // Lane E2-MOV1: a member's conversation, started at this start for the turn a restart cut (memberFor finishes it and
  // tells the chat). Past the ceiling nothing is paid: it is finished with the member's next message then.
  void bootMember(const std::string& chat) {
    std::string line;
    if (!paused()) (void)memberFor(chat, roleOf(chat), line);
  }

  // Lane E2-FIX610: the conversation of generation `n` (`known`: its number was read) that a /clear ends keeps no photo
  // copy at the provider.
  void endCopiesOf(bool known, uint32_t n) {
    if (binding_ && binding_->engine()) binding_->engine()->dropWantedCopies();   // E2-PHO3: also where the binding is kept
    if (known) (void)plain::endPhotoCopies(txFiles_, n ? o_.chatKey + "_c" + std::to_string(n) : o_.chatKey,
                                          {uint32_t(vclock::steadyMs()), uint64_t(vclock::epoch())});
  }

  void clearBoundaryRow() {
    if (!o_.captureRow) return;
    const std::string row = o_.captureRow(o_.chatId, "system", agent::kClearBoundaryText, std::string(agent::kClearBoundaryTag) + ",e2");
    if (o_.clearOld) o_.clearOld(row);
  }

  // Lane E2-Z2 (G02): engine 1's rules file into the owner's notes, when it changed since the last whole import
  // (a sync by its record in <data>/mem/notes/rules.import: added, updated, removed; a copy that was changed stays while its
  // rule does). As the device's (orchestrator_plain.cpp): what the owner hears about it goes to his chats (lane E2-SAY1).
  void importRulesNow() {
    const std::string line = rulesNews();
    if (!line.empty()) tellOwner(line);
  }
  // What the owner has not heard yet of the rules' import: a rule the notes cannot take is tried at every message, and told of
  // once. The line gets a row: the page reads its history again after each answer, and the words may stand nowhere else.
  std::string rulesNews() {
    std::string line = importRules();
    if (line.empty() || rulesTold_.find(line) != std::string::npos) return std::string();
    rulesTold_ = line;
    if (o_.captureRow) (void)o_.captureRow(o_.chatId, "system", line, "e2");
    return line;
  }
  std::string importRules() {   // what the owner hears about it (plain::rulesImportLine)
    namespace tx = nimbus::orch::tx;
    const std::string markerPath = o_.dataDir + "/mem/notes/rules.import";
    std::string blob, marker, next;
    (void)fsutil::readFile(markerPath, marker);
    // No rules file and no record: no rule was ever saved (E2-SAY1: a note under a rule's name is looked at all the same).
    const bool there = !o_.prefsPath.empty() && fsutil::readFile(o_.prefsPath, blob);
    if (!there && (o_.prefsPath.empty() || !marker.empty() || ::access(o_.prefsPath.c_str(), F_OK) == 0)) return std::string();
    if (rulesTaken_ && blob == rulesBlob_) return std::string();
    const tx::RulesRead read = tx::oldRulesFrom(blob, blob.size());
    tx::RulesImportOutcome out;
    const nimbus::orch::Principal owner = nimbus::orch::principalForRole(o_.chatId, nimbus::orch::Role::Admin);
    notes_.withBook([&](nimbus::orch::notes::Notebook& nb) {
      tx::importRules(read, marker, nb, owner, next, out);
      return true;
    });
    const bool saved = next == marker || fsutil::writeFileAtomic(markerPath, next);
    rulesTaken_ = saved && read.whole && out.refused == 0;   // else the next turn tries again
    if (rulesBlob_ != blob) rulesTold_.clear();
    rulesBlob_ = blob;
    std::fprintf(stderr, "[nimbusd] engine2: rules import: %u rules, added=%u updated=%u kept=%u removed=%u refused=%u%s%s\n",
                 unsigned(read.rules.size()), unsigned(out.added), unsigned(out.updated), unsigned(out.kept),
                 unsigned(out.removed), unsigned(out.refused), saved ? "" : " (record NOT saved)",
                 read.whole ? "" : " (file not read whole: no note changed)");
    return plain::rulesImportLine(out);
  }
  // Lane E2-Z2 (G02): the owner's /prefs (the device's): engine 1's rules command over its rules file, plus the
  // notes held for his approval (listed, "approve note <id>", "deny note <id>"); a changed rule is in the notes
  // before the next turn.
  nimbus::orch::Principal ownerPrincipal() const {
    return nimbus::orch::principalForRole(o_.chatId, nimbus::orch::Role::Admin);
  }
  std::string prefsCommand(const nimbus::orch::PrefsToolContext& ctx, const std::string& args, const plain::WaitingNumber& number = nullptr) {
    const nimbus::orch::Principal owner = ownerPrincipal();
    const std::string reply = notes_.withBook(
        [&](nimbus::orch::notes::Notebook& nb) { return plain::prefsCommandPlain(ctx, nb, owner, args, number); });
    const std::string line = rulesNews();
    return line.empty() ? reply : reply + "\n" + line;
  }

  // ---- what waits for the owner (lane E2-ASK2, hosted_asks.h) ---------------------------------
  struct AskHooks {
    std::function<plain::Status(const plain::TurnCtx& t, const plain::ToolCall& c)> keep;   // RailsDeps::pending, for what no store keeps
    std::function<bool()> droppedLately;
    std::function<void()> waits;   // something waits for him now
    std::function<plain::AppTool(const std::string& tool)> app;   // E2-SIGN1: his tool servers (hosted_apps.h)
    std::function<bool()> listsMarked;
  };
  void setAsks(AskHooks h) {
    asks_ = std::move(h);
    skillDeps_.waits = asks_.waits;
    if (o_.loops) o_.loops->setWaits(asks_.waits);
  }
  nimbus::orch::FileToolsIo& fileIo() { return fileTools_.io(); }
  template <class F>
  auto withNotes(F&& f) { return notes_.withBook(std::forward<F>(f)); }
  // His quiet hours, and neither he nor the person of `chat` is there: a card waits.
  bool cardWaits(const std::string& chat) const {
    if (!plain::inQuiet(quiet(), vclock::epoch(), tzNow())) return false;
    const uint64_t now = vclock::epoch();
    return !there_.there(o_.chatId, now) && !there_.there(chat, now);
  }
  // A line of the instance's own, kept in a chat's history (`shown`, with `tag`) and in its conversation, as
  // orch::recordNotice does on the device: of a card the conversation holds the number alone.
  void keepLine(const std::string& chat, const std::string& shown, const std::string& tag) {
    const std::string line = plain::noticeWords(tag, shown);
    const std::string row = o_.captureRow ? o_.captureRow(chat, "assistant", shown, plain::noticeRowTags(tag, vclock::epoch(), false)) : std::string();
    plain::ChatBinding* b = samePersonFn()(chat, o_.chatId) ? binding_.get() : member_ && member_->config().chatId == chat ? member_.get() : nullptr;
    if (b) (void)b->appendNotice(line, vclock::epoch(), tzNow(), nimbus::orch::tx::rowIdNumber(row), /*outside=*/false);
  }
  // One kept call after the owner's yes, run between turns as the person of its chat.
  plain::KeptRun runKept(const std::string& chat, const std::string& tool, const std::string& argsJson) {
    const nimbus::orch::Principal who = samePersonFn()(chat, o_.chatId) ? ownerPrincipal() : nimbus::orch::principalForRole(chat, roleOf(chat));
    plain::TurnCtx t;
    t.chatId = chat;
    t.who = &who;
    t.trigger = plain::Trigger::Owner;
    plain::ToolCall c;
    c.id = "kept";
    c.name = tool;
    c.argsJson = argsJson;
    const std::string chatBefore = curChat_;
    const bool inBefore = inTurn_, attendedBefore = attended_;
    const bool app = servers_ && !nimbus::orch::mcp::serverOf(tool).empty();
    if (app) servers_->forgetLast();
    curChat_ = chat, inTurn_ = attended_ = true;
    const std::vector<std::string> waited = routinesWaiting();
    const plain::ToolOutput out = o_.loops ? o_.loops->scheduleDispatch(notes_.dispatch())(c, t) : notes_.dispatch()(c, t);   // (judged as its words were written: plain_kept_calls.cpp)
    if (!out.isError && tool == "schedule") approveNew(waited, argsJson);
    curChat_ = chatBefore, inTurn_ = inBefore, attended_ = attendedBefore;
    plain::KeptRun r;
    r.ok = !out.isError;
    r.sent = r.ok || out.unsure;
    r.answered = !out.unsure;
    r.text = out.text;
    if (app) {   // E2-SIGN1: a tool server's own failure was sent and answered; one that stayed silent may have done it
      const ToolServers::Last& last = servers_->last();
      r.sent = last.sent, r.answered = last.answered;
      if (r.sent && !r.answered) r.text.clear();   // not a word of its own
    }
    return r;
  }
  // Is the tool there? After a restart its server's list is read first, as on the device. He pressed the button for it.
  bool reach(const std::string& tool) {
    if (servers_ && !reg_.has(tool)) (void)servers_->reach(reg_, tool, /*pressed=*/true);
    return reg_.has(tool);
  }

  // The owner's /compact: queued on the binding's driver, answered by it on this chat.
  bool requestCompaction() { return binding_ && binding_->requestCompaction(); }
  // Lane E2-HST1: a Telegram chat sees that something is under way before its turn starts (a voice note is written down).
  void showTyping(const std::string& chat) const {
    if (o_.turnProgress && chat != o_.chatId) o_.turnProgress(chat, true, std::string());
  }
  // Lane E2-FIX7: the instance's ceiling is reached (no paid engine-2 request runs).
  bool paused() const { return o_.paused && o_.paused(); }
  // Lane E2-FIX650: the owner's accounts are no member's news, as on a board: his limit's and key's lines go to a chat of his role,
  // every other chat gets the one neutral line (plain::accountWords).
  plain::LimitChat limitChatOf(const std::string& chat) const {
    return plain::LimitChat{false, chat == o_.chatId || roleOf(chat) == nimbus::orch::Role::Admin};
  }
  std::string pausedLineFor(const std::string& chat) const {
    return plain::accountWords(limitChatOf(chat).owner, kPausedLine, chat);
  }
  // The answer to the owner's /compact: queued (or already queued), or the pause line while paused (no summary
  // runs past the ceiling, so none is promised).
  std::string compactCommand() {
    if (paused()) return kPausedLine;
    return requestCompaction() ? "Compacting this conversation. A message follows when it is done."
                               : "A compaction is already queued. A message follows when it is done.";
  }

  // One unit of idle work (the compaction) between turns, on the engine thread. True when it
  // did work (a paid call may have run).
  bool idle(bool ownerWaiting) {
    if (!running()) return false;
    freshParts();
    if (o_.loops && drainNotes()) return true;
    if (tendUploads()) return true;   // lane E2-Z2 (G104): a kept photo upload expires or is deleted
    if (!ownerWaiting && copyPhoto()) return true;   // E2-PHO3: a photo's copy, made after the reply
    if (paused()) return false;   // no summarizer request past the ceiling (an attempt in flight has finished)
    plain::IdleCtx ctx;
    ctx.now = vclock::epoch();
    ctx.nowMs = vclock::steadyMs();
    ctx.ownerWaiting = ownerWaiting;
    ctx.quietForS = lastTurnEnd_ && ctx.now > lastTurnEnd_ ? uint32_t(ctx.now - lastTurnEnd_) : 0;
    ctx.tzMinutes = tzNow();
    ctx.clockSet = true;
    plain::IdleOutcome out;
    const plain::Status st = binding_->engine()->idle(ctx, out);
    if (!st.ok())
      std::fprintf(stderr, "[nimbusd] engine2: idle step failed %s@%s\n", nimbus::orch::tx::errSlug(st.err),
                   st.where);
    if (out.worked)
      std::fprintf(stderr, "[nimbusd] engine2: compaction step (thru %llu)\n",
                   (unsigned long long)(binding_->engine()->head() ? binding_->engine()->head()->thru : 0));
    return out.worked;
  }

  // Lane E2-SCHED: a routine note held for quiet hours goes once they end (one note a step). Lane E2-HST1 (item 54): each in
  // the chat it is for, by that chat's own sink. The outbox is one for the instance, where a device has one for each chat.
  bool drainNotes() {
    if (drainInto(binding_->ownerSink(), std::string())) return true;   // the web chat's, and whatever is over
    std::vector<std::string> chats;
    for (const plain::HeldNote& n : held_.notes())
      if (!webNote(n.chatId) && plain::heldDue(n, vclock::epoch(), tzNow(), quiet()) &&
          std::find(chats.begin(), chats.end(), n.chatId) == chats.end())
        chats.push_back(n.chatId);
    for (const std::string& chat : chats)
      if (drainChat(chat)) return true;
    return false;
  }
  bool webNote(const std::string& chat) const { return chat.empty() || chat == o_.chatId; }
  bool drainInto(const plain::OwnerSink& sink, const std::string& chat) {
    const std::string chatBefore = curChat_;
    curChat_ = chat;
    const bool did = plain::drainHeld(held_, sink, vclock::epoch(), tzNow(), quiet(), dayStart());
    curChat_ = chatBefore;
    return did;
  }
  // The due notes of one Telegram chat: an Admin's by the owner's conversation, a member's by his own (its binding boots only
  // now, never for a note that still waits), and none for a chat that lost its access.
  bool drainChat(const std::string& chat) {
    const nimbus::orch::Role role = roleOf(chat);
    if (role == nimbus::orch::Role::Unknown) return dropNotesOf(chat);
    if (role == nimbus::orch::Role::Admin) {
      plain::OwnerSink sink = binding_->ownerSink();
      sink.chatId = chat;
      return drainInto(sink, chat);
    }
    const uint64_t now = vclock::epoch();
    if (now < memberNotesFrom_) return false;
    std::string line;
    plain::ChatBinding* member = memberFor(chat, role, line);
    if (member && drainInto(member->ownerSink(), chat)) return true;
    memberNotesFrom_ = now + 60;   // that chat cannot run now: not at every step
    return false;
  }
  bool dropNotesOf(const std::string& chat) {
    for (const plain::HeldNote& n : held_.notes()) {
      if (n.chatId != chat) continue;
      std::fprintf(stderr, "[nimbusd] engine2: a held note's chat has no access any more: dropped\n");
      const std::string id = n.id;
      return held_.remove(id).ok();
    }
    return false;
  }

  // Lane E2-Z2 (G01): the park's own upkeep between turns (the device's parkUpkeep), at most every 30 s: one due
  // re-check of a parked provider (its probe lease, so no person's message is the re-check while a fall-back
  // answers), then a due "answering again" line to the owner's web chat and Telegram chat. True when it asked.
  bool parkUpkeep() {
    const uint32_t now = uint32_t(vclock::steadyMs());
    if (upkeepAtMs_ && (uint32_t)(now - upkeepAtMs_) < 30000) return false;
    upkeepAtMs_ = now | 1;
    bool asked = false;
    if (!paused()) {
      plain::RecheckDeps d;
      d.askable = [this](const std::string& p) { return !keyOf(p).empty(); };
      d.key = [this](const std::string& p) { return keyOf(p); };
      d.send = [this](const std::string& p) { return recheckSend(p); };
      d.nowMs = now;
      asked = !plain::recheckParked(d).empty();
    }
    tellBack(now);
    return asked;
  }

  // A routine while the park holds the head (lane E2-REP3): it waits (true, `o` says why), unless a stand-in is
  // open, when it starts there (`standIn`, lane E2-Z2 G01). A reminder never waits.
  bool routineWaits(const std::string& id, nimbus::orch::FireOutcome& o, bool& standIn) {
    std::string held;
    standIn = false;
    if (!o_.loops->firesAsRoutine(id) || !headHeldNow(held)) return false;
    standIn = standInNow();
    if (standIn) return false;
    o.deferred = true;
    o.error = "paid requests are held: " + held;
    return true;
  }

  // Lane E2-SML3 N9: an owner's reminder is a turn in its chat only while such a turn can be paid and answered, on the
  // stand-in where one is open (the device's bindChatTurns); else its stored text goes. Any other fire: as it is.
  bool fireIsATurn(const std::string& id, bool& standIn) {
    std::string held;
    if (o_.loops->firesAsRoutine(id)) return true;
    if (paused()) return false;
    if (!headHeldNow(held)) return true;
    return standIn = standInNow();
  }

  // Lane E2-SCHED: the routines tick's fire hook while engine 2 runs (the engine thread, between
  // turns). The owner's entries deliver to the owner conversation, as the hosted owner chat is one; lane
  // E2-P-SUB2: an entry a member set runs in and posts to that member's chat (their binding), and waits
  // while that chat cannot run a turn.
  nimbus::orch::FireOutcome fire(const nimbus::orch::LoopFireRequest& req) {
    nimbus::orch::FireOutcome o;
    bool standIn = false;
    if (fireWaits(req, o) || routineWaits(req.id, o, standIn)) return o;
    FireRoute route;
    if (!fireRoute(req, route)) {
      o.deferred = true;   // the member's chat cannot run now (or is not approved): never the owner's
      o.retryAfterSec = 60;
      return o;
    }
    freshParts();
    const bool turn = fireIsATurn(req.id, standIn);
    nimbus::orch::schedule::FireBinding b = fireBinding(route, standIn);
    if (!turn) b.inChat = nullptr;
    nimbus::orch::LoopFireRequest owner = req;
    owner.chatId = route.chat;
    const std::string chatBefore = curChat_;
    if (route.otherAdmin) curChat_ = route.chat;   // the owner binding's parts go to the named chat during this fire
    o = o_.loops->fireE2(owner, b);
    curChat_ = chatBefore;
    std::fprintf(stderr, "[nimbusd] engine2: fire %s ok=%d deferred=%d answered=%d\n", req.id.c_str(), int(o.ok),
                 int(o.deferred), int(o.answered));
    return o;
  }

  // Lane E2-Z9 (the hosted half of lane E2-Z5's G07 and G50): a wake-up's, or an owner's reminder's, turn in its
  // chat (engine 1 runs it there, with that chat's conversation): its device note under the fire's stamp, the chat's
  // own head, the class of its fire (TurnClass::Wakeup or Reminder, the wake-up's hop) checked on every call by the
  // one policy table, unattended under the action rules, and its spawns as a routine's (a run of its own only for a
  // wake-up with the owner's switch on). The money gates and the park apply as to every turn.
  nimbus::orch::FireOutcome chatFireTurn(plain::ChatBinding& b, const std::string& chat,
                                         const nimbus::orch::schedule::ChatFire& f, bool standIn) {
    plain::ChatMessage msg;
    msg.outside = f.outside;   // E2-SML3
    msg.trigger = plain::Trigger::Routine;
    msg.standIn = standIn;
    msg.text = f.text;
    msg.ch = chat == o_.chatId ? "web" : "tg";
    msg.tzMinutes = tzNow();
    fireFacts_ = nimbus::orch::UnattendedFacts{};
    fireFacts_.cls = f.cls;
    fireFacts_.hops = f.hops;
    fireFacts_.routineGrants = o_.loops && o_.loops->routineGrants();
    msg.closed = true;   // a report turn has no class here: files, notes and sending stay open to it (docs/security.md)
    inChatFire_ = true;
    routineSpawnOrigin(f.cls == nimbus::orch::TurnClass::Wakeup && fireFacts_.routineGrants);
    const PlainTurn t = runTurn(b, chat, msg);
    routineSpawnOrigin(false, /*clear=*/true);
    inChatFire_ = false;
    fireFacts_ = nimbus::orch::UnattendedFacts{};
    // Lane E2-Z16: the device's outcome rule (a turn that never started, Busy, is deferred to a later try).
    return nimbus::orch::schedule::chatTurnOutcome(t.status, t.out.delivered && !t.out.text.empty(), vclock::epoch());
  }

  bool running() const { return binding_ && binding_->engine(); }
  plain::ChatBinding* binding() { return binding_.get(); }
  const Engine2Head& head() const { return head_; }   // lane E2-R8b: the head the chats run on
  uint32_t ceilingRefusals() const { return gate_.refused(); }
  plain::ChatBinding* memberBinding() { return member_.get(); }   // lane E2-P-HOST2 (tests)
  // Lane E2-P-HOST2: /budget's view of engine 2 for `chat` in the owner's words ("" when no chat runs).
  std::string budgetViewText(const std::string& chat) {
    std::string line;
    const nimbus::orch::Role role = roleOf(chat);
    plain::ChatBinding* b = role == nimbus::orch::Role::Admin ? binding_.get() : memberFor(chat, role, line);
    plain::BudgetView v;
    if (!b || !b->budgetView(v).ok()) return std::string();
    char out[400];
    std::snprintf(out, sizeof(out),
                  "New engine, in tokens: system prompt %u, tools %u, fixed part %u. Summary %u (up to %u), "
                  "recent conversation %u (recent part %u). Compaction at %u, aim %u. Max rounds %u, hard time limit %u s.",
                  (unsigned)v.systemTokens, (unsigned)v.toolsTokens, (unsigned)v.fixedTokens, (unsigned)v.summaryTokens,
                  (unsigned)v.summaryBudgetTokens, (unsigned)v.recentTokens, (unsigned)v.recentPartTokens,
                  (unsigned)v.dueTokens, (unsigned)v.aimTokens, (unsigned)v.maxRounds, (unsigned)v.hardTimeS);
    return out;
  }
  nimbus::orch::ToolRegistry& registry() { return reg_; }
  // Lane E2-Z7 (E2-Z2 leftover a): the owner's held notes as Rules page rows ("note-<id>", the device's HeldNoteWeb
  // ids) and the owner's answer to one (approve, or remove: rejected). Run on the engine thread, the notes' writer.
  // Lane E2-Z9 (addendum b): each approved member's held notes too ("note-<chat>/<id>", "Note from <name> ..."), as
  // the device's Rules page lists them; the owner answers them there.
  std::vector<std::pair<std::string, std::string>> heldNoteRows() {
    const std::vector<plain::HeldMember> members = o_.heldMembers ? o_.heldMembers() : std::vector<plain::HeldMember>();
    std::vector<plain::HeldRow> held;
    notes_.withBook([&](nimbus::orch::notes::Notebook& nb) {
      held = plain::HeldNoteWeb().rows(nb, ownerPrincipal(), members);
      return true;
    });
    std::vector<std::pair<std::string, std::string>> rows;
    for (const plain::HeldRow& r : held) rows.emplace_back(r.id, r.text);
    return rows;
  }
  // "" when applied, else the notebook's own refusal.
  std::string answerHeldNote(bool approve, const std::string& rowId) {
    const std::string rest = rowId.substr(std::string(plain::HeldNoteWeb::kPrefix).size());
    const size_t slash = rest.find('/');
    const std::string chat = slash == std::string::npos ? std::string() : rest.substr(0, slash);
    const std::string id = slash == std::string::npos ? rest : rest.substr(slash + 1);
    const nimbus::orch::Principal who =
        chat.empty() ? ownerPrincipal() : nimbus::orch::principalForRole(chat, nimbus::orch::Role::User);
    const nimbus::orch::ToolResult r = approve ? notes_.approve(who, id) : notes_.reject(who, id);
    if (r.success) importRulesNow();
    return r.success ? std::string() : r.error;
  }

  // Lane E2-Z7 (G24): one web panel (plain::surface::Ask) of the owner's conversation, as the device's turn task
  // answers it (serveWebAsks): the summary card, the last turn's request rendered again, or a turn's log.
  std::string webAsk(int kind, const std::string& chat, uint64_t arg, size_t round) {
    plain::surface::AskReq q;
    q.kind = plain::surface::Ask(kind);
    q.chat = chat;
    q.arg = arg;
    q.round = round;
    return plain::surface::answerAsk(q, binding_ ? binding_->engine() : nullptr, o_.chatId, vclock::epoch(),
                                     [](size_t n) { return std::malloc(n); }, [](void* p) { std::free(p); });
  }
  // Lane E2-Z2 (G26): one call from an outside MCP client (the instance's /mcp, on the engine thread) on engine 2's
  // own registry, under the owner's access rows. It runs in no turn, so its origin is unattended: a note change is
  // kept for the owner's approval (ruling 130 item 7) and a skill change is refused, as for any unattended call.
  std::string mcpCall(const std::string& rpc, const nimbus::orch::Principal& who) {
    curChat_ = o_.chatId;
    attended_ = true;
    const std::string out = reg_.handleRpc(rpc, who);
    attended_ = false;
    curChat_.clear();
    return out;
  }
  HostedNotes& notes() { return notes_; }
  PosixTxFiles& txFiles() { return txFiles_; }
  // Somebody could answer: one AI service at least has a key (E2-DAY1).
  bool anyKey() const {
    for (size_t i = 0; i < nimbus::orch::kProviderSlotCount; ++i)
      if (!keyOf(nimbus::orch::kProviderSlots[i].slug).empty()) return true;
    return false;
  }

 private:
  agent::HttpTransport* transport() { return o_.transport ? o_.transport : &http_; }

  // ---- lane E2-REP3 ---------------------------------------------------------------------------------
  std::string keyOf(const std::string& slot) const { return o_.keyFor ? o_.keyFor(slot) : o_.key ? o_.key() : ""; }
  // The owner's binding holds turns only in RAM and the volume still does not take them: it keeps its head.
  bool heldOnOldHead() {
    if (!binding_ || binding_->reload()) return false;
    std::fprintf(stderr, "[nimbusd] engine2: the owner's chat keeps %s %s until its turns held in RAM are stored\n",
                 head_.slot.provider.c_str(), head_.slot.model.c_str());
    return true;
  }
  plain::MessageGateDeps gateDeps() const {
    plain::MessageGateDeps g;
    g.provider = head_.slot.provider;
    g.key = [this] { return keyOf(head_.slot.provider); };
    g.nowMs = [] { return uint32_t(vclock::steadyMs()); };
    if (o_.priority) g.standIn = [this](nimbus::orch::ErrorClass cls) { return standInOpen(cls); };   // G01
    g.services = [this](std::vector<plain::ServiceState>& out) { servicesFor(out); };   // E2-FBK1
    g.limitChat = [this](const std::string& chat) { return limitChatOf(chat); };
    return g;   // no inbound screen (the instance has no classifier) and no per-provider limit
  }

  // ---- lane E2-Z2 (G01): fail-over, the stand-in and the park's re-check ---------------------------
  plain::SlotSettings slotSettings() const {
    plain::SlotSettings s;
    s.key = [this](const std::string& p) { return keyOf(p); };
    s.routerHost = o_.routerHost;
    s.zaiHost = o_.zaiHost;
    return s;
  }
  // The heads a failed round (or a held head) may move to: the shipped rules over the instance's priority (the
  // device's fallbacksFor). Hosted engine 1 has no mid-turn switch and always fails over between attempts, so
  // this is always on. Each provider keyed and not held, on its own head model.
  void fallbacksFor(const plain::FailoverAsk& ask, std::vector<plain::HeadSlot>& out) const {
    if (!o_.priority) return;
    plain::FallbackPlan plan;
    plan.priority = o_.priority();
    plan.open = [this](const std::string& p) {
      const std::string k = keyOf(p);
      std::string held;
      return !k.empty() && !plain::headHeld(p, k, false, uint32_t(vclock::steadyMs()), held);
    };
    plan.model = [this](const std::string& p) { return o_.modelFor ? o_.modelFor(p) : std::string(); };
    plain::fallbackSlots(slotSettings(), plan, ask, out);
  }
  // Lane E2-FBK1: the instance's services with a key, in its order, and what closes each now (the device's servicesFor).
  void servicesFor(std::vector<plain::ServiceState>& out) const {
    if (!o_.priority) return;
    for (const std::string& p : o_.priority()) {
      const std::string k = keyOf(p);
      if (!k.empty()) out.push_back(plain::serviceStateOf(p, k, false, uint32_t(vclock::steadyMs())));
    }
  }
  // A fall-back for a held head (`cls`, engine 1's class for the cause) is open, priced and sized.
  bool standInOpen(nimbus::orch::ErrorClass cls) const {
    plain::FailoverAsk ask;
    ask.provider = head_.slot.provider;
    ask.model = head_.slot.model;
    ask.held = true;
    ask.heldClass = cls;
    std::vector<plain::HeadSlot> slots;
    fallbacksFor(ask, slots);
    for (const plain::HeadSlot& h : slots) {
      nimbus::orch::tx::HeadBudget b;
      plain::HeadRates r;
      if (nimbus::orch::tx::budgetFor(nimbus::orch::tx::HeadKey{h.provider, h.model, h.endpoint.routed}, o_.profile, b).ok() &&
          plain::slotRatesFor(h.provider, h.model, r))
        return true;
    }
    return false;
  }
  bool standInNow() const {
    nimbus::orch::ParkEntry e;
    const bool parked = plain::parkEntryOf(head_.slot.provider, uint32_t(vclock::steadyMs()), e) &&
                        e.kind != nimbus::orch::ParkKind::None;
    return standInOpen(plain::heldClassOf(parked ? e.kind : nimbus::orch::ParkKind::None, !parked || e.paused != 0));
  }
  // One small request to a parked provider (engine 1's askParkedHost): its head model on its slot, its spend
  // counted as a turn's.
  plain::RecheckAnswer recheckSend(const std::string& p) {
    plain::RecheckAnswer a;
    const std::string model = p == head_.slot.provider ? head_.slot.model : o_.modelFor ? o_.modelFor(p) : std::string();
    plain::HeadSlot slot;
    if (model.empty() || !plain::headSlotFor(slotSettings(), p, model, slot).ok()) return a;
    plain::ExchangeResult ex;
    const plain::Status st = plain::recheckAsk(platform_, gate_, plain::rungOf(slot), ex);
    a.sent = ex.requests > 0;
    a.answered = st.ok() && ex.err == plain::ExchangeErr::None;
    a.refused = ex.parkHost;
    a.status = ex.httpStatus;
    a.body = ex.parkBody;
    a.billing = ex.billing;
    if (ex.step.usage.responses && o_.spend) {
      nimbus::orch::TurnSpend spend;
      spend.add(p.c_str(), model.c_str(), plain::ledgerUsage(p, model, ex.step.usage));
      o_.spend(spend, "recheck");
    }
    std::fprintf(stderr, "[nimbusd] engine2: park re-check %s/%s: sent=%d answered=%d refused=%d HTTP %d\n", p.c_str(),
                 model.c_str(), int(a.sent), int(a.answered), int(a.refused), a.status);
    return a;
  }
  // The owner's one line when a provider he was told about answers again: outside quiet hours, on his web chat
  // and his Telegram chat.
  void tellBack(uint32_t nowMs) {
    if (plain::backLines().empty() || plain::inQuiet(quiet(), vclock::epoch(), tzNow())) return;
    std::string p;
    if (!plain::backLines().take(p)) return;
    std::string held;
    if (plain::headHeld(p, keyOf(p), false, nowMs, held)) return;   // held again since: no "back" line
    const std::string line = plain::backLine(p, p == head_.slot.provider ? head_.slot.model : std::string());
    std::fprintf(stderr, "[nimbusd] engine2: %s answers again: the owner is told\n", p.c_str());
    tellOwner(line);
  }
  // A line of the instance's own to the owner: his web chat and his Telegram chat.
  void tellOwner(const std::string& line) {
    if (!o_.deliver) return;
    o_.deliver(o_.chatId, line);
    if (o_.tellTelegram) return o_.tellTelegram(line);   // lane E2-MOV1: waits for a bot that is not reached yet
    const std::string tg = o_.send.ownerChat ? o_.send.ownerChat() : std::string();
    if (!tg.empty() && tg != o_.chatId) o_.deliver(tg, line);
  }
  // Lane E2-SML3: on an instance the web chat and every Admin chat are one conversation, so one person's.
  HostedLoops::SamePersonFn samePersonFn() const {
    return [roleOf = o_.roleOf, owner = o_.chatId](const std::string& a, const std::string& b) {
      const auto of = [&](const std::string& c) { return !roleOf || c == owner || roleOf(c) == nimbus::orch::Role::Admin ? owner : c; };
      return of(a) == of(b);
    };
  }
  // Lane E2-SML3: a text the assistant sent to another conversation leaves a row there, as on the device
  // (plain::sentRowTags): a chat's first conversation takes it in at its next start, and a member's resident one is let go
  // so that its next turn is one (after a /clear the row is for search). The owner's web chat and his Telegram chats are
  // one conversation, which holds the call.
  void sentRow(const std::string& chat, const std::string& text) {
    if (!o_.captureRow || samePersonFn()(chat, curChat_)) return;
    (void)o_.captureRow(chat, "assistant", text, plain::sentRowTags(/*samePerson=*/false));
    if (member_ && member_->config().chatId == chat && member_->reload()) member_.reset();
  }
  // A person's message the park holds: no request, engine 1's line (or nothing in that episode), and its row
  // in engine 1's day stream untagged, so the next import brings it into the conversation.
  PlainTurn heldByPark(const std::string& chat, const std::string& text, const plain::MessageGate& gate) {
    std::fprintf(stderr, "[nimbusd] engine2: %s holds the head (%s): no request\n", head_.slot.provider.c_str(), gate.why);
    if (o_.captureRow) (void)o_.captureRow(chat, "user", text, plain::ownerRowTags(std::string(), false));
    if (!gate.line.empty() && o_.deliver) o_.deliver(chat, gate.line);
    PlainTurn t;
    t.stated = "plain-rig:held";
    return t;
  }
  // Lane E2-Z2 (G01): the stand-in closed before the turn started (nothing stored or sent): the park's own answer,
  // as the device's heldAfterAll (the message's row is in the day stream already).
  PlainTurn heldAfterAll(const std::string& chat, const std::string& text) {
    dropPhotos();
    plain::MessageGateDeps g = gateDeps();
    g.standIn = nullptr;
    const plain::MessageGate gate = plain::gateMessage(g, chat, text, /*personWrote=*/true);
    if (gate.probe) nimbus::orch::providerPark().releaseProbe(head_.slot.provider.c_str());
    std::fprintf(stderr, "[nimbusd] engine2: the fall-back for %s closed before the turn: %s\n", chat.c_str(), gate.why);
    if (!gate.line.empty() && o_.deliver) o_.deliver(chat, gate.line);
    PlainTurn t;
    t.stated = "plain-rig:held";
    return t;
  }
  bool headHeldNow(std::string& why) const {
    return plain::headHeld(head_.slot.provider, keyOf(head_.slot.provider), false, uint32_t(vclock::steadyMs()), why);
  }
  // Who may call what: the released engine's table (nimbus::orch action rules, as NimbusdRig installs it on
  // engine 1's registry), with engine 2's own names read as engine 1's through the device's shared mapping
  // (toolActionKey, lane E2-Z7 G08: schedule by its operation and kind, the agent tools as session.*, note as
  // memory.write, speak as reply.speak, skill_* as skill.*). send keeps the hosted reading: reply.telegram or
  // files.send by its kind (another chat: their other_chat rows). A person's own message is attended; a message
  // resumed after a restart is his own too (bootAttended); anything else (a routine, a report) is not.
  static std::string actionKey(const std::string& name, ArduinoJson::JsonObjectConst a, const std::string& turnChat,
                               const nimbus::orch::ActionCaller& c) {
    if (name == "send") {
      const std::string kind = a["kind"] | "", chat = a["chat"] | "";
      const std::string base = kind == "file" || kind == "photo" ? "files.send" : "reply.telegram";
      return !chat.empty() && chat != turnChat ? base + ".other_chat" : base;
    }
    return nimbus::orch::toolActionKey(name, a, c);
  }
  void installAccess() {
    reg_.setAccessResolver([this](const std::string& name, ArduinoJson::JsonObjectConst args,
                                  const nimbus::orch::Principal& who) {
      const nimbus::orch::ActionCaller c = nimbus::orch::actionCaller(who, !attended_);
      std::string why = nimbus::orch::placed(nimbus::orch::actionRefusal(actionKey(name, args, curChat_, c), c).c_str());
      if (why.empty() && inChatFire_) why = nimbus::orch::unattendedRefusal(fireFacts_, name, args);   // E2-Z9 (G07)
      return why.empty() ? nimbus::orch::ToolRegistry::Verdict::allow() : nimbus::orch::ToolRegistry::Verdict::deny(why);
    });
    // Lane E2-CCH2: what a chat's requests offer follows the caller alone (ToolRegistry::offeredTo), by the same keys.
    reg_.setListingRule([](const std::string& name, const nimbus::orch::Principal& who) {
      const nimbus::orch::ActionCaller c = nimbus::orch::actionCaller(who, false);
      return nimbus::orch::actionAllowed(actionKey(name, ArduinoJson::JsonObjectConst(), std::string(), c), c);
    });
  }
  Engine2Head headNow() const {
    return engine2Head(o_.head ? o_.head() : std::string(), o_.model ? o_.model() : std::string(), o_.routerHost,
                       o_.zaiHost);
  }
  // The summarizer and routine model: the sub-agent pick on the head's slot (a router pick runs on its own
  // upstream's wire: the binding's slotDialect), else the head's model.
  std::string summarizerOn(const Engine2Head& h) const {
    const std::string pick = o_.summarizerModel ? o_.summarizerModel() : std::string();
    return pick.empty() ? h.slot.model : pick;
  }
  // Lane E2-Z7 (G85): the head's rung, then each keyed provider of the owner's sub-agent order, at most 3 rungs.
  // A routed head keeps its router rung and adds only a provider the owner named that has its own key (engine 1's
  // privacy rule, engine_fold.cpp foldRungs). Empty when only the head would run, so the binding's own rung stays.
  std::vector<plain::SummarizerRung> summarizerLadder() const {
    std::vector<std::string> order{head_.slot.provider};
    if (o_.summarizerOrder)
      for (const std::string& p : o_.summarizerOrder())
        if (std::find(order.begin(), order.end(), p) == order.end() && !keyOf(p).empty()) order.push_back(p);
    std::vector<plain::SummarizerRung> rungs;
    if (order.size() < 2) return rungs;
    for (const std::string& p : order) {
      const std::string model = p == head_.slot.provider ? summarizerOn(head_) : o_.subModelFor ? o_.subModelFor(p) : std::string();
      plain::HeadSlot slot;
      if (rungs.size() < 3 && !model.empty() && plain::headSlotFor(slotSettings(), p, model, slot).ok())
        rungs.push_back(plain::rungOf(slot));
    }
    return rungs.size() < 2 ? std::vector<plain::SummarizerRung>() : rungs;
  }
  uint16_t dayStart() const { return o_.dayStartMin ? o_.dayStartMin() : plain::kDayStartDefaultMin; }
  std::string skillsDir() const { return o_.dataDir + "/mem/skills"; }   // engine 1's HostedSkills store

  // The transcript key of a conversation: the base key, or "<key>_c<n>" after /clear. False when the
  // number could not be read (never taken as generation 0).
  bool conversationKey(const std::string& base, std::string& key) {
    uint32_t g = 0;
    if (plain::readGeneration(txFiles_, base, g) == plain::GenRead::Unknown) return false;
    key = g ? base + "_c" + std::to_string(g) : base;
    return true;
  }

  // Lane E2-SUB1: the stored photo f.name ("p<ref>"), when a message of the chat's conversation carries it.
 public:
  bool chatPhoto(const std::string& chat, plain::HelperFile& f) {
    std::string key;
    if (o_.photoDir.empty()) return false;
    if (!conversationKey(roleOf(chat) == nimbus::orch::Role::Admin ? o_.chatKey : chat, key))   // which conversation is not known
      return f.unlooked = plain::texts::tool_results::kHelperSearchCut, false;
    f.path = nimbus::orch::blobPath(o_.photoDir, f.name.substr(1), "bin");
    return plain::photoInChat(txFiles_, key, f, [] { return uint32_t(vclock::steadyMs()); }) && hostedFileSize(f);
  }

 private:
  nimbus::orch::Role roleOf(const std::string& chat) const {
    return o_.roleOf ? o_.roleOf(chat) : nimbus::orch::Role::Admin;
  }

  plain::ChatBindingConfig chatConfig(const std::string& key, const std::string& chat, nimbus::orch::Role role) const {
    plain::ChatBindingConfig c;
    c.chatKey = key;
    c.chatId = chat;
    plain::useSlot(head_.slot, c);   // a routed head's budget, price, spend and park key is the router's
    c.summarizerModel = summarizerOn(head_);
    c.summarizers = summarizerLadder();   // G85: empty (one rung, the head's) when no other provider is keyed
    c.role = role;
    c.timeZone = timeZoneNow();
    c.version = NIMBUS_FW_VERSION_ENGINE2;
    c.dayStartMin = dayStart();
    c.profile = profileNow();
    return c;
  }
  // Lane E2-Z9 (G58, G59): the zone name and the owner's history profile now.
  std::string timeZoneNow() const { return o_.timeZoneNow ? o_.timeZoneNow() : o_.timeZone; }
  nimbus::orch::tx::Profile profileNow() const { return o_.profileNow ? o_.profileNow() : o_.profile; }
  // A binding booted before the owner changed the zone, the day start or the history profile: the next turn boots
  // it again over its stored transcript, so the change applies there (the device's residentFor keep rule).
  bool settingsStale(const plain::ChatBindingConfig& c, bool spoke) const {
    return c.timeZone != timeZoneNow() || c.dayStartMin != dayStart() || c.profile != profileNow() || spoke != speaks();
  }

  // Lane E2-P-HOST2: a member's binding (the device's chatFor): the resident one when it serves this chat, role,
  // model and conversation, else booted over that chat's own transcript. A binding whose turns are held only in
  // RAM is never dropped with them (ruling 81): another chat is refused with the true cause meanwhile. Null, with
  // `line` the person's line, when no turn can run for the chat.
  plain::ChatBinding* memberFor(const std::string& chat, nimbus::orch::Role role, std::string& line) {
    if (!(headNow() == head_) && !heldOnOldHead()) {   // a head change: the owner's chat boots on the new head first
      const std::string why = start();
      if (!why.empty()) {
        std::fprintf(stderr, "[nimbusd] engine2: %s\n", why.c_str());
        line = headNow().ok() ? kNoStartLine : kNoHeadLine;
        return nullptr;
      }
    }
    std::string key;
    const bool keyRead = conversationKey(chat, key);
    bool keep = false;
    plain::ChatBinding* resident = residentMember(chat, role, keyRead ? key : std::string(), line, keep);
    if (keep) return resident;
    line = kNoStartLine;
    if (!keyRead || !nimbus::orch::tx::chatKeyOk(key)) {
      std::fprintf(stderr, "[nimbusd] engine2: chat %s has no readable transcript key\n", chat.c_str());
      return nullptr;
    }
    memberSpeaks_ = speaks();
    std::unique_ptr<plain::ChatBinding> b(new plain::ChatBinding(chatConfig(key, chat, role), bindingDeps(chat, false)));
    const plain::Status st = bootAttended(*b);
    if (b->migrationRan()) logImport(*b);
    if (!st.ok()) {
      std::fprintf(stderr, "[nimbusd] engine2: chat %s did not start: %s@%s\n", chat.c_str(),
                   nimbus::orch::tx::errSlug(st.err), st.where ? st.where : "");
      return nullptr;
    }
    member_ = std::move(b);
    return member_.get();
  }

  // The resident member binding when it serves this chat (`keep`); a binding whose turns are held only in RAM
  // keeps its chat and refuses another (null, `line` the true cause, keep true); else it is let go.
  plain::ChatBinding* residentMember(const std::string& chat, nimbus::orch::Role role, const std::string& key,
                                     std::string& line, bool& keep) {
    keep = false;
    if (!member_) return nullptr;
    const plain::ChatBindingConfig& c = member_->config();
    const bool same = c.chatId == chat && c.role == role;
    keep = same && c.provider == head_.slot.provider && c.model == head_.slot.model && (key.empty() || c.chatKey == key) &&
           !settingsStale(c, memberSpeaks_);   // lane E2-Z9 (G58, G59)
    if (keep) return member_.get();
    if (!member_->reload()) {
      keep = true;
      if (same) return member_.get();
      line = hostedOwnerLine(member_->elsewhereKind());
      return nullptr;
    }
    member_.reset();   // another chat, role or model: the arena goes back before the next one
    return nullptr;
  }

  // A fire that waits before anything runs: the engine not started, or a routine while paid calls are paused (a
  // reminder still goes). True with `o` set.
  bool fireWaits(const nimbus::orch::LoopFireRequest& req, nimbus::orch::FireOutcome& o) {
    if (!o_.loops || !running()) {
      o.deferred = true;   // not started: tried again, not counted
      o.retryAfterSec = 60;
      return true;
    }
    if (!paused() || !o_.loops->firesAsRoutine(req.id)) return false;
    o.deferred = true;
    o.error = nimbus::orch::kSpendFrozenError;
    return true;
  }
  // Where a fire runs and delivers: a member's entry on that member's binding and chat; the owner's on his binding,
  // in his web chat, or (lane E2-Z26, review item 11) in another approved Admin chat he aimed it at, as reportTurn
  // answers an Admin chat. False: the member's chat cannot run now.
  struct FireRoute {
    plain::ChatBinding* target = nullptr;
    std::string chat;
    bool otherAdmin = false;
  };
  bool fireRoute(const nimbus::orch::LoopFireRequest& req, FireRoute& r) {
    const nimbus::orch::Role role = roleOf(req.chatId);
    const bool other = !req.chatId.empty() && req.chatId != o_.chatId;
    r.target = binding_.get();
    r.chat = o_.chatId;
    if (other && role == nimbus::orch::Role::Admin) {
      r.otherAdmin = TelegramAccess::isChatId(req.chatId);
      if (r.otherAdmin) r.chat = req.chatId;
      return true;
    }
    if (!other) return true;
    std::string line;
    r.target = role == nimbus::orch::Role::Unknown ? nullptr : memberFor(req.chatId, role, line);
    r.chat = req.chatId;
    return r.target != nullptr;
  }
  nimbus::orch::schedule::FireBinding fireBinding(const FireRoute& route, bool standIn) {
    plain::ChatBinding* target = route.target;
    nimbus::orch::schedule::FireBinding b;
    b.owner = target->ownerSink();
    if (route.otherAdmin) b.owner.chatId = route.chat;
    b.tzMinutes = tzNow();
    b.dayStartMin = dayStart();
    b.files = &routineFiles_;
    b.grants = o_.loops->routineGrants();
    b.run = [this, target, standIn](const plain::RoutineFire& f, bool tainted, plain::FireReport& out) {
      return runFiredRoutine(*target, f, tainted, standIn, out);
    };
    // Lane E2-Z9 (E2-Z5 G07, G50): a wake-up, and an owner's reminder, is a turn in its chat.
    const std::string fireChat = route.chat;
    b.inChat = [this, target, fireChat, standIn](const nimbus::orch::schedule::ChatFire& f) {
      return chatFireTurn(*target, fireChat, f, standIn);
    };
    return b;
  }
  plain::Status runFiredRoutine(plain::ChatBinding& target, const plain::RoutineFire& f, bool tainted, bool standIn,
                                plain::FireReport& out) {
    routineSpawnOrigin(f.grants);   // lane E2-Z7 (G48)
    fireFacts_ = plain::routineFacts(f, tainted);   // E2-HAB1: what a PDF read in it may cost (pdfClosed)
    fileTools_.docs().newTurn();
    if (servers_) servers_->syncAll(reg_, /*alone=*/true);   // as runTurn: after the move a routine may come before his first message
    plain::RoutineDeps r = target.routineDeps(target.config().summarizerModel);
    if (standIn) target.standInRoutine(r);   // G01: the held head's routine starts on its fall-back
    r.head.tainted = tainted;
    r.tzMinutes = tzNow();
    r.held = &held_;
    const std::string chat = curChat_.empty() ? r.owner.chatId : curChat_;   // E2-HST1: the Admin chat it was aimed at (fire)
    r.noteChat = &chat;
    r.quiet = quiet();
    // Lane E2-SML3 N8: each answered request counts toward the ceiling at once, and the ceiling stops the fire before its
    // next one; the owner reads which routine and why, whosever chat it is. `answered` counts a turn's requests alone.
    if (o_.pendingSpend)
      r.pendingSpend = [this](const std::string& p, const std::string& m, const nimbus::orch::TokenUsage& u) {
        nimbus::orch::TurnSpend s;
        s.add(p.c_str(), m.c_str(), plain::ledgerUsage(p, m, u));
        o_.pendingSpend(s);
      };
    r.paidHeld = [this](const std::string&) { return paused() ? std::string(kPausedLine) : std::string(); };
    const plain::Status st = plain::runRoutine(r, f, out);
    fireFacts_ = nimbus::orch::UnattendedFacts{};
    routineSpawnOrigin(false, /*clear=*/true);
    sayRefused(f, out);
    if (!out.ownerLine.empty()) {
      tellOwner(out.ownerLine);
      if (o_.captureRow) (void)o_.captureRow(o_.chatId, "system", out.ownerLine, "e2");
    }
    if (o_.spend) o_.spend(plain::turnSpendOf(out.outcome, head_.slot.provider, r.head.model), "routine");   // like a turn
    return st;
  }

  // Lane E2-CURA: a routine the account's key or credit stopped says so to its owner: once in most of a day, as a daily one comes
  // up at the same time, and at once after any answer in between.
  void sayRefused(const plain::RoutineFire& f, plain::FireReport& out) {
    if (out.outcome.rounds) refusedSaid_ = 0;
    std::string line = plain::refusedRunLine(f, out);
    const uint64_t now = vclock::epoch();
    if (line.empty() || !out.ownerLine.empty() || (refusedSaid_ && now < refusedSaid_ + kRefusedAgainS)) return;
    refusedSaid_ = now;
    out.ownerLine = std::move(line);
  }

  // Lane E2-Z7 (G48): a routine's spawns are unattended (no attach, no owner project); with the owner's switch on
  // (`grants`) it may start sub-agents in a run of its own, inside the caps (the device's routineOrigin). `clear`:
  // the fire ended, the origin goes back to none.
  void routineSpawnOrigin(bool grants, bool clear = false) {
    if (!o_.jobs) return;
    if (clear) return o_.jobs->setSpawnOrigin(agent::JobEngine::SpawnOrigin{});
    o_.jobs->setSpawnOrigin(agent::JobEngine::SpawnOrigin{true, false, grants, grants ? o_.jobs->beginRun() : 0u});
  }
  // Lane E2-Z7 (G48, engine 1's engine.cpp setSpawnOrigin): a person's message starts its chat's run and its
  // spawns are attended ones in it; a report turn keeps deliverReports' origin (one wave of the results' run);
  // any other turn (a resumed one) spawns unattended in no run, so runAdmits refuses it.
  void spawnOriginFor(const std::string& chat, plain::Trigger trigger) {
    if (!o_.jobs || trigger == plain::Trigger::AgentResult || inChatFire_) return;   // E2-Z9: a fire set its own
    if (trigger == plain::Trigger::Owner || trigger == plain::Trigger::Console) plain::beginPersonRun(*o_.jobs, chat);
    else o_.jobs->setSpawnOrigin(agent::JobEngine::SpawnOrigin{true, false, false, 0u});
  }

  // A boot may resume a turn a restart cut, and only a person's own message is ever resumed (intents::bootAction): it counts
  // as his, as on the device, so what he ordered in it is done (review F4 of lane E2-CCH2).
  plain::Status bootAttended(plain::ChatBinding& b) {
    const bool was = attended_;
    attended_ = true;
    const plain::Status st = b.boot();
    attended_ = was;
    using nimbus::orch::intents::BootAction;
    const plain::ResumeReport& r = b.lastResume();   // E2-SAY1: whose message is taken up is there (a stored answer may be a routine's)
    if (r.action == BootAction::Resume || r.action == BootAction::Notice)
      there_.wrote(b.config().chatId, vclock::epoch());
    return st;
  }

  // One turn of `b` in `chat` and what follows it: the parts sent, the answer's row in engine 1's day stream,
  // the counters and the log lines.
  PlainTurn runTurn(plain::ChatBinding& b, const std::string& chat, const plain::ChatMessage& msg) {
    const std::string chatBefore = curChat_;   // a fire's (E2-HST1): what it says after its turn goes there too
    curChat_ = chat;
    inTurn_ = true;
    attended_ = msg.trigger == plain::Trigger::Owner;
    if (attended_) there_.wrote(chat, vclock::epoch());   // E2-SAY1
    if (takesCopies()) photoIds_.begin(b.config().chatKey);
    fileTools_.docs().newTurn();
    sent_.clear();
    unsent_.clear();
    pictures_.clear();
    spoke_ = false;
    freshParts();
    spawnOriginFor(chat, msg.trigger);
    if (servers_ && msg.trigger != plain::Trigger::AgentResult) servers_->syncAll(reg_, !attended_);   // E2-SIGN1; a report carries no service
    PlainTurn t;
    t.status = b.turn(msg, t.out);
    inTurn_ = false;
    photoIds_.end();
    attended_ = false;
    const bool stopped = gate_.refused() != gateSeen_ || pausedTold_;
    if (stopped && !pausedTold_) (void)deliverPart(kPausedLine);   // the ceiling stopped it and no part went yet
    freshParts();   // E2-SML3 N9: what goes out after this turn (a reminder, a held note) is not its failure line
    curChat_ = chatBefore;
    t.sent.swap(sent_);
    t.unsent.swap(unsent_);
    settleEnding(t);
    lastTurnEnd_ = vclock::epoch();
    if (stopped) {
      t.stated = "plain-rig:paused";
      std::fprintf(stderr, "[nimbusd] engine2: the monthly ceiling stopped the turn (a request was not sent)\n");
    }
    settlePictures(chat, msg.trigger == plain::Trigger::Owner);
    captureEnding(chat, t, stopped, msg.m);
    if (msg.trigger == plain::Trigger::Owner && !stopped) speakReply(chat, t);
    countTurn(t, msg.parts.size());
    return t;
  }
  // The counters, the Providers badge and the log lines of a turn that is over.
  void countTurn(const PlainTurn& t, size_t photos) {
    const nimbus::orch::tx::TurnEndFacts& e = t.out.end;
    if (o_.stats && t.out.headRequests) {
      const uint32_t in = e.promptTokens + e.cacheReadTokens + e.cacheWriteTokens;
      o_.stats->turns.fetch_add(1);
      o_.stats->lastIn.store(in);
      o_.stats->lastOut.store(e.outputTokens);
      o_.stats->sessIn.fetch_add(in);
      o_.stats->sessOut.fetch_add(e.outputTokens);
    }
    if (t.ending != PlainEnding::Reply)
      std::fprintf(stderr, "[nimbusd] engine2: turn ended %s: %s\n", plainEndingSlug(t.ending),
                   (t.stated == t.out.statusText ? t.out.statusStored : t.stated).c_str());   // no provider words in the log (E2-FIX11)
    if (t.out.parkHost) std::fprintf(stderr, "[nimbusd] engine2: the head's key or credit was refused\n");
    noteBadge(t.out);
    std::fprintf(stderr,
                 "[nimbusd] engine2: turn rounds=%u calls=%u requests=%u in=%u cacheR=%u cacheW=%u cacheW1h=%u out=%u "
                 "uUSD=%u photos=%u\n",
                 unsigned(t.out.rounds), unsigned(t.out.toolCalls), unsigned(t.out.headRequests), unsigned(e.promptTokens),
                 unsigned(e.cacheReadTokens), unsigned(e.cacheWriteTokens), unsigned(e.cacheWrite1hTokens),
                 unsigned(e.outputTokens), unsigned(e.microUsd), unsigned(photos));
  }

  // Lane E2-Z2 (G104): the head's photos have a home for their copies (else they go inline).
  bool takesCopies() const {
    return o_.uploadPhotos && !head_.slot.endpoint.routed &&
           plain::photoHomeOfHead(head_.slot.provider, head_.slot.model, false, head_.slot.dialect) >= 0;
  }
  // Lane E2-Z2 (G106): the Providers badge learns the refusal, or that the head answered (engine 1's onTurnEnd).
  void noteBadge(const plain::TurnOutcome& out) {
    if (out.rounds) refusedSaid_ = 0;
    if (out.parkHost && o_.headRefused) o_.headRefused(head_.slot.provider, out.parkStatus, out.parkBilling, out.parkText);
    else if (out.rounds > 0 && !out.switches && o_.headWorked) o_.headWorked(head_.slot.provider);
  }

  // The turn's ending in engine 1's day stream: the answer and then its status line (a cut, a limit, what the reply's
  // check found), or the line alone; the pause line when the ceiling stopped it. The web page reads the line here: its
  // turn has the reply already when the line comes (lane E2-LAT2, ReplyBuffer::noteTurnEnded).
  // Lane E2-Z18 (G57): first the turn's summary row (the chip and the Turn anatomy button), and the answer row carries
  // "turn:m<row>", the id the button asks /api/trace for, as the device's turnRows writes them.
  void captureEnding(const std::string& chat, const PlainTurn& t, bool stopped, uint64_t row) {
    if (row && o_.captureTurnEnd)
      o_.captureTurnEnd(chat, plain::surface::turnEndRow(t.out, head_.slot.provider, head_.slot.model, t.status.ok()),
                        plain::surface::turnEndTags(row));
    if (!o_.captureRow) return;
    const bool answered = !stopped && t.out.delivered && !t.out.text.empty();
    const std::string shown = pictureRows(chat, answered, row);
    if (stopped) {
      (void)o_.captureRow(chat, "system", pausedLineFor(chat), "e2");
      return;
    }
    if (answered) (void)o_.captureRow(chat, "assistant", t.out.text, turnTags(row) + shown);
    if (!t.out.statusStored.empty()) (void)o_.captureRow(chat, "system", t.out.statusStored, "e2");
  }

  void registerAgents() {   // lane E2-P-HOST2: the device's agent tools over the instance's one JobEngine
    plain::AgentsDeps a;
    a.jobs = o_.jobs;
    a.chat = [this] { return curChat_; };
    a.dispatchNow = [this] { (void)o_.jobs->dispatchQueued(); };
    if (o_.reportsWaitForQuiet) {
      a.reportWait = [this](bool alone) { return plain::reportWaitText(quiet(), vclock::epoch(), tzNow(), alone); };
      o_.jobs->setHoldReports([this] { return reportsQuiet(); },
                              [this](const std::string& chat) { return there_.there(chat, vclock::epoch()); });
    }
    (void)plain::registerAgentTools(reg_, a);
  }

  // ---- pictures (lane E2-HST1, design v6.5.0 B9) ----
  // The web chat draws a picture with the answer, without a word of the head: reply_buffer.h hands it to the chat's next
  // entry, and the rows below name it for the page's history. In a Telegram chat the head sends it by its path; a call
  // from no turn (the tools of the page, MCP) leaves it in the Files list.
  void registerPictures() {
    if (!o_.makePicture) return;
    plain::image_tool::Deps d;
    d.state = stateOf(nimbus::orch::Ability::ImageMake);
    d.make = [this](const HostedImage::Ask& ask, const nimbus::orch::Principal& who) { return makePicture(ask, who); };
    plain::image_tool::registerImageTool(reg_, d);
  }
  // Lane E2-HAB1: pdf_write, run_code, and read_file on a PDF, whose words come out in the same sandbox.
  void registerMaking() {
    const auto sends = [this] { return inTurn_ && curChat_ != o_.chatId && bool(o_.send.media); };
    PdfToolDeps p;
    p.files = o_.files;
    p.roomFor = o_.roomFor;
    p.sends = sends;
    p.code = [this] { return !paused() && o_.codeState && o_.codeState() == nimbus::orch::AbilityState::Ok; };
    registerHostedPdf(reg_, std::move(p));
    if (!o_.runCode || !o_.codeState) return;
    const auto run = [this](const CodeAsk& ask) {
      const std::string signTo = attended_ && telegramTurn() ? curChat_ : std::string();   // as a picture's
      if (!signTo.empty()) o_.turnProgress(signTo, true, std::string());
      return o_.runCode(ask, signTo);
    };
    const auto state = [this] { return paused() ? nimbus::orch::AbilityState::Paused : o_.codeState(); };
    CodeToolDeps c;
    c.files = o_.files;
    c.state = state;
    c.run = run;
    c.roomFor = o_.roomFor;
    c.sends = sends;
    c.shows = [this](const std::string& path) {
      if (!inTurn_ || curChat_ != o_.chatId) return false;
      pictures_.push_back(path);
      replyPictures().add(curChat_, path);
      return true;
    };
    registerRunCode(reg_, std::move(c));
    fileTools_.docs().run = run;
    fileTools_.docs().closed = [this, state] { return pdfClosed(state(), fireFacts_); };
  }
  // Lane E2-HST1: spoken replies are switched on and somebody could speak (a pause of the provider passes).
  bool speaks() const {
    if (!o_.mouth || !o_.abilityState) return false;
    const nimbus::orch::AbilityState s = o_.abilityState(nimbus::orch::Ability::VoiceOut);
    return s == nimbus::orch::AbilityState::Ok || s == nimbus::orch::AbilityState::Paused;
  }
  // A text of the `send` tool: whether Telegram took it (E2-SAY1; a host that cannot tell counts it as taken).
  bool deliverSent(const std::string& chat, const std::string& text) const {
    if (o_.send.deliver) return o_.send.deliver(chat, text);
    if (o_.deliver) o_.deliver(chat, text);
    return bool(o_.deliver);
  }
  // Lane E2-DAY1: the owner wants every reply of this chat spoken too (/voice on). The words went out first, so nothing is
  // lost where nobody speaks or the answer is too long for voice notes. Not when the assistant spoke in this turn.
  void speakReply(const std::string& chat, const PlainTurn& t) {
    if (spoke_ || t.ending != PlainEnding::Reply || t.out.text.empty()) return;
    if (!o_.speaksAll || !o_.speaksAll(chat) || !speaks()) return;
    const HostedVoiceSent s = sendVoice(chat, t.out.text, o_.turnProgress ? chat : std::string());
    if (!s.delivered) std::fprintf(stderr, "[nimbusd] engine2: the reply was not spoken: %s\n", s.why.c_str());
    sayUnspoken(chat, s);
  }
  // Lane E2-CURA: /voice on promised him a voice note with every reply. Where his account stands in the way, he reads it once.
  void sayUnspoken(const std::string& chat, const HostedVoiceSent& s) {
    if (s.delivered) unspokenSaid_ = false;
    if (s.delivered || !s.account || s.why.empty() || unspokenSaid_ || !o_.deliver) return;
    unspokenSaid_ = true;
    o_.deliver(chat, "No voice note with this reply: " + s.why + (std::isalnum((unsigned char)s.why.back()) ? "." : ""));
  }
  // One reply spoken into a Telegram chat, by the `send` tool in a turn.
  HostedVoiceSent sendVoice(const std::string& chat, const std::string& text) {
    spoke_ = true;
    return sendVoice(chat, text, attended_ && telegramTurn() ? curChat_ : std::string());
  }
  HostedVoiceSent sendVoice(const std::string& chat, const std::string& text, const std::string& signTo) {
    if (!signTo.empty()) o_.turnProgress(signTo, true, std::string());
    HostedMouth m = o_.mouth(signTo);
    m.paused = [this] { return paused(); };
    m.upload = [this](const std::string& to, const std::string& mp3) { return o_.send.media(to, "voice", "voice-reply.mp3", mp3, std::string()); };
    m.receipt = [] { return std::to_string((long long)lastMediaId().load()); };
    return m.say(chat, text);
  }
  HostedImage::Made makePicture(const HostedImage::Ask& ask, const nimbus::orch::Principal& who) {
    const std::string signTo = attended_ && telegramTurn() ? curChat_ : std::string();   // the turn stands still until it is made
    if (!signTo.empty()) o_.turnProgress(signTo, true, std::string());
    HostedImage::Made m = o_.makePicture(ask, who, signTo);
    if (!m.ok || !inTurn_) return m;
    if (curChat_ != o_.chatId) {
      if (o_.send.media) m.reach = plain::image_tool::Reach::Send;
      return m;
    }
    // The page draws the pictures of this one folder; another one's is in the Files list, and the assistant reads so.
    if (m.path.compare(0, 7, "images/")) return m;
    m.reach = plain::image_tool::Reach::Here;
    pictures_.push_back(m.path);
    replyPictures().add(curChat_, m.path);
    return m;
  }
  // The turn is over and nothing went out after its pictures: a person's chat still shows them, on their own. A routine
  // that chose to say nothing stays silent; its picture is in the Files list.
  void settlePictures(const std::string& chat, bool person) {
    if (!replyPictures().waiting(chat)) return;
    if (person && o_.deliver && !pictures_.empty()) return o_.deliver(chat, pictures_.back());
    (void)replyPictures().take(chat);
    pictures_.clear();
  }
  // Their rows, for the page's history: the answer's row names the last one (its tag is returned), each other picture
  // has a row of its own.
  std::string pictureRows(const std::string& chat, bool answered, uint64_t row) {
    std::string last;
    for (size_t i = 0; i < pictures_.size(); ++i) {
      const std::string tag = std::string(",") + kPictureTag + pictures_[i];
      if (answered && i + 1 == pictures_.size()) last = tag;
      else (void)o_.captureRow(chat, "assistant", pictures_[i], turnTags(row) + tag);
    }
    pictures_.clear();
    return last;
  }
  static std::string turnTags(uint64_t row) {
    if (!row) return "e2";
    char b[32];
    std::snprintf(b, sizeof b, "e2,turn:m%08x", (unsigned)row);
    return b;
  }
  static uint64_t rowNumber(const std::string& id) {
    return id.size() > 1 && id[0] == 'm' ? std::strtoull(id.c_str() + 1, nullptr, 16) : 0;
  }

  // The binding's parts for `chat`: the owner's conversation (`owner`) or a member's.
  // E2-Z35: hosted: 10 in view, 10 views; the route limits bound the bytes. E2-Z64 (test-only, main.cpp
  // testDeviceCaps): the device binding's photo caps (orchestrator_plain.cpp deviceViewCapacity: in view 4 / 600,000 B;
  // views 10 / 600,000 B on a routed or floor head; on a direct one the larger of that and the arrival turn's
  // 10 / 2,097,152 B less what is in view, within 1,500,000 B: E2-Z68), so the rig runs the real engine loop at the
  // device's capacity with a real head.
  plain::ViewCapacity viewCapacity() const {
    if (o_.deviceCaps)   // the device's (orchestrator_plain.cpp), E2-Z68's wide views included
      return plain::ViewCapacity{4,       600000u, (uint16_t)nimbus::orch::kTurnImageMax, 600000u,
                                 (uint16_t)nimbus::orch::kTurnImageMax, (uint32_t)nimbus::orch::kTurnImageBytes, 1500000u};
    return plain::ViewCapacity{(uint16_t)nimbus::orch::kTurnImageMax, 2500000u, (uint16_t)nimbus::orch::kTurnImageMax, 2500000u};
  }

  bool fillMember(nimbus::orch::tx::MigrateDeps& m, const std::string& chat) {
    if (o_.oldRowsWait) return false;
    memberOld_.reset(new nimbus::orch::tx::EpisodicRowSource(
        m.chatKey, [this, chat](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
          return o_.memberRows(chat, q, info);
        }));
    m.rows = memberOld_.get();
    m.tzMinutes = tzNow();
    return true;
  }

  plain::ChatBindingDeps bindingDeps(const std::string& chat, bool owner) {
    plain::ChatBindingDeps d;
    d.platform = &platform_;
    d.transport = &gate_;   // lane E2-R8b: no request leaves while paid calls are paused
    d.files = &txFiles_;
    d.registry = &reg_;
    // A member's binding sends to that member's chat (E2-P-SUB2: its routine's output arrives outside its turns);
    // the owner's to the chat of the running turn.
    const std::string to = owner ? std::string() : chat;
    d.sendPart = [this, to](const std::string&, const std::string& part) { return deliverPart(part, to); };
    d.resumed = [this, chat, owner](const plain::ResumeReport& r) { onResumed(chat, owner, r); };   // E2-MOV1
    d.ownerLineWords = [](plain::OwnerLine k) { return hostedOwnerLine(k); };   // lane E2-P-HOST2, by kind (E2-COPYA)
    d.key = [this] { return keyOf(head_.slot.provider); };   // lane E2-REP3: the key of the head the chat runs on
    d.parkHead = true;   // lane E2-REP3: the shared park learns what the head answered (the device's E2-FIX14)
    laneZ2Deps(d);   // lane E2-Z2: fail-over, the inline photo form, the rails' held skill save
    d.pinnedNotes = [this](const nimbus::orch::Principal& who) { return notes_.pinnedBlock(who); };
    d.compactCtl = hostedTextIO(o_.dataDir + "/mem/compact_ctl.txt");
    d.log = [](const std::string& line) { std::fprintf(stderr, "[nimbusd] engine2: %s\n", line.c_str()); };
    d.recentFiles = [this](const nimbus::orch::Principal& who) { return fileTools_.recentFilesFor(who); };
    // Lane E2-HST1: said only while they are on. Lane E2-DAY1: in the owner's request by closedHere, which is read each time:
    // his binding is made at the start, often before they are.
    if (!owner && speaks()) d.voiceReplies = [] { return true; };
    d.jobs = o_.jobs;   // lane E2-INT630
    d.photo = [this](const std::string& ref, plain::PhotoBytes& out) { return photoFor(ref, out); };
    // E2-Z35 (ruling 137 item 2a): no device to protect: the album limit, and 2,500,000 stored bytes (3.33 MB of
    // base64, inside the router's 4,194,304 B real-byte limit with the text beside it).
    d.viewCapacity = viewCapacity();
    d.skills = [this](const nimbus::orch::Principal&) { return plain::chatSkillsOf(skillFiles()); };
    d.usage = [this](const plain::TurnOutcome& out) {
      if (o_.spend) o_.spend(plain::turnSpendOf(out, head_.slot.provider, head_.slot.model), "turn");
    };
    d.compactUsage = [this](const std::string& provider, const std::string& model, const nimbus::orch::TokenUsage& u) {
      if (!o_.spend) return;
      nimbus::orch::TurnSpend s;
      s.add(provider.c_str(), model.c_str(), u);   // the binding gives it in the ledger's counts (E2-R8a)
      o_.spend(s, "compact");
    };
    // The progress line and the typing keep-alive go to the running turn's Telegram chat only.
    d.progress.send = [this](const std::string&, const std::string& text, int64_t& msgId) {
      msgId = 0;   // a new line each time: no edit on this path
      if (!telegramTurn()) return false;
      o_.turnProgress(curChat_, false, text);
      return true;
    };
    d.onProgress = [this](const plain::ProgressEvent& e) { typing(e); };
    if (owner && o_.oldRows) d.oldEngine = [this](nimbus::orch::tx::MigrateDeps& m) { return fillOld(m); };
    if (!owner && o_.memberRows)   // lane E2-P-HOST2: the member's own earlier rows, never another chat's
      d.oldEngine = [this, chat](nimbus::orch::tx::MigrateDeps& m) { return fillMember(m, chat); };

    d.deviceName = o_.deviceName;
    // The notes' origin and the schedule's call context on every call; search and view read the turn's
    // own conversation. Lane E2-P-HOST2: a call that read outside content (web_search; a read of inbox/ or
    // agents/, or of another person's file: the device's rule), by its name or through more, taints the turn.
    plain::ToolDispatchFn inner = o_.loops ? o_.loops->scheduleDispatch(notes_.dispatch(), [this] { return fireHops(); }, [this] { return curChat_; }) : notes_.dispatch();
    d.turnTool = [this, inner](const plain::ToolCall& c, const plain::TurnCtx& t, plain::ToolOutput& out) {
      if (turnAnswer(c, t, out)) return true;   // lane E2-C2: the connector tools, then search and view
      out = inner(c, t);
      const nimbus::orch::Principal who =
          t.who ? *t.who : nimbus::orch::principalForRole(o_.chatId, nimbus::orch::Role::Admin);
      out.outside = hostedReadsOutside(*o_.files, reg_, c.name, c.argsJson, who);
      return true;
    };
    d.connectors = o_.connectors;   // lane E2-REP3: the instance's connectors ride a direct head
    d.bearer = o_.bearer;
    if (servers_) d.toolServersWaiting = [this] { return servers_->waiting(); };
    static std::string outPath;   // lane E2-CON1: one instance a process, one watch
    outPath = o_.dataDir + "/mem/connectors_out.bin";
    plain::connectorWatch.load = [] { return hostedTextIO(outPath).load(); };
    plain::connectorWatch.save = [](const std::string& b) { return hostedTextIO(outPath).save(b); };
    d.moreSetup = [this](const plain::TurnCtx&, plain::TurnSetup& s) { s.bodyCapLimit = o_.bodyCapLimit; };
    laneZ9Deps(d, owner);
    return d;
  }

  // Lane E2-C2: connector_tools and connector_call, then search and view, answered through the turn (false for
  // any other tool).
  bool turnAnswer(const plain::ToolCall& c, const plain::TurnCtx& t, plain::ToolOutput& out) {
    if (o_.connectorToolDeps) {
      plain::ConnectorTools tools(o_.connectorToolDeps());
      if (tools.answer(c, t, out)) return true;
    }
    return history_.answer(c, t, out);
  }
  void startToolServers() {   // lane E2-SIGN1
    if (!o_.toolServers.connectors) return;
    ToolServers::Deps t = o_.toolServers;
    t.attended = [this] { return inTurn_ && attended_; };   // never for an outside MCP client (mcpCall), nor by itself
    servers_.reset(new ToolServers(std::move(t)));
  }
  // Lane E2-C2: connector_tools and connector_call on the instance's registry, as the device's
  // (src/agent/connector_tools_dev.cpp): owner only for the listing, answered through the turn.
  void registerConnectorTools() {
    const auto* lister = plain::toolDecl(plain::kConnectorToolsName);
    const auto* caller = plain::toolDecl(plain::kConnectorCallName);
    if (!lister || !caller || !o_.connectorToolDeps) return;
    reg_.add("connector_tools", lister->description, plain::connectorRegistryHandler(), plain::declSchema(*lister, false));
    reg_.add("connector_call", caller->description, plain::connectorRegistryHandler(), plain::declSchema(*caller, false));
    reg_.setAdminOnly(plain::kConnectorToolsName);
    reg_.setAdminOnly(plain::kConnectorCallName);
  }

  // Lane E2-Z9: the hosted halves of lane E2-Z6's binding deps. The directive, the open questions and the
  // engine-2 settings are the owner's (the binding reads the band on the owner's person turns only); the truth
  // check's probe and state are the instance's; a member's principal is the Members page's; the router ladder
  // keeps one last good selector across the bindings and moves the owner's router pick.
  void laneZ9Deps(plain::ChatBindingDeps& d, bool owner) {
    d.directive = o_.directive;   // G05
    d.connectorsToAdd = o_.connectorsToAdd;   // E2-Z32
    d.notHere = o_.closedHere;                // E2-HAB1
    d.connectorFacts = o_.connectorFacts;     // E2-C2: the binding reads it in the owner's chats only
    d.connectorShare = o_.connectorShare;
    if (owner) {   // G04: the owner's list, never a member's
      d.openQuestions = o_.openQuestions;
      d.observeOpenQ = o_.observeOpenQ;
    }
    d.e2Settings = o_.e2Settings;   // G12
    d.monthCeilingMicro = o_.monthCeilingMicro;   // E2-Z38: the turn's spend cap follows the ceiling
    // G35 (lane E2-Z16): the probe wire is named by the provider slug, as on the device; a routed head sends none
    // (the router offers no probe route). Empty (receipt-only) with no key for that provider.
    d.truthProbe = truth_.probeFor(head_.slot.endpoint.routed ? std::string() : head_.slot.provider);
    d.truthState = &truth_.mutableState();
    d.truthSave = [this](const nimbus::orch::truth::State&) { truth_.persist(); };
    d.principalFor = o_.principalFor;   // G60
    d.routerDefault = o_.routerDefault;   // G30
    d.routerLastGood = &routerLastGood_;
    d.routerPickMoved = o_.routerPickMoved;
  }

  // Lane E2-Z2: the binding's parts this lane adds. G01: the heads a failed round moves to. G104: the photo with no
  // file id, for a fall-back head. G03: the rails keep a tainted turn's note on the pending shelf and its
  // skill_save waiting in the store itself (skillSaveHeld).
  void laneZ2Deps(plain::ChatBindingDeps& d) {
    if (o_.priority)
      d.fallbacks = [this](const plain::FailoverAsk& ask, std::vector<plain::HeadSlot>& out) { fallbacksFor(ask, out); };
    d.services = [this](std::vector<plain::ServiceState>& out) { servicesFor(out); };   // E2-FBK1
    d.photoInline = [this](const std::string& ref, plain::PhotoBytes& out) { return photoInlineFor(ref, out); };
    d.samePerson = samePersonFn();   // E2-HST1
    d.limitChat = [this](const std::string& chat) { return limitChatOf(chat); };   // lane E2-FIX650
    d.railPending = [this, kept = notes_.railPending([this](const plain::TurnCtx& t, const plain::ToolCall& c) { return railSkill(t, c); })](
                        const plain::TurnCtx& t, const plain::ToolCall& c) {
      if (asks_.waits) asks_.waits();
      return asks_.keep && c.name != "note" && c.name != "skill_save" ? asks_.keep(t, c) : kept(t, c);
    };
    d.droppedLately = [this] { return asks_.droppedLately && asks_.droppedLately(); };   // lane E2-ASK2
    d.appTool = [this](const std::string& tool) {   // lane E2-SIGN1
      plain::AppTool out = asks_.app ? asks_.app(tool) : plain::AppTool{};
      if (servers_ && reg_.resolveName(tool).empty()) out.away = servers_->reach(reg_, tool);   // its list may not be read yet
      return out;
    };
    d.listsMarked = [this] { return asks_.listsMarked && asks_.listsMarked(); };
    d.vouched = HostedApps::vouched;
  }
  // The assistant's routines that wait for the owner.
  std::vector<std::string> routinesWaiting() const {
    std::vector<std::string> out;
    if (o_.loops)
      o_.loops->eachRoutine([&out](const nimbus::orch::LoopRecord& l) {
        if (l.createdBy == nimbus::orch::CreatedBy::Agent && !l.approved) out.push_back(l.id);
      });
    return out;
  }
  // His yes to a kept `schedule` call was the yes to the routine itself: no second question.
  void approveNew(const std::vector<std::string>& waited, const std::string& argsJson) {
    JsonDocument args;
    (void)deserializeJson(args, argsJson);
    for (const std::string& id : routinesWaiting())
      if (std::find(waited.begin(), waited.end(), id) == waited.end() || id == (args["id"] | "")) (void)o_.loops->approve(id);
  }
  plain::Status railSkill(const plain::TurnCtx& t, const plain::ToolCall& c) {
    namespace tx = nimbus::orch::tx;
    nimbus::orch::ToolResult r;
    plain::SkillToolDeps held = skillDeps_;   // the rails call outside the notes' scope: the turn's own origin
    const bool unattended = t.trigger != plain::Trigger::Owner && t.trigger != plain::Trigger::Console;
    held.unattended = [unattended] { return unattended; };
    if (!o_.skills || !t.who || !plain::skillSaveHeld(held, c.name, c.argsJson, *t.who, r))
      return plain::Status::fail(tx::Err::InvalidArgument, "nimbusd::Engine2Host::railPending");
    if (r.success) return plain::Status::success();
    std::fprintf(stderr, "[nimbusd] engine2: a held skill_save was not kept: %s\n", r.error.c_str());
    return plain::Status::fail(tx::Err::InvalidArgument, "nimbusd::Engine2Host::skill");
  }

  // No request was refused yet and the pause line has not gone: before a turn or anything else that delivers, and after it.
  void freshParts() {
    gateSeen_ = gate_.refused();
    pausedTold_ = plain::connectorWatch.hold = false;
  }
  // One part of the running turn to the chat it came from (a boot's resume or a fire: the owner chat).
  bool deliverPart(const std::string& raw, const std::string& to = std::string()) {
    // Lane E2-R8b: the ceiling stopped the turn: the pause line in place of the failure line, and nothing after it.
    if (pausedTold_) return true;
    std::string text = raw;
    const std::string dest = !to.empty() ? to : curChat_.empty() ? o_.chatId : curChat_;
    if (gate_.refused() != gateSeen_) {
      gateSeen_ = gate_.refused();
      pausedTold_ = true;
      text = pausedLineFor(dest);
    }
    const std::string& part = text;   // the binding's owner lines come in the instance's words (ownerLineWords)
    if (!o_.deliver) {
      unsent_.push_back(part);
      return false;
    }
    o_.deliver(dest, part);
    sent_.push_back(part);
    return true;
  }
  uint8_t fireHops() const { return inChatFire_ ? fireFacts_.hops : (uint8_t)0; }   // E2-Z16: the wake-up turn's hop
  // Lane E2-HST1: an ability's state as a tool's gate asks for it (null without a table: the tool's own rule).
  std::function<nimbus::orch::AbilityState()> stateOf(nimbus::orch::Ability a) const {
    if (!o_.abilityState) return nullptr;
    return [this, a] { return o_.abilityState(a); };
  }
  bool telegramTurn() const { return o_.turnProgress && !curChat_.empty() && curChat_ != o_.chatId; }
  // The typing keep-alive, on a turn a person started only (E2-PAR1: never a wake-up's, reminder's or report's).
  void typing(const plain::ProgressEvent& e) {
    if (e.person && telegramTurn()) o_.turnProgress(curChat_, true, std::string());
  }

  // The skill store's files: <data>/mem/skills/<id>/SKILL.md (chatSkillsOf keeps the approved ones).
  std::vector<plain::SkillFile> skillFiles() const {
    std::vector<plain::SkillFile> out;
    DIR* d = opendir(skillsDir().c_str());
    if (!d) return out;
    while (struct dirent* e = readdir(d)) {
      plain::SkillFile f;
      f.id = e->d_name;
      if (!plain::chatSkillIdOk(f.id)) continue;
      if (fsutil::readFile(skillsDir() + "/" + f.id + "/SKILL.md", f.md)) out.push_back(std::move(f));
    }
    closedir(d);
    return out;
  }
  void dropPhotos() {
    photoSet_.reset();   // its release hook settles the photo rows and frees the bytes
    carried_.clear();
  }
  // The photo hook: on a head whose copies have a home in the form TurnPhotoIds gives the photo for this turn (its bytes, or
  // its copy's id with the bytes beside it, for a route that takes no id), else its bytes. As the device's photoFor.
  plain::Status photoFor(const std::string& ref, plain::PhotoBytes& out) {
    const bool inlineOk = out.inlineOk;
    const plain::Status st = photoInlineFor(ref, out);
    if (!st.ok() || !photoIds_.on()) return st;
    agent::providers::TurnPhotoIds::Ask a;
    a.ref = ref;
    a.inlineOk = inlineOk;
    using Form = agent::providers::TurnPhotoIds::Form;
    const Form form = photoIds_.form(a, photoIo(), uint32_t(vclock::steadyMs()));
    out.inlineOk = form == Form::Inline;
    out.fileId = form == Form::Id ? a.id : std::string();
    return form == Form::None ? plain::Status::fail(nimbus::orch::tx::Err::Busy, "nimbusd::Engine2Host::photoFor") : st;
  }
  agent::providers::PhotoIo photoIo() {
    agent::providers::PhotoIo io;
    io.ctx = this;
    io.read = [](void* self, const std::string& ref, agent::providers::CardCopy& copy) {
      plain::PhotoBytes px;
      if (!static_cast<Engine2Host*>(self)->photoInlineFor(ref, px).ok()) return false;
      copy.bytes = px.bytes, copy.len = px.len;
      copy.mime = nimbus::orch::sniffImageMime(px.bytes, px.len);   // a static literal
      return true;
    };
    io.upload = [](void* self, nimbus::orch::TurnImages& one, int& status) {
      return static_cast<Engine2Host*>(self)->o_.uploadPhotos(one, status);
    };
    return io;
  }
  // E2-PHO3: one copy of a photo of a chat's last turn, after its reply. True when one was made.
  bool copyPhoto() {
    if (!takesCopies()) return false;
    const bool otherHead = !(headNow() == head_);
    for (plain::ChatBinding* b : {binding_.get(), member_.get()}) {
      plain::PlainEngine* e = b ? b->engine() : nullptr;
      if (!e || !e->photoCopyDue()) continue;
      // Another head since that turn, or a member who lost his access: no more copies for it.
      if (otherHead || (b == member_.get() && roleOf(b->config().chatId) == nimbus::orch::Role::Unknown)) {
        e->dropWantedCopies();
        continue;
      }
      const bool made = e->photoCopyStep(photoIo());
      carried_.clear();
      return made;
    }
    return false;
  }
  // Kept uploads near their expiry are queued for deletion; one queued deletion a pass. True when it worked.
  // Lane E2-Z7 (review of wave 1): after a failed delete that provider waits (UploadDeleteBackoff, E2-PHO2: each its own)
  // and the idle step goes on to the compaction meanwhile; true only when a delete was settled.
  bool tendUploads() {
    const uint32_t now = uint32_t(vclock::steadyMs());
    if (agent::providers::keptUploadsDue(now)) return agent::providers::tendKeptUploads(now) > 0;
    return o_.deleteUploads && agent::providers::uploadDeleteDue(now) && o_.deleteUploads(now);
  }
  // The photo's bytes only: this message's photos, else an earlier one in view, read back from the volume (a
  // fall-back head's form: nothing uploaded to the head's provider).
  plain::Status photoInlineFor(const std::string& ref, plain::PhotoBytes& out) {
    namespace tx = nimbus::orch::tx;
    if (plain::photoBytesFrom(photoSet_.get(), ref, out).ok()) return plain::Status::success();
    out = plain::PhotoBytes{};
    const std::string hash = ref.size() > 1 && ref[0] == 'p' ? ref.substr(1) : std::string();
    if (o_.photoDir.empty() || !nimbus::orch::validRef(hash))
      return plain::Status::fail(tx::Err::NotFound, "nimbusd::Engine2Host::photoFor");
    auto it = carried_.find(hash);
    if (it == carried_.end()) {
      std::string bytes;
      if (!fsutil::readFile(nimbus::orch::blobPath(o_.photoDir, hash, "bin"), bytes) || bytes.empty())
        return plain::Status::fail(tx::Err::NotFound, "nimbusd::Engine2Host::photoFor");
      it = carried_.emplace(hash, std::move(bytes)).first;
    }
    const char* mime = nimbus::orch::sniffImageMime((const uint8_t*)it->second.data(), it->second.size());
    if (!*mime) return plain::Status::fail(tx::Err::NotFound, "nimbusd::Engine2Host::photoFor");
    out.bytes = (const uint8_t*)it->second.data();
    out.len = it->second.size();
    out.mime = mime;
    return plain::Status::success();
  }

  // The history import's deps from the earlier engine (ChatBindingDeps::oldEngine): its owner rows, its
  // fold record, and the old summary's export to the file store.
  bool fillOld(nimbus::orch::tx::MigrateDeps& m) {
    if (o_.oldRowsWait) return false;
    oldRows_.reset(new nimbus::orch::tx::EpisodicRowSource(m.chatKey, o_.oldRows));
    m.rows = oldRows_.get();
    if (o_.oldFold) m.fold = nimbus::orch::tx::oldFoldOf(o_.oldFold());
    m.fold.byRow = o_.oldFoldByRow;
    m.tzMinutes = tzNow();
    m.exportText = [this](const std::string& path, const std::string& text) {
      const size_t slash = path.find('/');
      std::string err;
      return slash != std::string::npos && o_.files->put(path.substr(0, slash), path.substr(slash + 1), text, err);
    };
    return true;
  }
  static void logImport(const plain::ChatBinding& b) {
    const nimbus::orch::tx::MigrationOutcome& o = b.migration();
    std::fprintf(stderr, "[nimbusd] engine2: import %s@%s step=%s turns=%u imported=%u items=%u ms=%u\n",
                 nimbus::orch::tx::errSlug(b.migrationStatus().err),
                 b.migrationStatus().where ? b.migrationStatus().where : "", nimbus::orch::tx::migrationStepSlug(o.step),
                 unsigned(o.turns), unsigned(o.imported), unsigned(o.items), unsigned(b.migrationMs()));
  }

  // Lane E2-SRCH: the transcripts and the owner's unpinned notes. Lane E2-SRCH4: and the earlier engine's rows of the
  // chat, as the device binds them (history_tools_device.cpp oldRowsOf): the import's own forward reader over the
  // store (EpisodicRowSource, cold scan on, so the rows the index has not reached yet are read too), the owner's
  // rows through Engine2Options::oldRows, a member's own through memberRows. Without them the search read the
  // transcript only and said "searched to the start" over rows it never read.
  plain::HistoryDeps historyDeps() {
    plain::HistoryDeps d;
    d.files = &txFiles_;
    d.oldRows = [this](const std::string& chat) { return oldRowsOf(chat); };
    d.connectorShown = [this](const std::string& p, const plain::TurnCtx& t) {   // E2-C2 (ruling 158 A1)
      return plain::connectorAnswerShown(p, t, o_.connectorShare);
    };
    d.notes = [this](const nimbus::orch::Principal& who, std::vector<nimbus::orch::notes::Note>& out) {
      return notes_.unpinned(who, out);
    };
    d.tzAt = [this](uint64_t t) { return int16_t(o_.utcOffsetMin ? o_.utcOffsetMin(uint32_t(t)) : 0); };
    // Lane E2-Z31: view of a photo that left the view shows it again when its stored copy is there and is an image,
    // as the device's photoOnCard; the bytes it read are kept for the turn (carried_), so the next request sends
    // them (or the photo's file id on a direct head) through the binding's photo hook. A copy that is gone (the
    // store keeps the newest HostedPhotos::kKeep) gets the true line.
    d.photoReadable = [this](const std::string& ref) {
      plain::PhotoBytes b;
      return photoInlineFor(ref, b).ok();
    };
    d.nowMs = [] { return uint32_t(vclock::steadyMs()); };
    // Lane E2-P-HOST2: the two scopes lane E2-P-MEM added (files: the store's text files; memories: the earlier
    // engine's long-term memories, read only).
    d.fileSearch = [this](const nimbus::orch::Principal& who, const std::string& q, plain::FileSearch& out) {
      return hostedFileSearch(*o_.files, who, q, out);
    };
    // Lane E2-Z18 (G95): a search in one project reads that project only.
    d.fileSearchIn = [this](const nimbus::orch::Principal& who, const std::string& q, const std::string& project,
                            plain::FileSearch& out) { return hostedFileSearch(*o_.files, who, q, out, project); };
    if (o_.memories)   // E2-SML2: the hook answers a tool result; here every chat is the owner's, so nothing is marked
      d.memories = [this](const nimbus::orch::Principal& who, const std::string& q) {
        nimbus::orch::ToolResult r;
        std::string text;
        r.success = o_.memories(who, q, text);
        (r.success ? r.output : r.error) = std::move(text);
        return r;
      };
    d.memoryEdit = o_.memoryEdit;   // G38: memory.edit behind more, owner and attended only (the action rules)
    return d;
  }
  // Lane E2-SRCH4: one chat's earlier rows for search (one chat at a time, as the device keeps them); null: none.
  nimbus::orch::tx::OldRows* oldRowsOf(const std::string& chat) {
    if (searchOld_.rows && searchOld_.chat == chat) return searchOld_.rows.get();
    searchOld_.rows.reset();
    searchOld_.src.reset();
    nimbus::orch::tx::EpiQueryFn query;
    if (chat == o_.chatId) query = o_.oldRows;
    else if (o_.memberRows)
      query = [this, chat](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
        return o_.memberRows(chat, q, info);
      };
    if (!query) return nullptr;
    searchOld_.src.reset(new nimbus::orch::tx::EpisodicRowSource(chat, std::move(query)));
    nimbus::orch::tx::EpisodicRowSource* src = searchOld_.src.get();
    searchOld_.rows.reset(new nimbus::orch::tx::RowSourceRows(
        *src, [] { return uint32_t(vclock::steadyMs()); }, [src] { return src->unreadable().size(); }));
    searchOld_.chat = chat;
    return searchOld_.rows.get();
  }
  int16_t tzNow() const { return int16_t(o_.utcOffsetMin ? o_.utcOffsetMin(vclock::epoch32()) : 0); }
  // Lane E2-Z38: a sub-agent's report waits now (quiet hours, when the daemon asked for the wait).
  bool reportsQuiet() const {
    if (!o_.reportsWaitForQuiet) return false;
    return o_.quietNow ? o_.quietNow() : plain::inQuiet(quiet(), vclock::epoch(), tzNow());
  }
  plain::QuietHours quiet() const {   // the owner's end (E2-SAY1; 09:00 until he sets one)
    plain::QuietHours q;
    if (o_.loops) q.endMinute = o_.loops->quietEnd();
    return q;
  }

  plain::WhoIsThere there_;   // E2-SAY1: the chats a person wrote in within the hour
  AskHooks asks_;             // lane E2-ASK2
  Engine2Options o_;
  CgroupMemory mem_;
  agent::Platform platform_;
  DaemonHttpTransport http_;
  PosixTxFiles txFiles_;
  HostedNotes notes_;
  HostedFileTools fileTools_;
  PosixTxFiles routineFiles_;   // <data>/mem/routines: routine state files and the outbox (lane E2-SCHED)
  plain::HeldStore held_;
  plain::HistoryTools history_;   // after txFiles_ and notes_, which it reads
  nimbus::orch::ToolRegistry reg_;        // the owner chat's tools (the binding dispatches it)
  nimbus::orch::ToolRegistry webInner_;   // the old engine's web.search, reached by web_search only
  std::unique_ptr<nimbus::orch::tx::EpisodicRowSource> oldRows_;   // the last import's row source
  struct SearchOld {   // lane E2-SRCH4: search's earlier-engine rows of one chat
    std::string chat;
    std::unique_ptr<nimbus::orch::tx::EpisodicRowSource> src;
    std::unique_ptr<nimbus::orch::tx::RowSourceRows> rows;
  };
  SearchOld searchOld_;
  std::unique_ptr<plain::ChatBinding> binding_;
  std::unique_ptr<nimbus::orch::tx::EpisodicRowSource> memberOld_;   // lane E2-P-HOST2: a member's import source
  std::unique_ptr<plain::ChatBinding> member_;   // lane E2-P-HOST2: the one resident member chat
  bool ownerSpeaks_ = false, memberSpeaks_ = false;   // whether each was booted with spoken replies on (E2-HST1)
  std::unique_ptr<nimbus::orch::TurnImages> photoSet_;   // the running turn's photos (E2-P-PHOTO)
  std::map<std::string, std::string> carried_;           // earlier photos read back this turn, by hash
  std::vector<std::string> sent_, unsent_;
  std::vector<std::string> pictures_;   // lane E2-HST1: what the running turn made for the web chat (project/name)
  std::string curChat_;
  bool spoke_ = false;   // the assistant sent a voice note in the running turn (E2-DAY1)
  uint64_t memberNotesFrom_ = 0;   // the next try of the held notes of a member's chat that could not take them (E2-HST1)
  bool textSent_ = false;   // the running report turn sent its chat a text with the send tool (lane E2-UNA2)
  Engine2Head head_;          // the head the chats were booted on (lane E2-R8b)
  // Lane E2-REP3: an answered request of a running turn, priced as pending spend (the head's provider and model,
  // as the turn's own spend is booked), so the ceiling is checked against it before the turn's next request.
  void answered(const agent::HttpResponse& r) {
    if (!inTurn_ || !o_.pendingSpend || r.status != 200) return;
    JsonDocument filter;
    filter["usage"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, r.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;
    const nimbus::orch::TokenUsage u = nimbus::orch::tokenUsageFromJson(doc["usage"].as<JsonObjectConst>());
    if (u.empty() && !u.cacheReadTokens && !u.cacheWriteTokens) return;
    nimbus::orch::TurnSpend s;
    s.add(head_.slot.provider.c_str(), head_.slot.model.c_str(), u);
    o_.pendingSpend(s);
  }
  CeilingGate gate_{[this] { return transport(); }, [this] { return paused(); },
                    [this](const agent::HttpResponse& r) { answered(r); }};   // every engine-2 request (E2-R8b)
  // Lane E2-Z16: each probe answer is committed to the monthly ceiling at the probe model, outside the turn's pending
  // figure (the turn's own commit replaces that), tagged "truth" so it never ends the turn in flight.
  void probeAnswered(const agent::HttpResponse& r) {
    if (!o_.spend || r.status != 200) return;
    JsonDocument filter;
    filter["usage"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, r.body, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return;
    const nimbus::orch::TokenUsage u = nimbus::orch::tokenUsageFromJson(doc["usage"].as<JsonObjectConst>());
    if (u.empty() && !u.cacheReadTokens && !u.cacheWriteTokens) return;
    nimbus::orch::TurnSpend s;
    s.add(head_.slot.provider.c_str(), nimbus::orch::truth::kAnthropicProbeModel, u);
    o_.spend(s, "truth");
  }
  // The probe's own gate: no probe past the ceiling, and its cost counted apart from the head's.
  CeilingGate truthGate_{[this] { return transport(); }, [this] { return paused(); },
                         [this](const agent::HttpResponse& r) { probeAnswered(r); }};
  // Lane E2-Z9 (G35): the truth check's probe over the ceiling gate and its state file.
  HostedTruth truth_{o_.dataDir, HostedTruth::Deps{&truthGate_, o_.truthKey, nullptr, false, [] { return (int64_t)vclock::epoch(); }, nullptr}, nullptr};
  std::string routerLastGood_;   // G30: the last router selector that answered (the device's g_cumuloLastGood)
  static constexpr uint64_t kRefusedAgainS = 20 * 3600;
  uint64_t refusedSaid_ = 0;                 // E2-CURA: when the owner last read that a routine found the account closed (0: answered since)
  bool unspokenSaid_ = false;                // E2-CURA: his chat read why a reply is not spoken (until one is)
  bool inChatFire_ = false;                  // E2-Z9 (G07): a wake-up's or reminder's turn in its chat runs
  nimbus::orch::UnattendedFacts fireFacts_;  // its class and hop for the policy table; a routine's own run sets it too
  std::unique_ptr<ToolServers> servers_;   // E2-SIGN1
  bool inTurn_ = false;
  bool attended_ = false;     // a person's own message runs (lane E2-REP3: the action rules' attended turn)       // a person's turn runs (lane E2-REP3: its answers count as pending spend)
  uint32_t gateSeen_ = 0;     // the gate's refusals the person was told of
  bool pausedTold_ = false;   // the pause line went out in this turn
  bool cleared_ = false;      // the last clearCommand started a new conversation
  std::string bootAnswer_;    // what a start answered to the owner's cut turn (E2-MOV1)
  std::string bootRefused_;   // ... or why it could not
  uint64_t lastTurnEnd_ = 0;
  uint32_t upkeepAtMs_ = 0;   // lane E2-Z2 (G01): the park's last upkeep
  plain::SkillToolDeps skillDeps_;   // lane E2-Z2 (G03)
  agent::providers::TurnPhotoIds photoIds_;   // lane E2-Z2 (G104): the running turn's photo forms (off: inline)
  std::string rulesTold_;     // lane E2-SAY1: what the owner heard of the rules file as it is now
  bool rulesTaken_ = false;   // lane E2-Z2 (G02): rulesBlob_ was imported whole
  std::string rulesBlob_;
};

}  // namespace nimbusd
