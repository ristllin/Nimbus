#pragma once
#include <ArduinoJson.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/channel.h"
#include "nimbus/harness/http.h"
#include "nimbus/harness/log.h"
#include "nimbus/harness/plain/agents.h"   // agentReportNote (lane E2-RPT2)
#include "nimbus/harness/plain/chat_skills.h"
#include "nimbus/harness/plain/compact.h"
#include "nimbus/harness/jobs.h"   // kOutsideContentCloseLine: the one fence (RB-Q2a)
#include "nimbus/harness/plain/connector_watch.h"   // the connectors left out for now (lane E2-CON1)
#include "nimbus/harness/plain/deliver.h"
#include "nimbus/harness/plain/engine.h"
#include "nimbus/harness/plain/guards.h"
#include "nimbus/harness/plain/head_gate.h"   // noteHeadOutcome: the shared park after a turn (E2-FIX14)
#include "nimbus/harness/plain/head_slot.h"   // slotRatesFor, ledgerUsage (lane E2-R8a)
#include "nimbus/harness/plain/hooks.h"
#include "nimbus/harness/plain/photo_caps.h"   // withPhotoBudget: the owner's photo budget (E2-PHO1)
#include "nimbus/harness/plain/request.h"
#include "nimbus/harness/plain/resume.h"   // installResume - the crash resume (lane E2-FIX12)
#include "nimbus/harness/plain/unattended.h"   // OwnerSink, RoutineDeps (lane E2-SCHED)
#include "nimbus/harness/plain/notices.h"   // noticeNoteText: the device's own messages (lane E2-NTC1)
#include "nimbus/orch/tx/old_engine.h"      // the tags of a day row engine 2 writes (lane E2-ALB1)
#include "nimbus/harness/plain/rails.h"   // installRails - the safety rails (lane E2-FSAFE)
#include "nimbus/harness/plain/truth.h"   // installTruth - the truth check (lane E2-Z6, G35)
#include "nimbus/harness/platform.h"
#include "nimbus/orch/connector_grant.h"  // ConnectorGrantScope: what the provider runs itself (E2-CCH2)
#include "nimbus/orch/directive.h"        // effectiveDirective (E2-Z6 G05)
#include "nimbus/orch/fallback_rules.h"   // the owner's fallback rule set (E2-P-FO)
#include "nimbus/orch/model_catalog.h"    // modelSizeClass
#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/rbac.h"
#include "nimbus/orch/seen_index.h"
#include "nimbus/harness/plain/photo_sight.h"   // seesPhotos: may a fall-back head see them (E2-CFIX1, E2-FBK1)
#include "nimbus/orch/spend_guard.h"
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/digest.h"   // RecentFilesBlock::Source - the live file store's list
#include "nimbus/orch/tx/log.h"
#include "nimbus/orch/turn_spend.h"
#include "nimbus/orch/tx/migrate.h"

// plain/chat_binding.h - one chat on engine 2 on the device (lane E2-DEV). A copy of nimbusd's
// one-chat rig (nimbusd/src/plain_rig.h, PlainRig) with what a device chat needs on top:
//   - the arena sized for the head (tx::arenaBytesFor of its budget, about 1.1 MB for Sonnet),
//     not the 1,728 KB constant;
//   - compaction installed (plain::installCompaction): the summarizer is the head host's small
//     model on the same transport; the control file is the binding's TextIO (no chatsum mirror:
//     engine 2 never writes the earlier engine's fold record, lane E2-FIX2B finding P5);
//   - the suppression seam (installSuppression), the money guard (TurnSetup::cost from the head's
//     price row; no price row: boot refuses, fail closed) and one ChatBreaker;
//   - the seen index rebuilt from the filled arena after boot (RB-TG1);
//   - the safety rails (plain::installRails, RB-RL; lane E2-FSAFE): in a turn that read outside
//     content a note change goes to the binding's pending shelf (railPending) and never runs;
//     with no shelf every pending change is refused (fail closed);
//   - the shared tool registry, dispatched with the turn's Principal (plain_rig.h's dispatch).
// Lane E2-CHAT adds the owner's daily chat on top:
//   - photos: the message's image parts (ChatMessage::parts) and the photo hook (TurnSetup::photo);
//   - skills: the skills index and the context skills in their own room, each one whole or listed
//     (E2-OWN1: contextFit, chat_skills.h; nothing is said in the chat);
//   - commands that act on the engine: compactNow (a compaction now) and budgetView (/budget);
//   - the turn's usage handed to `usage` once per turn; the progress line (installProgress).
//   - lane E2-MIG: the earlier engine's conversation imported before the engine opens its log
//     (tx::migrate), when the device gives an oldEngine hook.
// Lane E2-FIX12: the crash resume (plain::installResume, PRD section 7) at every boot: a person's
// turn a restart cut is resumed once from what is stored (no tool run again), a second cut gives
// the plain crash notice; the seam's report is lastResume() and goes to `resumed` once boot is done.
// Lane E2-SCHED: ownerSink and routineDeps, the parts a reminder or routine fire takes from the chat
// (nimbus/harness/plain/schedule_binding.h).
// Only lib headers are included, so a host test drives the same class with a fake platform, a
// scripted transport and a fake card (test/test_plain_chat_binding). The device seam
// (src/agent/orchestrator_plain.cpp) gives it the device's parts.
//
// It adds no behavior to the loop: a turn is PlainEngine::runTurn, and what the owner sees is
// what the engine sent through `sendPart` (one already-made part per call).
namespace agent {
namespace plain {

enum class OwnerLine : uint8_t;   // which owner line a binding says (defined below with the lines)

struct ChatBindingDeps {
  const Platform* platform = nullptr;            // nowMs, delayMs, nowEpoch, allocLarge, freeLarge
  HttpTransport* transport = nullptr;            // the head and the summarizer (one TLS slot)
  nimbus::orch::tx::TxFiles* files = nullptr;    // /mem/tx (false everywhere: RAM only)
  nimbus::orch::ToolRegistry* registry = nullptr;   // the device's shared registry
  // One part the deliver function already made; true when the channel took it.
  std::function<bool(const std::string& chatId, const std::string& part)> sendPart;
  // Lane E2-NTC1: a device line the binding sent to this chat's person (a turn's or a resume's status line, an owner
  // line, the park's line, the compaction's tell), as it went, less a provider's own words (DeliverInput::statusKept):
  // the device records it in the conversation (outside: it still quotes a result from outside, a failed write's receipt;
  // tag: the row's own tag, "" for none). Null: nothing recorded. The model's reply never comes here (the turn stores it).
  void (*recordLine)(const std::string& chatId, const std::string& line, bool outside, const char* tag) = nullptr;
  // Lane E2-SML2: a message the schedule sent to this chat outside any turn (a routine's note, a reminder as text, its
  // stop line), as it left: its history row, written once per note `id` (notices.h fireRowTags; a restart may ask
  // again). The transcript has its own routine note, so the row is no notice. Null: no rows are kept.
  void (*recordFire)(const std::string& chatId, const std::string& words, const std::string& id) = nullptr;
  // Lane E2-FIX610: this chat was told of a pause of this kind within the last hour (a row with the own tag `tag`,
  // noticePauseTag). Asked for a binding's first pause only: a restart empties the breaker, never what the person read.
  // Null: not known, so it is told.
  bool (*pauseTold)(const std::string& chatId, const char* tag) = nullptr;
  // The words of an owner line by its kind (null: the binding's own words, ownerLineText). The hosted daemon names
  // its disk in place of the card (nimbusd/src/engine2_parity.h hostedOwnerLine).
  std::function<std::string(OwnerLine)> ownerLineWords;
  std::function<std::string()> key;              // the head's key, read at render time, never stored
  std::function<std::string(const nimbus::orch::Principal&)> pinnedNotes;   // null: none
  // E2-Z6 G05: the owner's stored directive (device store::sysPrompt, hosted settings directive), read each
  // turn; "" renders the shipped default (effectiveDirective). Null: no directive (a host not wired yet).
  std::function<std::string()> directive;
  // E2-Z6 G04: the owner's open questions (OpenQuestions::renderBlock under its lock), read in his chats only,
  // and the raise-once check after each completed owner turn (orch::observeOpenQ over his message and the
  // reply as it left). Null: none.
  std::function<std::string()> openQuestions;
  std::function<void(const std::string& ownerText, const std::string& reply)> observeOpenQ;
  // E2-Z6 G12: engine 2's own stored settings (tx::EngineSettings: recent part, summary budget, max rounds,
  // hard time; device NVS tx::kNvs*, hosted settings tx::kSetting*), read each turn and each compaction step
  // through tx::clampSettings. A person's turn runs to ownerCeiling of them (ruling 130 item 5: the engine-1
  // round limit of 1 to 8 never lowers it); compaction keeps their recent part and summary budget. Null: the
  // defaults (64 rounds, 1,200 s, 10,000 and 4,000 tokens).
  std::function<nimbus::orch::tx::EngineSettings()> e2Settings;
  // Lane E2-Z38 (ruling 137 item 3): the monthly spend ceiling now (micro-USD, 0: none), read at each turn's setup
  // so a changed ceiling bounds the next turn's spend cap. Null: ChatBindingConfig::monthlyCeilingMicro.
  std::function<uint64_t()> monthCeilingMicro;
  // E2-Z6 G35: the truth check, installed on every chat in enforce mode with no automatic move to shadow
  // (v5.2.0's rule). truthProbe sends one probe request (device: truthdev's send, gated on the probe wire and
  // an Anthropic key; hosted: HostedTruth::probeFor); empty: every head is receipt-only, so a reply after a
  // failed write still carries the failed-write receipt. truthState is truth_state.json in RAM (shared by
  // the chats; null: kept in this binding) and truthSave writes it after a turn changed it.
  // E2-Z6 G60: this chat's person as the Members page has them now (device chatPrincipal, hosted tg_access's
  // quota-bearing principal), read at the start of each turn and routine, so a quota edited there applies to
  // a resident binding. Null: principalForRole(chat, role), the role default.
  std::function<nimbus::orch::Principal(const std::string& chatId)> principalFor;
  // E2-Z6 G30: a router head ("cumulo") refused for its model or upstream answers the same turn on the last
  // selector that answered this chat, else on routerDefault (the device's CUMULO_MODEL); "" = no ladder.
  // routerPickMoved: the router refused the model itself and the turn was answered on `used` ("" = the router
  // default): the host stores it as the router pick (store::orchModel("cumulo")), as engine 1's
  // settleFallback does, only while the pick is the one the turn started with. Null: the pick stays.
  std::string routerDefault;
  std::function<void(const std::string& used)> routerPickMoved;
  std::string* routerLastGood = nullptr;   // the last good selector, kept by the host across bindings; null: own
  // E2-Z17 (G102, ruling 130 item 14): the staleness check of a routine note held through quiet hours for
  // kHeldRecheckAfterS or longer (OwnerSink::recheck): the device asks its sub model once, inside its gates.
  std::function<OwnerSink::Recheck(const std::string& note, std::string& text)> heldRecheck;
  // E2-Z6 G52: the Voice replies setting (device store::ttsEnabled), read each turn; null: not told.
  std::function<bool()> voiceReplies;
  nimbus::orch::truth::ProbeFn truthProbe;
  nimbus::orch::truth::State* truthState = nullptr;
  std::function<void(const nimbus::orch::truth::State&)> truthSave;
  // Lane E2-LAT2: the running turn's whole reply is out (`text` as it left, `m` its message's row): called once a turn,
  // before the reply's check asks its provider, or with the turn's last delivery when no check asks. The device writes
  // the chat's history row and lets the web page have the reply here, not when the turn is over. Null: nobody to tell.
  std::function<void(const std::string& chatId, const std::string& text, uint64_t m)> replied;
  // The same moment of any answer, a resumed turn's or a stored one's sent at a start too, after `replied`: a restart
  // from here on has cut no answer, so the device's crash journal ends here. Null: none is kept.
  std::function<void()> answered;
  // E2-REP2: the owner's tool servers waiting for his approval, named in his turn's tools index. Null: none.
  std::function<std::vector<std::string>()> toolServersWaiting;
  // E2-Z35 (ruling 137 item 2a): how many photos and stored bytes the open turn's view results may carry in one
  // request on this host (the device and the daemon set their own; the default is the device's old four).
  ViewCapacity viewCapacity;
  // E2-Z35 (ruling 138 item 3): after each answered request, the photos it carried; a host may free any photo it
  // holds for the turn that is not among them (the device's PSRAM copies). Null: nothing freed.
  std::function<void(const std::vector<std::string>&)> photosHeld;
  // E2-Z32 (ruling 136 item 1): the catalog connectors not set up (orch::connectorSetups' ids). Null: none named.
  std::function<std::vector<std::string>()> connectorsToAdd;
  // Lane E2-HAB1: one line that names what the assistant cannot do here now, for the owner's requests; it changes only when
  // a key, a switch or a provider's state does. Null or "": nothing to say (the device binds none).
  std::function<std::string()> notHere;
  // Lane E2-C2 (rulings 152, 153): what the device knows of connectors (the last finished sweep and the working
  // hand-entered cards), read at each owner's turn setup; the line and the two tools come from it. Null: nothing.
  std::function<ConnectorFacts()> connectorFacts;
  // Lane E2-C2: the owner's switch for a provider's connector answers going to a head of another provider (read
  // when a turn holding one would fail over). Null: never.
  std::function<bool(const std::string& connectorProvider)> connectorShare;
  void (*ranAfterOutside)(const std::string& name) = nullptr;   // lane E2-ASK1: EngineDeps::ranAfterOutside, his routines' too
  bool (*vouched)(const std::string& tool) = nullptr;           // lane E2-ASK2: EngineDeps::vouched
  TextIO compactCtl;                             // unset: kept in RAM
  nimbus::orch::SeenIndex* seen = nullptr;       // null: no rebuild (not a Telegram chat)
  // One line each; null: silent. A std::string, not a const char*: the tg_poll stack gate resolves
  // a std::function call to every handler of its exact signature, and the card listings' name
  // callbacks are void(const char*) (lane E2-FIX2B).
  std::function<void(const std::string& line)> log;
  // Lane E2-TOOLS: a tool whose result is outside content (web search); its outputs taint the turn
  // (ToolOutput::outside). Null: no tool reads outside content.
  std::function<bool(const std::string& tool)> outside;
  // Lane E2-TOOLS: EngineDeps::recentFiles for this chat's person (the device's file store); null: no list.
  std::function<nimbus::orch::tx::RecentFilesBlock::Source(const nimbus::orch::Principal&)> recentFiles;
  // Lane E2-CHAT.
  PhotoFn photo;                                 // the turn's photo bytes by ref; null: stubs only
  PhotoSizeFn photoSize;                         // E2-Z45: a photo's size without its bytes (null: photo reads it)
  PhotoFn photoInline;                           // the same with no provider file id (TurnSetup::photoInline, E2-PARK1)
  std::function<ChatSkills(const nimbus::orch::Principal&)> skills;   // null: no skills
  // Once per turn, after runTurn: what the turn spent, for the owner's usage view.
  std::function<void(const TurnOutcome& out)> usage;
  // Lane E2-CMP: each paid summarizer request of this chat's compaction, for the same usage view and
  // monthly ceiling (provider slug, model, its tokens). Null: not counted.
  std::function<void(const std::string& provider, const std::string& model, const nimbus::orch::TokenUsage& u)>
      compactUsage;
  ProgressDeps progress;                         // send unset: no progress line
  // The earlier engine's conversation (lane E2-MIG): fills rows, fold, exportText and tzMinutes
  // of the migration's deps (the binding sets the rest); null, or false: no import. Called at
  // every boot, before the engine opens the log (tx/migrate.h's contract), and only for the chat's
  // own key: a key /clear started (<chat>_c<n>) is never filled.
  std::function<bool(nimbus::orch::tx::MigrateDeps&)> oldEngine;
  // True when no card is fitted at all (the chat runs from RAM by design); null: a card is
  // fitted, so a log that cannot open is an outage (EngineDeps::noCard, lane E2-STORE).
  std::function<bool()> noCard;
  // Lane E2-CARD1 (CUM-1037): true while this start runs on internal flash although a card that holds (or may hold)
  // the device's memories was not reached: the earlier engine's conversation is on that card, so the import does not
  // run and no marker is stored; the first start that reaches the card imports (plain/flash_carry.h keeps the card's
  // first conversation for it). Null: never.
  std::function<bool()> importHeld;
  // E2-PAR1: the owner's loop deadline (orchLoopDlS, seconds) a routine fire on this chat runs under, read at each
  // fire; null or 0: the default (plain::routineCeiling).
  std::function<uint32_t()> loopDeadlineS;
  // E2-PAR1 (review par2-4): the device's acknowledgement of a message that waits while a routine fire runs, set for
  // every chat (v5.2.1 checked the queue on every loop turn whatever its chat): no typing, no line. Null: none.
  std::function<void()> fireAck;
  // Lane E2-Z72: EngineDeps::pace (after each tool call, at the engine's own scan's chunk boundaries). Null: none.
  void (*pace)() = nullptr;
  // Lane E2-FSAFE: RailsDeps::pending, the approval shelf for a tainted turn's pending calls (the
  // device: the notes' pending shelf). Null: a pending call is refused, nothing kept, nothing run.
  RailPendingFn railPending;
  SamePersonFn samePerson;   // lane E2-HST1: RailsDeps::samePerson. Null: a guarded call names its own chat alone
  std::function<AppTool(const std::string& tool)> appTool;   // lane E2-ASK2: RailsDeps::app, dropped and marked
  std::function<bool()> droppedLately, listsMarked;
  // Lane E2-P-SURF: RailsDeps::noted, a call the rails refused or put on the shelf (the device: the Safety tab).
  RailNotedFn railNoted;
  // Lane E2-FIX12: the plain crash notice's device name ("": Nimbus), and what the boot's crash
  // resume did when it acted (lastResume(); null: not told). Called once boot returned, never from
  // inside the seam: the device files the resumed answer or the notice where the chat's history
  // rows go and runs the resumed turn's deferred effects.
  std::string deviceName;
  std::function<void(const ResumeReport&)> resumed;
  // Lane E2-SRCH: a call the turn itself answers (search and view read the turn's own conversation,
  // plain/history.h HistoryTools::answer); true when it answered. Null: every call goes to the registry.
  std::function<bool(const ToolCall&, const TurnCtx&, ToolOutput&)> turnTool;
  // Lane E2-P-HOST1 (the hosted daemon): what a host adds to each turn's setup after the binding's own
  // fields (the head's effort, a test rig's body cap); null: nothing. Every progress event of a turn, before
  // the progress line's own rule (the Telegram typing keep-alive); null: none. The device sets neither.
  std::function<void(const TurnCtx&, TurnSetup&)> moreSetup;
  std::function<void(const ProgressEvent&)> onProgress;
  // Lane E2-FIX14: engine 1's money gate after a turn. True: the shared provider park
  // (nimbus::orch::providerPark) learns what the head answered (plain/head_gate.h noteHeadOutcome).
  bool parkHead = false;
  // The provider's own monthly limit is reached (store::providerOverBudget). Null: none. Read with parkHead
  // before the crash resume's one request (lane E2-FIX14 after E2-FIX12).
  std::function<bool(const std::string& provider)> overBudget;
  // Lane E2-P-FO: the heads a failed round may move to, in the owner's fallback order (fallbackSlots);
  // the device leaves it null with midTurnFailover off. Null: no fail-over.
  std::function<void(const FailoverAsk& ask, std::vector<HeadSlot>& out)> fallbacks;
  ServicesFn services;   // E2-FBK1: EngineDeps::services
  // Lane E2-REP1 (review F): EngineDeps::pendingSpend (here in the ledger's counts, as the turn's own booking)
  // and EngineDeps::paidHeld. Null: the limits are read between turns only.
  std::function<void(const std::string& provider, const std::string& model, const nimbus::orch::TokenUsage& u)> pendingSpend;
  std::function<std::string(const std::string& provider)> paidHeld;
  std::function<LimitChat(const std::string& chat)> limitChat;   // E2-CFIX3: EngineDeps::limitChat
  // Lane E2-INT630: the job engine whose waiting results this chat's messages know the files of (JobEngine::parkedFiles). Null: none.
  const JobEngine* jobs = nullptr;
  // Lane E2-FIX14: what engine 1's deliver() does to a model's reply before it leaves
  // (src/agent/orchestrator_common.cpp), each the shared code engine 1 calls. replyFilter: the owner's
  // output rules for this chat (prefs::filtersForRole, orch::applyOutputFilters: the no-dash rule);
  // null: none. replyScreen: the outbound screen (moderateGate, ModGate::OutboundReply); false: it
  // blocks this reply and nothing of it is sent, as on engine 1; null: none. Both run once on the
  // whole reply, before it is split into parts; the same runs on a routine's note to the chat.
  std::function<std::string(const std::string& chatId, const std::string& text)> replyFilter;
  std::function<bool(const std::string& chatId, const std::string& text)> replyScreen;
  // Lane E2-P-CONN2: HeadEndpoint::connectors and ::bearer of the turn's head (the owner's connectors
  // and the Code sandbox, as engine 1's attach reads them). Null: none ride.
  std::function<std::vector<nimbus::orch::ConnectorInfo>()> connectors;
  std::function<std::string(const nimbus::orch::ConnectorInfo&)> bearer;
};

// The owner's line on every turn while the stored conversation could not be loaded (lane
// E2-STORE, finding S5). Owner-facing only: sent to the owner's chat after the turn, never
// stored and never shown to a model. The owner's copy pass of 15 Dec 2026 (lane E2-COPYA) words every line of this
// block; saying each once per episode instead of every turn is deferred.
inline constexpr char kNotLoadedLine[] =
    "The assistant can't open its saved conversation right now, so it may forget new messages after a restart. If "
    "this lasts, unplug the power and battery for ten seconds, then plug it back in. (ref S03)";
// Lane E2-FIX3 (finding R1, ruling 116): the owner's line on each turn while the history import holds
// the chat (owner-facing only, as kNotLoadedLine). Stuck: it failed the same way twice in a row. While the import
// still runs nothing is said (E2-COPYA).
inline constexpr char kImportStuckLine[] =
    "After the update, the assistant couldn't load your earlier conversation, so this chat won't be kept after a "
    "restart. Send /clear to start a new one that is saved. The old one stays on the device, but the assistant won't "
    "remember it in the new chat. (ref S04)";
// Another chat (or role) refused while this binding holds turns in RAM (E2-FIX3, E2-FIX5, E2-Z40, E2-Z24): the
// refused person is told only that the assistant can't answer; the owner's own chat has the actionable line.
inline constexpr char kHeldElsewhereLine[] =
    "The assistant can't answer right now. Please let the person who set up this device know.";
// Lane E2-FIX5 (finding L2): the other held states. A restart would lose the held turns, so neither
// line advises one; each ends by itself (the card answers again, the import's next try succeeds).
inline constexpr char kHeldWaitingLine[] = "The assistant can't answer right now. Send your message again in a few minutes.";
// Lane E2-Z40 (review wave 6, confirmed 1): a stand-in conversation (E2-Z34) whose number the card, now answering,
// still cannot tell (the number file is there and does not read): the chat's own line names /clear, which stores
// the held turns as the start of a new conversation; another chat is refused with the second line (PC-0544).
inline constexpr char kNumberUnreadLine[] =
    "The assistant couldn't open your saved conversation. Send /clear to start a new one. Earlier conversations stay "
    "saved on the device. (ref S05)";
// One copy of each sentence in the image (E2-COPYA: several kinds share their words; the kind tells them apart).
inline constexpr const char* kHeldNumberUnreadLine = kHeldElsewhereLine;
inline constexpr const char* kHeldImportingLine = kHeldWaitingLine;
// E2-Z24 (review item 15): no storage at all this boot (no card, internal flash not mounted): the one conversation
// lives only in memory and ends at restart; another chat is refused with this, and a new head or settings take
// effect only after a restart (dropping the binding would drop the conversation, ruling 81).
inline constexpr const char* kHeldNoStorageLine = kHeldElsewhereLine;
inline constexpr char kNoStorageChangeLine[] =
    "Saved. The new settings start after the next restart, because the memory card isn't working right now.";
// Which of the lines above a binding says, by kind: a host that words them its own way (the hosted daemon's disk in
// place of the card) chooses by this, never by the text (several kinds share their words since E2-COPYA).
enum class OwnerLine : uint8_t {
  None = 0,
  NotLoaded,          // kNotLoadedLine
  ImportStuck,        // kImportStuckLine
  NumberUnread,       // kNumberUnreadLine
  HeldElsewhere,      // kHeldElsewhereLine
  HeldWaiting,        // kHeldWaitingLine
  HeldNumberUnread,   // kHeldNumberUnreadLine
  HeldImporting,      // kHeldImportingLine
};
inline const char* ownerLineText(OwnerLine k) {
  switch (k) {
    case OwnerLine::NotLoaded: return kNotLoadedLine;
    case OwnerLine::ImportStuck: return kImportStuckLine;
    case OwnerLine::NumberUnread: return kNumberUnreadLine;
    case OwnerLine::HeldElsewhere: return kHeldElsewhereLine;
    case OwnerLine::HeldWaiting: return kHeldWaitingLine;
    case OwnerLine::HeldNumberUnread: return kHeldNumberUnreadLine;
    case OwnerLine::HeldImporting: return kHeldImportingLine;
    case OwnerLine::None: break;
  }
  return nullptr;
}
// The same held states told to the OWNER (any of his chats; review C5 of the copy pass): he is the one who can act,
// so his line says what holds the chat and the way out. Members and strangers get the lines above. `hisChat`: the
// chat held in memory is one of his (second read C3): when it is another person's, he is told so, with a step he
// can take, never "/clear in that chat".
inline const char* ownerHeldLine(OwnerLine k, bool hisChat = true) {
  if (!hisChat) {
    switch (k) {
      case OwnerLine::HeldElsewhere:
      case OwnerLine::HeldNumberUnread:
        return "Another person's chat couldn't open its saved conversation and is holding it in memory, so this chat "
               "can't start yet. Ask them to send /clear in their chat; then this chat can start.";
      case OwnerLine::HeldWaiting:
        return "Another person's chat is waiting for the memory card, so this chat can't start yet. Check that the "
               "memory card is in place, then send your message again.";

      default: break;
    }
  }
  switch (k) {
    case OwnerLine::HeldElsewhere:   // its earlier history could not be loaded: the same step, one sentence
    case OwnerLine::HeldNumberUnread:
      return "Another of your chats couldn't open its saved conversation. Send /clear in that chat, then this chat "
             "can start.";
    case OwnerLine::HeldWaiting:
      return "Another of your chats is waiting for the memory card, so this chat can't start yet. Send your message "
             "again once the card works again.";
    case OwnerLine::HeldImporting:   // true whoever's chat it is: one sentence for both
      return "Another chat is still loading its earlier conversation. Send your message again in a minute.";
    default: break;
  }
  return ownerLineText(k);
}
inline constexpr char kOwnerHeldNoStorageLine[] =
    "Only the chat you used first can run until the device restarts, because the memory card isn't working.";
inline constexpr char kOwnerHeldNoStorageOtherLine[] =
    "Another person's chat holds the assistant until the device restarts, because the memory card isn't working. "
    "Check the memory card, then restart the device (unplug it and plug it back in).";

// What the resident binding does with no storage tier: kept for its own chat (`tell`: the change line, once), and
// another chat is refused with kHeldNoStorageLine.
struct NoTierResident {
  bool serve = false;      // the resident binding serves this message
  const char* line = nullptr;   // the refusal (another chat) or the once-told change line (same chat)
};
inline NoTierResident noTierResident(bool sameChat, bool changed, bool changeTold, bool owner = false,
                                     bool residentOwner = true) {
  NoTierResident r;
  r.serve = sameChat;
  if (!sameChat)
    r.line = !owner ? kHeldNoStorageLine : residentOwner ? kOwnerHeldNoStorageLine : kOwnerHeldNoStorageOtherLine;
  else if (changed && !changeTold) r.line = kNoStorageChangeLine;
  return r;
}

// The tags of the person's day-stream row for a message (the web chat's history, the import's
// rows). "e2" only when an engine-2 turn stores the message itself (it is then engine 2's: never
// imported). A message answered with a device line instead (the history wait, a refusal, a chat
// that could not start) is held for the import ("e2h"), which brings it into the conversation once
// at the chat's next boot (lane E2-FIX2B, finding P10), as the person's message and nothing else (E2-ALB1: untagged,
// it came back as a turn "answered by the earlier engine").
inline std::string ownerRowTags(const std::string& fromName, bool turnStoresIt) {
  const std::string from = fromName.empty() ? std::string() : "from:" + fromName + ",";
  return from + (turnStoresIt ? nimbus::orch::tx::kStoredTag : nimbus::orch::tx::kHeldTag);
}

struct ChatBindingConfig {
  std::string chatKey;                           // the transcript key (/mem/tx/<chatKey>)
  std::string chatId;                            // the routing chat; "" = chatKey
  // Lane E2-Z34: chatKey stands in for a conversation number the card could not tell (it did not answer). The
  // binding runs unloaded and stores nothing under it; attach() stores the held turns once the number is read.
  bool provisional = false;
  // Lane E2-R8a: the head on its provider slot (plain/head_slot.h; useSlot fills these). No default:
  // a binding with no provider or host does not boot.
  std::string host;                              // the head's endpoint host
  std::string provider;                          // its provider slot (budget, price, spend and park)
  std::string model;                             // the head model (cumulo: the router selector)
  Dialect dialect = Dialect::AnthropicMessages;  // the head's wire
  uint16_t port = 443;
  bool tls = true;
  std::string basePath;                          // "" = the slot's own
  bool routed = false;                           // through the Cumulo router
  bool toolsVerified = false;                    // a custom endpoint's verified tool call (HeadEndpoint's)
  std::string summarizerModel;                   // the compaction rung (the provider's small model)
  // The compaction ladder in order, each rung with its own endpoint and key (the released engine's
  // ladder across providers). Empty: one rung, the head's endpoint on summarizerModel.
  std::vector<SummarizerRung> summarizers;
  nimbus::orch::Role role = nimbus::orch::Role::Admin;
  std::string timeZone;
  std::string version;   // lane E2-KNOW1: the running firmware's, for the system text
  uint16_t dayStartMin = kDayStartDefaultMin;
  int storedRounds = 0;                          // the stored orchLoopRnds
  bool recallAtOpen = true;                      // E2-Z6 G09: EngineDeps::recallAtOpen (a test of search alone: off)
  uint64_t monthlyCeilingMicro = 0;              // the owner's monthly ceiling (0: none set)
  // The owner's pinned history profile (ruling 83: full unless the owner chose a smaller one).
  nimbus::orch::tx::Profile profile = nimbus::orch::tx::kDefaultProfile;
};

// The head `slot` into `cfg` (lane E2-R8a): the provider, model, wire and endpoint (its key is the
// binding's ChatBindingDeps::key).
inline void useSlot(const HeadSlot& slot, ChatBindingConfig& cfg) {
  cfg.provider = slot.provider;
  cfg.model = slot.model;
  cfg.dialect = slot.dialect;
  cfg.host = slot.endpoint.host;
  cfg.port = slot.endpoint.port;
  cfg.tls = slot.endpoint.tls;
  cfg.basePath = slot.endpoint.basePath;
  cfg.routed = slot.endpoint.routed;
  cfg.toolsVerified = slot.endpoint.toolsVerified;
}
// A summarizer rung on `slot` (its endpoint and key are the slot's).
inline SummarizerRung rungOf(const HeadSlot& slot) {
  SummarizerRung r;
  r.endpoint = slot.endpoint;
  r.host = slot.provider;   // the slot's name: caps, spend and the compaction lines
  r.model = slot.model;
  r.dialect = slot.dialect;
  return r;
}

// One message in.
struct ChatMessage {   // it lies on the poll task's stack under a whole turn: the small fields fill the gaps
  std::string text;
  std::string ch = "tg";                         // u.ch
  std::vector<uint64_t> src;                     // Telegram update ids
  int16_t tzMinutes = 0;
  bool photosBlind = false;                      // TurnCtx::photosBlind: the head takes no images (E2-P-PHOTO)
  uint64_t m = 0;                                // the day-stream row it mirrors
  std::vector<nimbus::orch::tx::Part> parts;     // its photos (Image parts "p<ref>")
  std::vector<std::string> stored;               // TurnInput::stored (lane E2-FIX10)
  // Lane E2-P-SUB: Owner for a person's message; AgentResult for a sub-agent's report turn (`reports`: each
  // is an agent device note, outside content, so the rails gate its writes; plain/agents.h).
  Trigger trigger = Trigger::Owner;
  bool probe = false;                            // the park's re-check request (MessageGate::probe, E2-FIX14)
  bool standIn = false;                          // the head is held: start on its fall-back (GateVerdict::StandIn, E2-PARK1)
  std::vector<std::string> notes;                // TurnInput::notes: device facts for this chat (E2-OWN1)
  // Lane E2-SML3: a wake-up's or reminder's text written after outside content was read (schedule::ChatFire::outside): it is
  // the turn's task as ever, and the turn runs under the rails from its start.
  bool outside = false;
  bool closed = false;       // lane E2-CCH2: the turn runs under a class of the unattended policy: its note says what is closed
  std::vector<agent::JobEngine::FreshResult>* reports = nullptr;   // lane E2-RPT2: a report turn's results; `fate` is set in each
};

// Lane E2-P-FO: the heads a failed round may move to, as engine 1's fallbackOrder picks them
// (lib/harness/src/engine.cpp): the owner's rule set (the shipped size-class defaults over the priority
// when none is set) for the head's provider, model, size class and the error's class, up to three
// providers, each open (keyed, not parked, paused or over its budget); none by the rules, the priority
// walk. Each on its provider slot with the rule's model, else that provider's head model.
struct FallbackPlan {
  std::string rulesJson;                                           // "" = the shipped defaults
  std::vector<std::string> priority;                               // provider slugs, in order
  std::function<bool(const std::string& provider)> open;
  std::function<std::string(const std::string& provider)> model;   // the provider's head model
};
inline nimbus::orch::ErrorClass fallbackClassOf(ExchangeErr e) {
  using nimbus::orch::ErrorClass;
  switch (e) {
    case ExchangeErr::Transport: return ErrorClass::Network;
    case ExchangeErr::Server:
    case ExchangeErr::Malformed: return ErrorClass::ServerError;
    case ExchangeErr::RateLimited: return ErrorClass::RateLimited;
    case ExchangeErr::KeyRefused: return ErrorClass::Auth;
    case ExchangeErr::Cut:
    case ExchangeErr::Timeout: return ErrorClass::Timeout;   // E2-Z6 G34: an owner rule on "timeout" sees it
    case ExchangeErr::Other: return ErrorClass::BadRequest;
    default: return ErrorClass::None;
  }
}
// The rule set's providers for `ctx`, up to four, each `usable`; none by the rules: the priority walk. E2-FBK1: every other
// service there is, so that one that sees photos is found wherever it stands.
inline std::vector<nimbus::orch::FallbackTarget> fallbackPicks(const FallbackPlan& plan, const nimbus::orch::TurnContext& ctx) {
  namespace orch = nimbus::orch;
  orch::FallbackRuleSet rs;
  if (!plan.rulesJson.empty()) orch::parseFallbackRules(plan.rulesJson, rs);
  if (rs.rules.empty()) rs = orch::defaultRuleSet(plan.priority);
  std::vector<orch::FallbackTarget> picks;
  auto usable = [&](const std::string& p, const std::string&) {
    if (p == ctx.provider || (plan.open && !plan.open(p))) return false;
    return std::none_of(picks.begin(), picks.end(), [&p](const orch::FallbackTarget& t) { return t.provider == p; });
  };
  for (int i = 0; i < 4; ++i) {
    const orch::FallbackChoice ch = orch::selectFallback(rs, ctx, usable);
    if (!ch.found) break;
    picks.push_back(ch.target);
  }
  if (picks.empty())   // never below the priority walk (engine 1's rawAlternates)
    for (const std::string& p : plan.priority)
      if (usable(p, "")) picks.push_back(orch::FallbackTarget{p, ""});
  return picks;
}
inline nimbus::orch::TurnContext fallbackContext(const FailoverAsk& ask) {
  namespace orch = nimbus::orch;
  orch::TurnContext ctx;
  ctx.provider = ask.provider;
  ctx.model = ask.model;
  ctx.sizeClass = orch::sizeClassWord(orch::modelSizeClass(ask.provider, ask.model));
  ctx.capability = "chat";
  ctx.errorClass = ask.held ? ask.heldClass : fallbackClassOf(ask.err);   // E2-PARK1: engine 1's class for a held head
  return ctx;
}
inline void fallbackSlots(const SlotSettings& set, const FallbackPlan& plan, const FailoverAsk& ask, std::vector<HeadSlot>& out) {
  namespace orch = nimbus::orch;
  for (const orch::FallbackTarget& t : fallbackPicks(plan, fallbackContext(ask))) {
    HeadSlot h;
    const std::string model = t.model.empty() && plan.model ? plan.model(t.provider) : t.model;
    if (!model.empty() && headSlotFor(set, t.provider, model, h).ok()) out.push_back(std::move(h));
  }
}

// A turn's spend as the owner's usage view files it (store::recordProviderSpend): one slot of the
// head's provider and model, in the counts the ledger reads for that provider (ledgerUsage: engine 2
// reports the uncached input, a provider whose input holds its cache gets it added back; lane
// E2-R8a), one billed response per head request.
inline nimbus::orch::TurnSpend turnSpendOf(const TurnOutcome& out, const std::string& provider, const std::string& model) {
  nimbus::orch::TurnSpend s;
  if (!out.shares.empty()) {   // E2-P-FO: a switched turn, each head's requests booked to it
    for (size_t i = 0; i < out.shares.size(); ++i) {
      const HeadShare& h = out.shares[i];
      nimbus::orch::TokenUsage u;
      u.promptTokens = h.promptTokens;
      u.completionTokens = h.outputTokens;
      u.cacheReadTokens = h.cacheReadTokens;
      u.cacheWriteTokens = h.cacheWriteTokens;
      u.cacheWrite1hTokens = h.cacheWrite1hTokens;
      u.responses = h.requests;
      u.maxRequestIn = h.longest;
      s.add(h.provider.c_str(), h.model.c_str(), ledgerUsage(h.provider, h.model, u));
    }
    return s;
  }
  nimbus::orch::TokenUsage u;
  u.promptTokens = out.end.promptTokens;
  u.completionTokens = out.end.outputTokens;
  u.cacheReadTokens = out.end.cacheReadTokens;
  u.cacheWriteTokens = out.end.cacheWriteTokens;
  u.cacheWrite1hTokens = out.end.cacheWrite1hTokens;   // the ledger prices it at 2x (R3; lane E2-CACHE)
  u.responses = out.headRequests;
  u.servedModel = out.end.servedModel;   // E2-P-SURF: the row is the model that answered, not only the one asked
  u.maxRequestIn = std::max(out.end.lastPromptTokens, out.paidPrompt);
  u = ledgerUsage(provider, model, u);
  s.add(provider.c_str(), model.c_str(), u);   // files nothing when nothing was billed
  return s;
}

class ChatBinding {
 public:
  // By reference: a caller that keeps both on the heap leaves no copy on its stack (E2-FIX2B).
  ChatBinding(const ChatBindingConfig& cfg, const ChatBindingDeps& d) : cfg_(cfg), d_(d), provisional_(cfg.provisional) {
    if (cfg_.chatId.empty()) cfg_.chatId = cfg_.chatKey;
    who_ = nimbus::orch::principalForRole(cfg_.chatId, cfg_.role);
    channel_.send = [this](const std::string& chat, const std::string& part) {
      // notice-route: the reply (the turn stores it), a status line (deliverRecorded), a routine's note (the sink's append)
      const bool ok = d_.sendPart && d_.sendPart(chat, part);
      if (ok) lastPart_ = part;   // E2-NTC1: what went (a status line over one part: its first part)
      ++(ok ? sent_ : refused_);
      return ok;
    };
    channel_.isAllowed = [this](const std::string& chat) { return chat == cfg_.chatId; };
    channel_.firstAllowedChat = [this] { return cfg_.chatId; };
  }
  ChatBinding(const ChatBinding&) = delete;
  ChatBinding& operator=(const ChatBinding&) = delete;

  const ChatBindingConfig& config() const { return cfg_; }
  PlainEngine* engine() { return engine_.get(); }
  const nimbus::orch::tx::TxArena* arena() const { return arena_.get(); }
  const HeadCost& cost() const { return cost_; }
  nimbus::orch::ChatBreaker& breaker() { return breaker_; }
  // The heads a failed round may move to, as the engine is offered them (each with its own cost).
  void failoverTargetsFor(const FailoverAsk& ask, std::vector<FailoverTarget>& out) { failoverTargets(ask, out); }
  // Parts the channel took and refused in the last turn.
  uint32_t sentParts() const { return sent_; }
  uint32_t refusedParts() const { return refused_; }
  // The last boot's import of the earlier engine's conversation (E2-MIG): whether it ran, its
  // status and its outcome. A refused import does not stop the boot (the owner is answered); the
  // next boot runs it again, and the library resumes where it stopped.
  bool migrationRan() const { return migrationRan_; }
  const Status& migrationStatus() const { return migrationStatus_; }
  const nimbus::orch::tx::MigrationOutcome& migration() const { return migration_; }
  uint32_t migrationMs() const { return migrationMs_; }
  // Lane E2-FIX2B (finding P3, tx/migrate.h's contract): the import ran and has not answered Done,
  // so nothing is stored for this chat; it runs unloaded and the import is tried again before
  // each turn (reload). A refusal it can never get past (InvalidArgument) does not hold the chat.
  bool importPending() const { return importPending_; }
  // Lane E2-FIX3 (finding R1): the import failed the same way (error and place) on its last two
  // tries, so trying again before each turn is not likely to get past it (a marker over 8 KB, a
  // page that never decodes, a read the card always refuses). The tries go on (it ends by itself
  // when the cause is gone); the owner is told the import is the cause and that /clear gets out.
  // A card that does not answer is the card's cause (kNotLoadedLine), never the import's.
  bool importStuck() const { return importPending_ && movedTo_.empty() && cardAnswered_ && sameFailures_ >= 2; }
  // The owner's line for another chat or role refused while this binding holds turns in RAM: the
  // true cause, never a restart (E2-FIX5, L2).
  // `owner`: the refused sender is the owner (review C5): the line with the way out; `residentOwner`: the chat held
  // here is his too (second read C3).
  const char* elsewhereLine(bool owner = false, bool residentOwner = true) const {
    return owner ? ownerHeldLine(elsewhereKind(), residentOwner) : ownerLineText(elsewhereKind());
  }
  OwnerLine elsewhereKind() const {
    if (importStuck()) return OwnerLine::HeldElsewhere;
    if (provisional_ && numberUnread_) return OwnerLine::HeldNumberUnread;   // E2-Z40
    return importPending_ && movedTo_.empty() && cardAnswered_ ? OwnerLine::HeldImporting : OwnerLine::HeldWaiting;
  }
  // The key storeHeldAs is storing the held turns into ("" before it was asked).
  const std::string& movedTo() const { return movedTo_; }

  // Once: the head's budget and price, the arena, the log, the seams, the engine and its boot,
  // then the seen-index rebuild. A refused allocation is a status, never an abort.
  Status boot(bool afterCrash = false) {
    namespace tx = nimbus::orch::tx;
    if (engine_) return Status::fail(tx::Err::Busy, "plain::ChatBinding::boot.twice");
    if (!bound()) return Status::fail(tx::Err::InvalidArgument, "plain::ChatBinding::boot");
    const Platform* p = d_.platform;
    Status st = headFigures();
    if (!st.ok()) return st;
    try {
      std::unique_ptr<tx::TxArena> arena(new tx::TxArena());
      st = arena->init(arenaBytes_, p->allocLarge, p->freeLarge);
      if (!st.ok()) return st;
      arena_ = std::move(arena);
      log_.reset(new tx::TxLog(*d_.files, cfg_.chatKey));
      st = installSeams();
      if (!st.ok()) return fail(st);
      migrateOld();
      engine_.reset(new PlainEngine(deps()));
      resume_ = ResumeReport{};
      resumeRan_ = false;
      st = engine_->boot(BootCtx{p->nowEpoch(), afterCrash});
    } catch (const std::bad_alloc&) {
      st = Status::fail(tx::Err::TooLarge, "plain::ChatBinding::boot.memory");
    }
    if (!st.ok() && !onlyResumeFailed(st)) return fail(st);
    if (resumeRan_) afterResume();
    if (engine_->unloaded()) say("e2: the stored conversation could not be loaded: held in RAM, retried before each turn");
    rebuildSeen();
    return st;
  }

  // What the last boot's crash resume did (action None when it found nothing to do or did not run).
  const ResumeReport& lastResume() const { return resume_; }

  // The stored conversation could not be loaded and is not yet (the owner's line is due).
  bool unloaded() const { return engine_ && engine_->unloaded(); }
  // While unloaded: open the log again and store the RAM turns after the conversation
  // (PlainEngine::reopen), then rebuild the seen index. True when the chat is loaded after it.
  // Lane E2-Z15 (review of wave 3): items storage refused while the log is open are written first; true only
  // when none is left in RAM, so a caller that rebuilds the binding (a setting, the model, the role, another
  // chat) never drops them (ruling 81): with items still held it keeps this binding.
  bool flushedAll() {
    if (!engine_->heldItems()) return true;
    const Status st = engine_->flushHeld();
    if (engine_->heldItems()) {
      say((std::string("e2: items held in RAM are not stored yet (") + nimbus::orch::tx::errSlug(st.err) +
           "): the binding is kept").c_str());
      return false;
    }
    return true;
  }
  bool reload() {
    if (!engine_ || moved_) return !!engine_;
    if (provisional_) return false;   // E2-Z34: the stand-in stores nothing; attach() does, under the number read
    if (!movedTo_.empty()) return storeHeldAs(movedTo_).ok();   // E2-FIX3: only into the new conversation
    if (!engine_->unloaded()) return flushedAll();   // E2-Z15: a rebuild never drops items held in RAM
    if (importPending_) {   // P3: the import first; the RAM turns follow what it stored, once, in order
      migrateOld();
      if (importPending_) {
        say("e2: the earlier engine's conversation is still not imported: this turn is held in RAM");
        return false;
      }
      say("e2: the earlier engine's conversation is imported now");
    }
    const Status r = engine_->reopen();
    if (engine_->unloaded()) {
      if (!r.ok()) say("e2: the stored conversation still cannot be loaded: this turn is held in RAM");
      return false;
    }
    say("e2: the stored conversation is loaded again; the turns held in RAM are stored after it");
    rebuildSeen();
    return true;
  }

  // Lane E2-FIX3 (finding R1): /clear on a chat the history import holds. The turns held in RAM are
  // stored, in order, each once, as the start of the transcript `key` (the new conversation), and
  // nothing is written under this chat's key: its earlier history stays on the card as it is, for a
  // later import. Success: this binding is done (moved), the caller boots one on `key`. Not ok:
  // still held, and every later reload() stores into `key` only (resuming after what landed).
  Status storeHeldAs(const std::string& key) {
    namespace tx = nimbus::orch::tx;
    if (moved_ || !engine_ || !engine_->unloaded() || (!importPending_ && movedTo_.empty()) ||
        (!movedTo_.empty() && key != movedTo_))
      return Status::fail(tx::Err::InvalidArgument, "plain::ChatBinding::storeHeldAs");
    std::unique_ptr<tx::TxLog> log(new (std::nothrow) tx::TxLog(*d_.files, key));
    if (!log) return Status::fail(tx::Err::TooLarge, "plain::ChatBinding::storeHeldAs.memory");
    movedTo_ = key;
    importPending_ = false;   // the import of this key is left to a later boot; nothing more runs here
    const Status st = engine_->reopenAs(*log, key);
    if (!st.ok()) {
      say("e2: the turns held in RAM are not stored in the new conversation yet: tried again before the next turn");
      return st;
    }
    log->close();
    moved_ = true;
    say("e2: the turns held in RAM are stored in the new conversation");
    return st;
  }
  // storeHeldAs succeeded: nothing more runs on this binding.
  bool moved() const { return moved_; }
  bool provisional() const { return provisional_; }
  // E2-Z40: the device says, for a stand-in, whether the card answers yet cannot tell its number (the lines above).
  void numberUnread(bool on) { numberUnread_ = on && provisional_; }
  // Lane E2-Z34: the number is read now (the card answers). Its own key: the stand-in was right, the turns are
  // stored after the conversation as after any outage (reload). Another key: they are stored there only, as the
  // start of what follows the conversation's own turns, and this binding is done (the caller boots one on `key`).
  bool attach(const std::string& key) {
    if (!provisional_) return reload();
    if (key == cfg_.chatKey) {
      provisional_ = false;
      return reload();
    }
    movedTo_ = key;
    provisional_ = false;
    return storeHeldAs(key).ok();
  }

  // reload() for a turn; not of a chat held for its new conversation, which the caller stores first (E2-FIX3). Part of turn(): a
  // re-read can ask for a summary, and a frame between the two lies under that request on the poll task's stack.
  inline __attribute__((always_inline)) void reloadIf(bool now) {
    if (now && movedTo_.empty()) (void)reload();
  }

  // One message through the loop: a person's, or a sub-agent's report (msg.trigger AgentResult,
  // lane E2-P-SUB). The breaker admits every person's message (it holds back only turns no person
  // started: a report it holds is Busy with nothing stored); the spend is recorded after.
  Status turn(const ChatMessage& msg, TurnOutcome& out) {   // `out`: the caller's, or freshOutcome()
    namespace tx = nimbus::orch::tx;
    if (!engine_ || moved_) return Status::fail(tx::Err::InvalidArgument, "plain::ChatBinding::turn.before-boot");
    if (busy_) return Status::fail(tx::Err::Busy, "plain::ChatBinding::turn.busy");
    // Review of wave 2: a wake-up's or reminder's turn (Routine) is no person's either: the breaker counts and holds it.
    const bool person = msg.trigger != Trigger::AgentResult && msg.trigger != Trigger::Routine;
    TurnInput& in = in_;
    renew(in);
    reloadIf(msg.reports);   // what was told stands in the stored conversation: read before the results are judged (review R7)
    const Status taken = takeText(msg, in);
    if (!taken.ok()) return taken.err == tx::Err::NotFound ? Status::success() : taken;
    // E2-PARK1: a held head's message starts on its fall-back; with none open now, nothing is stored or sent.
    if (msg.standIn && !standInFor(msg, in)) return Status::fail(tx::Err::Busy, "plain::ChatBinding::turn.held");
    const uint32_t now = d_.platform->nowMs();
    turnLong_ = ownerLongCache();   // E2-PRC1: the turn's one read of the cache lifetime (price, marks, rungs)
    (void)priceHead();   // E2-PRC1: today's price before the breaker asks its cap (no price: the boot's stays)
    const nimbus::orch::BreakerVerdict may = breaker_.admit(person, now);
    if (may.lineDue) tellPause(may.why, now);
    if (!may.run) return Status::fail(tx::Err::Busy, "plain::ChatBinding::turn.breaker");
    busy_ = true;
    struct Idle {
      bool& busy;
      ~Idle() { busy = false; }
    } idle{busy_};
    sent_ = refused_ = 0;
    refreshWho();   // G60: the person's quota as the Members page has it now
    shown_.clear();
    withheld_ = false;
    replyTold_ = false;
    replyOut_ = nullptr;   // a resumed turn's pointed into that turn
    replyRow_ = msg.m;
    openProbe(msg);
    personTurn_ = person;   // E2-PAR1: only a person's turn shows a progress line or typing
    if (reporter_) {
      reporter_->quiet(!person);
      reporter_->open(turnCtx(), now);
    }
    in.ctx = turnCtx();
    in.ctx.trigger = msg.trigger;
    in.ctx.tainted = msg.outside;
    in.ctx.closed = msg.closed;
    railNotes_ = 0;
    in.ch = msg.ch;
    in.src = msg.src;
    in.tzMinutes = msg.tzMinutes;
    in.m = msg.m;
    in.parts = msg.parts;
    in.ctx.photosBlind = msg.photosBlind;
    in.neutralSwitch = !ownerChat();   // R11: a member's or group's switch line names only the model that answered
    in.memberLines = !ownerChat();     // the copy pass's third read: a refusal's member form
    // Lane E2-STORE: a chat whose stored conversation could not be loaded tries again before
    // the turn, so the turn sees the whole conversation as soon as the card answers.
    reloadIf(true);
    owedInto(in);   // E2-NTC1: after the reload, before the message
    Status st;
    try {
      const nimbus::orch::ConnectorGrantScope ride(connectorRide(msg));
      st = engine_->runTurn(in, out);
    } catch (const std::bad_alloc&) {
      st = Status::fail(tx::Err::TooLarge, "plain::ChatBinding::turn.memory");
    }
    replyOut_ = nullptr;   // it pointed into the turn
    refusedReports(msg, out.reportsRefused);
    turnDone(msg, out, person);
    return st.err == tx::Err::Busy ? Status::fail(tx::Err::Io, st.where) : st;   // Busy: nothing was stored
  }
  // Lane E2-RPT2 (review R1): the host can run no report turn now (a held head, a reached limit). What was told already is found out
  // all the same, so deliverReports lets those go and the raw form after the minute does not repeat them.
  void judgeReports(std::vector<agent::JobEngine::FreshResult>& results) const {
    bool before = false;
    uint64_t inView = 0;
    try {
      for (agent::JobEngine::FreshResult& f : results) f.fate = fateOf(f.tag, before, inView);
    } catch (const std::bad_alloc&) {   // no memory to read a stored report: those not judged wait as they are
    }
  }
  // Lane E2-CCH2: what the provider runs itself in this turn (its own tools, the owner's connectors there). No access rule of
  // the device sees such a call, so it is decided here, for both hosts, by what the request carries: a person's message as
  // ever, and a wake-up or a reminder in his chat the same, except one whose entry was set for another person's chat after
  // outside content (ChatMessage::outside), which carries nothing; a report the provider's own tools only. The owner's
  // routine switch is asked for a routine's own run alone (runRoutine).
  static nimbus::orch::ConnectorGrant connectorRide(const ChatMessage& msg) {
    using nimbus::orch::ConnectorGrant;
    if (msg.trigger == Trigger::AgentResult) return ConnectorGrant::BuiltinsOnly;
    const bool rides = personTrigger(msg.trigger) || (msg.trigger == Trigger::Routine && !msg.outside);
    return rides ? nimbus::orch::currentConnectorGrant() : ConnectorGrant::None;
  }
  // The binding's own outcome, empty, for the next turn (E2-PHO2). It and the input live in the binding, which is on the
  // heap (PSRAM on the device): the turn does not lie on top of them on the poll task's stack, and no allocation of theirs
  // can be refused at its start. While a turn runs it is left alone (empty until that turn ends).
  TurnOutcome& freshOutcome() {
    if (!busy_) renew(out_);
    return out_;
  }
  const TurnOutcome& lastOutcome() const { return out_; }   // of the last turn that ran on freshOutcome()
  // E2-NTC1: the owed notices (owes()), each on its own, in row order: appended with their rows when the stored
  // conversation is loaded, else carried as this turn's notes after the message. Once one is carried every later one
  // is carried too, so they keep their order.
  void owedInto(TurnInput& in) {
    namespace tx = nimbus::orch::tx;
    bool carry = engine_->unloaded() || importPending_;
    for (const NoticeRow& r : owed_) {
      if (!owes(r.id)) continue;   // after the reload: on storage, or shown in RAM this boot
      const std::string note = noticeNoteText(r.text, r.at, r.tzMinutes, cfg_.dayStartMin, r.outside);
      if (!carry) {
        const Status st = appendNote(*engine_, note, r.at, tx::NoteClass::Notice, r.id);
        if (st.ok() || st.err == tx::Err::TooLarge) continue;   // stored or held in RAM; TooLarge: on the card
        carry = true;
      }
      in.noteRows.resize(in.notes.size(), 0);   // the facts before it mirror no row
      in.notes.push_back(note);
      in.noteRows.push_back(r.id);
    }
  }

  // Lane E2-CON1: which connector is left out for now, or works again: once, in the owner's own chat.
  void tellConnectors() {
    if (!d_.connectors || !ownerChat() || !who_.owner) return;
    const uint32_t now = (uint32_t)d_.platform->nowEpoch();
    for (char line[256]; connectorWatch.owed(d_.connectors, now, line); connectorWatch.told(now))
      if (!sendDevice(cfg_.chatId, line, false)) return;   // owed until the channel took it
  }
  // After a turn ran: the unloaded line, the park, the breaker, the progress line and the usage.
  void turnDone(const ChatMessage& msg, const TurnOutcome& out, bool person) {
    const OwnerLine k = engine_->unloaded() ? unloadedKind() : OwnerLine::None;
    if (k != OwnerLine::None)
      (void)sendDevice(cfg_.chatId, d_.ownerLineWords ? d_.ownerLineWords(k) : std::string(ownerLineText(k)), false);
    if (railNotes_) (void)sendDevice(cfg_.chatId, railKeptLine(railNotes_, ownerChat() && who_.owner), false);   // E2-SML3
    tellConnectors();
    noteHead(msg, out);   // E2-FIX14: the shared park learns what the head answered
    settleRouter(out);    // E2-Z6 G30
    breaker_.spent(person, out.end.microUsd, d_.platform->nowMs());
    if (reporter_) reporter_->close(d_.platform->nowMs(), out.delivered);   // "Done." only with a reply (E2-COPYA)
    if (d_.usage) d_.usage(out);
    // G04: engine 1's raise-once check over the reply as it left. Lane E2-CCH2: every turn of the chat shows the open
    // questions, so every one may ask one; only a person's words can drop or reopen one.
    if (d_.observeOpenQ && who_.owner && out.delivered)
      d_.observeOpenQ(personTrigger(msg.trigger) ? msg.text : std::string(), shown_.empty() ? out.text : shown_);
  }

  // A compaction of this chat now (/compact): the driver's manual run, stepped here until it has
  // answered (the driver tells the chat its one line through sendPart). Busy while one is queued.
  // E2-Z15 item 10: `started` runs once the run really starts (the request taken), never on a refusal.
  Status compactNow(const std::function<void()>& started = nullptr) {
    namespace tx = nimbus::orch::tx;
    if (!engine_ || !driver_) return Status::fail(tx::Err::InvalidArgument, "plain::ChatBinding::compactNow");
    if (engine_->unloaded()) return Status::fail(tx::Err::NotStored, "plain::ChatBinding::compactNow.unloaded");
    if (busy_ || !driver_->requestManual()) return Status::fail(tx::Err::Busy, "plain::ChatBinding::compactNow");
    if (started) started();
    Status st;
    for (uint32_t i = 0; i < kCompactManualRequests + 2 && driver_->manualPending(); ++i) {
      IdleCtx ctx;
      ctx.now = d_.platform->nowEpoch();
      ctx.nowMs = d_.platform->nowMs();
      ctx.clockSet = ctx.now != 0;
      IdleOutcome o;
      try {
        st = engine_->idle(ctx, o);
      } catch (const std::bad_alloc&) {
        st = Status::fail(tx::Err::TooLarge, "plain::ChatBinding::compactNow.memory");
      }
      if (!st.ok()) break;
    }
    return st;
  }

  // Lane E2-P-HOST1: a compaction queued for the host's idle step (engine()->idle runs it); false while
  // one is queued or before boot. compactNow() is the device's form, stepped at once.
  bool requestCompaction() { return engine_ && driver_ && driver_->requestManual(); }

  // The head's budget with the owner's settings (G12): the marks its conversation is summarized by.
  Status ownersMarks(nimbus::orch::tx::EngineSettings& set, nimbus::orch::tx::HeadBudget& b) const {
    set = d_.e2Settings ? nimbus::orch::tx::clampSettings(d_.e2Settings()) : nimbus::orch::tx::EngineSettings{};
    return nimbus::orch::tx::budgetFor(headKey(), cfg_.profile, set, b);
  }
  // What /budget shows (rulings 105 and 106): the fixed part as this chat composes it now, the
  // summary and the transcript after it, the marks and the settings, in tokens.
  Status budgetView(BudgetView& out) {
    namespace tx = nimbus::orch::tx;
    if (!engine_ || !engine_->head() || !engine_->digests())
      return Status::fail(tx::Err::InvalidArgument, "plain::ChatBinding::budgetView");
    tx::HeadBudget b;
    tx::EngineSettings set;
    Status st = ownersMarks(set, b);
    if (!st.ok()) return st;
    const TurnCtx t = turnCtx();
    TurnSetup ts;
    if (!(st = setup(t, ts)).ok()) return st;
    ts.facts.turn = &t;
    SystemBlocks sys;
    std::vector<ToolSpec> tools;
    if (!(st = composeSystem(ts.facts, sys)).ok() || !(st = toolManifest(ts.facts, tools)).ok()) return st;
    BudgetViewIn in;
    in.budget = &b;
    in.system = &sys;
    in.tools = &tools;
    in.live = engine_->digests();
    in.arena = arena_.get();
    in.thru = engine_->head()->thru;
    in.settings = set;
    return plain::budgetView(in, out);
  }

  // Lane E2-NTC1: what the device itself told this chat's person, appended to its transcript between its turns as a
  // Notice note with its time (plain/notices.h noticeNoteText), mirroring day-stream row `row` (0: none). Busy while a
  // turn runs, before boot, while the stored conversation is not loaded or its import is still owed; NotStored when
  // the note is only held in RAM (the card refused it: shown, not delivered). Not ok: the caller keeps the chat due.
  Status appendNotice(const std::string& words, uint64_t at, int16_t tzMinutes, uint64_t row, bool outside) {
    namespace tx = nimbus::orch::tx;
    if (!engine_ || busy_ || engine_->unloaded() || importPending_) return Status::fail(tx::Err::Busy, "plain::appendNotice");
    if (words.empty()) return Status::fail(tx::Err::InvalidArgument, "plain::appendNotice");
    const Status st =
        appendNote(*engine_, noticeNoteText(words, at, tzMinutes, cfg_.dayStartMin, outside), at, tx::NoteClass::Notice, row);
    return st.ok() && row && !noticeDelivered(row) ? Status::fail(tx::Err::NotStored, "plain::appendNotice") : st;
  }
  // Is the note of notice row `id` on storage (the log's delivered set: head.json n_rows and the lines after it)?
  bool noticeDelivered(uint64_t id) const {
    const nimbus::orch::tx::TxLog* log = engine_ ? engine_->deps().log : nullptr;
    return log && log->delivered(id);
  }
  // Is notice row `id` owed to this conversation: not on storage and not shown in RAM this boot (a held or a given-up
  // note is shown: never carried twice, never in the way; after a restart it is owed again, once)?
  bool owes(uint64_t id) const { return !noticeDelivered(id) && !noticeInRam(id); }
  // E2-NTC1: what the device told this chat that it may owe (plain::noticesToReplay), for the next turn(): appended
  // before the message once the stored conversation is loaded (turn() reloads it first), else carried as that turn's
  // notes after the message, so the turn that answers never misses them. Kept for owedAfter(owedRows()).
  void owe(std::vector<NoticeRow> rows) { owed_ = std::move(rows); }
  const std::vector<NoticeRow>& owedRows() const { return owed_; }
  // After a turn returned, whatever way (Busy, before boot, moved, a report run before, held, the breaker, a refused
  // note): how many rows of `owed` are owed still. The device keeps the chat due while any is (turnWithNotes).
  size_t owedAfter(const std::vector<NoticeRow>& owed) const {
    size_t left = 0;
    for (const NoticeRow& r : owed) left += owes(r.id);
    return left;
  }
  // Lane E2-SCHED: this chat as the sink of a reminder or routine fire (plain::deliverHeld): its
  // channel's delivery and a routine device note appended to its transcript between its turns.
  OwnerSink ownerSink() {
    OwnerSink s;
    s.chatKey = cfg_.chatKey;
    s.chatId = cfg_.chatId;
    s.deliver = [this](const DeliverInput& in, DeliverOutcome& out) {
      const Status st = deliverReply(in, out);
      // E2-FIX14: a note the outbound screen withheld is done with, as engine 1 drops it once; never
      // retried (a retry would ask the screen again and could send it on a classifier outage).
      if (withheld_ && in.text && !in.text->empty()) out.sent = out.replyDone = true;
      return st;
    };
    s.append = [this](const std::string& note, uint64_t at) {
      if (!engine_ || busy_) return Status::fail(nimbus::orch::tx::Err::Busy, "plain::ChatBinding::ownerSink.append");
      return appendOwnerNote(*engine_, note, at);
    };
    s.recheck = d_.heldRecheck;   // E2-Z17 G102: a long-held routine note's staleness check (null: as stored)
    if (d_.recordFire) s.shown = [this](const HeldNote& n, bool fresh) { fireShown(n, fresh); };
    return s;
  }

  // Lane E2-SCHED: one routine fire over this chat's parts (plain::runRoutine): the platform, the
  // transport, the card, the shared registry (runRoutine cuts it to the routine's tools), this
  // chat's dispatch and setup (pinned notes, the money guard's cost), the suppression seam, and
  // the head `model` on this chat's provider ("" = this chat's head). The caller sets held,
  // quiet, tzMinutes and head.tainted.
  RoutineDeps routineDeps(const std::string& model) {
    refreshWho();   // G60
    RoutineDeps r;
    r.platform = d_.platform;
    r.transport = d_.transport;
    r.files = d_.files;
    r.reg = d_.registry;
    r.dispatch = [this](const ToolCall& c, const TurnCtx& t) { return dispatchCall(c, t); };
    r.setup = [this](const TurnCtx& t, TurnSetup& out) { return fireSetup(t, out); };
    r.head = turnCtx();
    r.head.trigger = Trigger::Routine;
    if (!model.empty()) {
      r.head.model = model;
      r.head.dialect = slotDialect(cfg_.provider, model, cfg_.dialect);   // E2-R8a: a selector's own upstream
    }
    r.moreHooks = [](PlainHooks& h) { (void)installSuppression(h); };
    r.owner = ownerSink();
    r.loopDeadlineS = d_.loopDeadlineS ? d_.loopDeadlineS() : 0u;   // E2-PAR1
    // E2-PAR1 rework: the fire paces as this chat's turns do, and acknowledges a message that arrives meanwhile
    // through the device's hook as a turn no person started (no typing, no line).
    r.pace = d_.pace;
    r.pendingSpend = pendingInLedgerCounts();   // E2-LAT2: as this chat's turns
    r.paidHeld = d_.paidHeld;                   // E2-SML3: and stops where a limit does
    r.ranAfterOutside = d_.ranAfterOutside;
    if (d_.fireAck)
      r.ack = d_.fireAck;   // par2-4: the device's own, whatever the routine's chat
    else if (d_.onProgress)
      r.ack = [this] {
        ProgressEvent e;
        e.person = false;
        e.nowMs = d_.platform->nowMs();
        d_.onProgress(e);
      };
    return r;
  }

  // Review R8: a routine or wake-up fire on this chat while the head is held: it starts on the stand-in (engine
  // 1's start-past covers every turn), with no line and no latch of its own.
  void standInRoutine(RoutineDeps& r) {
    r.startPast = heldAsk(r.head.model);
    if (d_.fallbacks)
      r.failover = [this](const FailoverAsk& ask, std::vector<FailoverTarget>& out) {
        failoverTargets(ask, out, /*stable=*/false);   // a fire's requests mark 5 minutes (fireSetup)
      };
  }

  // The reply as it left in the last turn, after the owner's output rules ("" when no reply went
  // out, or when no rule is bound: the model's text is what left). E2-FIX14: the chat's history row.
  const std::string& shownReply() const { return shown_; }
  // The last turn's reply was told as it went out (ChatBindingDeps::replied).
  bool replyTold() const { return replyTold_; }
  // The outbound screen withheld the last turn's reply (nothing of it was sent).
  bool replyWithheld() const { return withheld_; }

  // The head of a message: true when every update id of `src` was already taken into this chat
  // (a re-served update after a restart: acked, never answered again).
  bool allSeen(const std::vector<uint64_t>& src) const {
    if (!d_.seen || !d_.seen->ready() || src.empty()) return false;
    for (uint64_t id : src)
      if (!d_.seen->seen(cfg_.chatId, id)) return false;
    return true;
  }

  // The turn's text and the device's facts beside it. NotFound: a report turn with nothing to tell in a turn (each result says
  // why: FreshResult::fate). Busy: no memory to read the results' notes: they wait.
  // Lane E2-INT630: `in.stored`, the files this conversation holds or is about to: the message's own, those of a report turn's
  // results, and for a person's message those of the results that wait for their report turn here. They render no file list anew.
  Status takeText(const ChatMessage& msg, TurnInput& in) {
    in.notes = msg.notes;
    in.text = msg.text;
    in.stored = msg.stored;
    if (personTrigger(msg.trigger) && d_.jobs) d_.jobs->parkedFiles(cfg_.chatId, in.stored);
    try {
      if (msg.reports && !takeReports(*msg.reports, msg.standIn, in)) return Status::fail(nimbus::orch::tx::Err::NotFound, "plain::ChatBinding::turn.told");
    } catch (const std::bad_alloc&) {
      return Status::fail(nimbus::orch::tx::Err::Busy, "plain::ChatBinding::turn.memory");
    }
    if (msg.closed) in.notes.push_back(texts::device_notes::kClosedHere);
    return Status::success();
  }
  static void refusedReports(const ChatMessage& msg, uint32_t refused) {
    for (size_t i = 0; refused; ++i, refused >>= 1)
      if (refused & 1u) (*msg.reports)[i].fate = agent::JobEngine::FreshResult::Fate::Raw;
  }
  // Lane E2-RPT2: each result is judged by itself, whatever it comes with. Its note is stored once: one whose turn was cut short
  // is named again by the device's line behind it, and that line is the count of its second try.
  bool takeReports(std::vector<agent::JobEngine::FreshResult>& results, bool standIn, TurnInput& in) {
    using Fate = agent::JobEngine::FreshResult::Fate;
    namespace dn = texts::device_notes;
    std::string again;
    uint32_t notes = 0;   // the new ones
    bool any = false;
    for (agent::JobEngine::FreshResult& f : results) {
      bool before = false;
      uint64_t inView = 0;
      f.fate = fateOf(f.tag, before, inView);
      in.reports.emplace_back();   // its place, in a refusal's bit too (TurnOutcome::reportsRefused)
      if (f.fate != Fate::InTurn) {
        agent::hlog::logf("plain(%s): the report of %s %s", cfg_.chatId.c_str(), f.tag.c_str(),
                          f.fate == Fate::Told ? "is in the conversation already: not run again" : "goes out as it is");
        continue;
      }
      any = true;
      in.stored.insert(in.stored.end(), f.saved.begin(), f.saved.end());
      if (before) again += texts::stubs::kAgentId + f.tag;
      if (inView) in.untold = in.untold ? std::min(in.untold, inView) : inView;
      else in.reports.back() = " ", ++notes;   // its text below
    }
    const uint32_t room = notes ? reportRoom(standIn) / notes : 0;
    for (size_t i = 0; i < results.size(); ++i)
      if (!in.reports[i].empty()) in.reports[i] = agentReportNote(results[i], room);
    if (!again.empty()) in.notes.push_back(dn::kReportAgain + again + dn::kReportAgainEnd);
    return any;
  }

  // The room of one turn's new results together, in equal parts (each at least the 3,500 B of the raw form): a sixth of what the
  // conversation holds before a summary, and no more than a quarter less the reports that it holds already. With two of 7 KB at every
  // third message a small head's conversation was summarized at up to 27 messages in a row; with a sixth for each turn, and a report at
  // every message, the turns that always stay filled the mark (review W8).
  // `standIn`: the head is held and the turn starts on its first open fall-back: the smaller mark of the two counts, for its request
  // may hold less (review W9).
  uint32_t reportRoom(bool standIn) {
    namespace tx = nimbus::orch::tx;
    tx::EngineSettings set;
    tx::HeadBudget b;
    if (!ownersMarks(set, b).ok()) return 0;
    uint32_t high = b.marks.high;
    std::vector<FailoverTarget> to;
    if (standIn && d_.fallbacks) failoverTargets(heldAsk(cfg_.model), to);
    if (!to.empty() && tx::budgetFor(tx::HeadKey{to[0].provider, to[0].model, to[0].head.routed}, cfg_.profile, set, b).ok())
      high = std::min(high, b.marks.high);
    uint32_t held = 0;
    tx::ArenaEntry e;
    tx::Item it;
    for (size_t i = arena_ ? arena_->count() : 0; i-- > 0;)
      if (arena_->header(i, e).ok() && e.kind == tx::ItemKind::DeviceNote && engine_->head() && e.q > engine_->head()->thru &&
          arena_->get(i, it).ok() && it.note == tx::NoteClass::Agent)
        held += it.x.size();
    const uint32_t shared = high / 4;
    return std::min(high / 6, shared > held ? shared - held : 0);
  }

  // What becomes of the result of job `tag`, by the conversation in RAM. `before`: a turn had it and did not tell it; `inView`:
  // the q of its note where no summary covers it (0: it is stored anew). Of the turns that had it (its note, or the line that names it again):
  //   one with a delivery told it (the boot that sends a stored answer stores one too): a result whose job was not marked before a
  //     restart is not told a second time. Nothing else is a proof: an answer that was only stored may have reached nobody (review
  //     R2, R3);
  //   one a limit of the owner's stopped before any reply told nothing (lane E2-UNA2, review Z1) and does not count: the result is
  //     told when a turn may run again, however often a limit came between;
  //   one that ended by itself and told nobody (a blank answer, one the channel refused, a failed provider, the rounds used up)
  //     sends it out as it is (lane E2-RPT2);
  //   one a restart cut runs again, once (lane E2-EVP2: the boot only closes it). Cut twice it goes out as it is: a report turn
  //     that brings the device down is not tried for ever.
  agent::JobEngine::FreshResult::Fate fateOf(const std::string& tag, bool& before, uint64_t& inView) const {
    namespace tx = nimbus::orch::tx;
    using Fate = agent::JobEngine::FreshResult::Fate;
    tx::ArenaEntry e;
    tx::Item it;
    TurnEnds ends;
    int cuts = 0;
    for (size_t i = arena_ ? arena_->count() : 0; i-- > 0;) {
      if (!arena_->header(i, e).ok() || !readFor(e.kind) || !arena_->get(i, it).ok()) continue;
      ends.see(it, e.turn);
      const bool note = noteOf(it, tag);
      if (!note && !namedAgain(it, tag)) continue;
      if (e.turn == ends.told) return Fate::Told;
      if (e.turn == ends.silent) return Fate::Raw;
      before = true;
      if (note && engine_->head() && e.q > engine_->head()->thru) inView = e.q;
      if (e.turn != ends.limited && ++cuts == 2) return Fate::Raw;
    }
    return Fate::InTurn;
  }
  // Of the turns behind a place, read backward: the newest that told, that ended by itself and told nobody, that a limit stopped.
  // The boot's closing of a cut one is no end.
  struct TurnEnds {
    uint32_t told = 0, silent = 0, limited = 0;
    void see(const nimbus::orch::tx::Item& it, uint32_t turn) {
      using K = nimbus::orch::tx::ItemKind;
      if (it.kind == K::Delivery) told = turn;
      else if (it.kind == K::TurnEnd && it.end.cause != kCauseClosed) (it.end.cause == kCausePaused ? limited : silent) = turn;
    }
  };
  // The first line of an agent note names its job
  // ("[agent report] <name> id=<tag>[ failed][ saved whole as <file>][ file <file>]...[ on <provider>/<model>...]",
  // agentReportNote): the device wrote it, and the first " id=" is its own, for a name holds no '=' and no line's end (review R9). A
  // helper's words stand behind it, inside the fence, and the names it gave its files behind the tag.
  static bool noteOf(const nimbus::orch::tx::Item& it, const std::string& tag) {
    namespace dn = texts::stubs;
    if (it.kind != nimbus::orch::tx::ItemKind::DeviceNote || it.note != nimbus::orch::tx::NoteClass::Agent) return false;
    const std::string want = dn::kAgentId + tag;
    size_t at = it.x.find(dn::kAgentId);
    if (at == std::string::npos || it.x.compare(at, want.size(), want) != 0) return false;
    at += want.size();
    return it.x[at] == '\n' || it.x.compare(at, sizeof dn::kAgentFailed - 1, dn::kAgentFailed) == 0 ||
           it.x.compare(at, sizeof dn::kAgentSaved - 1, dn::kAgentSaved) == 0 ||
           it.x.compare(at, sizeof dn::kAgentFile - 1, dn::kAgentFile) == 0 ||
           it.x.compare(at, sizeof texts::tool_results::kAgentOn - 1, texts::tool_results::kAgentOn) == 0;   // lane E2-SUB1
  }
  static bool namedAgain(const nimbus::orch::tx::Item& it, const std::string& tag) {
    if (it.kind != nimbus::orch::tx::ItemKind::DeviceNote || it.x.rfind(texts::device_notes::kReportAgain, 0) != 0) return false;
    const std::string want = texts::stubs::kAgentId + tag;
    const size_t at = it.x.find(want);
    return at != std::string::npos && (it.x[at + want.size()] == ' ' || it.x[at + want.size()] == '.');
  }
  // Lane E2-RPT2 (review W3): the results that this report turn had are all told, by the ledger of the jobs. Its answer never left, for
  // the chat could not start, and they went out as they are meanwhile.
  bool resultsTold(uint32_t turn) const {
    namespace tx = nimbus::orch::tx;
    const std::string id = texts::stubs::kAgentId;
    tx::ArenaEntry e;
    tx::Item it;
    bool any = false;
    for (size_t i = 0; i < arena_->count(); ++i) {
      if (!arena_->header(i, e).ok() || e.turn != turn || e.kind != tx::ItemKind::DeviceNote || !arena_->get(i, it).ok()) continue;
      const bool note = it.note == tx::NoteClass::Agent;   // its first line's one tag, else every one that the device's line names again
      if (!note && it.x.rfind(texts::device_notes::kReportAgain, 0) != 0) continue;
      for (size_t at = it.x.find(id); at != std::string::npos; at = note ? std::string::npos : it.x.find(id, at)) {
        at += id.size();
        if (!d_.jobs->reported(it.x.substr(at, it.x.find_first_of(" .\n", at) - at))) return false;
        any = true;
      }
    }
    return any;
  }
  static bool readFor(nimbus::orch::tx::ItemKind k) {
    using K = nimbus::orch::tx::ItemKind;
    return k == K::DeviceNote || k == K::Delivery || k == K::TurnEnd;
  }
  // The newest notice of row `row` in RAM. 0: none; 1: stored on the card; -1: held in RAM (the card refused it).
  int noticeInRam(uint64_t row) const {
    namespace tx = nimbus::orch::tx;
    tx::ArenaEntry e;
    tx::Item it;
    for (size_t i = arena_ && row ? arena_->count() : 0; i-- > 0;)
      if (arena_->header(i, e).ok() && e.kind == tx::ItemKind::DeviceNote && arena_->get(i, it).ok() &&
          it.note == tx::NoteClass::Notice && it.m == row)
        return (e.flags & tx::kItemNotStored) ? -1 : 1;
    return 0;
  }

  // Lane E2-FIX13: does the conversation in RAM hold this message as a person's item already (its
  // day-stream row `m`, or one of its update ids)? A message kept during the read-in and answered
  // before a restart is found here, so it is not answered a second time.
  bool holdsMessage(const std::vector<uint64_t>& src, uint64_t m) const {
    namespace tx = nimbus::orch::tx;
    if (!arena_) return false;
    tx::Item it;
    for (size_t i = arena_->count(); i-- > 0;) {
      tx::ArenaEntry e;
      if (!arena_->header(i, e).ok() || e.kind != tx::ItemKind::User || !arena_->get(i, it).ok()) continue;
      if (m && it.m == m) return true;
      for (uint64_t a : it.src)
        for (uint64_t b : src)
          if (a && a == b) return true;
    }
    return false;
  }

 private:
  // Lane E2-SML2: the row of a scheduled message: the text under the owner's output rules and the stop line, the words
  // the person got. No text when the outbound screen withheld it in this run; in a later one nobody knows whether it
  // did, so a chat the screen judges (never an admin's) gets none: a row never says a withheld text was delivered.
  void fireShown(const HeldNote& n, bool fresh) const {
    std::string words;
    const bool left = fresh ? !withheld_ : who_.owner || !d_.replyScreen;
    if (!n.text.empty() && left) words = d_.replyFilter ? d_.replyFilter(cfg_.chatId, n.text) : n.text;
    if (!n.stop.empty()) words += (words.empty() ? "" : "\n") + stopLine(n.stop);
    if (!words.empty()) d_.recordFire(cfg_.chatId, words, n.id);
  }
  // G60: this chat's person from the host's tenant table; the chat id stays the binding's own.
  void refreshWho() {
    if (!d_.principalFor) return;
    nimbus::orch::Principal p = d_.principalFor(cfg_.chatId);
    if (p.valid()) who_ = std::move(p);   // an empty answer keeps the role default
  }
  void say(const char* line) const {
    if (d_.log) d_.log(std::string(line));
  }
  // The owner's line for an unloaded turn, naming the true cause (E2-FIX3, ruling 116); null while the import still
  // runs (the owner's copy pass, E2-COPYA: it says nothing until the import fails).
  OwnerLine unloadedKind() const {
    if (importStuck()) return OwnerLine::ImportStuck;
    if (provisional_ && numberUnread_) return OwnerLine::NumberUnread;   // E2-Z40: the card is back, the number is not
    return importPending_ && cardAnswered_ ? OwnerLine::None : OwnerLine::NotLoaded;
  }
  // Every binding boot needs is there.
  bool bound() const {
    const Platform* p = d_.platform;
    const bool clock = p && p->nowMs && p->delayMs && p->nowEpoch;
    const bool memory = p && p->allocLarge && p->freeLarge;
    return clock && memory && d_.transport && d_.files && d_.registry && !cfg_.model.empty() && !cfg_.provider.empty() &&
           !cfg_.host.empty();
  }
  // Only the chat's own key (generation 0) takes the earlier engine's history: a conversation
  // that /clear started (<chat>_c<n>, E2-CHAT) begins empty, and the import never fills it. E2-CARD1
  // (CUM-1037): nor a start that did not reach the card holding it (ChatBindingDeps::importHeld).
  bool importRunsHere() const {
    if (!d_.oldEngine || cfg_.chatKey != cfg_.chatId) return false;
    if (!d_.importHeld || !d_.importHeld()) return true;
    say("e2: the earlier engine's conversation waits for the card");
    return false;
  }
  // E2-MIG: tx::migrate for this chat before the engine opens its log. Digest 0 is asked of the
  // compaction rung (the summarizer) on the same transport.
  void migrateOld() {
    namespace tx = nimbus::orch::tx;
    const Status before = migrationStatus_;
    migrationRan_ = false;
    importPending_ = false;
    migrationStatus_ = Status::success();
    migration_ = tx::MigrationOutcome{};
    if (!importRunsHere()) return;
    // On the heap: the import runs deep on the device's poll task (the tg_poll stack gate, E2-FIX2B).
    std::unique_ptr<tx::MigrateDeps> mp(new (std::nothrow) tx::MigrateDeps());
    if (!mp) {
      migrationRan_ = true;
      migrationStatus_ = Status::fail(tx::Err::TooLarge, "plain::ChatBinding::migrateOld.memory");
      importPending_ = !(d_.noCard && d_.noCard());
      return;
    }
    tx::MigrateDeps& m = *mp;
    m.files = d_.files;
    m.chatKey = cfg_.chatKey;
    m.head = headKey();
    m.arena = arena_.get();
    m.ramFollows = true;   // RAM turns are stored after the import (PlainEngine::reopen renumbers them)
    m.now = d_.platform->nowEpoch();
    m.dayStartMin = cfg_.dayStartMin;
    m.digest0 = digest0Asker(compactDeps());
    m.bound = boundTools();
    if (!d_.oldEngine(m)) return;
    migrationRan_ = true;
    const uint32_t t0 = d_.platform->nowMs();
    migrationStatus_ = tx::migrate(m, migration_);
    migrationMs_ = d_.platform->nowMs() - t0;
    if (importSettled()) return;
    say("e2: the earlier engine's conversation was not imported this time");
    const bool noCard = d_.noCard && d_.noCard();   // no card at all: RAM by design, nothing to hold for
    importPending_ = !noCard && migrationStatus_.err != tx::Err::InvalidArgument;
    const bool same = !before.ok() && before.err == migrationStatus_.err &&
                      std::string(before.where ? before.where : "") == (migrationStatus_.where ? migrationStatus_.where : "");
    sameFailures_ = same ? sameFailures_ + 1 : 1;
    std::vector<std::string> names;
    cardAnswered_ = d_.files->list(tx::kTxRoot, names);   // the card answers: the cause is the import
    if (importStuck()) say("e2: the earlier engine's conversation fails to import the same way: the owner is offered /clear");
  }
  // The import answered Done; or (E2-REP1) it stopped because its summarizer's provider is held (nothing
  // sent): it is pending and waits, the provider's cause, never the import's (not counted toward importStuck).
  bool importSettled() {
    if (migrationStatus_.ok()) {
      sameFailures_ = 0;
      return true;
    }
    if (migrationStatus_.err != nimbus::orch::tx::Err::Busy) return false;
    say("e2: the earlier engine's conversation waits for its summarizer's provider: nothing sent");
    importPending_ = !(d_.noCard && d_.noCard());
    return true;
  }
  // RB-TG1: the chat's taken updates from the filled arena and head.json's high water.
  void rebuildSeen() {
    if (!d_.seen || !d_.seen->ready() || !engine_->head()) return;
    if (!nimbus::orch::rebuildSeen(*d_.seen, cfg_.chatId, *engine_->head(), *arena_).ok())
      say("e2: seen-index rebuild refused");
  }
  // The hooks and every seam the binding installs on them.
  Status installSeams() {
    hooks_.reset(new PlainHooks());
    (void)installSuppression(*hooks_);
    RailsDeps rails;
    rails.pending = d_.railPending;
    rails.registry = d_.registry;
    rails.samePerson = d_.samePerson;
    rails.app = d_.appTool;
    rails.dropped = d_.droppedLately;
    rails.marked = d_.listsMarked;
    rails.noted = [this](const TurnCtx& t, const ToolCall& c, bool kept) { railNoted(t, c, kept); };
    Status st = installRails(*hooks_, rails);
    if (st.ok()) {
      driver_.reset(new CompactDriver(compactDeps()));
      st = installCompaction(*hooks_, *driver_);
    }
    if (st.ok() && d_.progress.send) {
      reporter_.reset(new ProgressReporter(d_.progress));
      st = installProgress(*hooks_, *reporter_, d_.platform->nowMs);   // a copy: no lambda of the same signature wrapping it
    }
    if (st.ok()) st = installTruth(*hooks_, truthDeps());   // E2-Z6 G35: engine 1's check on every reply
    if (st.ok()) st = installResume(*hooks_, resumeDeps());   // E2-FIX12: the device binding never installed it
    return st;
  }
  // Lane E2-SML3: the notes the rails keep for approval in a turn nobody writes are said at its end (turnDone).
  void railNoted(const TurnCtx& t, const ToolCall& c, bool kept) {
    if (d_.railNoted) d_.railNoted(t, c, kept);
    railNotes_ += kept && c.name == "note" && (t.trigger == Trigger::Routine || t.trigger == Trigger::AgentResult);
  }
  // E2-Z6 G35: the truth check's deps: this chat's arena and stored receipts, the registry's names, the
  // progress line's clock, enforce with no move to shadow.
  TruthDeps truthDeps() {
    TruthDeps t;
    t.mode = TruthMode::Enforce;
    t.allowShadow = false;
    t.arena = arena_.get();
    t.probe = d_.truthProbe;
    t.state = d_.truthState ? d_.truthState : &truthState_;
    t.save = d_.truthSave;
    t.askingCtx = this;
    t.asking = [](void* b) { static_cast<ChatBinding*>(b)->tellReply(); };
    t.older = recentFromLog(*d_.files, cfg_.chatKey);
    nimbus::orch::ToolRegistry* reg = d_.registry;
    t.resolves = [reg](const std::string& name) { return reg->has(reg->resolveName(name)); };
    t.progress = reporter_.get();
    t.nowMs = d_.platform->nowMs;
    t.ownerCtx = this;
    t.ownerChat = [](const void* b) {
      const ChatBinding& me = *static_cast<const ChatBinding*>(b);
      return me.ownerChat() && me.who_.owner;
    };
    return t;
  }
  // E2-FIX12: the crash resume runs after the chat is loaded; its own failure (a send the channel
  // refused, a resumed run that failed) leaves the turn open for a later boot and never keeps the
  // chat from starting.
  bool onlyResumeFailed(const Status& st) const {
    return resumeRan_ && engine_ && st.err == resume_.status.err && st.where == resume_.status.where;
  }
  // Lane E2-FIX12: the seam's deps, read when it runs (the engine exists by then: boot runs it).
  ResumeDeps resumeDeps() {
    ResumeDeps r;
    r.log = log_.get();
    r.arena = arena_.get();
    r.head = [this] { return engine_ ? engine_->head() : nullptr; };
    r.runTurn = [this](const TurnInput& in, TurnOutcome& out) { return resumeTurn(in, out); };
    // E2-FIX14: what the resume sends passes the owner's output rules and the outbound screen.
    r.deliver = [this](const DeliverInput& in, DeliverOutcome& out) {
      const Status st = deliverRecorded(in, out);
      if (withheld_ && in.text && !in.text->empty()) out.sent = out.replyDone = true;   // dropped once, as engine 1
      return st;
    };
    r.context = [this](TurnCtx& out) {
      out = turnCtx();
      return Status::success();
    };
    r.now = d_.platform->nowEpoch;   // a copy: no lambda of the same signature wrapping it (the tg_poll stack gate)
    r.deviceName = d_.deviceName;
    r.memberLines = !ownerChat();   // E2-FIX610: a member's resumed turn gets the member's lines too, as turn()'s
    if (d_.jobs) r.toldElsewhere = [this](uint32_t turn) { return resultsTold(turn); };
    r.done = [this](const ResumeReport& rep) {
      resume_ = rep;
      resumeRan_ = true;
    };
    return r;
  }
  // The held head's start-past question for `model` (engine 1's class for the park's cause; a pause or a budget:
  // none).
  FailoverAsk heldAsk(const std::string& model) const {
    namespace orch = nimbus::orch;
    orch::ParkEntry e;
    const bool parked = parkEntryOf(cfg_.provider, d_.platform->nowMs(), e) && e.kind != orch::ParkKind::None;
    FailoverAsk ask;
    ask.provider = cfg_.provider;
    ask.model = model;
    ask.held = true;
    ask.heldClass = heldClassOf(parked ? e.kind : orch::ParkKind::None, !parked || (e.paused != 0));
    return ask;
  }
  // The chat is the owner's (his words, the episode's notice); no limitChat answer: it is (the hosted daemon).
  bool ownerChat() const { return limitChatOr(d_.limitChat, cfg_.chatId).owner; }
  // Lane E2-PARK1 (engine 1's startPastParkedHead): the held head's turn, set to start on the first fall-back
  // the owner's rules name for the cause; false when none is open now. The owner's chat gets the episode's
  // notice once, on the stand-in's reply: the refusal's reason as the provider gave it (E2-FIX11's safe form,
  // RAM only), the stand-in's model; told already (the refusal's own turn took it), or a pause: no line.
  bool standInFor(const ChatMessage& msg, TurnInput& in) {
    namespace orch = nimbus::orch;
    const uint32_t now = d_.platform->nowMs();
    orch::ParkEntry e;
    const bool parked = parkEntryOf(cfg_.provider, now, e) && e.kind != orch::ParkKind::None;
    FailoverAsk ask = heldAsk(cfg_.model);
    ask.photos = bringsPhotos(msg.parts);
    std::vector<FailoverTarget> to;
    if (d_.fallbacks) failoverTargets(ask, to);
    if (to.empty()) {
      say("e2: the head is held and no fall-back is open now: the message is not run");
      return false;
    }
    in.startPast = ask;
    // R13: the latch is taken only once the line went out (noteHead), so a failed stand-in reply keeps the notice.
    if (!parked || e.paused || e.noticed || msg.trigger != Trigger::Owner || !ownerChat()) return true;
    const HeldReasons::Reason r = heldReasons().of(cfg_.provider, e.httpStatus);
    // The owner's copy pass (E2-COPYA): the cause and its one step by the one cause decision (orch::refusalWordsFor:
    // "out of credit" only at HTTP 402 or the router's typed reason), the service's own words where the cause is not
    // known; the stored form as before the pass, with no provider words (E2-FIX11).
    const auto words = orch::refusalWordsFor(e.kind, e.cause, e.httpStatus, r.modelOnly);
    bool quoted = false;
    in.startLine = failoverLine(cfg_.provider, r.status, words, r.text, &quoted);
    if (quoted) in.startKept = failoverLine(cfg_.provider, r.status, words);
    in.startStored = failoverLineStored(cfg_.provider, ExchangeErr::KeyRefused, r.status, std::string(), to.front().model);
    startTold_ = true;
    return true;
  }
  // Lane E2-FIX14: after a turn, the shared park learns what the head answered (parkHead only).
  // E2-REP1: a re-check the head refused again gets engine 1's words by the park's latches (the short
  // answer once, then nothing), never the exchange's line a second time; any other re-check's line goes
  // out as it was.
  void noteHead(const ChatMessage& msg, const TurnOutcome& out) {
    if (!d_.parkHead) return;
    namespace orch = nimbus::orch;
    const std::string key = d_.key ? d_.key() : std::string();
    const uint32_t now = d_.platform->nowMs();
    const bool refusedAgain = probeTurn_ && out.parkHost && !out.switches;
    // R3: only the owner's chat takes the episode's notice: a member's or group's line never tells him.
    // E2-COPYA: told only when the head's refusal line reached him (not when its fallback failed too).
    noteHeadOutcome(cfg_.provider, key, out, msg.probe, /*told=*/!refusedAgain && ownerChat() && !out.parkUntold, now);
    if (startTold_ && out.delivered && !out.statusText.empty())   // R13: the stand-in's notice went out
      (void)orch::providerPark().noticeDue(cfg_.provider.c_str());
    startTold_ = false;
    if (heldStatus_.empty()) return;
    std::string line, kept;
    line.swap(heldStatus_);
    kept.swap(heldKept_);
    bool outside = heldOutside_;
    if (refusedAgain) {
      const orch::ParkVerdict v =
          orch::providerPark().peek(cfg_.provider.c_str(), orch::PaidSeam::Chat, orch::parkKeyFingerprint(key), now);
      if (!v.open) {
        kept.clear();
        outside = false;
        line = parkedLine(cfg_.provider, v, msg.trigger != Trigger::AgentResult, HeldChat{cfg_.chatId, ownerChat(), now},
                          &kept);
      }
    }
    if (!line.empty()) (void)sendDevice(cfg_.chatId, line, outside, "", kept.empty() ? nullptr : &kept);
  }
  // Lane E2-FIX14: the resume's one request passes engine 1's money gates first. Over the limit, parked or
  // paused, nothing is sent: the resume fails as a refused run does, the turn stays open for a later boot and
  // the device keeps its crash notice. A resume never takes the park's re-check. After it, the park learns
  // what the head answered, as after any turn.
  Status resumeTurn(const TurnInput& in, TurnOutcome& out) {
    namespace tx = nimbus::orch::tx;
    if (!engine_) return Status::fail(tx::Err::InvalidArgument, "plain::ChatBinding::resume");
    const std::string key = d_.key ? d_.key() : std::string();
    std::string why;
    if (d_.parkHead && headHeld(cfg_.provider, key, d_.overBudget && d_.overBudget(cfg_.provider), d_.platform->nowMs(), why)) {
      say(("e2: boot resume held, no request: " + why).c_str());
      return Status::fail(tx::Err::Busy, "plain::ChatBinding::resume.held");
    }
    // E2-PAR1 (review, missed): every progress event comes from a turn the engine runs, which enters through turn()
    // or here; a resumed turn is a person's only when its trigger says so (no typing for a resumed wake-up).
    personTurn_ = personTrigger(in.ctx.trigger);
    if (reporter_) reporter_->quiet(!personTurn_);
    const Status st = engine_->runTurn(in, out);
    // E2-FIX610: told as after turn(): a member's line never tells the owner of an episode, nor one that never went out.
    if (d_.parkHead)
      noteHeadOutcome(cfg_.provider, key, out, /*probe=*/false, /*told=*/ownerChat() && !out.parkUntold, d_.platform->nowMs());
    return st;
  }
  // After boot: one log line when the seam acted; a resumed turn's spend as any turn's; the device told.
  void afterResume() {
    namespace tx = nimbus::orch::tx;
    namespace intents = nimbus::orch::intents;
    if (resume_.action == intents::BootAction::None && resume_.status.ok()) return;
    const std::string line = "e2: boot resume: action=" + std::string(intents::bootActionSlug(resume_.action)) +
                             " turn=" + std::to_string(resume_.turn) + " answered=" + std::to_string(resume_.answered) +
                             " counted=" + std::to_string(resume_.counted ? 1 : 0) +
                             " status=" + tx::errSlug(resume_.status.err) +
                             (resume_.status.where ? std::string("@") + resume_.status.where : std::string());
    say(line.c_str());
    if (resume_.action == intents::BootAction::Resume) {
      breaker_.spent(/*person=*/true, resume_.outcome.end.microUsd, d_.platform->nowMs());
      if (d_.usage) d_.usage(resume_.outcome);
    }
    if (d_.resumed) d_.resumed(resume_);
  }
  Status fail(const Status& st) {
    engine_.reset();   // a failed boot leaves the binding unbooted, never half-booted
    return st;
  }

  // The skills index and the context skills (E2-OWN1, B3): each context skill rides whole in its own room after
  // the notes, in id order while the room holds it (contextFit); one that does not is listed in the index and read
  // when needed. Nothing is said in the chat: the Skills page shows which of the two it is.
  void skillFacts(const TurnCtx&, RequestFacts& facts) {
    if (!d_.skills) return;
    const ChatSkills s = d_.skills(who_);
    const std::vector<bool> rides = contextFit(s);
    std::string misfit, ride;
    for (size_t i = 0; i < s.context.size(); ++i) {
      if (rides[i]) ride += (ride.empty() ? "" : "\n") + s.context[i].block;
      else misfit += (misfit.empty() ? "" : "\n") + s.context[i].indexLine;
    }
    // A riding skill that did not fit is listed FIRST, so the index's own ceiling never cuts it (review skills-4):
    // the Skills page's "listed, read when needed" is then true.
    std::string index = misfit;
    if (!s.index.empty()) index += (index.empty() ? "" : "\n") + s.index;
    facts.contextSkills = ride;
    facts.skillsIndex = index;
    ridingBytes_ = ride.size();
    ridingKnown_ = true;
  }

  // The head's marks, arena size and guard cost. No price: refused (money fails closed).
  Status headFigures() {
    namespace tx = nimbus::orch::tx;
    Status st = tx::budgetFor(headKey(), cfg_.profile, budget_);
    if (!st.ok()) return st;
    arenaBytes_ = tx::arenaBytesFor(budget_);
    turnLong_ = ownerLongCache();   // a crash-resumed turn runs on the boot's read (no engine needed to price it)
    if (!priceHead()) return Status::fail(tx::Err::NotFound, "plain::ChatBinding::boot.price");
    return Status::success();
  }
  // How a cold request's prompt is billed on a head of dialect `d`: by the marks this turn's requests
  // carry (the head, a failover target and a router rung alike; review F2, F3), from the turn's one read.
  // `stable` false: a routine fire's engine (no stable prefix, 5-minute marks; fireSetup).
  ColdWrite coldWrite(Dialect d, bool stable = kStablePrefix) const {
    return coldWriteFor(d, longCacheMarks(stable, turnLong_));
  }
  // The owner's cache lifetime (E2-CCH1): 5 minutes unless he chose 1 hour; no settings hook: 5 minutes.
  bool ownerLongCache() const { return d_.e2Settings && d_.e2Settings().cacheMin == nimbus::orch::tx::kCacheMinLong; }
  // The head's price through the one lookup (the owner's and the router's prices included, lane
  // E2-PRC1), its guard cost and the spend-rate breaker's cap. Read at boot and again at every
  // turn's start, so an owner price edit reaches the next turn's caps (no restart). A cold
  // request's writes are priced at the turn's lifetime (turnLong_). False (nothing changed) when
  // nothing prices the head.
  bool priceHead() {
    HeadRates r;
    if (!slotRatesFor(cfg_.provider, cfg_.model, r)) return false;
    cost_ = guardCostFor(budget_, r, coldWrite(slotDialect(cfg_.provider, cfg_.model, cfg_.dialect)));
    breaker_.setSpendCap(nimbus::orch::spendRateCapMicro(
        cfg_.monthlyCeilingMicro, nimbus::orch::blendedTurnMicro(cost_.warmRequestMicroUsd, cost_.coldRequestMicroUsd)),
        d_.platform->nowMs());
    return true;
  }

  // Lane E2-PRC1: a compaction request's spend counts in the spend-rate breaker's hour, priced
  // through the one lookup like a turn's request. Compaction runs on the idle step, never inside a
  // turn, so the per-turn cap cannot see it; the breaker (unattended spend) and the monthly ceiling
  // (the ledger, compactUsage) do.
  void compactionSpent(const SummarizerRung& r, const nimbus::orch::TokenUsage& u) {
    HeadRates rates;
    if (!slotRatesFor(r.host, r.model, rates)) return;
    const HeadCost c = guardCostFor(nimbus::orch::tx::HeadBudget{}, rates);
    const RequestTokens t{u.promptTokens, u.completionTokens, u.cacheReadTokens, u.cacheWriteTokens, u.cacheWrite1hTokens};
    breaker_.spent(/*person=*/false, requestMicroUsd(c, t), d_.platform->nowMs());
  }

  uint64_t ceilingNow() const { return d_.monthCeilingMicro ? d_.monthCeilingMicro() : cfg_.monthlyCeilingMicro; }
  nimbus::orch::tx::HeadKey headKey() const { return nimbus::orch::tx::HeadKey{cfg_.provider, cfg_.model, cfg_.routed}; }
  // TurnCtx::host: a direct slot's API host, else the slot's name (HeadSlot::turnHost).
  std::string turnHost() const {
    return cfg_.provider == "custom" || cfg_.provider == "cumulo" ? cfg_.provider : cfg_.host;
  }

  TurnCtx turnCtx() const {
    TurnCtx c;
    c.chatKey = cfg_.chatKey;
    c.chatId = cfg_.chatId;
    c.turn = 0;   // the engine numbers the turn
    c.trigger = Trigger::Owner;
    c.host = turnHost();
    c.model = cfg_.model;
    c.dialect = cfg_.dialect;
    c.dayStartMin = cfg_.dayStartMin;
    c.profile = cfg_.profile;
    c.who = &who_;
    return c;
  }

  HeadEndpoint endpoint() const {
    HeadEndpoint e;
    e.host = cfg_.host;
    e.port = cfg_.port;
    e.tls = cfg_.tls;
    e.basePath = cfg_.basePath;
    e.routed = cfg_.routed;
    e.toolsVerified = cfg_.toolsVerified;
    e.key = d_.key ? d_.key : [] { return std::string(); };
    return e;
  }

  // The facts that ride in the owner's chat only: the connector line's (lane E2-C2) and his open questions (G04). Lane
  // E2-CCH2: in every turn of the chat, whoever caused it, for they stand ahead of the conversation in the provider's cache.
  void ownerFacts(RequestFacts& f) const {
    if (!who_.owner) return;
    if (d_.connectorFacts) f.connectors = d_.connectorFacts();
    // Lane E2-CON1: that a service refused the owner's key is read in no other chat, a second admin's neither.
    if (f.connectors.state == FoundState::KeyRefused && !ownerChat()) f.connectors.state = FoundState::NoKey;
    if (d_.openQuestions) f.openQuestions = d_.openQuestions();
  }
  // E2-PHO1: the host's photo caps with the owner's inline photo budget (earlier photos, kPhotoPlaceBytes each).
  ViewCapacity viewCapNow() const {
    if (!d_.viewCapacity.earlierCount || !d_.e2Settings) return d_.viewCapacity;
    return withPhotoBudget(d_.viewCapacity, d_.e2Settings().photosInView);   // plain/photo_caps.h
  }
  // A turn of the chat; `fire`: a routine's or a wake-up's own run, which shares nothing with the chat's requests.
  Status setup(const TurnCtx& t, TurnSetup& out, bool fire = false) {
    out.facts.reg = d_.registry;
    out.facts.admin = who_.owner;
    out.facts.timeZone = cfg_.timeZone;
    out.facts.version = cfg_.version;
    if (d_.directive) out.facts.directive = nimbus::orch::effectiveDirective(d_.directive());   // G05
    if (d_.pinnedNotes) out.facts.pinnedNotes = d_.pinnedNotes(who_);
    if (d_.voiceReplies) out.facts.voice = d_.voiceReplies() ? RequestFacts::Voice::On : RequestFacts::Voice::Off;   // G52
    if (d_.toolServersWaiting) out.facts.toolServersWaiting = d_.toolServersWaiting();
    if (d_.notHere && who_.owner) out.facts.notHere = d_.notHere();   // E2-HAB1
    if (d_.connectorsToAdd && who_.owner) out.facts.connectorsToAdd = d_.connectorsToAdd();   // E2-Z32
    if (!fire) ownerFacts(out.facts);
    skillFacts(t, out.facts);
    out.photo = d_.photo;
    out.photoSize = d_.photoSize;
    out.viewCap = viewCapNow();   // E2-Z35: the host's
    out.photosHeld = d_.photosHeld;
    out.photoInline = d_.photoInline;   // E2-PARK1
    out.dayStartMin = cfg_.dayStartMin;
    out.head = endpoint();
    // E2-FIX14: as nimbusd sends for the same model; E2-Z6 G31: a fire of its own thinks low, as on engine 1. Lane
    // E2-CCH2: a wake-up or a reminder in the chat thinks as the chat does (another effort loses the provider's cache).
    background_ = fire;   // E2-Z17 G31: a head the turn moves to thinks the same way
    out.head.effort = headEffortFor(cfg_.provider, t.model, providers::RoundKind::ToolRound, background_);
    out.head.connectors = d_.connectors;   // lane E2-P-CONN2: the turn's requests only, never the summarizer's
    out.head.ownersChat = d_.connectors && ownerChat();   // lane E2-CON1
    out.head.bearer = d_.bearer;
    out.wire = nullptr;   // wireFor(the head's dialect)
    out.storedRounds = cfg_.storedRounds;
    if (d_.e2Settings && personTrigger(t.trigger)) out.ceiling = ownerCeiling(d_.e2Settings());   // G12
    // E2-CCH1: the owner's cache lifetime (5 minutes unless he chose 1 hour; no settings hook: 5 minutes).
    out.longCache = turnLong_;   // E2-PRC1: the read the turn's price used (turn() or boot), never a second one
    out.cost = cost_;
    out.cost.monthCeilingMicroUsd = ceilingNow();   // E2-Z38: the turn's spend cap follows the monthly ceiling
    if (d_.moreSetup) d_.moreSetup(t, out);
    return Status::success();
  }
  // A routine or wake-up fire's setup (routineDeps): the chat's, priced again at the fire's start for its own
  // head and at the lifetime its requests mark. plain_unattended's engine carries no stable prefix, so a fire
  // marks 5 minutes whatever the owner chose for his chat, and it never passes turn(), so the price the last
  // person turn read may be stale (lane E2-PRC1, re-check of 3ded71bf4). No price for its head: the chat's.
  Status fireSetup(const TurnCtx& t, TurnSetup& out) {
    const Status st = setup(t, out, /*fire=*/true);
    if (!st.ok()) return st;
    out.longCache = false;
    HeadRates r;
    if (!slotRatesFor(cfg_.provider, t.model, r)) return st;
    out.cost = guardCostFor(budget_, r, coldWrite(t.dialect, /*stable=*/false));
    out.cost.monthCeilingMicroUsd = ceilingNow();
    return st;
  }

  // plain_rig.h's dispatch: the registry's answer as the model sees it. Arguments that are not a
  // JSON object reach the handler as an empty object.
  ToolOutput dispatchCall(const ToolCall& c, const TurnCtx& turn) {
    ToolOutput o = answerCall(c, turn);
    if (o.account && !(ownerChat() && who_.owner)) forOthers(c, o);
    return o;
  }
  // Lane E2-SML2, the one filter of the owner's account state in what a tool answers: in a chat that is not his (a
  // member's, a group, a second admin's) a marked text is replaced here, before it is stored, so the model, the
  // receipt, the stored result and every later turn hold the neutral words only. The cause goes to his log.
  void forOthers(const ToolCall& c, ToolOutput& o) const {
    if (o.others.empty()) {
      std::string name = c.name;   // through `more`: the tool it named
      if (d_.registry->isRouter(name)) {
        JsonDocument args;
        (void)deserializeJson(args, c.argsJson, DeserializationOption::NestingLimit(64));
        name = args["name"] | name.c_str();
      }
      o.others = nimbus::orch::ToolRegistry::unavailableText(name);
    }
    if (o.text == o.others) return;   // the tool chose this chat's words already (agent_start)
    hlog::accountHidden(cfg_.chatId, o.text);
    o.text.swap(o.others);
  }
  ToolOutput answerCall(const ToolCall& c, const TurnCtx& turn) {
    // To the return: what device.control's settings (E2-SET1) and the row of a sent text (E2-SML3) judge by.
    const DispatchTaint taint(turnTainted(turn), arena_.get(), engine_ ? engine_->digests() : nullptr, turn.outsideBefore);
    ToolOutput own;
    if (d_.turnTool && d_.turnTool(c, turn, own)) return own;   // E2-SRCH: search, view
    JsonDocument args;
    (void)deserializeJson(args, c.argsJson, DeserializationOption::NestingLimit(64));
    // A direct call spelled with '_' (mcp_x_y) reaches the registry's dotted name, as one through `more` does (E2-REP2).
    const std::string regName = d_.registry->resolveName(c.name);
    const std::string& name = regName.empty() ? c.name : regName;
    const nimbus::orch::ToolResult r = d_.registry->dispatch(name, args.as<JsonObjectConst>(), turn.who ? *turn.who : who_);
    ToolOutput o;
    o.id = c.id;
    o.name = c.name;
    o.isError = !r.success;
    o.text = r.success ? r.output : r.error;
    o.outside = d_.outside && d_.outside(name);
    o.told = r.code == nimbus::orch::kToolCodeAccountTold;
    o.account = o.told || r.code == nimbus::orch::kToolCodeAccount;   // E2-FIX610: set where the text is made
    if (o.account) o.others = r.success ? r.error : r.output;
    if (r.success) (void)deferredFromCode(r.code, o.deferred, o.deferredArg);   // E2-P-TOOLS: restart, head switch
    return o;
  }

  // E2-FIX5: the tools a stub, an omission line or an import note may name (registered now).
  nimbus::orch::tx::BoundTools boundTools() const { return plain::boundTools(d_.registry); }
  CompactDeps compactDeps() {
    CompactDeps c;
    c.platform = d_.platform;
    c.transport = d_.transport;
    c.log = log_.get();
    c.arena = arena_.get();
    c.files = d_.files;
    c.chatKey = cfg_.chatKey;
    c.chatId = cfg_.chatId;
    c.head = [this] { return engine_ ? engine_->head() : nullptr; };
    c.digests = [this] { return engine_ ? engine_->digests() : nullptr; };
    c.omittedThru = [this] { return engine_ ? engine_->omittedThru() : uint64_t(0); };
    c.rungs = [this](std::vector<SummarizerRung>& out) {
      out = cfg_.summarizers;
      if (out.empty()) {
        SummarizerRung r;
        r.endpoint = endpoint();
        r.host = cfg_.provider;
        r.model = cfg_.summarizerModel.empty() ? cfg_.model : cfg_.summarizerModel;
        r.dialect = slotDialect(cfg_.provider, r.model, cfg_.dialect);
        out.push_back(r);
      }
      // E2-REP1: each rung's effort from the output table's summary (Fold) row, as engine 1 sends it.
      for (SummarizerRung& r : out) r.endpoint.effort = headEffortFor(r.host, r.model, providers::RoundKind::Fold);
    };
    c.jobRunning = [](uint32_t) { return false; };   // no agent jobs on engine 2 yet
    c.park = [this](const SummarizerRung&) { say("e2: compaction rung refused its key or credit"); };
    // E2-REP1: the summarizer asks engine 1's gates as a turn does (parkHead): a rung whose provider is
    // parked, paused or over its monthly limit sends nothing. The park is read only (never the re-check);
    // the head's own key is the one the park knows, another rung's is not compared (fingerprint 0).
    if (d_.parkHead) c.held = [this](const SummarizerRung& r) { return summarizerHeld(r); };
    c.spent = [this](const SummarizerRung& r, const nimbus::orch::TokenUsage& u) {
      if (d_.compactUsage) d_.compactUsage(r.host, r.model, ledgerUsage(r.host, r.model, u));
      compactionSpent(r, u);
    };
    c.tell = [this](const std::string& chat, const std::string& text) { (void)sendDevice(chat, text, false); };
    c.ctl = d_.compactCtl;
    c.headKey = headKey();
    c.dayStartMin = cfg_.dayStartMin;
    c.searchBound = boundTools().search;
    // G12: the recent part and the summary budget the owner set; E2-OWN1: and the bytes this chat's riding skills
    // take, as the last turn composed them (none: the history mark is the base's).
    c.settings = [this] {
      nimbus::orch::tx::EngineSettings s = d_.e2Settings ? d_.e2Settings() : nimbus::orch::tx::EngineSettings{};
      // Second read: from the skills themselves when no request was composed yet (a restart), never 0 by default.
      if (!ridingKnown_ && d_.skills) {
        ridingBytes_ = ridingBytes(d_.skills(who_));
        ridingKnown_ = true;
      }
      s.contextSkillsBytes = (uint32_t)ridingBytes_;
      return s;
    };
    return c;
  }

  // E2-REP1: a summarizer rung whose provider is parked, paused or over its monthly limit sends nothing (the park
  // read only; the head's own key is the one the park knows). R9: a parked provider never, even while its
  // re-check is due or its probe is out.
  bool summarizerHeld(const SummarizerRung& r) {
    const std::string key = r.host == cfg_.provider && d_.key ? d_.key() : std::string();
    std::string why;
    // R9: a parked provider is never asked here, also while its re-check is due or its probe is out.
    nimbus::orch::ParkEntry e;
    if (parkEntryOf(r.host, d_.platform->nowMs(), e) && e.kind != nimbus::orch::ParkKind::None &&
        (e.seamMask & (1u << (uint8_t)nimbus::orch::PaidSeam::Chat)))
      why = r.host + " is parked";
    else if (!headHeld(r.host, key, d_.overBudget && d_.overBudget(r.host), d_.platform->nowMs(), why))
      return false;
    say(("e2: summarizer " + r.host + " held, no request: " + why).c_str());
    return true;
  }
  // Lane E2-REP1 (review F): each answered exchange toward the limits, in the ledger's counts as the turn's own booking.
  std::function<void(const std::string&, const std::string&, const nimbus::orch::TokenUsage&)> pendingInLedgerCounts() {
    if (!d_.pendingSpend) return nullptr;
    return [this](const std::string& p, const std::string& m, const nimbus::orch::TokenUsage& u) {
      d_.pendingSpend(p, m, ledgerUsage(p, m, u));
    };
  }

  EngineDeps deps() {
    EngineDeps e;
    e.platform = d_.platform;
    e.transport = d_.transport;
    e.channel = &channel_;
    e.hooks = hooks_.get();
    e.log = log_.get();
    e.arena = arena_.get();
    e.files = d_.files;
    e.chatKey = cfg_.chatKey;
    e.dispatch = [this](const ToolCall& c, const TurnCtx& t) { return dispatchCall(c, t); };
    e.setup = [this](const TurnCtx& t, TurnSetup& out) { return setup(t, out); };
    if (d_.recentFiles) e.recentFiles = d_.recentFiles(who_);
    e.stablePrefix = kStablePrefix;   // lane E2-CACHE: a person's chat keeps its system part across switches
    e.recallAtOpen = cfg_.recallAtOpen;   // E2-Z6 G09: older lines of this chat at a person's turn open
    if (d_.progress.send || d_.onProgress)
      e.progress = [this](const ProgressEvent& ev) {
        if (d_.onProgress) {
          ProgressEvent seen = ev;
          seen.person = personTurn_;
          d_.onProgress(seen);
        }
        if (reporter_) (void)reporter_->tick(ev);
      };
    e.noCard = d_.noCard;
    e.pace = d_.pace;
    e.holdUnloaded = [this] { return importPending_ || provisional_; };   // E2-Z34: a stand-in runs unloaded
    e.pendingSpend = pendingInLedgerCounts();
    e.paidHeld = d_.paidHeld;
    e.limitChat = d_.limitChat;
    if (d_.fallbacks)
      e.failover = [this](const FailoverAsk& ask, std::vector<FailoverTarget>& out) { failoverTargets(ask, out); };
    e.services = d_.services;
    e.connectorShare = d_.connectorShare;   // E2-C2
    e.ranAfterOutside = d_.ranAfterOutside;
    e.vouched = d_.vouched;
    if (cfg_.provider == "cumulo" && !d_.routerDefault.empty())   // G30
      e.routerFallback = [this](const FailoverAsk& ask, std::vector<FailoverTarget>& out) { routerTargets(ask, out); };
    if (d_.parkHead)   // E2-PARK1 item 6: the account check, at most once per provider per ten minutes
      e.accountCheckDue = [this](const std::string& p) { return accountChecks().due(p, d_.platform->nowMs()); };
    // E2-NTC1: always through deliverRecorded, so every status line that went out is recorded (the one choke).
    e.deliver = [this](const DeliverInput& in, DeliverOutcome& out) { return deliverRecorded(in, out); };
    return e;
  }

  // Lane E2-P-FO: the binding's fallback slots as heads the engine can move a round to, each with its own
  // key, effort and rates; a slot nothing prices is left out (money fails closed).
  void failoverTargets(const FailoverAsk& ask, std::vector<FailoverTarget>& out, bool stable = kStablePrefix) {
    namespace tx = nimbus::orch::tx;
    std::vector<HeadSlot> slots;
    d_.fallbacks(ask, slots);
    // E2-FBK1: his order stands, but for a message with photos the heads that see them come before those that do not.
    const size_t n = slots.size();
    for (size_t i = 0; i < (ask.photos ? 2 * n : n); ++i) {
      HeadSlot& h = slots[i % n];
      const bool sees = plain::seesPhotos(h.provider, h.model);
      if (ask.photos && sees != (i < n)) continue;
      tx::HeadBudget b;
      HeadRates r;
      if (!tx::budgetFor(tx::HeadKey{h.provider, h.model, h.endpoint.routed}, cfg_.profile, b).ok() ||
          !slotRatesFor(h.provider, h.model, r))
        continue;
      FailoverTarget t;
      t.provider = h.provider;
      t.host = h.turnHost();
      t.model = h.model;
      t.dialect = h.dialect;
      t.head = std::move(h.endpoint);
      t.head.effort = headEffortFor(h.provider, h.model, providers::RoundKind::ToolRound, background_);
      t.cost = guardCostFor(b, r, coldWrite(h.dialect, stable));
      t.cost.monthCeilingMicroUsd = ceilingNow();   // E2-Z38
      // E2-CFIX1: the owner named this provider in his fall-back rules, so a head whose row takes images
      // sees what the head may see (the route's row rules still bound them; a file id never crosses).
      t.seesPhotos = sees;
      out.push_back(std::move(t));
    }
  }

  // E2-Z6 G30: the router ladder's next selector on this slot (router_refusal::fallbackFor), with engine 1's
  // notice; a refusal of another kind (the account, the budget, a tool) names none.
  void routerTargets(const FailoverAsk& ask, std::vector<FailoverTarget>& out) {
    namespace tx = nimbus::orch::tx;
    const RouterStep step =
        routerLadderStep(RouterAsk{ask.httpStatus, ask.routerReason, ask.routerMessage, ask.routerPicked, ask.model},
                         lastGood(), d_.routerDefault);
    const std::string& fb = step.next;
    tx::HeadBudget b;
    HeadRates r;
    if (fb.empty() || !tx::budgetFor(tx::HeadKey{cfg_.provider, fb, true}, cfg_.profile, b).ok() ||
        !slotRatesFor(cfg_.provider, fb, r))
      return;
    FailoverTarget t;
    t.provider = cfg_.provider;
    t.host = turnHost();
    t.model = fb;
    t.dialect = slotDialect(cfg_.provider, fb, cfg_.dialect);
    t.head = endpoint();
    t.head.effort = headEffortFor(cfg_.provider, fb, providers::RoundKind::ToolRound, background_);
    t.cost = guardCostFor(b, r, coldWrite(t.dialect));
    t.cost.monthCeilingMicroUsd = ceilingNow();   // E2-Z38
    t.seesPhotos = plain::seesPhotos(cfg_.provider, fb);
    t.notice = step.notice;
    t.movesPick = step.movesPick;
    out.push_back(std::move(t));
  }
  std::string& lastGood() { return d_.routerLastGood ? *d_.routerLastGood : lastGood_; }
  // G30: after a delivered turn on the router, the selector that answered is the last good one; a pick the
  // router refused moves to it while the pick is still the one the turn started with.
  void settleRouter(const TurnOutcome& out) {
    if (cfg_.provider != "cumulo" || !out.delivered) return;
    if (out.routerUsed.empty()) {
      if (!out.switches) lastGood() = cfg_.model;
      return;
    }
    lastGood() = out.routerUsed;
    if (out.routerMovesPick && d_.routerPickMoved && cfg_.model == out.routerPicked)
      d_.routerPickMoved(sameRouterRoute(out.routerUsed, d_.routerDefault) ? std::string() : out.routerUsed);
  }

  // E2-FIX14: one delivery as engine 1's deliver() makes it: the owner's output rules on the model's
  // whole reply, then the outbound screen, once per reply (a resend after a refused allocation, from
  // a later part, keeps the first verdict), then the portable deliver function over the channel. A
  // withheld reply sends nothing of itself; the status line, the harness's own words, still goes.
  // E2-REP1: this turn is the park's re-check: its own line waits for its answer.
  void openProbe(const ChatMessage& msg) {
    probeTurn_ = msg.probe && d_.parkHead;
    heldStatus_.clear();
  }
  // E2-REP1: a re-check's status line waits for its answer (noteHead sends it, or the park's words).
  void holdProbeStatus(DeliverInput& go, DeliverOutcome& out) {
    if (!probeTurn_ || !go.statusText || go.statusText->empty() || out.statusSent) return;   // nothing said: nothing held
    heldStatus_ = *go.statusText;
    heldKept_ = go.statusKept ? *go.statusKept : std::string();
    heldOutside_ = go.statusOutside;
    go.statusText = nullptr;
    out.statusSent = true;
  }
  // Lane E2-NTC1, the one choke for device lines: what went out is recorded as it went (d_.recordLine), never what was
  // only meant to go. While it records, the binding takes no direct append (the device keeps the chat due instead).
  void recordSent(const std::string& chat, const std::string& line, bool outside, const char* tag = "") {
    if (!d_.recordLine) return;
    const bool was = busy_;
    busy_ = true;
    d_.recordLine(chat, line, outside, tag);
    busy_ = was;
  }
  // `kept`: what the conversation keeps of `line` when it quotes a provider's own words (without them).
  bool sendDevice(const std::string& chat, const std::string& line, bool outside, const char* tag = "",
                  const std::string* kept = nullptr) {
    // notice-route: the binding's own device line; recorded right here once the channel took it
    const bool ok = d_.sendPart && d_.sendPart(chat, line);
    if (ok) recordSent(chat, kept ? *kept : line, outside, tag);
    return ok;
  }
  // Lane E2-FIX610: a pause's one line, to this chat's person as any device line. Owed until the channel took it: the
  // next held turn tries again, with the minutes left by then. The amount is the owner's (a share of his ceiling): a
  // member's chat and a group are told the reason without it.
  __attribute__((noinline)) void tellPause(nimbus::orch::BreakerTrip why, uint32_t now) {
    const uint32_t minutes = breaker_.minutesLeft(now);
    const char* tag = noticePauseTag(why);
    const uint64_t cap = ownerChat() && who_.owner ? breaker_.passedCap() : 0;
    const bool before = !pauseSaid_ && d_.pauseTold && d_.pauseTold(cfg_.chatId, tag);
    if (!before && !sendDevice(cfg_.chatId, nimbus::orch::breakerPausedText(why, cap, minutes), /*outside=*/false, tag))
      return;
    pauseSaid_ = true;
    breaker_.told();
    char line[128];
    std::snprintf(line, sizeof line, "e2: %.40s: turns no person started pause (%s) for about %u min, told %s",
                  cfg_.chatId.c_str(), nimbus::orch::breakerTripSlug(why), (unsigned)minutes, before ? "within the hour" : "now");
    say(line);
  }
  // A turn's and a resume's delivery: the status line that went out now is recorded (a re-check's held line is not:
  // noteHead sends what it decides); a refused send records nothing.
  Status deliverRecorded(const DeliverInput& in, DeliverOutcome& out) {
    const bool before = out.statusSent;
    const Status st = deliverReply(in, out);
    if (in.statusText && out.statusSent && !before && heldStatus_.empty())   // sent: deliverTurn had its turn
      recordSent(in.turn->chatId, in.statusKept ? *in.statusKept : lastPart_, in.statusOutside);   // it goes last: that part
    if (in.text && out.sent && !withheld_) replyOut_ = shown_.empty() ? in.text : &shown_;   // as it left
    if (!in.more) tellReply();   // the turn's last delivery
    return st;
  }
  // Lane E2-LAT2: ChatBindingDeps::replied and answered, once a turn, when some of its reply went out (replied for a
  // turn's only: a resumed one's reply is filed by the device's resumed hook).
  void tellReply() {
    if (!replyOut_ || replyTold_) return;
    replyTold_ = true;
    if (busy_ && d_.replied) d_.replied(cfg_.chatId, *replyOut_, replyRow_);
    if (d_.answered) d_.answered();
  }
  Status deliverReply(const DeliverInput& in, DeliverOutcome& out) {
    DeliverInput go = in;
    holdProbeStatus(go, out);
    if (!d_.replyFilter && !d_.replyScreen) return deliverTurn(DeliverDeps{&channel_, nullptr, nullptr}, go, out);
    if (in.text && !in.text->empty() && !out.replyDone && in.turn) {
      if (in.fromPart == 0) {
        shown_ = d_.replyFilter ? d_.replyFilter(in.turn->chatId, *in.text) : *in.text;
        withheld_ = d_.replyScreen && !d_.replyScreen(in.turn->chatId, shown_);
        if (withheld_) say("e2: the outbound screen withheld a reply");
      }
      go.text = withheld_ ? nullptr : &shown_;
    }
    const Status st = deliverTurn(DeliverDeps{&channel_, nullptr, nullptr}, go, out);
    if (withheld_ || !out.sent) shown_.clear();
    return st;
  }

  ChatBindingConfig cfg_;
  ChatBindingDeps d_;
  nimbus::orch::Principal who_;
  Channel channel_;
  HeadCost cost_;
  // Lane E2-PRC1 (re-check 1, 2): the owner's cache lifetime for the turn running or next to run, read
  // once at turn() start (and at boot, for a crash-resumed turn). The head's price, the turn's marks
  // (setup()) and every failover or router rung's cold price read this, so a save mid-turn moves the
  // next turn only.
  bool turnLong_ = false;
  static constexpr bool kStablePrefix = true;   // a person's chat keeps its system part (lane E2-CACHE)
  nimbus::orch::tx::HeadBudget budget_;   // the head's budget at boot (priceHead re-prices it)
  size_t arenaBytes_ = 0;
  nimbus::orch::ChatBreaker breaker_;
  bool pauseSaid_ = false;      // this binding has settled the line of a pause (tellPause)
  uint32_t sent_ = 0, refused_ = 0;
  std::string shown_;           // the reply as it left (E2-FIX14)
  bool withheld_ = false;       // the outbound screen withheld it
  const std::string* replyOut_ = nullptr;   // the running turn's reply once some of it went out (E2-LAT2: tellReply)
  bool replyTold_ = false;
  uint64_t replyRow_ = 0;       // its message's row in the chat's history
  bool probeTurn_ = false;      // this turn is the park's re-check (E2-REP1)
  bool startTold_ = false;      // this stand-in turn carries the episode's notice (E2-PARK1 R13)
  std::string heldStatus_;      // its status line, sent once its answer is known (E2-REP1)
  std::string heldKept_;        // that line without the provider's own words, when it quotes them
  bool heldOutside_ = false;    // that line quotes a result from outside
  std::string lastPart_;        // E2-NTC1: the last part the channel took (deliverRecorded records it)
  std::vector<NoticeRow> owed_;   // E2-NTC1: owe()
  bool busy_ = false;
  bool migrationRan_ = false;
  bool importPending_ = false;
  uint16_t railNotes_ = 0;   // railNoted: this turn's kept notes
  uint32_t sameFailures_ = 0;   // the import's failures in a row with the same error and place (E2-FIX3)
  bool cardAnswered_ = false;   // the card listed /mem/tx after the import's last failure
  std::string movedTo_;         // storeHeldAs's key: the held turns go there only
  bool provisional_ = false;    // E2-Z34: the key stands in; nothing is stored before attach()
  bool numberUnread_ = false;   // E2-Z40: the card answers and still cannot tell this stand-in's number
  bool moved_ = false;          // storeHeldAs succeeded: the binding is done
  uint32_t migrationMs_ = 0;
  Status migrationStatus_;
  nimbus::orch::tx::MigrationOutcome migration_;
  std::unique_ptr<nimbus::orch::tx::TxArena> arena_;
  std::unique_ptr<nimbus::orch::tx::TxLog> log_;
  std::unique_ptr<PlainHooks> hooks_;
  std::unique_ptr<CompactDriver> driver_;        // the hooks call it: it outlives no hook
  std::unique_ptr<ProgressReporter> reporter_;
  bool personTurn_ = true;   // the running turn's: a person's message (not a wake-up, reminder or report)
  size_t ridingBytes_ = 0;   // E2-OWN1: the riding skills' bytes the last composed request carried (skillFacts)
  bool ridingKnown_ = false;
  std::unique_ptr<PlainEngine> engine_;
  std::string lastGood_;   // G30: the last router selector that answered this chat
  bool background_ = false;   // E2-Z17 G31: the running turn is a fire of its own (its effort is low)
  nimbus::orch::truth::State truthState_;   // the truth check's state when the host keeps none (G35)
  TurnInput in_;             // the turn in flight's, kept until the next one (freshOutcome)
  TurnOutcome out_;
  ResumeReport resume_;      // the last boot's crash resume (E2-FIX12)
  bool resumeRan_ = false;   // the seam ran in the last boot (the chat was loaded first)
};

}  // namespace plain
}  // namespace agent
