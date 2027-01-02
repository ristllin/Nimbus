#pragma once
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <random>   // bootId (lane E2-Z9)
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "spend_ceiling_vn.h"   // lane DEF: the monthly spend ceiling (R7: hosted too)
#include "hosted_budget.h"   // lane RB-BG: the owner's history profile and the spending advice
#include "nimbus/orch/spend_guard.h"   // lane QW4: sentWithoutAnswer - a sent embedding counts
#include "nimbus/orch/calc_tool.h"   // RB-REC8: calc
#include "connectors_store.h"
#include "daemon_config.h"
#include "daemon_http.h"
#include "signins.h"             // E2-SIGN1: signing in at a service in the browser
#include "tool_servers.h"        // E2-SIGN1: HostedAppLog
#include "hosted_abilities.h"    // E2-HST1: Cumulo's ability list, the ability settings
#include "hosted_can.h"          // E2-HAB1: code in Cumulo's sandbox
#include "hosted_closed.h"       // E2-HAB1: what is not there now
#include "hosted_hello.h"        // E2-DAY1: /start, /voice
#include "hosted_code.h"
#include "hosted_connectors.h"   // E2-HST1: the Checks asked for
#include "hosted_fold.h"
#include "hosted_image.h"        // E2-HST1: one picture over the ability table
#include "hosted_loops.h"
#include "hosted_photos.h"
#include "hosted_settings.h"
#include "hosted_skills.h"
#include "hosted_speech.h"       // E2-HST1: a reply spoken
#include "hosted_voice.h"        // E2-HST1: a voice note written down
#include "move_in.h"   // rows of an earlier daemon (design v6.5.0 B11)
#include "nimbus/cloud/relay_slot.h"   // kBusyBody
#include "nimbus/docs_pack.h"
#include "nimbus/harness/conversation.h"
#include "nimbus/harness/plain/agents.h"          // briefContext
#include "nimbus/harness/plain/chat_commands.h"   // hostedHelpText: engine 2's /help (E2-PAR1)
#include "engine2_parity.h"   // lane E2-P-HOST2: engine 2's sub-agent files and its rows
#include "nimbus/harness/dream.h"
#include "nimbus/harness/engine.h"
#include "nimbus/harness/fold_driver.h"   // FoldDriver - the one fold driver (lane F)
#include "nimbus/orch/request_budget.h"    // requestBudgetFor, installBudgetLink - the fold's trigger and step
#include "nimbus/harness/turn_progress.h"  // lane PROG: the round-boundary signal plan
#include "nimbus/harness/log.h"
#include "nimbus/harness/providers.h"
#include "nimbus/harness/turn_anatomy.h"   // the /api/lastturn page head
#include "nimbus/harness/turn_contract.h"
#include "nimbus/harness/websearch.h"
#include "nimbus/orch/action_rules.h"  // who may call what, on every route
#include "nimbus/orch/budget.h"       // the fold slice bytes (headContextBudget)
#include "nimbus/orch/model_window.h"   // installListedCtxLookup - the listed window
#include "nimbus/orch/turn_images.h"    // installImageInputLookup - photos only to a head that takes them
#include "nimbus/orch/tool_gates.h"
#include "nimbus/orch/caps.h"
#include "nimbus/orch/command.h"
#include "nimbus/orch/embed_pick.h"     // which keyed provider long-term memory embeds with
#include "nimbus/orch/embedding.h"
#include "nimbus/orch/episodic_log.h"
#include "nimbus/orch/failure_rows.h"    // the turn-end row the chat's turn view reads
#include "nimbus/orch/key_shape.h"
#include "nimbus/orch/mem_config.h"
#include "nimbus/orch/memory_tools.h"
#include "hosted_helper_files.h"
#include "nimbus/orch/model_choices.h"
#include "nimbus/orch/open_questions.h"   // lane POL2: the owner's open items
#include "nimbus/orch/openq_tools.h"      // lane POL2: openq.edit
#include "nimbus/orch/owner_prefs.h"      // lane POL2: the owner's standing rules
#include "nimbus/orch/prefs_tools.h"      // lane POL2: prefs.edit
#include "nimbus/orch/owner_first.h"     // a due automatic fold waits for the owner
#include "nimbus/orch/pending_embed.h"   // memory writes that survive an embedding outage
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/router_route.h"
#include "nimbus/orch/scratchpad.h"
#include "nimbus/orch/servedby.h"        // the turn row's served-by disclosure
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/trace_rows.h"      // the row one tool call leaves
#include "nimbus/orch/tx/old_engine.h"   // engine2RowTags (E2-ALB1)
#include "nimbus/orch/vector_memory.h"
#include "nimbus/orch/wire_limits.h"     // foldDigestCap
#include "posix_files.h"
#include "posix_fs.h"
#include "nimbus/harness/plain/connectors.h"   // lane E2-C2: the line, the tools, the extras
#include "nimbus/orch/connector_discovery.h"   // lane E2-C1: the discovery job and registry
#include "posix_platform.h"
#include "provider_verify.h"
#include "router_head.h"
#include "hosted_effects.h"   // lane RB-FX: each chat's recent effects on the volume
#include "nimbus/harness/router_catalog.h"   // CUM-530: the device's bound + order for the router list
#include "sub_fabric.h"
#include "telegram.h"   // the typing sign (E2-HST1)
#include "tg_access.h"
#include "version.h"

// NimbusdRig - a whole Nimbus orchestrator as a hosted daemon.
//
// The SAME composition harness-lab's LabRig builds (the device's TurnEngine,
// tool registry, memory engines and provider adapters, above one HttpTransport
// seam), but wired to DURABLE POSIX stores instead of RAM: the episodic
// append-log, vector memory, scratchpad, memory config and file artifacts all
// live under a data directory and are rehydrated on construction, so the assistant's
// memory survives a process restart. Everything above the transport seam is
// byte-for-byte the code the device runs.
//
// It exposes the same surface the scenario suite drives (say / scheduled /
// callTool / vectors / episodic / files / turns), so the harness-lab scenarios
// run against the daemon composition unchanged, plus flush() + a restart-safe
// data layout the lab (in-memory) cannot have.
namespace nimbusd {

namespace orch = nimbus::orch;

// The Cumulo router seam the DEVICE consumes (src/agent/orchestrator.cpp cumulo
// head, over agent_config.h's CUMULO_HOST_DEFAULT / CUMULO_MODEL): a keyed
// instance runs the WHOLE assistant over the fixed router base + path prefix and
// the router key - the flagship "one key, one balance" path. Mirrored here (the
// daemon cannot include the firmware header) so a keyed Virtual Nimbus routes
// identically to a keyed device (CUM-286). Values are the router's external
// contract; the device's agent_config.h stays the source of truth.
constexpr const char* kCumuloEnvKey     = "CUMULO_API_KEY";      // canonical env name
constexpr const char* kCumuloHost       = "app.cumulo-nimbus.ai";  // CUMULO_HOST_DEFAULT
constexpr const char* kCumuloPathPrefix = "/router/openai/v1";     // replaces the default /v1
constexpr const char* kCumuloModel      = "gpt-5.6";               // CUMULO_MODEL default
constexpr const char* kCumuloSlug       = "cumulo";               // head + routing slug

// The Z.ai (GLM) direct-BYOK head the DEVICE consumes (src/agent/orchestrator.cpp
// zai head + agent_config.h ZAI_HOST_PRIMARY / ZAI_BASE_PATH / ZAI_MODEL): an
// OpenAI-compatible provider with its own key. Mirrored here (the daemon cannot
// include the firmware header) so a keyed Virtual Nimbus routes to Z.ai identically
// to a keyed device (CUM-445). The canonical env name is Z_AI_TOKEN (daemon_config.h
// providerEnvName is the single slug->env source). The device probes api.z.ai then
// open.bigmodel.cn; a hosted instance has no probe seam, so it uses the primary host
// and lets NIMBUSD_ZAI_BASE override it.
constexpr const char* kZaiEnvKey     = "Z_AI_TOKEN";     // canonical env name
constexpr const char* kZaiHost       = "api.z.ai";       // ZAI_HOST_PRIMARY
constexpr const char* kZaiPathPrefix = "/api/paas/v4";   // ZAI_BASE_PATH (NOT /v1)
constexpr const char* kZaiConv       = "openai";         // OpenAI-compatible wire
constexpr const char* kZaiModel      = "glm-5.3";        // ZAI_MODEL default
constexpr const char* kZaiSlug       = "zai";            // head + routing slug

// The chat id the web app's chat surface runs its turns under (web_api.h posts
// every /api/chat turn with it). It is the hosted instance's SYNCHRONOUS channel:
// the page resolves its poll only on a delivered message. The shared engine names
// it the web UI in the turn's [CHANNEL] line, never Telegram (CUM-542).
constexpr const char* kWebChatId = nimbus::orch::kHostedWebChatId;

struct TurnRecord {
  std::string chatId, userText, reply;
  std::vector<std::string> toolCalls;
  std::vector<std::string> toolResults;
  std::vector<std::string> deliveries;
  std::string host;
  uint32_t    tokensIn = 0, tokensOut = 0;
  double      seconds = 0;
  bool        ok = false;
};

// One head call's inputs and outputs as the engine hands them to a head (the
// provider conversation, the instructions, the per-turn input, the loop tools; the
// orch_turn JSON, the error, the usage), bundled for the router head's helpers.
struct HeadCall {
  std::string& conv;
  const std::string& ins;
  const std::string& inp;
  const agent::HeadTools* tools;
};
struct HeadOut {
  std::string& out;
  std::string& err;
  orch::TokenUsage* usage;
};

// Lane POL2: the owner's standing rules and open questions over the instance's
// own POSIX files - the same PrefsStoreIO seam the device runs over LittleFS
// (prefs_subsystem.cpp), so the portable stores behave identically here. A
// read is capped at the store's file max, exactly as the device's reader.
class PosixStoreIO : public orch::PrefsStoreIO {
 public:
  bool load(std::string& out) override {
    if (!fsutil::readFile(path_, out)) return false;
    if (out.size() > cap_) out.resize(cap_);
    return true;
  }
  bool saveChecked(const std::string& blob) override {
    // The device seam's checked save refuses an over-cap blob; a silent write
    // here would read back truncated and diverge from the device.
    if (blob.size() > cap_) return false;
    return fsutil::writeFileAtomic(path_, blob);
  }
  void setPath(const std::string& path, size_t cap) {
    path_ = path;
    cap_ = cap;
  }

 private:
  std::string path_;
  size_t cap_ = 0;
};

class NimbusdRig {
 public:
  struct Options {
    std::string dataDir = "/data";               // durable store root
    std::string priority = "mistral,openai,anthropic";
    // Device parity (store::subPriority / store::orchHost): the sub-agent provider
    // ladder ("" -> same as priority) and an explicit head pin ("" -> the first
    // keyed provider in priority, the device's resolvedOrchHost rule).
    std::string subPriority;
    std::string orchHost;
    std::string devName = "Nimbus";
    std::string role = "admin";                   // hosted instance is single-owner
    bool        toolLoop = true;
    // Master switch for long-term memory embeddings (NIMBUSD_EMBEDDINGS). Whether a
    // call can actually run is decided per call from the CURRENT keys (embedRoute),
    // so a key set in the app later, or a Cumulo-only instance, embeds without a
    // restart.
    bool        embeddings = true;
    bool        verboseHttp = false;
    // The turn-structured history (device histV2, on by default); 0 restores the old
    // text window and the single turn-capture row.
    bool        histV2 = true;
    std::string embedModel = "mistral-embed";
    std::string embedHost = "mistral";
    int         embedDims = 1024;
    int         maxVectors = 5000;
    std::map<std::string, std::string> models;
    // Test seam (test_vn_parity): the automatic fold trigger in bytes (0 = the hosted
    // trigger: kHostedCompactKb through lane B's foldTriggerBytes over the head's budget).
    uint32_t    foldTriggerBytes = 0;
    // Test seam (NIMBUSD_FOLD_FAULT, the device's PROVFAULT for the fold): a fold request
    // on this direct host answers with no summary and sends nothing, so a persona can
    // watch the ladder walk to the next provider. "" = off (always, in production).
    std::string foldFaultHost;
    // Lane E2-P-HOST2: the engine this instance runs (engine2_parity.h engineChoice). 2: the sub-agents' brief
    // files and reports are engine 2's (the device's), and a finished job's report runs as an engine-2 turn.
    int engine = 1;
    // Lane E2-C1: the discovery sweep's spacing, as on the device (tests shorten it).
    uint32_t discoveryGapMs = 1500;     // after a request that answered
    uint32_t discoveryRetryMs = 60000;  // after a failure, before the same request again
  };

  // `httpOverride` lets a host test inject a FakeHttpTransport in place of the
  // libcurl transport, so the router wire (base/path/bearer) can be asserted
  // offline. Production passes nullptr and gets the owned DaemonHttpTransport.
  NimbusdRig(Config cfg, Options opt, agent::HttpTransport* httpOverride = nullptr)
      : cfg_(std::move(cfg)), opt_(std::move(opt)) {
    // The hosted page chats as "owner" (kWebChatId): make the shared chat rule read it
    // as the web chat for this process (a device never does this).
    nimbus::orch::setHostedWebChatAlias(true);
    // Lane B's request budgets on a server link (no device upload or pacing terms); the
    // fold reads its trigger and step from them (lane F).
    nimbus::orch::installBudgetLink(nimbus::orch::BudgetLink::Server);
    if (httpOverride) {
      http_ = httpOverride;
    } else {
      ownedHttp_.reset(new DaemonHttpTransport());
      http_ = ownedHttp_.get();
    }
    tap_.setInner(http_);   // the cumulo head's view of the transport (router refusals)
    tap_.setClock(steadyMs);
    installLog(opt_.verboseHttp);
    // Lane DEF: an instance that already ran an earlier release has its memory dir.
    struct stat st;
    const bool hadState = ::stat(memDir().c_str(), &st) == 0;
    fsutil::mkdirs(memDir());
    ceiling_.reset(new SpendCeilingVn(memDir() + "/spend_ceiling.txt", hadState,
                                      cfg_.has("TELEGRAM_BOT_TOKEN")));
    ceiling_->install();
    budget_.reset(new HostedBudget(memDir() + "/budget.json"));   // lane RB-BG: before any turn
    loadSettings();   // the owner's settings from the app (CUM-543), else the env defaults
    // Telegram trust (CUM-459): the device model, durable on the instance volume.
    access_.reset(new TelegramAccess(memDir()));
    seedTelegramAllowlist();
    buildMemory();
    loadSecrets();   // in-app provider keys persisted from a prior session (CUM-279)
    if (opt_.engine == 2) routerAbilities_.init(opt_.dataDir + "/abilities_cumulo.json", cumuloKey());   // E2-HST1
    if (settings_.get().orchHost != hostBadge()) keepHead(lastHead(), hostBadge());
    else noteHead();   // his own choice stands, also one made while an earlier release ran here
    registerWebSearchTool();   // a web search key saved on the page earlier
    applyEmbedPick();   // memory follows the keys this instance holds
    loadModels();    // in-app model picks persisted from a prior session (CUM-425)
    loadSubModels(); // in-app sub-agent model picks (device subM_<slug>)
    conns_.setPath(memDir() + "/connectors.json");
    conns_.load();   // connector registry (CUM-424); tolerant of absent/torn
    // E2-SIGN1: beside the memory folder, so GET /backup, which copies that folder, never has a sign-in in it.
    signins_.reset(new Signins(conns_, opt_.dataDir + "/connector_signins.json", cfg_.get("DEVICE_ID")));
    appLog_.setPath(memDir() + "/app_log.txt");
    apps_.signingIn = [this](const std::string& name) { return signins_->at(name); };
    connectorsChanged();
    installToolHints();
    installListedWindows();   // the window each harvested catalog lists (model_window.h)
    buildFabric();   // sub-agent adapters + the durable job journal (device parity)
    buildEngine();
    readVoiceOpen();   // E2-HST1: the poll thread may ask before the engine's first idle step
  }

  ~NimbusdRig() {
    if (listedSelf().load() == this) {
      nimbus::orch::installListedCtxLookup(nullptr);
      nimbus::orch::installImageInputLookup(nullptr);
      listedSelf().store(nullptr);
    }
    flush();
  }

  // ---- durable data layout --------------------------------------------------
  std::string memDir() const { return opt_.dataDir + "/mem"; }
  // Lane RB-FX: the instance's effect rings (the truth check and the recent-actions view read
  // effects().ring()).
  HostedEffects& effects() {
    std::call_once(effectsOnce_, [this] { effects_.reset(new HostedEffects(opt_.dataDir)); });
    return *effects_;
  }
  std::string vectorsPath() const { return memDir() + "/vectors.bin"; }
  // Memory writes waiting for an embedding (an outage), as text (lane P).
  std::string pendingPath() const { return memDir() + "/pending_embed.bin"; }
  std::string scratchPath() const { return memDir() + "/scratchpad.txt"; }
  std::string memConfigPath() const { return memDir() + "/memconfig.txt"; }
  std::string episodicDir() const { return memDir() + "/episodic"; }
  std::string filesDir() const { return memDir() + "/files"; }
  // In-app provider keys (CUM-279): durable, owner-only. The instance disk plays the
  // device's NVS role, so a key set in the UI survives a process/pod restart.
  std::string secretsPath() const { return memDir() + "/secrets.env"; }
  // For each in-app key: a fingerprint of the portal's value when it was saved (see
  // dropOverridesThePortalReplaced).
  std::string secretsBasisPath() const { return memDir() + "/secrets.basis"; }
  // In-app model picks (CUM-425): durable like the keys, but not secret material,
  // so they live in their own plain file (slug=model lines).
  std::string modelsPath() const { return memDir() + "/models.txt"; }
  std::string subModelsPath() const { return memDir() + "/submodels.txt"; }
  // Lane POL2: the owner's standing rules and open questions, the hosted twins
  // of the device's /data/prefs.txt and /data/openq.txt.
  std::string prefsPath() const { return memDir() + "/prefs.txt"; }
  std::string openQPath() const { return memDir() + "/openq.txt"; }

  // Persist every whole-file store with the atomic tmp->rename writer. The
  // episodic append-log is already durable per-message; this flushes the RAM
  // engines (vectors, scratchpad, memconfig). Called after each turn and on exit.
  void flush() {
    fsutil::writeFileAtomic(vectorsPath(), vec_.serialize());
    fsutil::writeFileAtomic(scratchPath(), scratch_.serialize());
    fsutil::writeFileAtomic(memConfigPath(), memCfg_.serialize());
    if (pending_.dirty()) persistPending();
  }

  // ---- memory writes that survive an embedding outage (lane P) ------------
  static uint32_t steadyMs() { return vclock::steadyMs(); }
  bool persistPending() {
    const bool ok = fsutil::writeFileAtomic(pendingPath(), pending_.serialize());
    if (ok) pending_.markClean();
    return ok;
  }
  size_t pendingCount() const { return pending_.size(); }
  const orch::EmbedPark& embedPark() const { return park_; }
  // One drain step (engine thread): the oldest queued fact through the same write
  // rails, under its namespace's current principal; the vectors are persisted
  // before the entry leaves the queue.
  orch::EmbedDrainResult drainPendingOnce() {
    orch::EmbedDrainDeps d;
    d.principalForNs = [this](const std::string& ns, orch::Principal& who) {
      if (ns == orch::kOwnerNs) { who = principal(); return true; }
      if (ns.rfind("chat:", 0) != 0) return false;
      who = access_->principalFor(ns.substr(5));
      return true;
    };
    d.persistVectors = [this] { return fsutil::writeFileAtomic(vectorsPath(), vec_.serialize()); };
    const orch::EmbedDrainResult r = orch::drainOne(memCtx_, d);
    if (r.step != orch::EmbedDrainStep::Idle)
      std::fprintf(stderr, "[nimbusd] pending drain %s %s (left=%zu)\n", orch::embedDrainStepName(r.step),
                   r.id.c_str(), pending_.size());
    return r;
  }
  // The recall embed, through the park memo (device parity): no doomed call on
  // every turn while parked; a failure parks, a success ends the park. `why` gets
  // the cause words when no vector came back.
  std::vector<int8_t> recallEmbed(const std::string& q, std::string& why) {
    if (park_.blocked(steadyMs())) {
      why = orch::embedFailWords(park_.reason(), park_.detail());
      return {};
    }
    std::string eerr, detail;
    auto v = embed(q, eerr);
    orch::EmbedFail kind = orch::EmbedFail::None;
    if (v.empty()) {
      kind = orch::classifyEmbedFail(eerr, detail);
      if (kind == orch::EmbedFail::None) kind = orch::EmbedFail::Unknown;
      why = orch::embedFailWords(kind, detail);
    }
    park_.onResult(kind, steadyMs(), detail);
    return v;
  }
  // Automatic recall (device parity, memory_subsystem recallFor): semantic when
  // embeddings serve it, else the labelled keyword scan over the store and the
  // pending queue. Device read boundary: STRICTLY the caller's own namespace, so
  // an approved member never recalls the owner's memories; an unattributed caller
  // recalls nothing rather than everything.
  orch::RecallOut recallFor(const std::string& q, const orch::Principal& who) {
    orch::RecallOut out;
    if (vec_.size() == 0 && pending_.empty()) return out;
    const std::vector<std::string> ns{who.valid() ? who.ns : std::string("\x01none")};
    std::string why;
    std::vector<int8_t> v;
    if (embedAvailable()) v = recallEmbed(q, why);
    else why = orch::embedFailWords(orch::EmbedFail::NoKey, "");
    if (v.empty()) return orch::lexicalRecall(vec_, &pending_, q, orch::RecallScope{ns, nowHours(), 5}, why);
    for (const auto& hit : vec_.search(v, 5, nowHours(), ns)) out.hits.push_back(hit.content);
    return out;
  }
  // Lane DEF: the monthly spend ceiling (the web API reads and edits it).
  SpendCeilingVn& spendCeiling() { return *ceiling_; }
  // The engine thread's idle tick for the ceiling: the month rollover, and the notices
  // it owes the owner, once per channel (the web chat; Telegram's owner chat - the first
  // allowlisted chat - when a bot runs here), each recorded and forwarded like any reply.
  void spendTick() {
    ceiling_->tick();
    if (eng_) ceiling_->setHeadModel(modelFor(eng_->headHost()));
    if (eng_) budget_->night(vclock::epoch32(), hostedOffsetAt(vclock::epoch32()), nimbus::orch::day::startOrDefault(settings_.get().dayStarts.c_str()), ceiling_->stateJson(), {eng_->headHost(), modelFor(eng_->headHost()), settings_.get().toolLoop, opt_.engine == 2});   // lane RB-BG
    spendNotice(nimbus::orch::NoticeChannel::Web, kWebChatId);
    const std::string owner = ownerTelegramChat();
    if (!owner.empty()) spendNotice(nimbus::orch::NoticeChannel::Telegram, owner);
    tellOwed();
    tellAppLines();
    abilityTick();
    greetTick();
  }
  // Lane E2-HST1: the instance's Admin chats, in the order they were approved ("a,b"): a person's, never a group. An approved
  // chat with no Admin role is a member's, though it may be the first on the list.
  std::string adminChats() const {
    std::string csv;
    if (!access_) return csv;
    for (const TelegramAccess::Member& m : access_->members())
      if (m.owner && nimbus::net::mayOwn(m.id)) csv += (csv.empty() ? "" : ",") + m.id;
    return csv;
  }
  // The owner's chat for what the instance itself has to tell him ("": the web page alone): the first Admin's, as for `send`.
  std::string ownerTelegramChat() const {
    if (!cfg_.has("TELEGRAM_BOT_TOKEN")) return std::string();
    const std::string admins = adminChats();
    return admins.substr(0, admins.find(','));
  }
  // Lane E2-MOV1: on Telegram a notice is delivered when it went out. Until then the ceiling's file keeps it owed, over a
  // restart too.
  void spendNotice(nimbus::orch::NoticeChannel ch, const std::string& chat) {
    const bool telegram = ch == nimbus::orch::NoticeChannel::Telegram;
    std::string text;
    if (budget_->take(ch, text)) telegram ? tellTelegram(text) : record(chat, text);   // lane RB-BG: the spending advice
    if (telegram && !telegramDue()) return;
    const auto k = ceiling_->nextNotice(ch, text);
    // At night the message about the limit waits for the owner himself; once the assistant is paused it is no news of a start.
    const bool waits = telegram && k == SpendCeilingVn::Kind::Migration && nightAlone(ownerWroteAt_) && !ceiling_->frozen();
    if (k == SpendCeilingVn::Kind::None || waits) return;
    if (!telegram) record(chat, text);
    else if (wentOut(chat, text)) recordRow(chat, text);
    else return;
    ceiling_->delivered(ch, k);
  }
  // Lane E2-CURF: it is in the owner's quiet hours, and it is an hour since `wrote`. What an instance says by itself after a move
  // (the prices, the monthly limit) waits for their end. The page wakes nobody: without a Telegram chat nothing waits.
  bool nightAlone(uint64_t wrote) const {
    const uint64_t now = vclock::epoch();
    if (now < wrote + agent::plain::WhoIsThere::kForS || ownerTelegramChat().empty()) return false;
    agent::plain::QuietHours quiet;
    quiet.endMinute = loops_.quietEnd();
    return agent::plain::inQuiet(quiet, now, int16_t(hostedOffsetAt(uint32_t(now))));
  }
  // Lane E2-MOV1: a line of the instance's own for the owner's Telegram chat. Nobody asked for it, so nobody asks again
  // when it is lost: it waits here until it went out (the bot may not be reached yet), and stands on the page meanwhile.
  // `row`: it is a row of that chat's history too. No bot or no owner's chat: nothing to tell. Engine thread.
  void tellTelegram(const std::string& text, bool row = true) { owe({text, row}); }
  // An owner notice from the prefs/openq rails (a rule added or evicted, an open
  // item changed): the hosted page always, the Telegram owner chat too when a
  // bot runs here - the same pair the spend-ceiling notices use.
  void notifyOwnerWords(const std::string& text) {
    record(kWebChatId, text);
    tellTelegram(text);
  }
  // Lane E2-CURC: what he hears about a service an AI provider runs (tool_servers.h), each sentence once, after the turn that
  // found it (spendTick). Its tools could not be read: it is left out, and that is said again only when it had worked in between.
  void appUnread(const std::string& name, bool unread) {
    const std::string mark = nimbus::orch::mcp::slugifyServer(name);
    if (unread) return appLine(mark, unreadAppLine(name));
    appLines_.erase(std::remove_if(appLines_.begin(), appLines_.end(), [&mark](const auto& l) { return l.first == mark; }), appLines_.end());
    std::string told = settings_.get().appsTold;
    const size_t at = told.find("," + mark + ",");
    if (at == std::string::npos) return;
    told.erase(at + 1, mark.size() + 1);
    (void)settings_.update([&told](HostedSettings& s) { s.appsTold = told.size() > 1 ? told : std::string(); });
  }
  // It has tools that change something: a routine that may use his services could call them before v6.6, as his AI provider ran
  // them (Cumulo's router never did), and now only reads there.
  void appChanges(const nimbus::orch::ConnectorInfo& c) {
    const std::string head = eng_ ? eng_->headHost() : std::string();
    if (head == "cumulo" || !nimbus::orch::forwardsToProviderHead(c, head.c_str())) return;
    bool routine = false;
    loops_.eachRoutine([&routine](const nimbus::orch::LoopRecord& l) { routine = routine || (l.enabled && l.approved); });
    if (routine && loops_.routineGrants()) appLine(nimbus::orch::mcp::slugifyServer(c.name) + "!", onlyReadsLine(c.name));
  }
  void appLine(const std::string& mark, const std::string& text) {
    if (settings_.get().appsTold.find("," + mark + ",") == std::string::npos) appLines_.push_back({mark, text});
  }
  void tellAppLines() {
    for (const auto& line : std::exchange(appLines_, {})) {
      notifyOwnerWords(line.second);
      (void)settings_.update([&line](HostedSettings& s) { s.appsTold += (s.appsTold.empty() ? "," : "") + line.first + ","; });
    }
  }
  // How such a line goes out; false when it did not. Unset: as a reply does, and it counts as gone out.
  void setTelegramOut(std::function<bool(const std::string& chat, const std::string& text)> fn) { telegramOut_ = std::move(fn); }
  // The engine thread's idle tick: a parked provider nothing else is calling is asked
  // here, so it recovers by itself. recheckParkedHost is a no-op until one is due.
  void recheckTick() {
    if (eng_) eng_->recheckParkedHost();
  }
  // The engine thread's idle tick: at most one step every 5 s, never while parked.
  void drainTick() {
    embedPickTick();
    if (pending_.empty() || park_.blocked(steadyMs())) return;
    const uint32_t now = steadyMs();
    if (lastDrainMs_ && now - lastDrainMs_ < 5000) return;
    lastDrainMs_ = now;
    drainPendingOnce();
  }
  // Test seam (offline suite, live embed-outage scenario): make only the
  // embedding call fail with a recorded provider token ("" = off). Off also ends
  // the embedding pause, like the device's FAULT embed_fail off.
  void setEmbedShim(const std::string& token) {
    embedShim_ = token;
    if (token.empty()) park_.clear();
  }

  // ---- the surface a scenario drives ---------------------------------------
  TurnRecord say(const std::string& chatId, const std::string& text) {
    cur_ = TurnRecord{};
    cur_.chatId = chatId;
    cur_.userText = text;
    // The engine seam fails closed too (CUM-459): whatever posted it (the Telegram
    // poll, POST /api/message), a Telegram chat the owner has not approved - or has
    // revoked since the message was queued - never gets a turn.
    if (!access_->mayConverse(chatId)) {
      std::fprintf(stderr, "[nimbusd] telegram: chat %s is not approved - no turn\n", chatId.c_str());
      return cur_;
    }
    // Deterministic commands (/clear, /help) are answered here, before any model
    // call: never a paid turn (device parity, orchestrator.cpp handleMessage).
    if (handleCommand(chatId, text)) {
      if (!cur_.deliveries.empty()) cur_.reply = cur_.deliveries.back();
      cur_.ok = true;
      return cur_;
    }
    // Safety net for the one-namespace rule below: the engine thread HOLDS such a
    // turn until it may run (EngineThread), so this only refuses a direct caller.
    if (turnMustWait(chatId)) {
      std::fprintf(stderr, "[nimbusd] chat %s must wait for another person's sub-agents\n", chatId.c_str());
      return cur_;
    }
    const uint32_t t0 = vclock::steadyMs();
    eng_->handleMessage(text, "Owner", chatId);
    cur_.seconds = (double)(uint32_t)(vclock::steadyMs() - t0) / 1000.0;
    cur_.tokensIn = eng_->lastTurnUsage().promptTokens;
    cur_.tokensOut = eng_->lastTurnUsage().completionTokens;
    cur_.ok = !cur_.deliveries.empty();
    if (!cur_.deliveries.empty()) cur_.reply = cur_.deliveries.back();
    turns_.push_back(cur_);
    flush();
    return cur_;
  }

  // Lane E2-P-PHOTO: engine 2's photo turn: the same offer sayWithPhotos makes (each photo kept by its
  // hash in photoDir(), its row written, the set in the shared slot), and the routed text engine 2
  // takes the set with. The caller drops an untaken set (orch::dropTurnImages) after its turn.
  // Lane E2-Z46: `rowTags` on each photo row ("e2" when an engine-2 turn takes the message; "" otherwise).
  std::string offerPhotoTurn(const std::string& chatId, const std::string& text, const std::vector<PhotoIn>& photos,
                             const std::string& rowTags = std::string()) {
    return photos_->offerTurn(chatId, "Owner", text, photos, rowTags);
  }
  std::string photoDir() { return memDir() + "/photos"; }

  // A turn that brings photos: the same turn as say(), with the photos offered to the
  // head as images (hosted_photos.h). A chat the owner has not approved gets no turn.
  TurnRecord sayWithPhotos(const std::string& chatId, const std::string& text, const std::vector<PhotoIn>& photos) {
    if (photos.empty() || !access_->mayConverse(chatId)) return say(chatId, text);
    const std::string routed = photos_->offerTurn(chatId, "Owner", text, photos);
    photos_->dropPageCopies();
    TurnRecord t = say(chatId, routed);
    orch::dropTurnImages();   // a turn that never started (a held or refused one) frees them
    return t;
  }

  // /help's list: engine 1's, or engine 2's /clear and /compact (E2-PAR1, plain/chat_commands.h).
  std::string helpText(const std::string& chat) const {
    if (opt_.engine == 2) return agent::plain::hostedHelpText(hosted::helpLines(access_->principalFor(chat).owner, voicePrice()));
    return "Commands on this instance:\n/clear - forget this conversation (keeps memory and files)\n"
           "/compact - summarize this conversation now\n/help - this list\n"
           "To chat, write without the slash.";
  }

  // The slash commands a hosted instance answers itself. /clear is the device's
  // light two-step (it explains and asks; "/clear yes" clears); /help lists them;
  // the device commands that need hardware or a routines engine say so; anything
  // else gets a deterministic reply instead of a paid model turn.
  bool handleCommand(const std::string& chat, const std::string& text) {
    const orch::Command cmd = orch::parseCommand(text);
    if (!cmd.isCommand) return false;
    const std::string& v = cmd.verb;
    if (commandHello(chat, cmd)) return true;
    if (v == "clear") {
      commandClear(chat, cmd.args);
      return true;
    }
    if (v == "compact") {
      commandCompact(chat);
      return true;
    }
    if (v == "loops" || v == "loop" || v == "skill") {
      commandRoutines(chat, v, cmd.args);
      return true;
    }
    if (v == "mcp") {
      commandServers(chat, cmd.args);
      return true;
    }
    for (const char* d : {"update", "remind", "fetch", "play"}) {
      if (v != d) continue;
      record(chat, "/" + v + " is not available on a hosted Nimbus yet.");
      return true;
    }
    commandUnknown(chat, v);
    return true;
  }
  void commandUnknown(const std::string& chat, const std::string& v) {
    // The reply is stored as an assistant row, so it never echoes free text a
    // sender chose (a "verb" can be a whole sentence spaced with non-ASCII blanks).
    const bool plain = !v.empty() && v.size() <= 24 &&
                       std::all_of(v.begin(), v.end(), [](char ch) { return isalnum((unsigned char)ch) || ch == '_'; });
    record(chat, (plain ? "There is no /" + v + " command." : std::string("There is no such command.")) +
                     " Send /help for the list, or write without the slash to chat.");
  }
  void commandServers(const std::string& chat, const std::string& args) {   // lane E2-SIGN1, as the device's
    const bool owner = access_->principalFor(chat).owner;
    record(chat, owner ? apps_.command(args) : "Only the owner can approve or block a service.");
    if (owner) connectorsChanged();
  }
  // ---- the first words and the voice (lane E2-DAY1, hosted_hello.h) ----
  bool commandHello(const std::string& chat, const orch::Command& cmd) {
    if (opt_.engine == 2 && cmd.verb == "voice") return commandVoice(chat, cmd.args), true;
    if (cmd.verb != "start" && cmd.verb != "help") return false;
    const bool hello = opt_.engine == 2 && cmd.verb == "start";
    if (hello) (void)newChats_.erase(chat);
    record(chat, hello ? helloText(chat) : helpText(chat));
    return true;
  }
  // What this instance can do now for this chat, for /start and for one that was just let in.
  std::string helloText(const std::string& chat) const {
    using nimbus::orch::Ability;
    hosted::CanDo c;
    c.keyed = anyHeadKey();
    c.owner = access_->principalFor(chat).owner;
    c.unread = hasCumulo() && !routerAbilities_.known();
    c.credit = creditWhy();
    c.others = othersAnswer();
    c.search = hosted::isThere(abilityState(Ability::Search));
    c.pictures = hosted::isThere(abilityState(Ability::ImageMake));
    c.hears = hosted::isThere(abilityState(Ability::VoiceIn));
    c.speaks = hosted::isThere(abilityState(Ability::VoiceOut));
    c.code = hosted::isThere(codeState());
    return hosted::helloText(c);
  }
  // A chat was let in on the page; it is greeted a moment later (greetTick), or with its first message. "This is me" lets the
  // chat in first and makes it the owner's right after, and the owner can do more than another person. Engine thread.
  void greet(const std::string& chat) {
    if (opt_.engine == 2) newChats_[chat] = steadyMs();
  }
  void greetNow(const std::string& chat) {
    if (!newChats_.erase(chat) || !onDeliver_ || !access_->mayConverse(chat)) return;
    record(chat, helloText(chat));
  }
  void greetTick() {
    std::vector<std::string> due;
    for (const auto& n : newChats_)
      if (steadyMs() - n.second >= kGreetAfterMs) due.push_back(n.first);
    for (const std::string& chat : due) greetNow(chat);
  }
  // How many things wait for the owner's yes or no: noted between turns, read by the page's Home (/api/state asks).
  void noteWaiting(unsigned n) { waitingAsks_.store(n); }
  unsigned waitingAsks() const { return waitingAsks_.load(); }
  // A message while no AI service has a key: its sender reads that, and no request goes out. His words are kept above the answer
  // and held for the import (rowTags), as those of a message a parked head holds: the conversation takes them in once there is a key.
  void tellNoService(const std::string& chat, const std::string& text) {
    if (!text.empty()) (void)captureEngine2Row(chat, "user", text, "");
    record(chat, hosted::noServiceYet());
  }
  bool anyHeadKey() const {
    for (size_t i = 0; i < nimbus::orch::kProviderSlotCount; ++i)
      if (keyedForEngine(nimbus::orch::kProviderSlots[i].slug)) return true;
    return false;
  }
  std::string voicePrice() const {
    return hosted::speechPrice(nimbus::orch::abilityRoute(nimbus::orch::Ability::VoiceOut, abilityView()));
  }
  // /voice: how spoken replies stand; /voice on: every reply of the owner's Telegram chats is spoken too, which switches
  // them on where they were off; /voice off: only when he asks. The answer names the price, so it counts as told.
  void commandVoice(const std::string& chat, std::string arg) {
    if (!access_->principalFor(chat).owner) {
      record(chat, hosted::kVoiceOwnerOnly);
      return;
    }
    for (char& ch : arg) ch = (char)tolower((unsigned char)ch);
    if ((arg == "on" || arg == "off") && !chooseVoice(arg == "on")) {
      record(chat, hosted::kNotSaved);
      return;
    }
    const HostedSettings st = settings_.get();
    record(chat, hosted::voiceText(spokenOn(st), st.voiceAll, abilityState(nimbus::orch::Ability::VoiceOut), voicePrice(),
                                   pausedWhy(nimbus::orch::Ability::VoiceOut)));
  }
  bool chooseVoice(bool all) {
    HostedSettings next = settings_.get();
    if (all) next.chooseSpoken(true);
    next.abil = nimbus::orch::withPageTold(next.abil, nimbus::orch::Ability::VoiceOut, abilityViewOf(next));
    return settings_.update([all, &next](HostedSettings& s) {
      if (all) s.chooseSpoken(true);
      s.voiceAll = all;
      s.abil = nimbus::orch::mergeTold(s.abil, next.abil);
    });
  }
  // Spoken replies as they stand: what the owner chose, else open with a Cumulo key.
  bool spokenOn(const HostedSettings& st) const { return st.spoken(hasCumulo()); }
  bool spokenOn() const { return spokenOn(settings_.get()); }
  // Every reply of this chat is spoken too.
  bool speaksAll(const std::string& chat) const {
    return settings_.get().voiceAll && TelegramAccess::isChatId(chat) && access_->principalFor(chat).owner;
  }
  // /loop grants on|off (RB-Q2a, ruling 80 item 5; device parity) is the owner's routine switch;
  // the rest of /loops, /loop and /skill is managed on the instance's page.
  void commandRoutines(const std::string& chat, const std::string& verb, const std::string& args) {
    const bool grants = verb == "loop" && (args == "grants on" || args == "grants off");
    if (!grants) {
      record(chat, "Routines and skills are managed on this instance's page. You can also ask "
                   "the assistant to set one up.");
    } else if (!access_->principalFor(chat).owner) {
      record(chat, "Only the owner can change what routines may do.");
    } else {
      loops_.setRoutineGrants(args == "grants on");
      record(chat, agent::plain::routineGrantsLine(args == "grants on", /*hosted=*/true));   // the device's lines (lane E2-COPYB)
    }
  }
  // /compact (device parity): the summary runs on the next engine tick and answers
  // with its own result, on this chat's channel.
  void commandCompact(const std::string& chat) {
    if (!access_->principalFor(chat).owner) {
      record(chat, "Only the owner can compact this conversation.");
      return;
    }
    const orch::ChatFold* f = folds_.peek(chat);
    if (!f || (f->msgsSinceFold == 0 && f->summary.empty())) {
      record(chat, "Nothing to compact yet.");
      return;
    }
    if (foldDriver_->requestManual(chat) == agent::FoldDriver::Manual::Full) {
      record(chat, "Other summaries are waiting. Try again in a few minutes.");
      return;
    }
    record(chat, "Compacting this conversation. A message follows when it is done.");
  }
  void commandClear(const std::string& chat, std::string arg) {
    if (!access_->principalFor(chat).owner) {
      record(chat, "Only the owner can clear this conversation.");
      return;
    }
    for (char& ch : arg) ch = (char)tolower((unsigned char)ch);
    if (arg == "yes" || arg == "confirm") {
      clearConversation(chat);
      record(chat, "Cleared this conversation and its active task. Long-term memory and files are kept.");
      return;
    }
    record(chat, "Clear this conversation and the current active task? Long-term memory and files are kept. "
                 "Send /clear yes to confirm.");
  }

  orch::FireOutcome scheduled(const std::string& chatId, const std::string& prompt,
                              const std::string& name, bool quietOk = false) {
    cur_ = TurnRecord{};
    cur_.chatId = chatId;
    cur_.userText = prompt;
    if (!access_->mayConverse(chatId)) {   // same fail-closed seam as say()
      orch::FireOutcome blocked;
      blocked.detail = "blocked: chat not approved";
      return blocked;
    }
    auto r = eng_->injectScheduledTurn(chatId, prompt, name, "", quietOk);
    if (!cur_.deliveries.empty()) cur_.reply = cur_.deliveries.back();
    cur_.ok = r.ok;
    turns_.push_back(cur_);
    flush();
    return r;
  }

  std::string callTool(const std::string& name, const std::string& argsJson) {
    std::string rpc = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" +
                      name + R"(","arguments":)" + argsJson + "}}";
    std::string out = reg_.handleRpc(rpc, principal());
    flush();
    return out;
  }

  // Outbound delivery hook: called (on the engine thread, inside a turn) with
  // every reply the engine produces, so the daemon can forward it to Telegram.
  // Set once at wiring time; the rig still records deliveries for scenarios.
  void setDeliver(std::function<void(const std::string&, const std::string&)> fn) {
    onDeliver_ = std::move(fn);
  }

  // Lane PROG: the running turn's round-boundary signals. Called on the engine
  // thread with the turn's chat, whether to send a typing keep-alive now, and
  // the turn's ONE progress line when it is time (empty otherwise).
  void setTurnProgress(
      std::function<void(const std::string&, bool, const std::string&)> fn) {
    onTurnProgress_ = std::move(fn);
  }

  agent::TurnEngine& engine() { return *eng_; }
  // Session usage since the process started, across engine rebuilds (CUM-546).
  // Engine thread (the snapshot publishes them for the HTTP thread).
  orch::TokenUsage sessionUsage() const {
    orch::TokenUsage u = carriedUsage_;
    u += eng_->sessionUsage();
    return u;
  }
  uint32_t turnCount() const { return carriedTurns_ + eng_->turnCount(); }
  orch::TokenUsage lastTurnUsage() const { return lastUsage_; }
  orch::ToolRegistry& registry() { return reg_; }
  // RB-TR1: the per-result clamp this turn applies and the loop's own setting (0: derived, as on
  // the device).
  size_t toolResultCap() { return toolResultCapNow(); }
  int loopResultCapSetting() { return config().loop.resultCap(); }
  int loopTotalCapSetting() { return config().loop.totalCap(); }
  orch::VectorMemory& vectors() { return vec_; }
  orch::Scratchpad& scratchpad() { return scratch_; }
  orch::MemConfig& memConfig() { return memCfg_; }
  orch::EpisodicStore& episodic() { return overlay_; }
  const Config& cfg() const { return cfg_; }
  // The instance's honest memory picture (the container's free/cap heap), for the
  // web app's "Free RAM" tile - a real hosted-process figure, never faked HW SRAM.
  uint32_t freeHeapBytes() const { return mem_.freeBytes(); }
  uint32_t heapCapBytes() const { return mem_.capBytes(); }
  // Memory follows the keys this instance holds (device parity, nimbus/orch/embed_pick.h):
  // an OpenAI-only instance embeds with OpenAI instead of queueing every write for a
  // Mistral key it will never get. Stored vectors keep their space; a working provider
  // is never overridden; the Cumulo key carries either direct route (embedRoute).
  // Runs on start, on every key save, and every 10 s for a verdict that changed.
  void applyEmbedPick() {
    pickEmbed();
    noteMemoryPayer();
  }
  void pickEmbed() {
    if (!opt_.embeddings) return;
    const bool hasVectors = vec_.size() > 0;
    const orch::EmbedPick p = orch::pickEmbedProvider(
        orch::EmbedConfig{opt_.embedHost, opt_.embedModel, opt_.embedDims}, usableEmbedKeys(!hasVectors), hasVectors,
        vec_.dims());
    if (p.act != orch::EmbedPickAct::Switch) return;
    memLog("memory: embeddings now via " + p.pick.provider + " (" + p.pick.model + ", " +
           std::to_string(p.pick.dims) + " wide); " + opt_.embedHost + " has no usable key");
    opt_.embedHost = p.pick.provider;
    opt_.embedModel = p.pick.model;
    opt_.embedDims = p.pick.dims;
    if (!hasVectors && p.pick.dims != vec_.dims()) vec_.configure(p.pick.dims);
    park_.clear();   // a new provider: try embeddings again at once
    saveEmbedCfg();
  }
  void embedPickTick() {
    const uint32_t now = steadyMs();
    if (lastPickMs_ && now - lastPickMs_ < 10000) return;
    lastPickMs_ = now;
    applyEmbedPick();
  }
  // Whether an embedding call can run right now (the master switch plus a route
  // with a key: direct, or through the Cumulo router). Engine thread only.
  bool embedAvailable() const {
    EmbedRoute r;
    return opt_.embeddings && embedRoute(opt_.embedHost, r);
  }
  // The live embedding config (engine thread only, like every embed call).
  std::string embedProvider() const { return opt_.embedHost; }
  std::string embedModelName() const { return opt_.embedModel; }
  int embedWidth() const { return opt_.embedDims; }
  // The route an embedding takes right now: "direct", "router" (the Cumulo key)
  // or "none" (off, or no key can carry it). For /api/mem/stats.
  std::string embedRouteLabel() const {
    EmbedRoute r;
    if (!opt_.embeddings || !embedRoute(opt_.embedHost, r)) return "none";
    return r.viaRouter ? "router" : "direct";
  }
  // Persist the whole-file stores after a web mutation (config/vector edit). Same
  // atomic writer flush() uses; safe to call on the engine thread.
  void persist() { flush(); }
  agent::HttpTransport& http() { return *http_; }
  PosixFiles& files() { return *files_; }
  const std::vector<TurnRecord>& turns() const { return turns_; }

  uint32_t totalIn() const { uint32_t n = 0; for (auto& t : turns_) n += t.tokensIn; return n; }
  uint32_t totalOut() const { uint32_t n = 0; for (auto& t : turns_) n += t.tokensOut; return n; }

  bool hostAvailable(const std::string& h) const { return !cfg_.providerKey(h).empty(); }

  // Whether the ENGINE may treat `h` as a keyed provider (CUM-541): every BYOK key,
  // and the instance's own Cumulo router key, which Config::providerKey() keeps out
  // of the BYOK-only paths (connector auth, embeddings-by-key). Device parity
  // (src/agent/store_config.cpp hasKey): the router head is a first-class keyed
  // provider, so [AVAILABLE MODELS] lists it and a spawn may run on it.
  bool keyedForEngine(const std::string& h) const { return !engineKey(h).empty(); }
  // The key the engine uses for `h` (the Cumulo router key for "cumulo").
  std::string engineKey(const std::string& h) const {
    return h == kCumuloSlug ? cumuloKey() : cfg_.providerKey(h);
  }

  // The sub-agent ladder the JobEngine walks: the configured order, then the
  // router keys this instance holds (Cumulo, then Z.ai) when the order does not
  // name them, so a one-key instance runs a spawn on its own key instead of
  // answering "No provider is configured to run that agent". A keyed BYOK
  // provider in the configured order still wins (it comes first).
  std::string subLadder() const {
    std::string ladder = subPriority();
    for (const char* r : {kCumuloSlug, kZaiSlug}) {
      if (!keyedForEngine(r) || nimbus::orch::modelInChoices(ladder, r)) continue;
      ladder += (ladder.empty() ? "" : ",") + std::string(r);
    }
    return ladder;
  }

  // The Cumulo router key from the canonical env (CUM-286). This is the daemon's
  // equivalent of the device's store::cumuloKey() - the material the "cumulo"
  // head places in its bearer, and the source that makes the router the fallback
  // head when no direct provider key is set.
  std::string cumuloKey() const { return cfg_.get(kCumuloEnvKey); }
  bool hasCumulo() const { return !cumuloKey().empty(); }

  // The model the cumulo head requests: an operator override (opt.models
  // ["cumulo"]) or the router default. Mirrors the device's orchModel("cumulo").
  std::string cumuloModel() const {
    // A fold rung pinned on another router model (thread-local: the engine thread's fold only).
    const std::string pinned = agent::providers::modelOverrideFor(kCumuloSlug);
    if (!pinned.empty()) return pinned;
    std::lock_guard<std::mutex> lk(modelsMu_);
    auto it = opt_.models.find(kCumuloSlug);
    return (it != opt_.models.end() && !it->second.empty()) ? it->second
                                                            : std::string(kCumuloModel);
  }

  // ---- connectors (CUM-424) -------------------------------------------------
  ConnectorsStore& connectors() { return conns_; }
  const ConnectorsStore& connectors() const { return conns_; }
  // Every successful connectors write drops the stored conversation id: Mistral
  // pins connectors at conversation creation, so the next turn must start a
  // fresh conversation carrying the new set (device parity: setOrchConvId("")).
  void noteConnectorsWrite() { convId_.clear(); }
  // E2-SIGN1. Any thread, after every change of the registry: what was kept for a connector that is gone, has another address
  // or is no longer approved goes at once.
  void connectorsChanged() {
    signins_->prune();
    appLog_.approvals(conns_.parsed());
  }
  Signins& signins() { return *signins_; }
  HostedAppLog& appLog() { return appLog_; }
  nimbus::orch::TokenRefusals& tokenRefusals() { return refusals_; }   // lane E2-CURB
  HostedApps& apps() { return apps_; }
  bool providerKeyed(const char* h) const { return !cfg_.providerKey(h).empty(); }
  // The host the turn ACTUALLY runs on, which the connector catalog, the web badge
  // and the Capabilities table all key "callable on your own turns" off: an explicit
  // orchHost, else the first KEYED provider in priority, else the router fallback
  // head, else the bare first token - the engine's resolveTurnHost rule. The old
  // raw-first-token badge told a mistral-only instance whose priority led with
  // openai that it was "running on openai", so it misjudged every connector.
  std::string hostBadge() const {
    const HostedSettings st = settings_.get();
    return nimbus::orch::resolveHeadHost(
        st.orchHost, st.provPrio,
        [this](const std::string& h) { return keyedForEngine(h); },
        hasCumulo() ? std::string(kCumuloSlug)
                    : (hostAvailable(kZaiSlug) ? std::string(kZaiSlug) : std::string()));
  }

  // ---- Telegram trust (CUM-459, the device model) -------------------------------
  // The fail-closed allowlist + RBAC table the owner manages in the web app. It
  // replaced the VNC stopgap (an "untrusted chat" set that only blocked sub-agent
  // spawns while EVERY chat still ran turns as the owner): an unapproved chat now
  // never reaches a turn at all, and an approved one runs as its real role.
  TelegramAccess& telegramAccess() { return *access_; }
  // web.search's handler deps (Tavily when the instance holds its key, else the provider's own search,
  // CUM-823) and whether one of them can run now. Engine 2's web_search reaches the same handler (lane E2-P-HOST1).
  // Lane E2-HST1: who searches is the ability table's answer.
  agent::websearch::WebSearchToolDeps webSearchDeps() {
    agent::websearch::WebSearchToolDeps wd;
    wd.search = [this](const std::string& q, int k) {
      using nimbus::orch::Ability;
      if (nimbus::orch::abilityRoute(Ability::Search, abilityView()).wire == nimbus::orch::AbilityWire::Tavily)
        return agent::websearch::search(*http_, tavilyKey_, q, k);
      agent::websearch::Result r = agent::providers::hostedWebSearch(providerDeps(), q, k);
      if (r.routeGone) noteAbilityGone(Ability::Search);
      // Lane E2-DAY1: refused for the account's credit: in words, and where it is added.
      const bool cumulos = nimbus::orch::abilityRoute(Ability::Search, abilityView()).who == nimbus::orch::Who::Cumulo;
      const std::string credit = cumulos && !r.ok ? creditWords(r.code) : std::string();
      if (!credit.empty()) r.err = credit;
      return r;
    };
    return wd;
  }
  bool webSearchOpen() const {
    return abilityState(nimbus::orch::Ability::Search) == nimbus::orch::AbilityState::Ok;
  }

  // ---- abilities (lane E2-HST1, design v6.5.0 B4 to B7) --------------------------
  // What the one table (nimbus/orch/ability_route.h) asks about this instance; any thread. The earlier engine shows it
  // the three searches it always had and no setting, so its search opens exactly as before.
  // `seam`: whose pauses count (abilitySeam); the page's whole view goes by the chat's, as the device's does.
  nimbus::orch::AbilityView abilityView(nimbus::orch::PaidSeam seam = nimbus::orch::PaidSeam::Chat) const {
    return abilityViewOf(settings_.get(), seam);
  }
  nimbus::orch::AbilityView abilityViewOf(const HostedSettings& st, nimbus::orch::PaidSeam seam = nimbus::orch::PaidSeam::Chat) const {
    using nimbus::orch::Who;
    nimbus::orch::AbilityView v;
    readAbilityKeys(v, seam);
    if (opt_.engine != 2) {
      v.keyed &= nimbus::orch::whoBit(Who::Tavily) | nimbus::orch::whoBit(Who::Mistral) | nimbus::orch::whoBit(Who::Zai);
      return v;
    }
    v.refused = refusedKeys(v.keyed);
    v.setting = st.abil;
    v.voiceInProv = st.sttProv;
    v.voiceOutProv = st.ttsProv;
    v.voiceOutOn = spokenOn(st) && hostedCan(nimbus::orch::Ability::VoiceOut);
    for (nimbus::orch::Ability a : {nimbus::orch::Ability::ImageMake, nimbus::orch::Ability::VoiceIn})
      if (!hostedCan(a)) v.setting = nimbus::orch::withOn(v.setting, a, false);
    v.router = routerAbilities_.list();
    v.gone = routerAbilities_.gone();
    v.ended = endedVoices();
    v.unread = hasCumulo() && v.router.empty() && !routerAbilities_.known();
    v.chatProv = hostBadge();
    v.memoryProv = memoryPayer();
    return v;
  }
  // A key that may chat but not make pictures pauses pictures alone (the device's ability_device.cpp seamOf).
  static nimbus::orch::PaidSeam abilitySeam(nimbus::orch::Ability a) {
    using nimbus::orch::Ability;
    using nimbus::orch::PaidSeam;
    return a == Ability::ImageMake ? PaidSeam::ImageGen : a == Ability::VoiceIn ? PaidSeam::Stt : a == Ability::VoiceOut ? PaidSeam::Tts : PaidSeam::Chat;
  }
  nimbus::orch::AbilityState abilityState(nimbus::orch::Ability a) const {
    return hostedAbilityState(a, abilityView(abilitySeam(a)));
  }
  // Cumulo refused an ability's last way: closed until its next list.
  void noteAbilityGone(nimbus::orch::Ability a) { routerAbilities_.markGone(a); }
  // An own key's voice is not there any more: not asked again until the next start, or until that key is another one (the
  // device's ability_device.cpp).
  void noteVoiceEnded(nimbus::orch::Who w) { voiceEnded_[w == nimbus::orch::Who::Mistral].store(keyMark(w)); }
  uint32_t keyMark(nimbus::orch::Who w) const { return nimbus::orch::parkKeyFingerprint(engineKey(nimbus::orch::whoSlug(w))); }
  uint8_t endedVoices() const {
    uint8_t bits = 0;
    for (const nimbus::orch::Who w : {nimbus::orch::Who::OpenAI, nimbus::orch::Who::Mistral}) {
      const uint32_t mark = voiceEnded_[w == nimbus::orch::Who::Mistral].load();
      if (mark && mark == keyMark(w)) bits |= nimbus::orch::whoBit(w);
    }
    return bits;
  }
  // The way of a paid request beside the chat: the same transport as the chat's, the keys as the engine reads them.
  // `signTo`: the Telegram chat that shows typing while the answer is awaited ("" none). A stop of the daemon ends the wait.
  PaidDoor paidDoor(const std::string& signTo = std::string()) {
    PaidDoor d;
    d.http = http_;
    d.routerHost = kCumuloHost;
    d.key = [this](nimbus::orch::Who w) { return engineKey(nimbus::orch::whoSlug(w)); };
    d.own = ownedHttp_.get();
    std::function<std::string()> sign;
    if (!signTo.empty() && cfg_.has("TELEGRAM_BOT_TOKEN")) sign = [this, signTo] { return typingSign(signTo); };
    d.waiting = WaitSign(std::move(sign), [] { return gDaemonStop.load(); });
    return d;
  }
  // One picture for engine 2's image_generate, made and stored. Engine thread; up to 90 seconds. `signTo`: as paidDoor's.
  HostedImage::Made makePicture(const HostedImage::Ask& ask, const orch::Principal& who, const std::string& signTo) {
    HostedImage h;
    h.door = paidDoor(signTo);
    h.files = files_.get();
    h.view = [this] { return abilityView(); };
    h.gone = [this] { noteAbilityGone(nimbus::orch::Ability::ImageMake); };
    h.shows = [this](const std::string& bytes, const char* mime, const std::string& about) { return photos_->shows(bytes, mime, about); };
    return h.make(ask, who);
  }
  // Lane E2-HAB1: code in Cumulo's sandbox as this instance stands now; any thread.
  CodeView codeView() const {
    const HostedSettings st = settings_.get();
    CodeView c;
    c.on = opt_.engine == 2 && st.codeOn;
    c.keyed = hasCumulo();
    c.known = routerAbilities_.known();
    c.offer = routerAbilities_.code();
    c.told = st.codeTold;
    const nimbus::orch::AbilityView v = abilityViewOf(st);
    c.open = (v.open & ~v.over & nimbus::orch::whoBit(nimbus::orch::Who::Cumulo)) != 0;
    return c;
  }
  nimbus::orch::AbilityState codeState() const { return nimbusd::codeState(codeView()); }
  // One run. Engine thread; up to a minute and a half. `signTo`: as paidDoor's.
  CodeRan runCode(const CodeAsk& ask, const std::string& signTo) {
    HostedCode h;
    h.door = paidDoor(signTo);
    h.offer = routerAbilities_.code();
    h.gone = [this] { routerAbilities_.markCodeGone(); };
    return h.run(ask);
  }
  // Lane E2-HAB1: whether another `n` bytes fit beside what this person keeps in Files (the file tools' own limit).
  bool roomFor(const orch::Principal& who, size_t n, std::string& err) const {
    const orch::Quota q = orch::effectiveQuota(who.role, who.quota);
    if (who.owner || !q.maxBytes) return true;
    std::lock_guard<std::recursive_mutex> g(files_->mutex());
    if (uint64_t(files_->toolsIndex().bytesFor(who.ns)) + n <= q.maxBytes) return true;
    return (err = orch::kMediaOverQuota).empty();
  }
  // The line of the owner's request that says what is not there now ("" when everything is), and how his replies are spoken
  // (E2-DAY1): read for each request, as a command or the page may change it between two.
  std::string closedHere() const {
    using nimbus::orch::Ability;
    const std::string closed = closed_here::lineOf([this](Ability a) {
      const nimbus::orch::AbilityState s = abilityState(a);
      return closed_here::Stands{s, s == nimbus::orch::AbilityState::Paused ? pausedWhy(a) : std::string()};
    }, {codeState(), creditWhy()});
    return closed_here::withSpoken(closed, abilityState(nimbus::orch::Ability::VoiceOut), settings_.get().voiceAll);
  }
  // Lane E2-DAY1: why Cumulo refuses for the account, as it said last (creditWords), "" when it does not: by its refusal, or by
  // its list. For the owner.
  std::string creditWhy() const {
    if (!hasCumulo()) return std::string();
    const std::string refused = creditWords(nimbus::orch::providerPark().causeOf(kCumuloSlug));
    return refused.empty() ? creditWords(routerAbilities_.closedReason()) : refused;
  }
  // The same for one ability that is paused: "" where somebody else does it. Without a row it was Cumulo's.
  std::string pausedWhy(nimbus::orch::Ability a) const {
    const nimbus::orch::AbilityRoute r = nimbus::orch::abilityRoute(a, abilityView(abilitySeam(a)));
    return !r.known || r.who == nimbus::orch::Who::Cumulo ? creditWhy() : std::string();
  }
  // What was said in one voice note. Engine thread; up to a minute. `signTo`: as paidDoor's.
  HostedEar::Heard hearVoice(const std::string& note, const std::string& signTo) {
    HostedEar e;
    e.door = paidDoor(signTo);
    e.view = [this] { return abilityView(abilitySeam(nimbus::orch::Ability::VoiceIn)); };
    e.gone = [this] { noteAbilityGone(nimbus::orch::Ability::VoiceIn); };
    e.closed = [this] { return routerAbilities_.closedReason("voice_in"); };
    return e.hear(note);
  }
  // What a voice note is answered with before it is downloaded: "" while this instance listens, or while only a pause
  // stands in the way (its turn says that one in its own words). Any thread: the poll thread asks for each note.
  std::string voiceLine() const { return voiceOpen_.load() ? std::string() : std::string(kVoiceNobody); }
  // Who speaks a reply, and in which voice; the chat's side (upload, receipt, paused) is the engine's.
  HostedMouth mouth(const std::string& signTo) {
    const HostedSettings st = settings_.get();
    HostedMouth m;
    m.door = paidDoor(signTo);
    m.view = [this] { return abilityView(); };
    m.gone = [this] { noteAbilityGone(nimbus::orch::Ability::VoiceOut); };
    m.ended = [this](nimbus::orch::Who w) { noteVoiceEnded(w); };
    m.voice = st.ttsVoice;
    m.voiceFor = st.ttsProv;
    return m;
  }
  // Who speaks as the settings stand, for the page and for a voice chosen alone: the owner's choice, else whose key pays,
  // else the shipped one.
  std::string speaker(const HostedSettings& st) const {
    if (!st.ttsProv.empty()) return st.ttsProv;
    const nimbus::orch::AbilityRoute r = nimbus::orch::abilityRoute(nimbus::orch::Ability::VoiceOut, abilityViewOf(st));
    return nimbus::orch::whoSlug(r.known ? r.who : nimbus::orch::Who::Mistral);
  }
  using AbilityWrites = std::vector<std::pair<const hosted::AbilityField*, std::string>>;
  // The page's ability choices (validated, hosted::applyAbilityField) as one change of the settings. Engine thread.
  // The page names the price beside the choice, so an ability changed there counts as told, for the one who pays now and
  // where there is a price; without one there was nothing to see and the notice still comes (withPageTold).
  std::function<void(HostedSettings&)> abilityWrite(const AbilityWrites& fields) const {
    const HostedSettings before = settings_.get();
    HostedSettings next = before;
    for (const auto& f : fields) (void)hosted::applyAbilityField(*f.first, f.second, nullptr, next);
    // A voice chosen alone is one of the service the page shows: the one that speaks now, also where the stored one has no key
    // any more (lane E2-SAY1).
    const auto posted = [&fields](const char* name) {
      return std::any_of(fields.begin(), fields.end(), [name](const auto& f) { return !std::strcmp(f.first->name, name); });
    };
    const nimbus::orch::AbilityRoute r = nimbus::orch::abilityRoute(nimbus::orch::Ability::VoiceOut, abilityViewOf(next));
    if (posted("ttsVoice") && !posted("ttsProv") && !next.ttsVoice.empty() && r.known) next.ttsProv = nimbus::orch::whoSlug(r.who);
    if (next.ttsProv.empty() && !next.ttsVoice.empty()) next.ttsProv = speaker(next);
    for (const auto& f : fields)
      if (!hosted::sameAbilityChoice(before, next, f.first->ability))
        next.abil = nimbus::orch::withPageTold(next.abil, f.first->ability, abilityViewOf(next));
    return [next](HostedSettings& s) {
      s.abil = next.abil;
      s.sttProv = next.sttProv;
      s.ttsProv = next.ttsProv;
      s.ttsVoice = next.ttsVoice;
      s.ttsOn = next.ttsOn;
      s.ttsAuto = next.ttsAuto;
      s.voiceAll = next.voiceAll;
    };
  }
  // Lane E2-DAY1: a message of a person, or a routine, is served next, and everything this instance can do is open for it.
  // What Cumulo offers is asked where it is not known, or was closed a moment ago; a price nobody was told yet goes out now,
  // before the answer. `chat`: who wrote ("" a routine); a message from Telegram shows that the bot is reached. `command`: one
  // that the instance answers itself, so it asks no model: what Cumulo said of the account stands, and is told. Engine thread,
  // between turns.
  void openAbilities(const std::string& chat, bool command = false) {
    if (opt_.engine != 2) return;
    const bool telegram = TelegramAccess::isChatId(chat);
    if (!chat.empty()) noteWrote(chat, command);
    if (!command) greetNow(chat);
    if (!chat.empty() && !command) askCumuloAgain();
    if (hasCumulo() && routerAbilities_.due(steadyMs() - abilityListMs_, /*asked=*/true)) {
      if (telegram) (void)typingSign(chat);   // Cumulo may take seconds
      relistAbilities(kListAskedMs);
    }
    if (telegram) telegramWaitMs_ = 0;
    tellPrices();
    if (telegram && pricesOwed()) telegramWaitMs_ = 0, tellOwed();   // it did not go out: once more, still before the answer
    readVoiceOpen();
  }
  // For nightAlone. A command of somebody else costs nothing and wakes nobody; what the assistant answers him may cost, and its
  // price goes first.
  void noteWrote(const std::string& chat, bool command) {
    const bool his = chat == kWebChatId || chat == ownerTelegramChat();
    if (his) ownerWroteAt_ = vclock::epoch();
    if (his || !command) askedAt_ = vclock::epoch();
  }
  // Cumulo refused for the account's credit, plan or limit, and nobody else has a key: the person may have changed that since,
  // so his message asks again instead of waiting for the half-hourly re-check. A refusal costs nothing, and its line says each
  // time how to add credit.
  void askCumuloAgain() {
    using nimbus::orch::ParkCause;
    nimbus::orch::ProviderPark& park = nimbus::orch::providerPark();
    const ParkCause why = hasCumulo() ? park.causeOf(kCumuloSlug) : ParkCause::Unspecified;
    if (why != ParkCause::WalletEmpty && why != ParkCause::NeedsPlan && why != ParkCause::KeyBudget) return;
    if (!othersAnswer()) park.forgetParks(steadyMs());
  }
  // A key of another AI service is there, which answers while Cumulo does not.
  bool othersAnswer() const {
    for (size_t i = 0; i < nimbus::orch::kProviderSlotCount; ++i) {
      const std::string slug = nimbus::orch::kProviderSlots[i].slug;
      if (slug != kCumuloSlug && keyedForEngine(slug)) return true;
    }
    return false;
  }
  // New cost is told first (B7): one message to the web chat and the first Admin's Telegram chat names what would open
  // and what it costs; what it named opens with it. Idle steps of the engine thread. A bot takes a moment to be
  // reached after a start (kNoticeWaitMs), and a choice that cannot be stored stays closed until the next start.
  void abilityTick() {
    if (opt_.engine != 2) return;
    readVoiceOpen();
    const uint32_t now = steadyMs();
    if (hasCumulo() && routerAbilities_.due(now - abilityListMs_)) relistAbilities();
    if (abilityTickMs_ && now - abilityTickMs_ < kAbilityTickMs) return;
    if (!ownerTelegramChat().empty() && now - startedMs_ < kNoticeWaitMs) return;
    abilityTickMs_ = now ? now : 1;
    tellPrices();
  }
  // The one message about what is new and what it costs, and what it opens. `all`: as if nothing had been told.
  struct Prices {
    std::string text;
    uint32_t told = 0;
    int code = -1;
  };
  Prices untoldPrices(bool all) const {
    Prices p;
    nimbus::orch::AbilityView v = abilityView();
    CodeView code = codeView();
    if (all) v.setting &= ~nimbus::orch::mergeTold(0, v.setting), code.told = -1;
    p.text = nimbus::orch::abilityNotice(v, /*hosted=*/true, p.told);
    const std::string more = hosted::codeNotice(code);   // E2-HAB1: in the same message, when both are new
    if (more.empty()) return p;
    p.text += (p.text.empty() ? "" : "\n\n") + more;
    p.code = code.price();
    return p;
  }
  // To the web chat and the owner's Telegram chat. Told while he had none there, or while the message did not go out before the
  // instance stopped, it is told there once, all of it, when it can be. At night it waits, and what it names stays closed, also
  // for a routine: no cost before he could read of it.
  void tellPrices() {
    if (!onDeliver_ || abilityToldFailed_ || nightAlone(askedAt_)) return;
    const bool chat = !ownerTelegramChat().empty();
    const bool again = chat && settings_.get().toldOnPageOnly && !pricesOwed();
    const Prices fresh = untoldPrices(false), p = again ? untoldPrices(true) : fresh;
    if (p.text.empty()) return;
    if (!fresh.text.empty()) record(kWebChatId, fresh.text);
    owe({p.text, /*row=*/true, /*prices=*/true});
    const bool waits = !chat || pricesOwed();
    if (settings_.update([&p, waits](HostedSettings& s) {
          s.abil = nimbus::orch::mergeTold(s.abil, p.told);
          if (p.code >= 0) s.codeTold = p.code;
          s.toldOnPageOnly = waits;
        }))
      return;
    abilityToldFailed_ = true;
    std::fprintf(stderr, "[nimbusd] abilities: the settings could not be saved; what is new stays closed until the next start\n");
  }
  // The copy voiceLine answers from: read at the start, with every save of the page and in every idle step. The engine may
  // be busy for minutes between two of those; a save waits for it too, and brings this copy along. A note that comes while
  // only its price is untold, or Cumulo's list unread, is taken in: openAbilities runs before its turn (E2-DAY1).
  void readVoiceOpen() {
    if (opt_.engine != 2) return;
    const nimbus::orch::AbilityState s = abilityState(nimbus::orch::Ability::VoiceIn);
    voiceOpen_.store(hosted::isThere(s) || s == nimbus::orch::AbilityState::NotRead);
  }
  static constexpr uint32_t kAbilityTickMs = 5000, kNoticeWaitMs = 60000, kListAskedMs = 6000, kGreetAfterMs = 2000;
  const TelegramAccess& telegramAccess() const { return *access_; }

  // ---- one person's background work at a time -----------------------------------
  // The shared JobEngine (lib/harness, tracked as CUM-463) keeps ONE pool of
  // sub-agent results: every result is folded into the NEXT turn whoever sends it,
  // and the report goes to the chat whose job finished last. That is fine for one owner and wrong for several
  // approved people (one would read another's calendar), so a hosted instance keeps
  // all queued, running and unreported sub-agent work inside ONE data namespace at
  // a time: a spawn from another namespace is refused with the reason, and a
  // member's turn from another namespace WAITS until that work is reported (the
  // engine thread holds it; nothing is dropped). The owner's own turns never wait.
  // Engine thread only.
  bool backgroundBusy() const {
    return jobs_ && (jobs_->activeCount() > 0 || jobs_->hasFreshResults());
  }
  bool turnMustWait(const std::string& chat) const {
    if (!backgroundBusy()) return false;
    const orch::Principal who = access_->principalFor(chat);
    return !who.owner && who.ns != bgNs_;
  }

  // ---- sub-agent jobs (device parity: orchestrator pollJobs -> JobEngine::pump) ----
  // One pump step: reap, the synthesis clock, at most one dispatch, one poll round.
  // Engine thread only (a Mistral dispatch is a synchronous provider call, and a
  // synthesis runs a whole turn) - the EngineThread drives it on every tick.
  int pumpJobs() {
    if (!jobs_) return 0;
    const int n = jobs_->pump();
    // Lane E2-P-HOST2: the chat whose finished reports the pump named runs them on engine 2, after the pump
    // (never inside a turn: this is the engine thread between tasks).
    if (!e2ReportsFor_.empty() && e2Reports_) {
      const std::string chat = std::move(e2ReportsFor_);
      e2ReportsFor_.clear();
      e2Reports_(chat);
    }
    return n;
  }
  // Lane E2-P-HOST2, set before the engine thread starts while engine 2 runs: the reports of a chat, as turns.
  void setEngine2Photo(std::function<bool(const std::string& chat, agent::plain::HelperFile& f)> fn) { e2Photo_ = std::move(fn); }
  void setEngine2Reports(std::function<void(const std::string& chat)> fn) { e2Reports_ = std::move(fn); }
  // Lane E2-Z7 (G24): engine 2's web panels (the summary card, the last turn, the turn log as the device's
  // plain::surface answers them, and its tool table), read on the engine thread. Unset: engine 1's panels.
  struct Engine2Web {
    std::function<std::string(int kind, const std::string& chat, uint64_t arg, size_t round)> ask;   // surface::Ask
    std::function<const nimbus::orch::ToolRegistry*()> tools;
    std::function<std::vector<std::pair<std::string, std::string>>()> heldRows;   // the Rules page's held notes
    std::function<std::string(bool approve, const std::string& rowId)> answerHeld;   // "" applied, else why not
    std::function<void()> clear;   // E2-MOV1: the page's Clear Conversation: a new conversation, as /clear yes
  };
  void setEngine2Web(Engine2Web w) { e2Web_ = std::move(w); }
  const Engine2Web* engine2Web() const { return opt_.engine == 2 && e2Web_.ask ? &e2Web_ : nullptr; }
  // An engine-2 turn's row in the day stream (the web chat's history, the way back to engine 1); no fold count.
  std::string captureEngine2Row(const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
    const std::string id = capture(chat, role, text, tags);
    if (photos_ && !std::strcmp(role, "user")) photos_->dropPageCopies();   // the person's message stands
    return id;
  }
  // Lane E2-MOV1, for a message an earlier process left (engine_thread.h). The number of the history's newest row (any
  // thread); whether that person's words stand in the chat after row `row` (the row of a photo comes before them, and a
  // kill can come between the two); whether an older release cleared the chat's conversation after it, up to row `upTo`.
  // Engine 2 runs messages in their order, so one that still waits was sent after every /clear engine 2 has run.
  uint32_t newestRow() const { return epiSeq_.load(); }
  bool personRowAfter(const std::string& chat, uint32_t row) const {
    return rowAfter(chat, row, [](const orch::EpisodicMessage& m) { return m.role == "user" && m.kind == orch::MsgKind::Message; });
  }
  bool clearedAfter(const std::string& chat, uint32_t row, uint32_t upTo) const {
    return rowAfter(chat, row, [upTo](const orch::EpisodicMessage& m) {
      return agent::isClearBoundary(m) && !orch::tx::hasTag(m.tags, orch::tx::kStoredTag) && orch::tx::rowIdNumber(m.id) <= upTo;
    });
  }
  // The message whose turn starts now had started before, the history's newest row being `row` then: a photo's row that
  // stands after it is this message's, and is not written again. Below 0: it had not.
  void photoRowsSince(int64_t row) { photoRowsSince_ = row; }
  void tellChat(const std::string& chat, const std::string& line) { send(chat, line); }
  // The same to a Telegram chat alone: the page had it. Nothing says it again later, so one that did not go out is tried
  // once more here.
  void sendOnly(const std::string& chat, const std::string& line) {
    if (telegramOut_) (void)(telegramOut_(chat, line) || telegramOut_(chat, line));
    else send(chat, line);
  }
  // Lane E2-Z18 (G57): an engine-2 turn's summary row, a Log row as the device writes it (the chat's chip).
  void captureEngine2Log(const std::string& chat, const std::string& json, const std::string& tags) {
    (void)capture(chat, "system", json, tags, orch::MsgKind::Log);
  }
  // Lane E2-Z18 (G38): engine 2's memory.edit over this instance's long-term memories, through engine 1's handlers.
  bool editMemoryFor(const orch::Principal& who, const std::string& op, const std::string& id, const std::string& text,
                     std::string& out) {
    orch::ToolResult r;
    if (!orch::editMemory(memCtx_, op, id, text, who, r)) {
      out = agent::plain::texts::tool_results::kMemBadArgs;
      return false;
    }
    out = r.success ? r.output : r.error;
    // Lane E2-Z26 (review item 10): the change is on the volume at once (engine 1's web route persists after its
    // own vector ops), so a hard stop never undoes a delete, a pin or a replace; a write that failed is said.
    if (r.success && !fsutil::writeFileAtomic(vectorsPath(), vec_.serialize()))
      out += agent::plain::texts::tool_results::kMemRamOnly;
    return r.success;
  }
  // Lane E2-Z9 (G04): the owner's open questions for engine 2: the store (openq.edit), the band and the raise-once
  // check after a delivered owner turn, under the same lock engine 1 takes.
  orch::OpenQToolContext openQContext() { return openqCtx(); }
  std::string openQBlock() { return openQBlockForRole(true); }
  std::string observeOwnerOpenQ(const std::string& ownerText, const std::string& reply) {
    std::lock_guard<std::mutex> g(prefsMu_);
    return orch::observeOpenQ(openq_, ownerText, reply);
  }
  // Lane E2-Z9 (G30): engine 2's router ladder moved the owner's router pick ("" = the router default).
  void setRouterPick(const std::string& model) { setModelPick(kCumuloSlug, model); }
  // search scope memories on engine 2: engine 1's memory.search, read only, as engine 1 dispatched it.
  bool searchMemoriesFor(const orch::Principal& who, const std::string& query, std::string& out) {
    const orch::ToolResult r = orch::searchMemories(memCtx_, query, who);
    out = r.success ? r.output : r.error;
    return r.success;
  }
  int engineNumber() const { return opt_.engine; }
  // Lane E2-Z9 (review of wave 2): this process's own mark in /api/state, so a tool that restarts the instance
  // (nimbusd/tools/engine_flip.py) takes only an answer from the new process.
  const std::string& bootId() const { return bootId_; }
  // Lane E2-Z2 (G33): engine 2 refused to start (before the engine thread starts): engine 1 runs this boot, and
  // /api/state says why; the stored choice stays, so a fixed key and a restart bring engine 2 back.
  void refuseEngine2(const std::string& why) {
    opt_.engine = 1;
    e2Refused_ = why;
    e2Stats_ = nullptr;
    // Lane E2-Z7: the job engine was built for engine 2's reports; engine 1 files them its own way (no result
    // re-parked at each boot, so no second paid synthesis). Called before the engine starts.
    if (jobs_) jobs_->dropReportTurns();
  }
  const std::string& engine2Refusal() const { return e2Refused_; }
  // Lane E2-Z2 (G106): engine 2's head refused its key or credit: on the Cumulo router the Providers badge learns
  // what it means, by engine 1's classifier over the router's reply (the reason as the refusal tap reads it).
  void notePlainRefusal(const std::string& slot, int status, const std::string& body) {
    if (slot != kCumuloSlug) return;
    agent::router_refusal::RouterRefusal r;
    r.status = status;
    JsonDocument d;
    if (deserializeJson(d, body) == DeserializationError::Ok) {
      const char* why = d["reason"] | "";
      if (!why[0] && d["error"].is<const char*>()) why = d["error"].as<const char*>();
      const char* msg = d["error"]["message"] | "";
      if (!msg[0]) msg = d["message"] | "";
      r.reason = std::string(why).substr(0, 48);
      r.message = std::string(msg).substr(0, 160);
    }
    recordRouterBadge(agent::router_refusal::classifyRefusal(r));
  }
  // An engine-2 head answered: its badge is working (engine 1's onTurnEnd).
  void notePlainWorked(const std::string& slot) { verify_.markWorking(slot); }
  // Lane E2-Z2 (G104): the head's provider deps over the instance's transport, for engine 2's photo uploads.
  agent::providers::ProviderDeps photoUploadDeps() { return headProviderDeps(); }
  // Lane E2-Z2 (G02): the rules store's context for engine 2's /prefs (the same store the Rules page writes).
  orch::PrefsToolContext prefsContext() { return prefsCtx(); }
  const std::string& dataDir() const { return opt_.dataDir; }
  // The engine-2 counters /api/state reads while engine 2 runs (null: engine 1).
  void setEngine2Stats(const Engine2Stats* s) { e2Stats_ = s; }
  const Engine2Stats* engine2Stats() const { return e2Stats_; }
  // Whether a pump can do real work right now (a job queued, running, or results
  // waiting for synthesis) - lets the engine thread mark itself busy around it.
  // Lane QW4 round 3: the stop list (helpers whose stop is not yet confirmed, read from
  // disk before the first pump) is work too, or nothing would ever ask them again.
  bool jobsBusy() const { return jobs_ && jobs_->hasBackgroundWork(); }
  agent::JobEngine& jobs() { return *jobs_; }
  // The running and queued sub-agents, for GET /api/orch and the page's watcher
  // (device sessionsJson). Engine thread: the snapshot publishes it.
  std::string sessionsJson() const {
    JsonDocument d;
    JsonArray a = d.to<JsonArray>();
    if (jobs_)
      for (const auto& s : jobs_->sessionInfos()) {
        JsonObject o = a.add<JsonObject>();
        o["tag"] = s.id;
        o["backend"] = s.provider;
        o["model"] = s.model;
        o["category"] = s.title;
        o["state"] = s.state;
      }
    std::string out;
    serializeJson(d, out);
    return out;
  }
  // Background work that may still deliver to the chat (device chatActivity).
  int activeJobCount() const { return jobs_ ? (int)jobs_->sessionInfos().size() : 0; }

  // ---- the conversation fold (device compactTick, over the same engine calls) ---
  // One step per engine-thread tick through the shared FoldDriver (fold_driver.h): at
  // most one rung of one cycle, nothing unless a chat is due, and a due automatic fold
  // waits for a quiet moment (OwnerFirstGate). The summary is stored first, then the
  // provider chain reset, then the boundary row (foldLanded). An automatic fold tells
  // the owner nothing; its record is the ev:compact row and the log.
  // `busy` marks the thread in flight around each rung's request.
  agent::FoldTick foldTick(const std::function<void(bool)>& busy) {
    if (!eng_ || !foldDriver_) return agent::FoldTick::Idle;
    // Lane E2-Z2 (G25): engine 2 compacts its own conversation; engine 1's summarizer and its cache fill stay off,
    // and only the shared search index's background indexing runs.
    if (opt_.engine == 2) {
      if (epi_ && epi_->hydrateTruncated()) epi_->backfillStep();
      return agent::FoldTick::Idle;
    }
    foldBusy_ = &busy;
    const agent::FoldTick t = foldDriver_->tick(steadyMs(), vclock::epoch32());
    foldBusy_ = nullptr;
    // The conversation cache's idle fill (device historyCacheTick): a page a pass after a
    // restart, between turns.
    eng_->historyIdleStep();
    // The store's background indexing (device memory_subsystem's backfill), a slice a pass
    // until the index holds every row (lane CTXR1): the boot scan reads the newest rows only,
    // and an index that never reaches a chat's anchor left its fold and its cache fill
    // walking the cold region on every read.
    if (epi_ && epi_->hydrateTruncated()) epi_->backfillStep();
    return t;
  }
  void noteFoldPumpEnd() { ownerFirst_.notePumpEnd(); }
  // Routines: one due fire per sweep (engine thread, between turns).
  void loopsTick(const std::function<void(bool)>& busy) {
    if (tzMoved_.exchange(false)) loops_.onTzChanged();
    loops_.tick(eng_ && eng_->turnInFlight(), busy);
  }
  HostedLoops& routines() { return loops_; }
  // Lane E2-SCHED: while engine 2 runs, the routines tick fires through it (Engine2Host::fire);
  // set before the engine thread starts.
  void setEngine2Fire(std::function<orch::FireOutcome(const orch::LoopFireRequest&)> fire) { e2Fire_ = std::move(fire); }
  HostedSkills& skills() { return *skills_; }
  // The chat's anchored summary ("" = never folded): diagnostics and the tests.
  orch::ChatFold foldState(const std::string& chat) const { return folds_.get(chat); }
  agent::FoldDriver& foldDriver() { return *foldDriver_; }
  // The last router selector a head turn worked on (the Selector refusal's fallback): tests.
  const std::string& lastGoodCumuloSelector() const { return lastGoodCumulo_; }
  // GET /api/fold/status (engine thread): the chat's fold health ("" = the default
  // chat: the Telegram owner when a bot runs here, else the web chat). False for a chat
  // the instance does not know.
  bool foldStatusJson(std::string chat, std::string& out) const {
    if (chat.empty()) chat = foldDefaultChat();
    if (!foldChatKnown(chat)) return false;
    const uint32_t now = vclock::epoch32();
    std::vector<agent::FoldStatus> all;
    for (const std::string& c : foldChats()) all.push_back(foldDriver_->status(c, steadyMs(), now));
    out = agent::foldStatusJson(foldDriver_->status(chat, steadyMs(), now), now, hostedOffsetAt(now), &all);
    return true;
  }
  // POST /api/fold/run (engine thread): queue a manual catch-up. 404 for an unknown chat,
  // 429 when the queue is full, else 202.
  int requestManualFold(std::string chat, std::string& chosen) {
    if (chat.empty()) chat = foldDefaultChat();
    if (!foldChatKnown(chat)) return 404;
    chosen = chat;
    if (opt_.engine == 2) return 409;   // lane E2-Z2 (G25): engine 2's own compaction, never engine 1's fold
    return foldDriver_->requestManual(chat) == agent::FoldDriver::Manual::Full ? 429 : 202;
  }

  // ---- connector discovery (lane E2-C1; device parity: connector_discovery_dev.cpp and
  // provider_verify runDiscoveryStep). What the Mistral key reaches is DISCOVERED by the portable
  // job (connector_discovery.h): the connector list read by its cursor, then each connector's
  // accounts at the user, workspace and organization scopes, one request a pass. The web layer
  // and the startup checks post one pass at a time on the engine thread (postDiscovery below), so
  // a turn posted meanwhile runs between two requests. The hand-entered Mistral cards tick from
  // the registry (workspaceFromRegistry). The registry is a file in the data folder, bound to the
  // key's tag: a changed or removed key empties it.
  struct WorkspaceProbe {
    int status = -1;        // last HTTP status (0 transport failure, -1 never ran)
    size_t bytes = 0;       // size of the last response body
    bool noted = false;     // the last sweep landed the connector list
    uint64_t epoch = 0;     // when it ran
    uint32_t runs = 0;      // requests sent since start (lets a poller see a new one)
  };
  // Whether a sweep would do anything: a Mistral key (or `assumeKey`, for a caller about to
  // apply one).
  bool wantsWorkspaceProbe(bool assumeKey = false) const {
    const bool keyed = assumeKey || !cfg_.providerKey("mistral").empty();
    if (opt_.engine != 2)   // engine 1 keeps the old rule: only for an enabled Studio connector
      return keyed && nimbus::orch::wantsMistralWorkspaceProbe(conns_.parsed());
    return keyed;
  }
  // Coalescing: at most one sweep request queued at a time. claimProbe() is true for the caller
  // that should post one; the sweep releases the claim as it starts, so a request that lands
  // mid-sweep queues exactly one follow-up (which goes on with the same sweep).
  bool claimProbe() { return !probeQueued_.exchange(true); }
  // A sweep is queued or running (the page's "N of M checked"), or a Check the page asked for waits: the page reads again.
  bool discoveryChecking() const {
    if (probeQueued_.load() || sweeping_.load()) return true;
    std::lock_guard<std::mutex> lk(wsMu_);
    return !checkWishes_.empty();
  }
  // Whether the answer is worth refreshing on a connectors write: none yet, or an
  // enabled Studio connector the last answer did not list (the owner may have just
  // added it in Mistral). A hosted page has no verify button to force this.
  bool workspaceStale() const {
    for (const auto& c : connectorsView())
      if (c.enabled && c.workspace != nimbus::orch::ConnectorInfo::Workspace::NotApplicable &&
          c.workspace != nimbus::orch::ConnectorInfo::Workspace::ListedSignedIn &&
          c.workspace != nimbus::orch::ConnectorInfo::Workspace::ListedNotSignedIn)
        return true;
    return false;
  }
  // Engine thread only: begin a sweep (a running one goes on where it stood). True when the
  // caller should drive it: no chain of passes is running already.
  bool startDiscovery() {
    probeQueued_.store(false);   // a request arriving from now on queues a follow-up
    if (!wantsWorkspaceProbe()) {   // engine 1's rule (a key and an enabled Studio card) for every caller
      sweeping_.store(false);
      return false;
    }
    loadRegistryOnce();
    const std::string key = cfg_.providerKey("mistral");
    if (!key.empty()) {
      connReg_.keyTag = nimbus::orch::mistralKeyTag(key);
      job_.start();
      if (opt_.engine == 2) extras_.sweepStarted();   // lane E2-C2: the key's organization and workspace first
      publishRegistry();
    }
    sweeping_.store(job_.running());
    if (chainLive_) return false;
    chainLive_ = true;
    return true;
  }
  // Engine thread only: one request of the sweep. True while the job wants another; the claim
  // is released when it does not.
  bool discoveryStep() {
    loadRegistryOnce();
    if (extrasStep(cfg_.providerKey("mistral"))) return discoveryWants();   // lane E2-C2: whoami, the checks first
    return jobStep();
  }
  bool jobStep() {
    const std::string key = cfg_.providerKey("mistral");
    std::string path;
    if (key.empty() || !job_.next(path)) {
      chainLive_ = false;
      sweeping_.store(false);
      return false;
    }
    const agent::HttpRequest req = discoveryRequest("GET", path, std::string(), key);
    agent::HttpResponse resp;
    std::string err;
    const bool sent = http_->exec(req, resp, err);
    const bool listing = connReg_.phase == nimbus::orch::SweepPhase::List;
    job_.begin();
    if (sent) job_.feed(resp.body.data(), resp.body.size());
    const auto step = job_.finish(sent ? resp.status : 0, sent, vclock::epoch());
    const bool listLanded = listing && connReg_.phase != nimbus::orch::SweepPhase::List && step != decltype(step)::Stopped;
    if (step != decltype(step)::Retry) {
      persistRegistry();
      publishRegistry();
    }
    {
      std::lock_guard<std::mutex> lk(wsMu_);
      wsProbe_ = WorkspaceProbe{sent ? resp.status : 0, resp.body.size(), listLanded || (wsProbe_.noted && !listing),
                                vclock::epoch(), wsProbe_.runs + 1};
    }
    std::fprintf(stderr, "[nimbusd] connectors: discovery GET %s HTTP %d (%zu bytes)%s\n", path.c_str(),
                 sent ? resp.status : 0, resp.body.size(),
                 step == decltype(step)::Stopped ? (" - stopped: " + connReg_.stopped).c_str() : "");
    const bool more = discoveryWants();
    if (!more) chainLive_ = false;
    sweeping_.store(more);
    // The next pass waits, as the device's does: a moment after an answer, a minute after a
    // failure (discoveryTick runs it between turns).
    nextDiscoveryMs_ = steadyMs() + (step == decltype(step)::Retry ? opt_.discoveryRetryMs : opt_.discoveryGapMs);
    return more;
  }
  // Engine thread, between tasks (EngineThread::pumpPeriodic): the next pass of a running sweep
  // once its spacing has passed.
  void discoveryTick() {
    if (!chainLive_ || (int32_t)(steadyMs() - nextDiscoveryMs_) < 0) return;
    (void)discoveryStep();
  }
  // A whole sweep inline (the one-shot CLI): true when the connector list landed.
  bool refreshMistralWorkspace() {
    startDiscovery();
    bool landed = false;
    while (discoveryStep()) landed = landed || wsProbe_.noted;
    return landed || workspaceProbe().noted;
  }
  // GET /api/connectors discovered.mistral ("null" before anything was found).
  std::string discoveredJson() const {
    std::lock_guard<std::mutex> lk(wsMu_);
    if (regView_.empty()) return "null";
    return checksAsWished(nimbus::orch::shareAsWished(regView_, wantShare_.load()), checkWishes_);
  }
  WorkspaceProbe workspaceProbe() const {
    std::lock_guard<std::mutex> lk(wsMu_);
    return wsProbe_;
  }
  // ---- lane E2-C2: the connector line, the two tools and the page (device parity: connector_discovery_dev.h) ----
  // Engine thread only (turns and discovery both run there): a copy of the registry when it is the key's now.
  bool connectorSnapshot(nimbus::orch::ConnectorRegistry& out) {
    loadRegistryOnce();
    const std::string key = cfg_.providerKey("mistral");
    if (key.empty() || connReg_.keyTag != nimbus::orch::mistralKeyTag(key)) return false;
    out = connReg_;
    out.shareOtherHeads = connectorShare(agent::plain::kConnectorProvider);   // lane E2-FBK1: as the page says it, in a running turn too
    return true;
  }
  void connectorUpdate(const std::function<void(nimbus::orch::ConnectorRegistry&)>& fn) {
    loadRegistryOnce();
    fn(connReg_);
    persistRegistry();
    publishRegistry();
  }
  agent::plain::ConnectorFacts connectorFacts() {
    loadRegistryOnce();
    const std::string key = cfg_.providerKey("mistral");
    const std::string tag = key.empty() ? std::string() : nimbus::orch::mistralKeyTag(key);
    const auto cards = agent::plain::workingCards(connectorsView(), [this](const std::string& p) {
      return p == "any" || (!p.empty() && !cfg_.providerKey(p).empty());
    });
    const nimbus::orch::ConnectorRegistry* fin = connFinished_.refreshed || !connFinished_.keyTag.empty() ? &connFinished_ : nullptr;
    agent::plain::ConnectorFacts f = agent::plain::connectorFacts(fin, agent::plain::foundState(connReg_, fin, tag), cards);
    f.refused = agent::plain::refusedApps(connectorsView());
    return f;
  }
  bool connectorShare(const std::string& provider) {
    const uint8_t wish = wantShare_.load();   // lane E2-FBK1: what the page says holds
    return provider == agent::plain::kConnectorProvider && (wish ? wish == 1 : connReg_.shareOtherHeads);
  }
  void setConnectorShare(bool on) {   // engine thread (the web layer posts it)
    const std::string key = cfg_.providerKey("mistral");
    if (!key.empty()) connectorUpdate([on](nimbus::orch::ConnectorRegistry& r) { r.shareOtherHeads = on; });
    uint8_t done = on ? 1 : 2;
    wantShare_.compare_exchange_strong(done, 0);   // lane E2-FBK1: a newer wish stays
  }
  void wishConnectorShare(bool on) { wantShare_ = on ? 1 : 2; }   // lane E2-FBK1: any thread; served until it is stored
  // Lane E2-HST1 (item 112): the page's Check of one found account, any thread: served as being checked from now on, however long
  // the engine thread is busy. New: the caller posts requestConnectorCheck; Waiting: one is posted already.
  enum class CheckAsk : uint8_t { NotListed, New, Waiting };
  CheckAsk wishConnectorCheck(const std::string& connector, const std::string& cred) {
    const CheckWish w{connector, cred};
    std::lock_guard<std::mutex> lk(wsMu_);
    JsonDocument d;
    if (regView_.empty() || deserializeJson(d, regView_) || !wishedAccount(d, w)) return CheckAsk::NotListed;
    if (std::find(checkWishes_.begin(), checkWishes_.end(), w) != checkWishes_.end()) return CheckAsk::Waiting;
    checkWishes_.push_back(w);
    return CheckAsk::New;
  }
  bool requestConnectorCheck(const std::string& connector, const std::string& cred) {   // engine thread
    loadRegistryOnce();
    const bool asked = extras_.askCheck(connReg_, connector, cred);
    if (asked) {
      publishRegistry();   // the page reads the account's checking flag
      sweeping_.store(true);
    }
    {   // the wish goes only now: the page sees no moment without the one or the other
      std::lock_guard<std::mutex> lk(wsMu_);
      checkWishes_.erase(std::remove(checkWishes_.begin(), checkWishes_.end(), CheckWish{connector, cred}), checkWishes_.end());
    }
    if (!asked) return false;
    if (!chainLive_) {
      chainLive_ = true;
      (void)discoveryStep();
    }
    return true;
  }
  agent::HttpTransport* httpTransport() const { return http_; }   // lane E2-C2: the connector tools' client
  // The Mistral key's organization and workspace names (any thread).
  bool mistralKeyNames(std::string& org, std::string& ws) const {
    std::lock_guard<std::mutex> lk(wsMu_);
    org = regOrg_;
    ws = regWs_;
    return !org.empty() || !ws.empty();
  }
  // Lane E2-Z79: the provider gave the stored Mistral key an accepted answer (any thread).
  bool mistralKeyAccepted() const {
    std::lock_guard<std::mutex> lk(wsMu_);
    return regOk_;
  }
  bool workspaceProbed() const {
    std::lock_guard<std::mutex> lk(wsMu_);
    return ws_.probed;
  }
  // ---- provider verify + model catalogs (CUM-545, device provider_verify) -------
  // One unmetered read of the provider's model list: its status is the badge
  // (verified / rejected / could not verify + reason) and its body is the catalog
  // the model picker and the prompt's model list read. Engine thread only (it uses
  // the engine's transport); readers take a copy from verify_.
  bool verifyProvider(const std::string& slug) {
    releaseVerify(slug);
    const std::string key = engineKey(slug);
    if (key.empty()) return false;
    ProbeTarget t;
    if (!probeTarget(slug, key, ProbeHosts{zaiHost(), kCumuloHost}, t)) return false;
    agent::HttpRequest req;
    req.method = "GET";
    req.host = t.host;
    req.path = t.path;
    req.timeoutMs = 15000;
    req.headers = t.headers;
    agent::HttpResponse resp;
    std::string err;
    const int status = http_->exec(req, resp, err) ? resp.status : 0;
    std::string reason;
    const int8_t verdict = probeVerdict(slug, status, reason, resp.body);
    verify_.record(slug, verdict, reason, status);
    if (status == 200) nimbus::orch::providerPark().keyWorks(slug.c_str(), nimbus::orch::parkKeyFingerprint(key));
    noteMemoryPayer();
    if (status == 200) {
      std::vector<nimbus::orch::ModelInfo> cat;
      nimbus::orch::parseModelsList(slug, resp.body, cat);
      // The router body is untrusted and only byte-bounded: the device's rule keeps
      // at most kCatalogMaxRows rows, the router default, each upstream's newest
      // model and the flagships first, and drops dated twins and ids no upstream
      // runs. Then the parser's (upstream, bare id) becomes the routable
      // "<upstream>/<model>" the picker posts back as the head selector.
      const orch::NamedDefaults named = orch::namedDefaults(slug.c_str(), orch::serializeModelStore({}, cat));
      if (slug == kCumuloSlug) {
        agent::router_catalog::protectHeads(cat, kCumuloModel);
        for (auto& m : cat) m.id = agent::router_catalog::selectorOf(m);
      }
      if (!cat.empty()) verify_.setCatalog(slug, std::move(cat), named);
      if (slug == kCumuloSlug) readRouterAbilities(t);
    }
    std::fprintf(stderr, "[nimbusd] verify %s: HTTP %d%s%s\n", slug.c_str(), status,
                 reason.empty() ? "" : " ", reason.c_str());
    return status == 200;
  }
  // Lane E2-HST1 (design v6.5.0 B9): what Cumulo can do beside chat, and at what price, read with its model list; also
  // unmetered. RouterAbilitiesStore::take says what each answer means.
  // Read again now and then (RouterAbilitiesStore::due), so a new price, or a way Cumulo refused, needs no restart.
  void relistAbilities(uint32_t limitMs = 15000) {
    ProbeTarget t;
    if (probeTarget(kCumuloSlug, cumuloKey(), ProbeHosts{zaiHost(), kCumuloHost}, t)) readRouterAbilities(t, limitMs);
  }
  void readRouterAbilities(const ProbeTarget& models, uint32_t limitMs = 15000) {
    if (opt_.engine != 2) return;
    abilityListMs_ = steadyMs();
    agent::HttpRequest req;
    req.method = "GET";
    req.host = models.host;
    req.path = "/router/abilities";
    req.timeoutMs = limitMs;
    req.headers = models.headers;
    req.maxResponseBytes = nimbus::orch::kRouterAbilitiesMax + 1;
    agent::HttpResponse resp;
    std::string err;
    const int status = http_->exec(req, resp, err) ? resp.status : 0;
    routerAbilities_.take(status, resp.body);
    std::fprintf(stderr, "[nimbusd] abilities of cumulo: HTTP %d\n", status);
  }
  ProviderVerify verifyState(const std::string& slug) const { return verify_.get(slug); }
  // The listed window (model_window.h listedWindowTokens): this instance's harvested
  // catalog answers by the device's rule (orch::listedCtxTokens). The lookup is
  // process-wide and the daemon runs one rig, as the spend ceiling's install does.
  static std::atomic<NimbusdRig*>& listedSelf() {
    static std::atomic<NimbusdRig*> self{nullptr};
    return self;
  }
  void installListedWindows() {
    listedSelf().store(this);
    nimbus::orch::installListedCtxLookup(+[](const char* host, const char* model) -> uint32_t {
      NimbusdRig* rig = listedSelf().load();
      return rig ? rig->listedWindow(host, model) : 0;
    });
    // Lane E2-HST1 (item 112): and whether a model takes photos, as on the device (model_refresh.cpp), for the new engine.
    if (engineNumber() == 2) nimbus::orch::installImageInputLookup(+[](const char* host, const char* model) -> int {
      NimbusdRig* rig = listedSelf().load();
      return rig ? rig->listedImageInput(host, model) : -2;
    });
  }
  int listedImageInput(const std::string& host, const char* model) const {
    std::vector<nimbus::orch::ModelInfo> rows = verify_.get(host).models;
    if (rows.empty()) return -2;   // no list of that provider
    for (nimbus::orch::ModelInfo& m : rows) m.upstream.clear();   // verifyProvider made a router row's id the whole selector
    return nimbus::orch::storeImageInput(host, nimbus::orch::serializeModelStore({}, rows), model ? model : "");
  }
  uint32_t listedWindow(const std::string& host, const std::string& model) const {
    const std::vector<nimbus::orch::ModelInfo> rows = verify_.get(host).models;
    if (rows.empty()) return 0;
    return nimbus::orch::listedCtxTokens(host, nimbus::orch::serializeModelStore({}, rows), model);
  }
  // At most one verify queued per provider (claim before posting; the verify
  // releases the claim as it starts, so a request mid-verify queues one more).
  bool claimVerify(const std::string& slug) {
    std::lock_guard<std::mutex> lk(verifyMu_);
    return verifyQueued_.insert(slug).second;
  }
  void releaseVerify(const std::string& slug) {
    std::lock_guard<std::mutex> lk(verifyMu_);
    verifyQueued_.erase(slug);
  }
  // The Recommended list the picker and the prompt read for a provider: the
  // harvested catalog when there is one, else the shared cold-start list
  // (orch::staticModelChoices, the device's source). Cumulo advertises only what
  // a spawn accepts (jd.modelIsValid): the harvested router catalog, else nothing
  // (the prompt then names the configured sub model).
  std::string modelChoicesFor(const std::string& h) const {
    const std::string harvested = listedChoices(h, verify_.get(h).models);
    if (!harvested.empty() || h == kCumuloSlug) return harvested;
    return nimbus::orch::staticModelChoices(h.c_str());
  }
  // The device's short list for a direct provider (one rule: the picker, the prompt); "" when its list was never read.
  static std::string listedChoices(const std::string& h, const std::vector<nimbus::orch::ModelInfo>& rows) {
    return h == kCumuloSlug ? catalogCsv(rows, nimbus::orch::RoleOrchestrator, 8) : nimbus::orch::directChoices(h, rows, 0);
  }
  // Lane E2-HST1 (ruling 691): the model of `role` on engine 2 while nobody picked one: the one table of defaults by the
  // device's rule (store.cpp defaultModelFor). It stays while the provider offers it, whatever else its list names.
  std::string defaultModelFor(const std::string& h, orch::DefaultRole role) const {
    const ProviderVerify v = verify_.get(h);
    const std::string listed = listedChoices(h, v.models);
    return orch::keptRoleDefault(h.c_str(), role, orch::effectiveModelChoices(h.c_str(), listed), !listed.empty(), v.named,
                                 orch::calendarNowOrZero((int64_t)vclock::epoch()));
  }
  // The Z.ai host: NIMBUSD_ZAI_BASE reduced to a bare host (a scheme, port or path
  // in the operator's value never becomes part of a hostname), else api.z.ai.
  std::string zaiHost() const {
    std::string b = cfg_.get("NIMBUSD_ZAI_BASE");
    const size_t sch = b.find("://");
    if (sch != std::string::npos) b = b.substr(sch + 3);
    b = b.substr(0, b.find_first_of("/:"));
    return b.empty() ? std::string(kZaiHost) : b;
  }

  // The credential state for one connector by the shared rule, against the current
  // workspace answer; a browser sign-in (E2-SIGN1) says whether the service still takes it.
  int8_t connectorAuth(nimbus::orch::ConnectorInfo c) const {
    const int8_t signin = signinState(c);
    c.refused = refusals_.any() && refusals_.refused(c, signins_->held(c));
    std::lock_guard<std::mutex> lk(wsMu_);
    return nimbus::orch::connectorAuthFor(c, ws_, signin);
  }
  // 1: signed in, 0: the service has ended it, -1: no browser sign-in. Marks the entry as one that has one.
  int8_t signinState(nimbus::orch::ConnectorInfo& c) const {
    const Signins::View v = signins_->view(c);
    if (!v.any) return -1;
    c.hasOauth = true;
    return v.ended ? 0 : 1;
  }
  // The parsed registry with auth + the workspace hint stamped: the ONE view the
  // model catalog, GET /api/connectors and /api/tools all read (device parity:
  // connectors.cpp portableList).
  // A Virtual Nimbus has no provider-file capture, so the hosted code_interpreter
  // stays off its wires (a file it built could never come back) and the web page
  // hides the Code sandbox switch; any stored Code Interpreter card is dropped the
  // same way the device drops it (applyCodeSandbox, wf_plan 3).
  std::vector<nimbus::orch::ConnectorInfo> connectorsView() const {
    auto cs = conns_.parsed();
    nimbus::orch::applyCodeSandbox(cs, false);
    const bool any = refusals_.any();
    for (nimbus::orch::ConnectorInfo& c : cs) {
      (void)signinState(c);
      c.refused = any && refusals_.refused(c, signins_->held(c));
    }
    std::lock_guard<std::mutex> lk(wsMu_);
    nimbus::orch::applyConnectorAuth(cs, ws_, [this](nimbus::orch::ConnectorInfo c) { return signinState(c); });
    if (opt_.engine == 2) apps_.holdTools(cs);
    return cs;
  }
  // What holds a provider off on `seam` (the shared park: a 402 or 401 parks a VN
  // provider as it does a device's). A Virtual Nimbus has no monthly budget check.
  // `dueIsOpen`: the prompt's reads (a park whose re-check is due is open); the head guard
  // reads Chat without it, as the device does.
  static nimbus::orch::HeadPause pauseOf(const std::string& p, nimbus::orch::PaidSeam seam,
                                         bool dueIsOpen = true) {
    return nimbus::orch::parkPause(p, seam, steadyMs(), dueIsOpen);
  }
  // Lane E2-HST1: which keys the ability table may count on, and which are open now (no park, no pause, the month's
  // limit not reached). Tavily has no park here: its own plan refuses.
  void readAbilityKeys(nimbus::orch::AbilityView& v, nimbus::orch::PaidSeam seam) const {
    using nimbus::orch::Who;
    const bool frozen = nimbus::orch::spendFrozen();
    for (Who w : {Who::Cumulo, Who::OpenAI, Who::Anthropic, Who::Mistral, Who::Zai}) {
      const char* slug = nimbus::orch::whoSlug(w);
      if (w == Who::Cumulo ? !hasCumulo() : !providerKeyed(slug)) continue;
      v.keyed |= nimbus::orch::whoBit(w);
      if (!frozen && !nimbus::orch::pauseHolds(pauseOf(slug, seam))) v.open |= nimbus::orch::whoBit(w);
    }
    if (!cfg_.has("TAVILY_API_KEY")) return;
    v.keyed |= nimbus::orch::whoBit(Who::Tavily);
    v.open |= nimbus::orch::whoBit(Who::Tavily);
  }
  // Lane E2-CURF: the provider refused this key (a 401), by its last check or by an answer since. A key that was not checked
  // yet is no refused key, nor one that may not read the model list (a 403): it may do all the rest.
  bool keyRefused(const std::string& slug) const {
    return verify_.refused(slug) ||
           nimbus::orch::providerPark().keyRefused(slug.c_str(), nimbus::orch::parkKeyFingerprint(engineKey(slug)));
  }
  uint8_t refusedKeys(uint8_t keyed) const {
    using nimbus::orch::Who;
    uint8_t bits = 0;
    for (Who w : {Who::Cumulo, Who::OpenAI, Who::Anthropic, Who::Mistral, Who::Zai})
      if ((keyed & nimbus::orch::whoBit(w)) && keyRefused(nimbus::orch::whoSlug(w))) bits |= nimbus::orch::whoBit(w);
    return bits;
  }
  // Whose key pays for the memory's embeddings, for the page ("" while they are off). Any thread: the setting it is read
  // from is the engine thread's, which writes this copy when it or a key changes.
  std::string memoryPayer() const {
    std::lock_guard<std::mutex> lk(payerMu_);
    return memoryPayer_;
  }
  void noteMemoryPayer() {
    EmbedRoute r;
    std::string who;
    if (opt_.embeddings) who = embedRoute(opt_.embedHost, r) && r.viaRouter ? std::string(kCumuloSlug) : opt_.embedHost;
    std::lock_guard<std::mutex> lk(payerMu_);
    memoryPayer_ = who;
  }
  // Does a head on `h` run the tool loop (web.search on its own turn)? The device's rule:
  // native hosts and Z.ai, the Cumulo head on one of those upstreams, never custom.
  bool headRunsTools(const std::string& h) const { return nimbus::orch::headRunsToolLoop(h, cumuloModel()); }
  // The provider state the catalog and the capability scope read. `headCallsTools`:
  // the head runs a tool loop, so web.search (a Tavily key) is a web route (CUM-822).
  nimbus::orch::ProviderState providerState(bool headCallsTools = true) const {
    nimbus::orch::ProviderState ps;
    ps.openaiKeyed = providerKeyed("openai");
    ps.anthropicKeyed = providerKeyed("anthropic");
    ps.mistralKeyed = providerKeyed("mistral");
    // CUM-821: a parked provider is PAUSED in the catalog and no spawn or file route.
    ps.openaiPause = pauseOf("openai", nimbus::orch::PaidSeam::Spawn);
    ps.anthropicPause = pauseOf("anthropic", nimbus::orch::PaidSeam::Spawn);
    ps.mistralPause = pauseOf("mistral", nimbus::orch::PaidSeam::Spawn);
    ps.hostPause = pauseOf(hostBadge(), nimbus::orch::PaidSeam::Chat);
    ps.webSearchTool = headCallsTools && webSearchOpen();
    ps.capProbe = 0;   // no verify cache: report key presence, never claim "verified"
    ps.currentHost = hostBadge();
    ps.mistralHeadCarriesStudio = false;   // Studio connectors ride subs only (headDeps)
    // The durable volume keeps files (the SD role, web_api.h mem/stats). Engine 2 brings a sub-agent's file back
    // (HelperFileFetch, lane E2-SUB1); engine 1 has no way to, and files.pdf is not registered: its PDF line says so
    // instead of promising a file (pdfRoute).
    ps.fileStoreReady = true;
    ps.fileCapture = opt_.engine == 2;
    ps.pdfWriter = opt_.engine == 2;   // E2-HAB1: pdf_write (hosted_pdf.h)
    return ps;
  }
  // The "[PROVIDERS & CONNECTORS]" block exactly as the next turn's context gets it
  // ("" when no connector is configured, matching the turn path).
  // The catalog as the engine renders it for the current head (its rule: the tool loop on and
  // this head runs it), for GET /api/connectors/catalog.
  std::string connectorsCatalogForHead() const {
    return connectorsCatalog(settings_.get().toolLoop && headRunsTools(hostBadge()));
  }
  // E2-Z32 (ruling 136 item 1): the catalog connectors a keyed provider could run that are not set up here.
  std::vector<std::string> connectorsToAdd() const {
    std::vector<std::string> out;
    for (const nimbus::orch::ConnectorSetup& s : nimbus::orch::connectorSetups(connectorsView(), providerState()))
      out.push_back(s.id);
    return out;
  }
  std::string connectorsCatalog(bool headCallsTools = true) const {
    auto cs = connectorsView();
    if (cs.empty()) return std::string();
    return nimbus::orch::catalogText(cs, providerState(headCallsTools));
  }

  // True iff at least one chat provider is configured - a direct BYOK key OR the
  // Cumulo router key. Drives the web chat page's honest "no provider key
  // configured" state (CUM-211/CUM-286): a keyless instance produces no reply,
  // so the surface must say so, but a Cumulo-only instance DOES reply (via the
  // router head) and must read healthy, never degraded.
  // Enumerated over the CANONICAL registry (anySlotWhere), not a hand-listed provider
  // array: the b2f4930 / CUM-246 drift ("anyKeyed missed cumulo/zai") that told a
  // Z.ai-only instance it had no provider - and so never dispatched its turn - cannot
  // recur, because a slot added to provider_slots.h is counted here with no edit.
  // cumulo is the router key (not a BYOK env slot), so it is read via hasCumulo().
  bool anyProviderConfigured() const {
    return nimbus::orch::anySlotWhere([this](const char* slug) {
      if (std::string(slug) == kCumuloSlug) return hasCumulo();
      return !cfg_.providerKey(slug).empty();
    });
  }

  // ---- in-app provider keys (CUM-279, device parity) ------------------------
  // Canonical env name for a provider slug - delegates to the single source in
  // Config (daemon_config.h). Empty for an unknown slug (the caller rejects it).
  static std::string keyEnvFor(const std::string& host) {
    return Config::providerEnvName(host);
  }
  // Map a web /api/orch key FIELD back to its provider slug through the CANONICAL
  // registry (lib/core provider_slots.h): the device UI posts `oaiKey`/`antKey`/
  // `mistKey`/`zaiKey`/`cumuloKey` (NOT `<slug>Key` - `oaiKey` != `openaiKey`), so a
  // suffix strip silently dropped every direct-provider write (CUM-445). The registry
  // is the ONE table the device, this GET, and this POST all read, so the field name
  // can never drift again. Empty for a field no slot owns.
  static std::string hostForKeyField(const std::string& field) {
    for (size_t i = 0; i < nimbus::orch::kProviderSlotCount; i++)
      if (field == nimbus::orch::kProviderSlots[i].keyField)
        return std::string(nimbus::orch::kProviderSlots[i].slug);
    return std::string();
  }

  // Set (or clear, when `key` is empty) a provider key from the running UI and make
  // it take effect. Device parity (owner ruling, CUM-279): the key you set in the UI
  // is the one the instance uses. Persisted to a durable, owner-only secrets file
  // (survives a pod restart) and applied WITHOUT a restart by rebuilding the engine
  // in place - a head for a newly keyed provider is registered at build time, so a
  // rebuild is how it takes effect. MUST run on the engine thread (serialized, never
  // mid-turn - the web layer dispatches it there and refuses mid-turn with a 503).
  bool applyProviderKey(const std::string& host, const std::string& posted) {
    const std::string env = keyEnvFor(host);
    const std::string key = storableKey(posted);   // stored without spaces around it (CUM-545)
    if (env.empty() || (!posted.empty() && key.empty())) return false;
    const std::string was = hostBadge();
    cfg_.setOverride(env, key);   // authoritative; an empty key erases the override
    saveSecrets();
    verify_.forget(host);         // a new key starts unverified; the web layer re-verifies it
    keepHead(was, host);
    if (host == kCumuloSlug) routerAbilities_.useKey(cumuloKey());   // E2-HST1: another one is closed until its own list is read
    // Device parity (resetMistralConnectorsProbe on a mistKey write): a connector
    // listed under the OLD key's workspace must not read usable under the new key
    // until a fresh probe lands (the web layer kicks one right after).
    if (host == "mistral") {
      job_.abandon();   // lane E2-C1: the discovered connectors were the old key's too
      connReg_ = nimbus::orch::ConnectorRegistry();
      connFinished_ = nimbus::orch::ConnectorRegistry();   // lane E2-C2: the line, the switch and the names go too
      extras_ = agent::plain::DiscoveryExtras();
      regLoaded_ = true;
      std::remove(registryPath().c_str());
      std::lock_guard<std::mutex> lk(wsMu_);
      ws_ = nimbus::orch::MistralWorkspace();
      regView_.clear();
      regOrg_.clear();   // lane E2-C2
      regWs_.clear();
      regOk_ = false;   // lane E2-Z79
    }
    applyEmbedPick();             // memory follows the keys this instance now holds
    buildEngine();                // re-register heads for the new key set
    ++keyGen_;
    return true;
  }
  // Ruling 746: who answers never changes by itself (device parity: store.cpp keyWrite). `was`: who answered before the key of `saved`
  // was written; at a start, who answered last, because a key saved in the portal comes as another environment.
  void keepHead(const std::string& was, const std::string& saved) {
    const std::string pin = nimbus::orch::headAfterKey(was, hostBadge(), saved, [this](const std::string& h) {
      return keyedForEngine(h) && verify_.get(h).verify != 0;
    });
    if (!pin.empty()) (void)updateSettings([&pin](HostedSettings& s) { s.orchHost = pin; });
    noteHead();
  }
  void noteHead() {
    const std::string now = hostBadge();
    if (keyedForEngine(now) && now != lastHead()) fsutil::writeFileAtomic(headPath(), now);
  }
  std::string headPath() const { return memDir() + "/head.txt"; }
  std::string lastHead() const {
    std::string h;
    (void)fsutil::readFile(headPath(), h);
    return h;
  }
  // The web search key from the page (device parity, Abilities > Web search),
  // durable with the provider keys; web.search is offered from the next turn on, and
  // goes when the key is cleared. Engine thread. False when the key cannot be stored.
  bool applyTavilyKey(const std::string& posted) {
    const std::string key = storableKey(posted);
    if (!posted.empty() && key.empty()) return false;
    cfg_.setOverride("TAVILY_API_KEY", key);
    saveSecrets();
    registerWebSearchTool();
    return true;
  }
  // Set (or clear, when `model` is empty) a per-head model pick from the running UI
  // (device parity: store::setOrchModel, "" -> provider default). The hosted head
  // has no live-harvested choice list to validate against, so the gate is shape,
  // not membership: a bounded selector token ("glm-4.5-flash", "zai/glm-4.5-flash").
  // The cumulo head resolves its router route from this at engine build (CUM-425),
  // so the same rebuild-on-the-engine-thread discipline as applyProviderKey applies.
  bool applyOrchModel(const std::string& host, const std::string& model) {
    if (keyEnvFor(host).empty()) return false;   // unknown provider slug
    if (!validSelector(model)) return false;
    setModelPick(host, model);
    buildEngine();                // the head captures its model/route at build time
    ++keyGen_;                    // the web save-flow polls this counter
    return true;
  }

  // Monotonic key-change counter, surfaced as the providers' verify timestamp so the
  // web save-flow's poll observes the change (a hosted instance has no cheap verify).
  uint32_t keyGen() const { return keyGen_.load(); }

  // Served-by of the most recent turn (CUM-236), for the web chat's honest footer.
  bool lastFallback() const { return lastFallback_; }
  std::string lastServedBy() const { return lastServedBy_; }

  const Options& options() const { return opt_; }
  // The sub-agent provider ladder (device store::subPriority): the configured one,
  // else the head priority.
  std::string subPriority() const {
    const HostedSettings st = settings_.get();
    return st.subPrio.empty() ? st.provPrio : st.subPrio;
  }

  // ---- the owner's settings (CUM-543) ---------------------------------------
  HostedSettings settings() const { return settings_.get(); }
  // Apply a settings change, only if it persists on the instance volume. A new
  // time zone takes effect at once (the next turn's clock and /api/state read it);
  // clearing it returns to the operator's TZ, else UTC - the same zone a restart
  // would run. Callers validate first (hosted_settings.h). Thread-safe (the store
  // and the tz lock); called from the engine thread (/api/orch) and the HTTP
  // thread (/api/config).
  bool updateSettings(const std::function<void(HostedSettings&)>& fn) {
    const HostedSettings before = settings_.get();
    const std::string& tzBefore = before.devTz;
    if (!settings_.update(fn)) return false;
    if (settings_.get().orchHost != before.orchHost || settings_.get().provPrio != before.provPrio) noteHead();
    const std::string tzAfter = settings_.get().devTz;
    if (tzAfter != tzBefore) {
      hosted::applyTz(tzAfter.empty() ? envTz_ : tzAfter);
      tzMoved_.store(true);   // routines are the engine thread's: its next tick rebases them
    }
    return true;
  }
  // The time zone /api/state shows: the owner's, else the operator's TZ, else UTC.
  std::string clockTz() const {
    const std::string tz = settings_.get().devTz;
    if (!tz.empty()) return tz;
    return envTz_.empty() ? std::string("UTC") : envTz_;
  }

  // The web app's "Clear conversation" and the /clear command (device parity,
  // orchestrator.cpp clearConversation, CUM-511): a boundary row in the chat's own
  // history that every conversation read stops at, the chat's provider-side thread
  // and running notes dropped, and the scratchpad's active task cleared. Long-term
  // memory, files and the history itself are kept. Engine thread.
  void clearConversation(const std::string& chat) {
    if (const Engine2Web* e2 = engine2Web(); e2 && e2->clear) return e2->clear();
    const std::string boundary = capture(chat, "system", agent::kClearBoundaryText, agent::kClearBoundaryTag);
    if (eng_) eng_->clearChatConv(chat);
    memory_.erase(chat);
    scratch_.setActiveTask("");
    // A clear is not a fold: empty summary, zeroed counters, epoch 0 (device parity). The
    // anchor is the boundary row (lane CTXR1): no later fold reads a row before it.
    folds_.applyFold(chat, std::string(), 0, boundary);
    if (foldDriver_) foldDriver_->noteCleared(chat);   // a cycle's slice is gone with it
    if (skills_) skills_->dropChat(chat);
    flush();
  }
  // Lane E2-MOV1: engine 2's /clear ends the one conversation of all of the owner's chats. The earlier engine keeps one for
  // each, and what it carries beside the words: after the way back it has to start as after a /clear of its own. `row`: the
  // page's boundary row, stored. The others need its words: v5.2.1 looks for the newest boundary of a chat by them.
  void clearOldConversations(const std::vector<std::string>& chats, const std::string& row) {
    for (const std::string& chat : chats)
      folds_.applyFold(chat, std::string(), 0,
                       chat == kWebChatId ? row : captureEngine2Row(chat, "system", agent::kClearBoundaryText, std::string(agent::kClearBoundaryTag) + ",e2"));
    scratch_.setActiveTask("");
    flush();
  }
  // "Erase the assistant's memory" (device requestMemoryClear): every chat's
  // running notes; the directive and long-term memory are kept. Engine thread.
  void clearRunningMemory() { memory_.clear(); }
  // Drop every provider-side conversation so the next turn starts clean (device
  // convReset). Engine thread.
  void resetConversations() { convId_.clear(); }

  // Per-provider sub-agent model picks (device subM_<slug>, "" = the head's model).
  bool applySubModel(const std::string& host, const std::string& model) {
    if (keyEnvFor(host).empty() || !validSelector(model)) return false;
    storePick(subModels_, subModelsPath(), host, model);
    return true;
  }
  // The model a spawn on `h` runs, and engine 2's summaries and routines: the sub pick, else the table's (engine 1: the
  // head's model there).
  std::string subModelFor(const std::string& h) const {
    {
      std::lock_guard<std::mutex> lk(modelsMu_);
      auto it = subModels_.find(h);
      if (it != subModels_.end()) return it->second;
    }
    if (opt_.engine == 2) return defaultModelFor(h, orch::DefaultRole::Sub);
    return h == kCumuloSlug ? cumuloModel() : modelFor(h);
  }
  // A provider key as it is stored (CUM-545), by the shared credential rule the
  // device applies (lib/core key_shape.h): the spaces around it dropped (a header
  // never carried them), then 1 to kKeyMax printable ASCII characters with no space
  // or control character inside. Keys are stored one KEY=VALUE per line in the
  // secrets file, so a line break in a value would add lines of the poster's
  // choosing that the next start reads as config. "" when it cannot be stored.
  // Only a new key from the page meets the field's own shape too (keyShapeErrorFor):
  // a stored key is held to this rule alone, so a key that worked before still loads.
  static constexpr size_t kKeyMax = 512;
  static std::string storableKey(const std::string& v) {
    const std::string t = nimbus::orch::trimSpaces(v);
    if (t.empty() || t.size() > kKeyMax || !nimbus::orch::credentialCharsOk(t)) return std::string();
    return t;
  }
  // The device's own check and owner sentence for a key posted to provider `host`
  // (POST /api/orch): its field's shape in key_shape.h. "" when `posted` fits.
  static std::string keyShapeErrorFor(const std::string& host, const std::string& posted) {
    const nimbus::orch::ProviderSlot* slot = nimbus::orch::findProviderSlot(host.c_str());
    const nimbus::orch::KeyShape* ks = slot ? nimbus::orch::keyShapeFor(slot->keyField) : nullptr;
    if (ks) return nimbus::orch::keyShapeError(*ks, posted);
    return storableKey(posted).empty() ? "That key is not valid. Paste just the key and save again." : "";
  }
  // The env names the secrets file may hold: the in-app provider keys, nothing else.
  static bool secretsName(const std::string& name) {
    if (name == "TAVILY_API_KEY") return true;   // the web search key, set on the page like the device
    return nimbus::orch::anySlotWhere([&name](const char* slug) { return name == Config::providerEnvName(slug); });
  }
  // A secrets-file line's stored form: the provider key it holds (storableKey), or
  // "" when it is not one clean provider key, logging the NAME (never the value)
  // with `what` saying what happens to it.
  static std::string storedSecret(const std::string& name, const std::string& value, const char* what) {
    const bool known = secretsName(name);
    const std::string stored = known ? storableKey(value) : std::string();
    if (stored.empty())
      std::fprintf(stderr, "[nimbusd] secrets: %s %s (not a clean provider key)\n", what,
                   known ? name.c_str() : "a line with an unknown name");
    return stored;
  }

  // A bounded selector token ("glm-4.5-flash", "zai/glm-4.5-flash"); "" clears.
  static bool validSelector(const std::string& model) {
    if (model.size() > 64) return false;
    for (char ch : model)
      if (!isalnum((unsigned char)ch) && ch != '.' && ch != '_' && ch != '-' && ch != '/' && ch != ':')
        return false;
    return true;
  }

  // The model a head requests: an operator override (opt.models[h]) else the
  // provider default (engine 2: the table's, but the Cumulo key keeps the router's
  // own). Wired into the provider deps as orchModel, so the engine's budget
  // derivation reads through here for the resolved head. Public so the one-key path test
  // can assert the router head resolves a model (CUM-288).
  std::string modelFor(const std::string& h) const {
    {
      std::lock_guard<std::mutex> lk(modelsMu_);
      auto it = opt_.models.find(h);
      if (it != opt_.models.end()) return it->second;
    }
    if (opt_.engine == 2 && h != kCumuloSlug) return defaultModelFor(h, orch::DefaultRole::Head);
    if (h == "openai")    return "gpt-5.6";
    if (h == "anthropic") return "claude-haiku-5-5";
    if (h == "mistral")   return "mistral-large-latest";
    // CUM-288: the Cumulo router head resolves to the router default model, not ""
    // - an empty model made budgeting fall to the conservative default window and
    // (with the fold path fixed) the fold request would carry no model at all.
    if (h == kCumuloSlug) return std::string(kCumuloModel);
    // Z.ai direct head resolves to its default GLM model so budgeting reads a real
    // window and the model picker shows a value (CUM-445), same shape as cumulo.
    if (h == kZaiSlug) return std::string(kZaiModel);
    return std::string();
  }

  orch::Role role() const {
    orch::Role r = orch::Role::Admin;
    orch::roleFromName(opt_.role, r);
    return r;
  }
  static bool validRole(const std::string& s) {
    orch::Role r = orch::Role::Admin;
    return orch::roleFromName(s, r);
  }
  orch::Principal principal() const { return orch::principalForRole("owner", role()); }

  // ---- harness log capture (the degraded scenario asserts on these) --------
  // A BOUNDED ring (CUM-546): it used to be an unbounded vector that grew for the
  // life of the daemon. Thread-safe: the engine thread writes, GET /api/log reads.
  static std::vector<std::string> harnessLog() {
    std::lock_guard<std::mutex> lk(logMu());
    return std::vector<std::string>(logLines().begin(), logLines().end());
  }
  static bool loggedContaining(const char* needle) {
    std::lock_guard<std::mutex> lk(logMu());
    for (const auto& l : logLines())
      if (l.find(needle) != std::string::npos) return true;
    return false;
  }
  // The log tail as text (newest last), at most `maxBytes`; `failuresOnly` keeps
  // the lines that record a failure (the hosted /api/errlog/recent).
  static std::string logTail(size_t maxBytes, bool failuresOnly) {
    std::vector<std::string> picked;   // newest first, chosen under the lock
    {
      std::lock_guard<std::mutex> lk(logMu());
      size_t total = 0;
      for (auto it = logLines().rbegin(); it != logLines().rend(); ++it) {
        if (failuresOnly && !isFailureLine(*it)) continue;
        if (total + it->size() + 1 > maxBytes) break;
        total += it->size() + 1;
        picked.push_back(*it);
      }
    }
    std::string out;
    for (auto it = picked.rbegin(); it != picked.rend(); ++it) out += *it + "\n";
    return out;
  }
  // Mask anything shaped like a key in a log line before it is kept (provider error
  // texts can quote a key's prefix and last characters, and the log is served by
  // /api/log): the prefixes of the keys the page takes (sk-, which covers sk-ant-,
  // sk_, cumulo_sk_, Tavily's tvly-), and, for a key with no prefix (a Mistral
  // key), a long token named a key or a token (namedTokenSpans).
  static constexpr const char* kKeyMask = "[key]";   // what a masked key reads as
  static constexpr size_t kKeyMaskLen = 5;
  static std::string redactKeys(std::string l) {
    for (const char* pre : {"cumulo_sk_", "sk-", "sk_", "tvly-"}) {
      for (size_t at = l.find(pre); at != std::string::npos; at = l.find(pre, at + 1)) {
        size_t end = at + std::strlen(pre);
        while (end < l.size() && (isalnum((unsigned char)l[end]) || l[end] == '_' || l[end] == '-' || l[end] == '*' ||
                                  l[end] == '.'))
          end++;
        if (end - at > std::strlen(pre) + 3) l.replace(at, end - at, kKeyMask);
      }
    }
    const std::vector<std::pair<size_t, size_t>> spans = namedTokenSpans(l);
    for (auto it = spans.rbegin(); it != spans.rend(); ++it) l.replace(it->first, it->second, kKeyMask);
    return l;
  }
  // A token that could be a key: 20 to 512 characters of letters, digits and
  // _ - . : + / with at least one letter and one digit (a long ordinary word has
  // no digit, so "the key internationalization" is left alone).
  static bool keyLikeToken(const std::string& t) {
    if (t.size() < 20 || t.size() > 512) return false;
    bool alpha = false, digit = false;
    for (unsigned char ch : t) {
      if (!tokenChar(ch)) return false;
      alpha = alpha || isalpha(ch);
      digit = digit || isdigit(ch);
    }
    return alpha && digit;
  }
  // "key", "keys", "token", "tokens" or "bearer" (any case), or a name ending in
  // one after a separator or a camel-case hump ("API_KEY", "apiKey", "accessToken").
  static bool namesAKey(const std::string& w) {
    std::string lw = w;
    for (char& ch : lw) ch = (char)tolower((unsigned char)ch);
    for (const char* k : {"key", "keys", "token", "tokens", "bearer"}) {
      const size_t n = std::strlen(k);
      if (lw.size() < n || lw.compare(lw.size() - n, n, k) != 0) continue;
      const size_t at = lw.size() - n;   // where the naming word starts
      if (at == 0 || !isalpha((unsigned char)w[at - 1])) return true;
      if (islower((unsigned char)w[at - 1]) && isupper((unsigned char)w[at])) return true;
    }
    return false;
  }
  // Text around a token that is not part of it: ASCII quotes, brackets, punctuation,
  // markdown emphasis, a JSON escape, and any non-ASCII byte (curly quotes).
  static bool edgeChar(unsigned char c) {
    return c != 0 && (c >= 0x80 || std::strchr("\"'`()[]{}<>,;:.!?*\\", c));
  }
  // The characters a key or token is made of (keyLikeToken), and those of a name.
  static bool tokenChar(unsigned char c) { return isalnum(c) || (c != 0 && std::strchr("_-.:+/", c)); }
  static bool nameChar(unsigned char c) { return isalnum(c) || c == '_' || c == '-'; }
  // The next whitespace-separated word at or after `i` (moving `i` past it), with
  // the quotes, brackets and punctuation around it left out: [first, second), empty
  // at the end of the text.
  static std::pair<size_t, size_t> nextWord(const std::string& l, size_t& i) {
    while (i < l.size() && isspace((unsigned char)l[i])) i++;
    size_t b = i;
    while (i < l.size() && !isspace((unsigned char)l[i])) i++;
    size_t e = i;
    while (b < e && edgeChar((unsigned char)l[b])) b++;
    while (e > b && edgeChar((unsigned char)l[e - 1])) e--;
    return {b, e};
  }
  // Each NAME=value or "name":"value" in word `w` (at `base` in the text) whose name
  // ends in key or token and whose value is key-like, as (offset, length) spans. One
  // word can hold several: compact JSON ({"model":"m","api_key":"..."}) and a query
  // string (?api_key=...&alt=json). False when it holds none. Every scan around a
  // separator is bounded (a quote run, a naming word, a key's longest form), so a
  // word of thousands of ':' costs a constant per separator, not a rescan of the word.
  static constexpr size_t kEdgeMax = 8;    // quotes and escapes around a name or value
  static constexpr size_t kNameMax = 64;   // a key's name ("ANTHROPIC_API_KEY") is shorter
  static bool namedValues(const std::string& w, size_t base, std::vector<std::pair<size_t, size_t>>& out) {
    bool any = false;
    for (size_t sep = w.find_first_of("=:"); sep != std::string::npos; sep = w.find_first_of("=:", sep + 1)) {
      if (!namesAKey(nameBefore(w, sep))) continue;
      const std::pair<size_t, size_t> v = valueAfter(w, sep);
      if (!keyLikeToken(w.substr(v.first, v.second - v.first))) continue;   // over kKeyMax never is
      out.push_back({base + v.first, v.second - v.first});
      any = true;
      sep = v.second - 1;   // a ':' inside the value (a Telegram token) is not a separator
    }
    return any;
  }
  // The name before the separator at `sep` (its closing quote skipped), bounded.
  static std::string nameBefore(const std::string& w, size_t sep) {
    size_t ne = sep;
    while (ne > 0 && sep - ne < kEdgeMax && edgeChar((unsigned char)w[ne - 1])) ne--;
    size_t nb = ne;
    while (nb > 0 && ne - nb < kNameMax && nameChar((unsigned char)w[nb - 1])) nb--;
    return w.substr(nb, ne - nb);
  }
  // The value after the separator at `sep` (its opening quote skipped) as [first,
  // second), at most kKeyMax + 1 characters: anything longer is no key.
  static std::pair<size_t, size_t> valueAfter(const std::string& w, size_t sep) {
    size_t vb = sep + 1;
    while (vb < w.size() && vb - sep <= kEdgeMax && edgeChar((unsigned char)w[vb])) vb++;
    size_t ve = vb;
    while (ve < w.size() && ve - vb <= kKeyMax && tokenChar((unsigned char)w[ve])) ve++;
    return {vb, ve};
  }
  // Whether a word inside the three-word window after "key" or "token" may be a
  // key. A model id of a known family ("claude-sonnet-5-20260301",
  // "gpt-4o-2024-08-06", "anthropic/claude-opus-5") is not. A word with URL or
  // query punctuation (a URL, "host/path?sig=...", JSON around a URL) is judged by
  // its parts: any part that looks like a secret makes it one (a webhook's or a
  // bot's path, a query value, a UUID, "bot123:AAH-...", a Slack webhook's last
  // part), and a user:password part always does. A host label counts only when it
  // looks random (a long run of letters and digits with a digit, a function or
  // tunnel URL's id), so "generativelanguage.googleapis.com" is left alone. The host
  // ends at the first character a host cannot hold, so whatever follows a bare host
  // in the same word (JSON around it, a second URL in a query) is read part by part.
  // A word with no scheme that holds URL or query punctuation or a percent escape is
  // read part by part too; any other word must be one key-like token ("the key
  // insight is internationalization's reach" is words, not a key).
  static bool secretInWindow(const std::string& w) {
    const size_t scheme = w.find("://");
    if (scheme == std::string::npos) {
      if (w.find_first_of("?=&@#\\\"%") == std::string::npos) return keyLikeToken(w) && !modelId(w);
      return anySecretPart(w, 0, w.size());
    }
    const size_t authority = scheme + 3;
    const size_t authEnd = std::min(w.find_first_of("/?#", authority), w.size());
    size_t host = authority;
    const size_t at = authEnd > authority ? w.rfind('@', authEnd - 1) : std::string::npos;   // the last '@'
    if (at != std::string::npos && at >= authority) {
      if (hasPassword(w, authority, at) || anySecretPart(w, authority, at)) return true;
      host = at + 1;
    }
    size_t hostEnd = host;
    while (hostEnd < authEnd && hostChar((unsigned char)w[hostEnd])) hostEnd++;
    return anySecretPart(w, 0, scheme) || randomHost(w, host, hostEnd) || anySecretPart(w, hostEnd, w.size());
  }
  // A character a host (with its port) may hold: letters, digits, '.', '-', ':' and
  // the brackets of an IPv6 literal. A percent escape ends the host, so an encoded
  // path or query stuck to it ("host%2Fpath", "host%3Fsig%3D...") is read part by part.
  static bool hostChar(unsigned char c) { return isalnum(c) || (c != 0 && std::strchr(".-:[]", c)); }
  // A user:password part with a password (anything after its first ':').
  static bool hasPassword(const std::string& w, size_t from, size_t at) {
    const size_t colon = w.find(':', from);
    return colon < at && colon + 1 < at;
  }
  // A model id: lowercase, holding a '-', no 16-character run of letters and digits
  // (a key's random part has one: "xoxb-..."), a known family after any
  // "<upstream>/". A UUID or "sdk-<uuid>" names no family, so it is none.
  static bool modelId(const std::string& t) {
    if (longRun(t) || t.find('-') == std::string::npos) return false;
    for (unsigned char ch : t)
      if (isupper(ch)) return false;
    return modelFamily(t.substr(t.find('/') == std::string::npos ? 0 : t.find('/') + 1));
  }
  // A run of 16 or more letters and digits (a key's random part), anywhere in `t`.
  static bool longRun(const std::string& t) {
    size_t run = 0;
    for (unsigned char ch : t) {
      run = isalnum(ch) ? run + 1 : 0;
      if (run >= 16) return true;
    }
    return false;
  }
  // A character that stays inside one part of a URL or a query: letters, digits,
  // RFC 3986 unreserved punctuation, '%' (an escape) and '+'. Anything else (/ ? &
  // = : @ # ; and the quotes, commas and brackets of JSON around a URL) separates.
  static bool partChar(unsigned char c) { return isalnum(c) || (c != 0 && std::strchr("-._~%+", c)); }
  // A part that looks like a secret: a 16-character run, or 20+ characters with
  // letters and digits that is no model id.
  static bool secretPart(const std::string& p) {
    if (longRun(p)) return true;
    bool alpha = false, digit = false;
    for (unsigned char ch : p) {
      alpha = alpha || isalpha(ch);
      digit = digit || isdigit(ch);
    }
    return p.size() >= 20 && alpha && digit && !modelId(p);
  }
  // Whether any part of t[from, to) looks like a secret. Each part is read once.
  static bool anySecretPart(const std::string& t, size_t from, size_t to) {
    for (size_t b = from; b < to;) {
      size_t e = b;
      while (e < to && partChar((unsigned char)t[e])) e++;
      if (e > b && secretPart(t.substr(b, e - b))) return true;
      b = e + 1;
    }
    return false;
  }
  // Whether a host t[from, to) has a label that looks random: a run of 16 or more
  // letters and digits holding a digit.
  static bool randomHost(const std::string& t, size_t from, size_t to) {
    size_t run = 0;
    bool digit = false;
    for (size_t i = from; i < to; ++i) {
      const unsigned char ch = (unsigned char)t[i];
      if (!isalnum(ch)) { run = 0; digit = false; continue; }
      digit = digit || isdigit(ch);
      if (++run >= 16 && digit) return true;
    }
    return false;
  }
  // A model id's family name at the start of `m` ("o4-mini" counts, "o4x" does not).
  static bool modelFamily(const std::string& m) {
    for (const char* fam : {"claude", "gpt", "mistral", "ministral", "magistral", "codestral", "devstral",
                            "pixtral", "glm", "gemini", "llama", "qwen", "deepseek", "grok"})
      if (m.rfind(fam, 0) == 0) return true;
    return m.size() > 2 && m[0] == 'o' && isdigit((unsigned char)m[1]) && m[2] == '-';
  }
  // The (offset, length) of each key-like token named a key: within the three words
  // after "key" or "token" ("my mistral key is q7Kx...", "the key: q7Kx...", but not
  // a URL or a model id there: secretInWindow), or the
  // value of a NAME=value or "name":"value" whose name ends in one
  // ("MISTRAL_API_KEY=q7Kx...", {"api_key":"q7Kx..."}). One pass over the words,
  // so it stays linear in the text however long it is.
  static std::vector<std::pair<size_t, size_t>> namedTokenSpans(const std::string& l) {
    std::vector<std::pair<size_t, size_t>> out;
    int window = 0;   // words left in which a key-like token is masked
    for (size_t i = 0; i < l.size();) {
      const std::pair<size_t, size_t> at = nextWord(l, i);
      if (at.first == at.second) continue;
      const std::string w = l.substr(at.first, at.second - at.first);
      const size_t named = out.size();
      namedValues(w, at.first, out);
      // In the window the whole word may be the secret; it covers any named value
      // inside it (spans never overlap: they are replaced back to front).
      if (window > 0 && secretInWindow(w)) {
        out.resize(named);
        out.push_back({at.first, w.size()});
      }
      window = namesAKey(w) ? 3 : std::max(window - 1, 0);
    }
    return out;
  }
  static bool isFailureLine(const std::string& l) {
    for (const char* k : {"fail", "FAIL", "error", "refused", "HTTP 4", "HTTP 5", "rejected", "timed out"})
      if (l.find(k) != std::string::npos) return true;
    return false;
  }
  // Cut the anatomy at `cap` without keeping the head of a word the cut splits: a
  // key saved after the turn is masked on read only when enough of it is left to
  // recognize, so the trailing run of key characters (at most a key's length) goes
  // too. A longer run is no key's tail and stays.
  static void capAnatomy(std::string& t, size_t cap) {
    if (t.size() <= cap) return;
    t.resize(cap);
    size_t b = t.size();
    while (b > 0 && t.size() - b <= kKeyMax && tokenChar((unsigned char)t[b - 1])) b--;
    if (t.size() - b <= kKeyMax) t.resize(b);
  }
  // The most recent turn's anatomy (device /api/lastturn): what the model got and
  // what it answered. "" before the first turn. Masked again as it is served: a key
  // saved after the turn (typed in chat before the instance held it) is masked
  // too, not only the keys held when the turn was captured (256 KB at most, a few
  // linear passes).
  std::string lastTurnAnatomy() const {
    std::string t;
    {
      std::lock_guard<std::mutex> lk(diagMu_);
      t = lastTurn_;
    }
    return redactKeys(redactHeldKeys(std::move(t)));
  }

 private:
  static constexpr size_t kLogLinesMax = 1000;
  static std::deque<std::string>& logLines() {
    static std::deque<std::string> v;
    return v;
  }
  static std::mutex& logMu() {
    static std::mutex m;
    return m;
  }
  static void installLog(bool echo) {
    {
      std::lock_guard<std::mutex> lk(logMu());
      logLines().clear();
    }
    static bool s_echo = false;
    s_echo = echo;
    agent::hlog::setSink(+[](const char* l) {
      {
        std::lock_guard<std::mutex> lk(logMu());
        logLines().push_back(redactKeys(l));
        while (logLines().size() > kLogLinesMax) logLines().pop_front();
      }
      if (s_echo) std::fprintf(stderr, "[harness] %s\n", l);
    });
  }

  // Build the /api/lastturn page from the engine's introspection hook (device
  // captureTurnDebug shape), capped so a huge prompt cannot grow it without bound.
  void captureTurn(const agent::TurnDebugEv& ev) {
    static constexpr size_t kCap = 256 * 1024;
    // The head (provider chain, the history the device sent, the section legend)
    // is the device's own (turn_anatomy.h), so both pages tell the same truth.
    std::string t = agent::turnAnatomyHeader(ev) +
                    (ev.instructions ? hostedPrompt(*ev.instructions) : std::string()) +
                    "\n\n===== 2. INPUT - the per-turn input block =====\n" +
                    (ev.inputs ? *ev.inputs : std::string()) +
                    "\n\n===== 3. OUTPUT - the raw model output =====\n" + (ev.rawOut ? *ev.rawOut : std::string());
    if (ev.transcriptBrief && !ev.transcriptBrief->empty())
      t += "\n\n===== 4. TOOL LOOP - the mid-turn rounds =====\n" + *ev.transcriptBrief;
    // Masked like /api/log and /api/errlog (CUM-546): a key typed in chat, quoted in
    // the directive or carried by a tool result is never served back in clear. The
    // held values go first and the cap last, so neither the prefix mask nor the cut
    // can leave part of a key that the exact-value mask no longer recognizes.
    t = redactKeys(redactHeldKeys(std::move(t)));
    capAnatomy(t, kCap);
    std::lock_guard<std::mutex> lk(diagMu_);
    lastTurn_ = std::move(t);
  }
  // Mask every secret value this instance holds wherever it appears, whatever its
  // shape (a Mistral or Tavily key has no prefix redactKeys can recognize), and a
  // cut copy of one too: tool-loop and job lines are clipped (ending in "...")
  // before the anatomy is built, so a held key can arrive as its first part only.
  // A run of at least kHeldHead of a key's leading characters is masked as far as
  // it matches, and when it stops matching before the key ends, on to the end of
  // the token it sits in: keys of one provider share their first characters
  // (every Anthropic key starts "sk-ant-api03-"), so a DIFFERENT key of that
  // provider must not lose only its prefix and keep its body in clear. A clipped
  // copy's clip mark ("..." is made of token characters) is masked with it.
  static constexpr size_t kHeldHead = 12;
  std::string redactHeldKeys(std::string t) const {
    std::vector<std::string> names = {"TAVILY_API_KEY", "TELEGRAM_BOT_TOKEN", "NIMBUSD_WEB_TOKEN"};
    for (size_t i = 0; i < nimbus::orch::kProviderSlotCount; i++)
      names.push_back(Config::providerEnvName(nimbus::orch::kProviderSlots[i].slug));
    for (const auto& n : names) {
      const std::string v = cfg_.get(n);
      if (v.size() < 8) continue;   // too short to be a key, and masking it would garble text
      const size_t head = std::min(v.size(), kHeldHead);
      for (size_t at = t.find(v.data(), 0, head); at != std::string::npos;
           at = t.find(v.data(), at + kKeyMaskLen, head)) {
        size_t len = head;
        while (len < v.size() && at + len < t.size() && t[at + len] == v[len]) len++;
        if (len < v.size())
          while (at + len < t.size() && tokenChar((unsigned char)t[at + len])) len++;
        t.replace(at, len, kKeyMask);
      }
    }
    return t;
  }

  static uint32_t nowHours() { return (uint32_t)(vclock::epoch() / 3600); }

  // Legacy NIMBUSD_TG_CHAT_ID: an optional one-time SEED of the allowlist, no longer
  // a gate (TelegramAccess::seedFromEnv has the rules). Logged so an operator can see
  // what it did.
  void seedTelegramAllowlist() {
    const std::string note = access_->seedFromEnv(cfg_.get("NIMBUSD_TG_CHAT_ID"));
    if (!note.empty())
      std::fprintf(stderr, "[nimbusd] telegram: NIMBUSD_TG_CHAT_ID (legacy seed): %s\n", note.c_str());
  }

  // ---- in-app provider keys: durable secrets (CUM-279) ----------------------
  // Load previously-set in-app keys as config OVERRIDES (authoritative), so a key
  // the owner set in the UI persists across restarts. Tolerant of an absent/torn
  // file (KEY=VALUE lines, trailing CR/LF trimmed). Only provider key names with a
  // key-shaped value load: the file is never a general config channel. Never logs
  // a value. A key an earlier build stored with spaces around it (the page posts
  // the field as typed, and that build stored it verbatim; it worked, since HTTP
  // drops them) loads trimmed and the file is rewritten trimmed, instead of the
  // key vanishing on the first start after an update (CUM-545).
  void loadSecrets() {
    std::string blob;
    if (!fsutil::readFile(secretsPath(), blob)) return;
    std::istringstream is(blob);
    std::string line;
    bool trimmed = false;
    while (std::getline(is, line)) {
      const size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string k = line.substr(0, eq), v = line.substr(eq + 1);
      while (!v.empty() && (v.back() == '\r' || v.back() == '\n')) v.pop_back();
      const std::string stored = storedSecret(k, v, "ignored");
      if (stored.empty()) continue;
      cfg_.setOverride(k, stored);
      if (stored == v) continue;
      trimmed = true;
      std::fprintf(stderr, "[nimbusd] secrets: %s had spaces around it; stored trimmed\n", k.c_str());
    }
    const bool dropped = dropOverridesThePortalReplaced();
    if (trimmed || dropped || !basisExists()) saveSecrets();
  }

  // A key can be saved in two places: the portal (it arrives as this process's env, on the
  // restart that save causes) and the app (an override in secrets.env). The rule is that
  // the one saved last wins. An in-app key records the portal's value it was saved over,
  // as a fingerprint; a different value now means the portal saved since, so the override
  // goes. That includes the portal removing the key. A file with no basis yet (from before
  // this rule) proves nothing, so its keys stay and the current env becomes the basis.
  static std::string envFingerprint(const std::string& name) {
    const char* e = std::getenv(name.c_str());
    uint64_t h = 14695981039346656037ULL;   // FNV-1a: stable across builds; 0600 like the keys
    for (const char* p = e ? e : ""; *p; ++p) {
      h ^= static_cast<unsigned char>(*p);
      h *= 1099511628211ULL;
    }
    char out[17];
    std::snprintf(out, sizeof(out), "%016llx", static_cast<unsigned long long>(h));
    return out;
  }
  bool basisExists() const {
    struct stat st{};
    return ::stat(secretsBasisPath().c_str(), &st) == 0;
  }
  bool dropOverridesThePortalReplaced() {
    std::string blob;
    if (!fsutil::readFile(secretsBasisPath(), blob)) return false;
    std::istringstream is(blob);
    std::string line;
    bool dropped = false;
    while (std::getline(is, line)) {
      const size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      const std::string name = line.substr(0, eq);
      if (line.substr(eq + 1) == envFingerprint(name)) continue;
      const auto current = cfg_.overrides();
      if (current.find(name) == current.end()) continue;
      cfg_.setOverride(name, "");
      dropped = true;
      std::fprintf(stderr, "[nimbusd] secrets: %s was saved in the portal after the in-app key; using the portal's\n", name.c_str());
    }
    return dropped;
  }
  void writeSecretsBasis() {
    std::string blob;
    for (const auto& kv : cfg_.overrides()) blob += kv.first + "=" + envFingerprint(kv.first) + "\n";
    const std::string tmp = secretsBasisPath() + ".tmp";
    const int fd = ::open(tmp.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd < 0) return;
    const ssize_t n = ::write(fd, blob.data(), blob.size());
    ::close(fd);
    if (n != (ssize_t)blob.size()) { ::unlink(tmp.c_str()); return; }
    if (::rename(tmp.c_str(), secretsBasisPath().c_str()) != 0) ::unlink(tmp.c_str());
  }

  // Persist the current in-app overrides to the owner-only secrets file. Written
  // 0600 from creation (never a world-readable window - the general atomic writer
  // creates 0644 then chmods, which leaves a race and a 0644 file if the process
  // dies between rename and chmod), then atomically renamed into place. Never logs a
  // value.
  void saveSecrets() {
    std::string blob;
    for (const auto& kv : cfg_.overrides()) {
      // The writer refuses what the loader would misread (the second guard behind
      // the web layer's shape check): one clean KEY=VALUE line per provider key.
      const std::string v = storedSecret(kv.first, kv.second, "not writing");
      if (!v.empty()) blob += kv.first + "=" + v + "\n";
    }
    const std::string tmp = secretsPath() + ".tmp";
    const int fd = ::open(tmp.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd < 0) return;
    const ssize_t n = ::write(fd, blob.data(), blob.size());
    ::close(fd);
    if (n != (ssize_t)blob.size()) { ::unlink(tmp.c_str()); return; }
    if (::rename(tmp.c_str(), secretsPath().c_str()) != 0) { ::unlink(tmp.c_str()); return; }
    writeSecretsBasis();
  }

  // ---- in-app model picks: durable overrides (CUM-425) ----------------------
  // slug=model lines, tolerant of an absent/torn file. Only slugs the daemon
  // knows are loaded (a stale line for a removed provider is dropped on read).
  void loadModels() { readPicks(modelsPath(), opt_.models); }
  void loadSubModels() { readPicks(subModelsPath(), subModels_); }
  static void readPicks(const std::string& path, std::map<std::string, std::string>& out) {
    std::string blob;
    if (!fsutil::readFile(path, blob)) return;
    std::istringstream is(blob);
    std::string line;
    while (std::getline(is, line)) {
      const size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string k = line.substr(0, eq), v = line.substr(eq + 1);
      while (!v.empty() && (v.back() == '\r' || v.back() == '\n')) v.pop_back();
      if (!k.empty() && !v.empty() && !keyEnvFor(k).empty()) out[k] = v;
    }
  }
  // The owner's settings (CUM-543): the env/options are the defaults, a value the
  // owner saved in the app wins. The process time zone is put in the environment
  // here, before any thread starts, so a later change replaces it in place.
  void loadSettings() {
    HostedSettings def;
    def.orchHost = opt_.orchHost;
    def.provPrio = opt_.priority;
    def.subPrio = opt_.subPriority;
    def.devName = opt_.devName;
    def.toolLoop = opt_.toolLoop;
    settings_.init(memDir() + "/settings.json", def);
    const char* env = std::getenv("TZ");
    envTz_ = env ? env : "";
    const std::string tz = settings_.get().devTz;
    if (!tz.empty() || envTz_.empty()) hosted::applyTz(tz);
  }

  // Store (or clear, when `model` is empty) one head's pick and persist the set.
  // The picks are read by the HTTP thread (GET /api/orch) while the engine thread
  // writes them, so the map sits behind modelsMu_.
  void setModelPick(const std::string& host, const std::string& model) {
    storePick(opt_.models, modelsPath(), host, model);
  }
  void storePick(std::map<std::string, std::string>& picks, const std::string& path,
                 const std::string& host, const std::string& model) {
    std::string blob;
    {
      std::lock_guard<std::mutex> lk(modelsMu_);
      if (model.empty()) picks.erase(host);
      else picks[host] = model;
      for (const auto& kv : picks) blob += kv.first + "=" + kv.second + "\n";
    }
    fsutil::writeFileAtomic(path, blob);
  }

  // ---- memory + tools -------------------------------------------------------
  void buildMemory() {
    const bool savedWidth = loadEmbedCfg();   // the owner's embed choice from the app (CUM-540), else the env defaults
    vec_.configure(opt_.embedDims);
    vec_.setMaxEntries(opt_.maxVectors);
    // Rehydrate the durable stores (each is tolerant of an absent/torn file).
    std::string blob;
    if (fsutil::readFile(vectorsPath(), blob)) vec_.deserialize(blob);
    reconcileVectorWidth(savedWidth);
    if (fsutil::readFile(scratchPath(), blob)) scratch_.deserialize(blob);
    if (fsutil::readFile(memConfigPath(), blob)) memCfg_.deserialize(blob);

    epi_.reset(new orch::AppendLogEpisodicStore(epiFs_, episodicDir(), /*recentCap=*/256));
    moveInBeforeHydrate(opt_.dataDir);   // rows of an earlier daemon (move_in.h)
    epi_->hydrate();  // rebuild index/cache from the day-streams
    moveInAfterHydrate(opt_.dataDir, epiFs_);
    epiSeq_ = moveInSeq(epi_->nextIdHint());   // row ids continue past the stored history (E2-MOV1: and past the move's)
    overlay_.bind(epi_.get());      // a photo row's settled text, on every read
    foldIO_.setPath(memDir() + "/chatsum.txt");
    folds_.begin(&foldIO_);
    foldCtlIO_.setPath(memDir() + "/fold_ctl.txt");   // the device's /data/fold_ctl.txt

    files_.reset(new PosixFiles(filesDir()));

    orch::MemoryContext mc;
    mc.vec = &vec_;
    mc.scratch = &scratch_;
    mc.cfg = &memCfg_;
    mc.episodic = &overlay_;
    mc.nowHours = [] { return nowHours(); };
    mc.embed = [this](const std::string& text, std::string& err) { return embed(text, err); };
    // Memory writes survive an embedding outage (device parity, lane P): the
    // queue persists beside the vectors with the same atomic writer, loaded
    // after them so a crash replay is recognised by id on the first drain.
    if (fsutil::readFile(pendingPath(), blob)) pending_.deserialize(blob);
    pending_.markClean();
    mc.pending = &pending_;
    mc.persistPending = [this] { return persistPending(); };
    mc.park = &park_;
    mc.nowMs = [] { return steadyMs(); };
    mc.embedProvider = [this] { return memoryPayer(); };
    mc.holdsEmbedKey = [this] {
      const orch::EmbedKeys k = usableEmbedKeys(false);
      return k.openai || k.cumulo || k.mistral;
    };
    // Lane POL2: a mem_write item marked standing:true routes to the owner's
    // rules instead of the vector store, as on the device (memory_subsystem).
    mc.saveStanding = [this](const std::string& text, const orch::Principal& who,
                             bool& handled) {
      return orch::prefsSaveStanding(prefsCtx(), text, who, handled);
    };
    memCtx_ = mc;
    orch::registerCalcTool(reg_);   // RB-REC8: calc, always on, as the device registers it
    orch::registerMemoryTools(reg_, mc);
    // Lane POL2 (hosted parity): the owner's standing rules and open questions,
    // the same tools and rails the device runs - owner only, never from an
    // unattended turn, outside content means pending (prefs_tools.h).
    buildPrefs();
    orch::registerPrefsTools(reg_, prefsCtx());
    orch::registerOpenQTools(reg_, openqCtx());

    registerWebSearchTool();
    registerDocsTools();
    registerDeviceStatusTool();
    files_->registerTools(reg_);
    // RB-TR1: a plain read's part fits the result this turn carries.
    files_->setResultCap([this] { return toolResultCapNow(); });
    buildRoutinesAndSkills();
    // Who may call what (CUM-813), at the dispatch seam every route shares: the device's
    // one rule table, read with this turn's chat and whether anyone is attending it.
    // RB-Q2a: then what the turn's class may call when nobody is writing it (unattended_policy.h).
    orch::installActionRules(
        reg_, [this] { return eng_ && eng_->inScheduledTurn(); }, [this] { return cur_.chatId; },
        [this](const std::string& name, ArduinoJson::JsonObjectConst args, const orch::ActionCaller& c) {
          if (c.lan || !eng_) return std::string();
          return orch::unattendedRefusal(eng_->unattendedFacts(), name, args);
        });

    for (const auto& s : reg_.toolSpecs()) toolNames_.push_back(s.name);
  }

  // ---- lane POL2: the owner's standing rules and open questions (hosted parity)
  // The same portable stores the device runs (owner_prefs.h, open_questions.h),
  // over this instance's own POSIX files. Single-context like everything else
  // here; the mutex exists so a future reader off the engine thread stays safe.
  void buildPrefs() {
    prefsIO_.setPath(prefsPath(), orch::kPrefsFileMax);
    openqIO_.setPath(openQPath(), orch::kOpenQFileMax);
    prefs_.begin(&prefsIO_);
    openq_.begin(&openqIO_);
  }
  orch::PrefsToolContext prefsCtx() {
    orch::PrefsToolContext c;
    c.withPrefs = [this](const std::function<void(orch::OwnerPrefs&)>& fn) {
      std::lock_guard<std::mutex> g(prefsMu_);
      fn(prefs_);
      return true;
    };
    c.inScheduledTurn = [this] { return eng_ && eng_->inScheduledTurn(); };
    c.externalContentSeen = [this] { return eng_ && eng_->externalContentSeen(); };
    c.nowHours = [] { return nowHours(); };
    c.notify = [this](const std::string& text) { notifyOwnerWords(text); };
    return c;
  }
  orch::OpenQToolContext openqCtx() {
    orch::OpenQToolContext c;
    c.withOpenQ = [this](const std::function<void(orch::OpenQuestions&)>& fn) {
      std::lock_guard<std::mutex> g(prefsMu_);
      fn(openq_);
      return true;
    };
    c.inScheduledTurn = [this] { return eng_ && eng_->inScheduledTurn(); };
    c.externalContentSeen = [this] { return eng_ && eng_->externalContentSeen(); };
    c.nowHours = [] { return nowHours(); };
    return c;
  }
  // The [STANDING RULES] / [OPEN QUESTIONS] bodies for one chat's role ("" for a
  // member or guest turn - both lists are the owner's).
  std::string prefsBlockForRole(bool ownerFacing) {
    if (!ownerFacing) return std::string();
    std::lock_guard<std::mutex> g(prefsMu_);
    return prefs_.renderBlock();
  }
  std::string openQBlockForRole(bool ownerFacing) {
    if (!ownerFacing) return std::string();
    std::lock_guard<std::mutex> g(prefsMu_);
    return openq_.renderBlock();
  }
  // The active rule texts for the loops' standing gate (owner_prefs.h
  // standingBlocksFire): a stop rule whose subject is a routine's topic defers
  // that routine's fire.
  std::vector<std::string> activeRuleTexts() {
    std::vector<std::string> out;
    std::lock_guard<std::mutex> g(prefsMu_);
    for (const orch::PrefEntry& e : prefs_.entries())
      if (!e.pending && !e.moved && !e.evicted) out.push_back(e.text);
    return out;
  }
  // Lane E2-MOV1: one of tellTelegram's lines, and whether it has a row. `prices`: it is the message that tells the prices, which
  // the settings keep owed too (toldOnPageOnly), over a restart.
  struct OwedLine {
    std::string text;
    bool row = true, prices = false;
  };
  void owe(OwedLine line) {
    if (ownerTelegramChat().empty()) return;
    if (owed_.size() >= kOwedMax) owed_.pop_front();
    owed_.push_back(std::move(line));
    tellOwed();
  }
  bool pricesOwed() const {
    return std::any_of(owed_.begin(), owed_.end(), [](const OwedLine& l) { return l.prices; });
  }
  void tellOwed() {
    const std::string chat = ownerTelegramChat();
    if (chat.empty()) owed_.clear();
    const bool night = pricesOwed() && nightAlone(askedAt_);   // one that did not go out by day
    const auto first = [this, night] { return std::find_if(owed_.begin(), owed_.end(), [night](const OwedLine& l) { return !(l.prices && night); }); };
    for (auto it = first(); it != owed_.end() && telegramDue() && wentOut(chat, it->text); it = first()) {
      const OwedLine out = std::move(*it);
      owed_.erase(it);
      if (out.row) recordRow(chat, out.text);
      if (out.prices && !pricesOwed() && settings_.get().toldOnPageOnly) (void)settings_.update([](HostedSettings& s) { s.toldOnPageOnly = false; });
    }
  }
  // After a line that did not go out the next try waits 5 s, then twice as long each time, at most 5 minutes.
  bool telegramDue() const { return !telegramWaitMs_ || steadyMs() - telegramTriedMs_ >= telegramWaitMs_; }
  bool wentOut(const std::string& chat, const std::string& text) {
    bool out = true;
    if (telegramOut_) out = telegramOut_(chat, text);
    else send(chat, text);
    telegramTriedMs_ = steadyMs();
    telegramWaitMs_ = out ? 0 : std::min<uint32_t>(std::max<uint32_t>(2 * telegramWaitMs_, 5000), 300000);
    return out;
  }

  // Routines, wake-ups and skills, over the shared cores (hosted_loops.h, hosted_skills.h).
  void buildRoutinesAndSkills() {
    const auto scheduledNow = [this] { return eng_ && eng_->inScheduledTurn(); };
    HostedLoopHooks lh;
    lh.fire = [this](const orch::LoopFireRequest& r) { return fireRoutine(r); };
    // Lane E2-Z26 (review item 11): the web chat, or a numeric Telegram chat the owner approved (as the device):
    // a made-up non-numeric id is never an approved chat.
    lh.chatAllowed = [this](const std::string& c) {
      return c == kWebChatId || (TelegramAccess::isChatId(c) && access_->mayConverse(c));
    };
    // Lane E2-HST1: a routine that names no chat is the owner's: his Admin chat's. With no Admin, as before.
    lh.world = [this] { return orch::deliveryWorld(cfg_.get("TELEGRAM_BOT_TOKEN"), access_->allowCsv(), adminChats()); };
    lh.alert = [this](const std::string& t) { notifyOwnerWords(t); };   // E2-SAY1: on the page and on his Telegram
    lh.originChat = [this] { return cur_.chatId; };
    lh.inScheduledTurn = scheduledNow;
    // Lane POL2: the standing gate - the owner's active rules, snapshotted for
    // each sweep; a stop rule whose subject is a due routine's topic defers it.
    lh.standingRules = [this] { return activeRuleTexts(); };
    lh.ruleId = [this](const std::string& rule) {
      std::lock_guard<std::mutex> g(prefsMu_);
      for (const orch::PrefEntry& e : prefs_.entries())
        if (!e.pending && !e.moved && !e.evicted && e.text == rule) return e.id;
      return uint32_t(0);
    };
    lh.log = [](const std::string& l) { memLog(l); };
    lh.quietEnd = [this] {   // E2-SAY1
      uint16_t end = orch::kQuietHoursEndDefault;
      orch::day::parseStart(settings_.get().quietEnd.c_str(), end);
      return end;
    };
    loops_.begin(memDir(), std::move(lh));
    loops_.registerTools(reg_);
    skills_.reset(new HostedSkills(memDir() + "/skills"));
    skills_->setHooks(HostedSkillHooks{scheduledNow, [this](const std::string& t) { record(kWebChatId, t); }});
    skills_->registerTools(reg_);
    photos_.reset(new HostedPhotos(memDir() + "/photos", memDir() + "/rowtext.txt", &overlay_, photoHooks()));
    photos_->registerTools(reg_);
  }
  HostedPhotos::Hooks photoHooks() {
    HostedPhotos::Hooks h;
    h.captureRow = [this](const std::string& c, const std::string& t, const std::string& blob, const std::string& tags) {
      const auto same = [&t](const orch::EpisodicMessage& m) { return m.kind == orch::MsgKind::Image && m.text == t; };   // its label names the photo
      if (photoRowsSince_ >= 0 && rowAfter(c, (uint32_t)photoRowsSince_, same)) return;
      char id[16];
      snprintf(id, sizeof id, "m%08x", (unsigned)(++epiSeq_));
      orch::EpisodicMessage m;
      m.id = id;
      m.sessionId = c;
      m.kind = orch::MsgKind::Image;
      m.role = "user";
      m.text = t;
      m.blobPath = blob;
      m.tags = rowTags("user", tags);   // lane E2-Z46: "e2" on engine 2's own photo rows; "" as before for engine 1
      m.tsHours = nowHours();
      epi_->addMessage(m);
    };
    h.fetchFile = [this](const std::string& p, const std::string& n, std::string& out) { return files_->fetch(p, n, out); };
    h.storeFile = [this](const std::string& c, const std::string& p, const std::string& n, const std::string& bytes, std::string& err) {
      const orch::Principal who = access_->principalFor(c);
      return roomFor(who, bytes.size(), err) && files_->put(p, n, bytes, err, who.ns);
    };
    h.readsPdf = [this] { return codeState() == orch::AbilityState::Ok; };
    h.dropFile = [this](const std::string& p, const std::string& n) {
      if (isChatPhoto(p, n)) files_->remove(p, n);
    };
    // Engine 2 reads a photo over a Cumulo key too (ruling 709); the earlier engine never did.
    h.key = [this](const std::string& p) { return opt_.engine == 2 ? engineKey(p) : cfg_.providerKey(p); };
    h.priority = [this] { return settings_.get().provPrio; };
    h.routerHost = [this] { return hasCumulo() ? std::string(kCumuloHost) : std::string(); };
    h.routerSelection = [this] { return cumuloModel(); };
    h.ownersChat = [this](const std::string& c) { return access_->roleOf(c) == orch::Role::Admin; };   // as limitChatOf
    h.http = http_;
    h.log = [](const std::string& l) { memLog(l); };
    h.engine2 = opt_.engine == 2;
    return h;
  }
  // One routine's turn (device: main.cpp's fire hook), never quiet: the routine's message
  // is its point. It delivers between web turns, so the page's watcher shows it.
  orch::FireOutcome fireRoutine(const orch::LoopFireRequest& r) {
    if (e2Fire_) return e2Fire_(r);   // lane E2-SCHED: engine 2 runs the owner's entries
    cur_ = TurnRecord{};
    cur_.chatId = r.chatId;
    cur_.userText = r.prompt;
    if (!access_->mayConverse(r.chatId)) {
      orch::FireOutcome blocked;
      blocked.detail = "blocked: chat not approved";
      return blocked;
    }
    // A routine into a member's chat waits while another person's sub-agent work is in
    // flight, like that member's own message: a defer, not a failure.
    if (turnMustWait(r.chatId)) {
      orch::FireOutcome wait;
      wait.deferred = true;
      wait.retryAfterSec = 60;
      return wait;
    }
    orch::FireOutcome o = eng_->injectScheduledTurn(r.chatId, r.prompt, r.name, r.id, false, r.once, r.ownerReminder, r.selfWakeup);
    if (!cur_.deliveries.empty()) cur_.reply = cur_.deliveries.back();
    cur_.ok = o.ok;
    turns_.push_back(cur_);
    flush();
    return o;
  }

  void registerWebSearchTool() {
    tavilyKey_ = cfg_.get("TAVILY_API_KEY");
    // Tavily when the instance holds its key, else the provider's own search (CUM-823).
    // Listed exactly while one of them can run: a key added in-app counts at once.
    agent::websearch::registerWebSearchTool(reg_, webSearchDeps());
    nimbus::orch::applyToolGates(reg_, [this](nimbus::orch::ToolGate g) {
      if (g == nimbus::orch::ToolGate::WebSearchKey) return webSearchOpen();
      return true;   // image.generate is not registered on a hosted instance
    });
  }

  // The on-device docs pack (docs.search / docs.read) through the real portable
  // retrieval. Unlike the device build there is no maker/user audience split
  // here (DocSection carries no audience flag in the current core), so hosted
  // docs are served straight.
  void registerDocsTools() {
    reg_.add("docs.search",
             "Search your own documentation (ranked keyword match) - use it BEFORE "
             "saying what you can or cannot do.",
             [](ArduinoJson::JsonObjectConst a, const orch::Principal&) -> orch::ToolResult {
               std::string q = a["query"].is<const char*>()
                                   ? std::string(a["query"].as<const char*>()) : std::string();
               if (q.empty()) return orch::ToolResult::fail("missing 'query'");
               nimbus::docs::DocHit hits[8];
               size_t n = nimbus::docs::search(q, hits, 8);
               if (n == nimbus::docs::kUnread) return orch::ToolResult::fail(nimbus::cloud::kBusyBody);
               if (n == 0)
                 return orch::ToolResult::ok("no sections match - try fewer keywords");
               JsonDocument d;
               auto arr = d.to<JsonArray>();
               for (size_t i = 0; i < n; i++) {
                 auto o = arr.add<JsonObject>();
                 o["id"] = hits[i].section->id;
                 o["title"] = hits[i].section->title;
                 o["snippet"] = hits[i].snippet;
               }
               std::string s; serializeJson(d, s);
               return orch::ToolResult::ok(s);
             },
             R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"]})");
    reg_.add("docs.read",
             "Read ONE section of your documentation by id (from docs.search).",
             [](ArduinoJson::JsonObjectConst a, const orch::Principal&) -> orch::ToolResult {
               std::string id = a["id"].is<const char*>()
                                    ? std::string(a["id"].as<const char*>()) : std::string();
               if (id.empty()) return orch::ToolResult::fail("missing 'id'");
               const nimbus::docs::DocSection* s = nimbus::docs::find(id);
               if (!s) return orch::ToolResult::fail("unknown doc id '" + id + "'");
               std::string out = std::string("## ") + s->title + "\n\n";
               if (!nimbus::docs::appendBody(*s, out)) return orch::ToolResult::fail(nimbus::cloud::kBusyBody);
               return orch::ToolResult::ok(out);
             },
             R"({"type":"object","properties":{"id":{"type":"string"}},"required":["id"]})");
  }

  // CUM-538 (device parity, src/agent/orchestrator.cpp): a head that calls a name
  // that is not a tool gets a way back. A configured connector names the provider
  // whose sub-agents run it (this instance's own registry), and a spawn field of
  // the reply carries the REAL remaining spawn room (the [SPAWN CAPACITY] number).
  // Both read live state and run only on an unknown name, never on a real tool call.
  void installToolHints() {
    orch::ToolRegistry::UnknownToolHints hints;
    hints.connectorProvider = [this](const std::string& name) {
      return nimbus::orch::connectorProviderForName(conns_.parsed(), name);
    };
    hints.spawnRoom = [this] { return orch::spawnRoomFor(jobs_ ? jobs_->pendingCount() : 0); };
    reg_.setUnknownToolHints(hints);
  }

  void registerDeviceStatusTool() {
    reg_.add("device.status", "Report the instance's current state.",
             [this](ArduinoJson::JsonObjectConst, const orch::Principal&) {
               JsonDocument d;
               d["name"] = settings_.get().devName;   // owner-set: escaped, never spliced
               d["mode"] = "orchestrator";
               d["host"] = "nimbusd";
               d["vectors"] = vec_.size();
               std::string out;
               serializeJson(d, out);
               return orch::ToolResult::ok(out);
             },
             R"({"type":"object","properties":{}})");
  }

  // Where an embedding call for `provider` goes (CUM-540, device parity with
  // src/agent/adapters/embeddings.cpp + orch::embedRouteFor): a direct key wins;
  // without one, the Cumulo key carries the call through the router on the SAME
  // upstream and model, so the vectors stay comparable if a direct key is added
  // later ("cumulo" itself is the device's router route, /router/openai/v1). False
  // when no key can carry it.
  struct EmbedRoute {
    std::string host, path, key, dialect;   // dialect: the buildEmbeddingRequest provider
    bool viaRouter = false;
  };
  // The keys the pick may use. The Cumulo key can carry a Mistral or OpenAI embedding
  // through the router on the same model, so with it every route counts as keyed.
  orch::EmbedKeys usableEmbedKeys(bool storeEmpty) const {
    const auto usable = [this, storeEmpty](const char* p, bool keyed) {
      const ProviderVerify v = verify_.get(p);
      return orch::embedKeyServes(keyed, v.verify, v.reason, false, storeEmpty);
    };
    orch::EmbedKeys k;
    k.cumulo = usable(kCumuloSlug, hasCumulo());
    k.openai = usable("openai", !cfg_.providerKey("openai").empty()) || k.cumulo;
    k.mistral = usable("mistral", !cfg_.providerKey("mistral").empty()) || k.cumulo;
    return k;
  }
  // The own key goes first, but for one that was refused beside a Cumulo key that works.
  bool embedsDirectly(const std::string& provider) const {
    if (cfg_.providerKey(provider).empty()) return false;
    return !hasCumulo() || !keyRefused(provider) || keyRefused(kCumuloSlug);
  }
  // Where an embedding's spend is filed: a routed one on the router, its upstream named.
  struct EmbedMeter {
    std::string provider, model;
  };
  static EmbedMeter embedMeterOf(const EmbedRoute& route, const std::string& provider, const std::string& model) {
    if (!route.viaRouter) return EmbedMeter{provider, model};
    return EmbedMeter{kCumuloSlug, provider != kCumuloSlug ? provider + "/" + model : model};
  }
  bool embedRoute(const std::string& provider, EmbedRoute& r) const {
    const orch::EmbedRoute er = orch::embedRouteFor(provider);
    if (!er.known) return false;
    r = EmbedRoute{};
    r.dialect = provider;
    if (!er.viaCumuloRouter && embedsDirectly(provider)) {
      r.host = provider == "mistral" ? "api.mistral.ai" : "api.openai.com";
      r.path = er.path;
      r.key = cfg_.providerKey(provider);
      return true;
    }
    if (!hasCumulo()) return false;
    r.host = kCumuloHost;
    r.path = er.viaCumuloRouter ? std::string(er.path) : "/router/" + provider + er.path;
    r.key = cumuloKey();
    r.viaRouter = true;
    return true;
  }

  // Text -> quantized embedding, on the honest 2-arg Embedder contract (CUM-435):
  // an empty return writes the REAL cause into `err` using the SAME token vocabulary
  // the device seam emits (src/agent/adapters/embeddings.cpp), so orch::classifyEmbedFail
  // names the true failure (no key / key rejected / HTTP nnn / parse: ...) instead of a
  // fixed guess. `err` is left empty on success.
  std::vector<int8_t> embed(const std::string& text, std::string& err) {
    err.clear();
    if (!embedShim_.empty()) { err = embedShim_; return {}; }
    if (!opt_.embeddings) { err = "no model"; return {}; }
    const auto once = [&] { return embedWith(text, err, opt_.embedHost, opt_.embedModel, opt_.embedDims); };
    const bool direct = embedsDirectly(opt_.embedHost);
    std::vector<int8_t> v = once();
    if (!v.empty() || !direct || embedsDirectly(opt_.embedHost)) return v;
    noteMemoryPayer();   // its key was refused just now, and the Cumulo key carries the same model
    return once();
  }

  // The machine code of a provider error body ({"error":"x"}, or {"error":{"code"
  // or "type"}}): bounded and limited to [a-z0-9_.-], so it is secret-safe.
  static std::string errorCodeOf(const std::string& body) {
    ArduinoJson::JsonDocument d;
    if (deserializeJson(d, body)) return std::string();
    std::string c;
    ArduinoJson::JsonVariantConst e = d["error"];
    if (e.is<const char*>()) c = e.as<const char*>();
    else if (e["code"].is<const char*>()) c = e["code"].as<const char*>();
    else if (e["type"].is<const char*>()) c = e["type"].as<const char*>();
    if (c.size() > 48) c.resize(48);
    for (char ch : c)
      if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-'))
        return std::string();
    return c;
  }

  // One embeddings call with an explicit (possibly candidate) config: the live
  // embed above and the web app's "verify before save" both run through here.
  // Engine thread only (it uses the engine's transport).
 public:
  std::vector<int8_t> embedWith(const std::string& text, std::string& err, const std::string& provider,
                                const std::string& model, int dims) {
    err.clear();
    EmbedRoute route;
    if (!embedRoute(provider, route)) { err = "no embeddings key for " + provider; return {}; }
    if (text.empty())  { err = "empty text"; return {}; }
    if (model.empty()) { err = "no model"; return {}; }
    // Lane DEF: at the monthly spend ceiling no embedding is requested (the device's
    // embeddings ride the per-provider park, which a hosted instance does not consult).
    if (!orch::paidCallAllowed(orch::SpendSeam::Embed)) { err = orch::kSpendFrozenError; return {}; }
    agent::HttpRequest req;
    req.method = "POST";
    req.host = route.host;
    req.path = route.path;
    req.timeoutMs = 30000;
    req.headers.push_back({"Content-Type", "application/json"});
    req.headers.push_back({"Authorization", "Bearer " + route.key});
    if (route.viaRouter)   // ruling 710: Cumulo ends it before this side stops waiting
      req.headers.push_back({agent::providers::kRoutedDeadlineHeader, std::to_string(req.timeoutMs - agent::providers::kRoutedDeadlineSlackMs)});
    // One provider decision drives the body dialect (CUM-469: mistral never gets
    // OpenAI fields; "cumulo" is the OpenAI dialect).
    req.body = orch::buildEmbeddingRequest(route.dialect, model, text, dims);
    agent::HttpResponse resp;
    std::string httpErr;
    const EmbedMeter meter = embedMeterOf(route, provider, model);
    if (!http_->exec(req, resp, httpErr)) {
      // Lane QW4 (CUM-776): sent and no usable answer: it may have been billed, so the
      // text's estimate counts.
      if (orch::sentWithoutAnswer(resp.status, httpErr))
        orch::meterSeamAnswerBody(orch::SpendSeam::Embed, meter.provider.c_str(), meter.model.c_str(), nullptr,
                                  text.size(), 0);
      err = "connect failed";
      return {};
    }
    if (resp.status < 200 || resp.status >= 300) {
      if (resp.status == 401 && !route.viaRouter) verify_.record(provider, 0, "", resp.status);   // the next one takes another way
      // Device parity (embeddings.cpp): the shared token, the provider's machine code
      // appended, so a billing refusal classifies as billing and a router refusal by
      // its reason.
      err = orch::embedRefusalToken(resp.status, resp.body, errorCodeOf(resp.body), route.viaRouter);
      return {};
    }
    // Lane DEF: an answered embedding is billed (its reported usage, else an estimate).
    orch::meterSeamAnswerBody(orch::SpendSeam::Embed, meter.provider.c_str(), meter.model.c_str(),
                              resp.body.c_str(), text.size(), 0);
    std::vector<float> f;
    std::string perr;
    if (!orch::parseEmbeddingResponse(resp.body.c_str(), 0, f, perr)) {
      err = "parse: " + perr;
      return {};
    }
    return orch::VectorMemory::quantize(f);
  }

  // The web app's embedding settings save (device parity, web_memory.cpp
  // handleEmbedCfgPost): refused while memories exist unless `reset` erases them
  // (vectors of two models cannot be compared). `width` is the width the live
  // check read from the model (web_api.h embedCfgPost): a width is never saved
  // unchecked, since a wrong one made every later memory write fail. Persisted on
  // the instance volume. Returns "" or the refusal sentence; `status` carries the
  // HTTP status. Engine thread only.
  std::string applyEmbedCfg(const std::string& provider, const std::string& model, int width, bool reset,
                            int& status) {
    status = 400;
    const std::string why = embedCfgRefusal(provider, model, width);
    if (!why.empty()) return why;
    if (width <= 0) return "Couldn't read the model's embedding size. Try again.";
    if (!reset && vec_.size() > 0) {
      status = 409;
      return "Memories exist for the current model. Save again and choose to erase them to switch.";
    }
    if (reset) vec_.flushAll();
    opt_.embedHost = provider;
    opt_.embedModel = model;
    opt_.embedDims = width;
    vec_.configure(width);
    // The store first, the config last: a restart between the two writes finds an
    // EMPTY store at the new width under the old config, which the load simply
    // re-widens (reconcileVectorWidth), never old vectors under a new config.
    flush();
    saveEmbedCfg();
    noteMemoryPayer();
    status = 200;
    return std::string();
  }
  // The shape check for an embedding candidate ("" = valid): a provider this
  // instance can embed with, a model name that fits one line of embed.txt, and a
  // width in range (0 = the model's own).
  static std::string embedCfgRefusal(const std::string& provider, const std::string& model, int dims) {
    if (!orch::embedRouteFor(provider).known || provider == "custom") return "Choose Cumulo Nimbus, OpenAI or Mistral.";
    if (model.empty() || !validSelector(model)) return "Choose a model.";
    if (dims < 0 || dims > 4096) return "Dimensions must be 0 to 4096.";
    return std::string();
  }

 private:
  std::string embedCfgPath() const { return memDir() + "/embed.txt"; }

 public:
  static constexpr const char* kEmbedProbeText = "nimbus embedding check";   // the verify/width probe

 private:
  // True when the saved config set the width (the owner's choice, not the env's).
  bool loadEmbedCfg() {
    std::string blob;
    if (!fsutil::readFile(embedCfgPath(), blob)) return false;
    std::istringstream is(blob);
    std::string line;
    bool savedWidth = false;
    while (std::getline(is, line)) {
      const size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
      if (k == "provider" && orch::embedRouteFor(v).known) opt_.embedHost = v;
      else if (k == "model" && !v.empty() && validSelector(v)) opt_.embedModel = v;
      else if (k == "dims") {
        const int dims = std::atoi(v.c_str());
        if (dims > 0 && dims <= 4096) {
          opt_.embedDims = dims;
          savedWidth = true;
        }
      }
    }
    return savedWidth;
  }
  // The loaded vector store and the embedding config must agree on the width:
  // vectors of another width can never be compared with what the model returns
  // now (every write fails and recall finds nothing, silently).
  //  * an empty store takes the configured width (its blob header can carry the
  //    old one, device CUM-469);
  //  * vectors at a width the owner's saved config does not produce (a restart
  //    inside a model switch) are copied aside to vectors.bin.mismatch-<time> and
  //    memory starts empty, said in the log; if the copy cannot be written, nothing
  //    is erased: the stored width is kept (writes fail honestly) and the log says so;
  //  * with no saved config the stored width wins (the env default never chose it).
  void reconcileVectorWidth(bool savedWidth) {
    const int want = opt_.embedDims, have = vec_.dims();
    if (have == want || vec_.adoptWidthIfEmpty(want)) return;
    const std::string n = std::to_string(vec_.size()), haveS = std::to_string(have), wantS = std::to_string(want);
    if (!savedWidth) {
      opt_.embedDims = have;
      memLog("memory: the stored memories are " + haveS + " wide, so embeddings use that width");
      return;
    }
    const std::string kept = vectorsPath() + ".mismatch-" + std::to_string((long long)vclock::epoch());
    if (!fsutil::writeFileAtomic(kept, vec_.serialize())) {
      opt_.embedDims = have;
      memLog("memory: " + n + " stored memories are " + haveS + " wide but the saved embedding model is " + wantS +
             " wide, and a copy could not be written, so they are kept as they are; save the embedding settings " +
             "again with erase to start fresh");
      return;
    }
    memLog("memory: " + n + " stored memories are " + haveS + " wide but the saved embedding model is " + wantS +
           " wide; they cannot be compared, so memory starts empty (the old store is kept as " +
           kept.substr(memDir().size() + 1) + ")");
    vec_.flushAll();
    vec_.configure(want);
    fsutil::writeFileAtomic(vectorsPath(), vec_.serialize());
  }
  static void memLog(const std::string& line) {
    std::fprintf(stderr, "[nimbusd] %s\n", line.c_str());
    agent::hlog::logf("%s", line.c_str());
  }
  void saveEmbedCfg() {
    fsutil::writeFileAtomic(embedCfgPath(), "provider=" + opt_.embedHost + "\nmodel=" + opt_.embedModel +
                                                "\ndims=" + std::to_string(opt_.embedDims) + "\n");
  }

  // ---- config / provider deps ----------------------------------------------
  agent::HarnessConfig config() {
    agent::HarnessConfig c;
    auto& p = c.provider;
    p.hasKey = [this](const std::string& h) { return keyedForEngine(h); };
    p.key = [this](const std::string& h) { return cfg_.providerKey(h); };
    // CUM-286 / CUM-242 mirror: with NO direct BYOK head keyed, the verified
    // Cumulo router key is the fallback head that runs the whole assistant - the
    // engine consults this only after every BYOK head in the priority list
    // misses (a keyed BYOK head still wins), exactly as the device does
    // (src/agent/store_config.cpp routerFallbackHost).
    // Device parity (src/agent/store_config.cpp routerFallbackHost): Cumulo first
    // (the flagship one-key path), then Z.ai. Consulted only after every BYOK head in
    // the priority list misses, so a VN with ONLY a Z.ai key still runs its turns on
    // Z.ai instead of falling through to the first (keyless) priority head (CUM-445).
    p.routerFallbackHost = [this] {
      if (hasCumulo()) return std::string(kCumuloSlug);
      if (hostAvailable(kZaiSlug)) return std::string(kZaiSlug);
      return std::string();
    };
    // Device-truth "is any provider configured", INCLUDING the router key that
    // hasKey() above does not report (cumulo is not a canonical-env BYOK slot).
    // Keeps the engine's honest "no provider set up" reply from firing on a
    // Cumulo-only instance (CUM-211).
    p.anyKeyed = [this] { return anyProviderConfigured(); };
    p.orchHost = [this] { return settings_.get().orchHost; };
    p.providerPriority = [this] { return settings_.get().provPrio; };
    p.subPriority = [this] { return subPriority(); };
    p.orchModel = [this](const std::string& h) { return modelFor(h); };
    p.subModel = [this](const std::string& h) { return subModelFor(h); };
    p.modelChoices = [this](const std::string& h) { return modelChoicesFor(h); };
    p.convId = [this] { return convId_; };
    p.setConvId = [this](const std::string& v) { convId_ = v; };
    p.customBase = [] { return std::string(); };
    p.customKey = [] { return std::string(); };
    p.customConv = [] { return std::string("openai"); };
    p.customModel = [] { return std::string(); };

    c.loop.toolLoopOn = [this] { return settings_.get().toolLoop; };
    c.loop.rounds = [] { return 12; };
    c.loop.deadlineS = [] { return 600; };
    // RB-TR1: no owner override, so the loop clamps each result at the head's derived budget
    // and the turn's results at its derived total, as the device does (v5.1.2's table: 8,192 B
    // and 65,536 B on Sonnet and Haiku), not at a fixed 4,096 / 24,576 B.
    c.loop.resultCap = [] { return 0; };
    c.loop.totalCap = [] { return 0; };

    c.budget.overBudget = [](const std::string&) { return false; };
    c.budget.recordTokens = [](const std::string&, uint32_t, uint32_t, uint32_t, uint32_t,
                               const std::string&, const std::string&) {};
    // Lane DEF: every turn's spend counts toward the monthly spend ceiling (a fold runs
    // inside a turn and does not end its pending rounds).
    c.budget.recordSpend = [this](const orch::TurnSpend& spend, const std::string& tag) {
      ceiling_->commit(spend, tag != "compact");
    };
    c.ttsEnabled = [] { return false; };
    c.deviceName = [this] { return settings_.get().devName; };
    return c;
  }

  agent::providers::ProviderDeps providerDeps() {
    agent::providers::ProviderDeps pd;
    pd.http = http_;
    pd.key = [this](const char* h) { return cfg_.providerKey(h); };
    // Whose key a refusal of Cumulo was about (wire.h noteParkRefusal), so that a new one ends the pause at once: a helper's
    // request goes out with these deps. It moves nothing to the router, for routerBase stays unset.
    pd.routerKey = [this] { return cumuloKey(); };
    pd.orchModel = [this](const char* h) {
      std::string pinned = agent::providers::modelOverrideFor(h);   // a fold rung on its own model
      return pinned.empty() ? modelFor(h) : pinned;
    };
    pd.toolLoopOn = [this] { return settings_.get().toolLoop; };
    pd.zaiHead = [this](agent::providers::ProviderDeps& z) { pointAtZai(z); };
    pd.antEnvId = [this] { return antEnv_; };
    pd.setAntEnvId = [this](const std::string& v) { antEnv_ = v; };
    pd.antAgentMap = [this] { return antAgents_; };
    pd.setAntAgentMap = [this](const std::string& v) { antAgents_ = v; };
    pd.customBase = [] { return std::string(); };
    pd.customKey = [] { return std::string(); };
    pd.customConv = [] { return std::string("openai"); };
    pd.customModel = [] { return std::string(); };
    pd.nowMs = [] { return vclock::steadyMs(); };
    pd.monoMs = pd.nowMs;   // lane QW4: a request's held time (the no-answer estimate)
    pd.delayMs = [](uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };   // a router's retryAfterMs
    pd.freeHeap = [this] { return mem_.freeBytes(); };
    if (opt_.engine == 2) {   // lane E2-HST1; the earlier engine's search goes by the keys alone, as before
      pd.abilityView = [this] { return abilityView(); };
      pd.cumuloHead = [this](agent::providers::ProviderDeps& c) { pointAtCumulo(c); };
    }
    // Connector attach seams (CUM-424): BYOK heads advertise the instance's
    // configured connectors exactly as a device with direct keys does
    // (builtinsOnly=false; the portable guard already keeps disabled, wrong-prov
    // and private-URL entries off the wire). They read connectorsView(): no
    // code_interpreter (no capture here) and no Studio connector the workspace
    // answer does not list, the same view the catalog describes. The cumulo router head overrides
    // these with builtinsOnly=true (routerHeadDeps): router lanes carry no private
    // connectors, the same boundary the device draws on shared keys.
    pd.attachOpenAI = [this](JsonDocument& doc) {
      nimbus::orch::attachOpenAIWire(doc, connectorsView(), bearerFn(), false);
    };
    pd.attachMistral = [this](JsonDocument& doc) {
      nimbus::orch::attachMistralWire(doc, connectorsView(), false);
    };
    pd.attachAnthropic = [this](JsonDocument& doc) {
      nimbus::orch::attachAnthropicWire(doc, connectorsView(), bearerFn(), false);
    };
    return pd;
  }

  // The deps a HEAD turn runs with: the base deps, except that a Mistral head turn
  // attaches only the hosted built-ins, never the Studio connectors. The head's
  // single-shot turn always carries the strict orch_turn json_schema, and a
  // Conversations call with a Studio connector plus that schema never answers
  // (Mistral's edge closes it at 60 s, measured 3 of 3; without the schema the same
  // call returns in ~5 s). So Studio connectors run where the device's default loop
  // runs them anyway: on a spawned mistral sub-agent (free text, no schema). The
  // catalog says so (ProviderState.mistralHeadCarriesStudio = false).
  agent::providers::ProviderDeps headProviderDeps() {
    auto pd = providerDeps();
    pd.attachMistral = [this](JsonDocument& doc) {
      nimbus::orch::attachMistralWire(doc, connectorsView(), /*builtinsOnly=*/true);
    };
    return pd;
  }

  // The provider deps for one Cumulo router head attempt on `model` (a bare id
  // after the "<upstream>/" split): device parity with src/agent/orchestrator.cpp's
  // cumulo head (CUM-242). The router override (routerBase/routerKey) makes the
  // NATIVE upstream wire travel through /router/<upstream> with the Cumulo key as
  // the bearer; the upstream loop steps read key()/orchModel() for their own host
  // arg, so both resolve to the router credential and the selected model. The head
  // advertises provider BUILT-IN tools only: the owner's private connectors stay
  // off the shared router key (attach*Wire builtinsOnly=true). Every request goes
  // through tap_, which records the router's reason when it refuses one.
  // Any request of these deps goes over the router with the Cumulo key, through tap_ (lane E2-HST1: also a search's own
  // small request, ProviderDeps::cumuloHead).
  void pointAtCumulo(agent::providers::ProviderDeps& pd) {
    pd.http = &tap_;
    pd.routerBase = [] { return std::string(kCumuloHost); };
    pd.routerKey = [this] { return cumuloKey(); };
    pd.key = [this](const char*) { return cumuloKey(); };
  }
  agent::providers::ProviderDeps routerHeadDeps(const std::string& model) {
    auto pd = providerDeps();
    pointAtCumulo(pd);
    pd.orchModel = [model](const char*) { return model; };
    pd.attachOpenAI = [this](JsonDocument& doc) {
      nimbus::orch::attachOpenAIWire(doc, connectorsView(), nullptr, /*builtinsOnly=*/true);
    };
    pd.attachMistral = [this](JsonDocument& doc) {
      nimbus::orch::attachMistralWire(doc, connectorsView(), /*builtinsOnly=*/true);
    };
    pd.attachAnthropic = [this](JsonDocument& doc) {
      nimbus::orch::attachAnthropicWire(doc, connectorsView(), nullptr, /*builtinsOnly=*/true);
    };
    return pd;
  }

  // One head attempt on the router `selector` ("<upstream>/<model>", or a bare id
  // for the openai upstream): the SAME portable split the device head and the
  // sub-session adapter use (resolveRouterRoute). anthropic/openai/mistral run the
  // upstream's native head (its real tool loop when `tools` is set and the loop is
  // on); zai runs its own tool loop over /router/zai, and any upstream the native fabric
  // does not drive keeps the single-shot chat-completions path over /router/<upstream>
  // with json_object (GLM behind the router ignores json_schema, CUM-495).
  //
  // Every router selector shares the engine's ONE conversation slot for the
  // "cumulo" host, so the marker an upstream leaves is stored tagged with that
  // upstream and handed back only to it: a Mistral conversation id or an Anthropic
  // "messages" marker never rides to the OpenAI Responses wire as
  // previous_response_id after a pick switch.
  bool runRouterHead(const std::string& selector, HeadCall& c, HeadOut& o) {
    const nimbus::orch::RouterRoute rr = nimbus::orch::resolveRouterRoute(selector);
    std::string conv = routerConvFor(c.conv, rr.upstream);
    const bool ok = runRouterUpstream(rr, conv, c, o);
    c.conv = conv.empty() ? std::string() : rr.upstream + kRouterConvSep + conv;
    return ok;
  }
  static constexpr const char* kRouterConvSep = "~";
  // The marker `upstream` may continue: only one it wrote itself, and never a
  // stateless marker (the providers' "responses" / "messages" / "chat" name no
  // server-side thread; the loop's "responses" would otherwise become the
  // single-shot turn's previous_response_id once the tool loop is switched off).
  static std::string routerConvFor(const std::string& stored, const std::string& upstream) {
    const std::string tag = upstream + kRouterConvSep;
    if (stored.compare(0, tag.size(), tag) != 0) return std::string();
    const std::string marker = stored.substr(tag.size());
    for (const char* stateless : {"responses", "messages", "chat"})
      if (marker == stateless) return std::string();
    return marker;
  }
  bool runRouterUpstream(const nimbus::orch::RouterRoute& rr, std::string& conv, HeadCall& c, HeadOut& o) {
    const std::string& ins = c.ins;
    const std::string& inp = c.inp;
    const agent::HeadTools* tools = c.tools;
    auto pd = routerHeadDeps(rr.model);
    if (rr.upstream == "anthropic")
      return agent::providers::orchTurnAnthropic(pd, conv, ins, inp, o.out, o.err, tools, o.usage);
    if (rr.upstream == "mistral") {
      // The router admits only POST /v1/conversations (a new conversation), never an
      // append to /v1/conversations/<id>: start fresh every turn. The prompt already
      // carries the recent conversation, so nothing is lost.
      conv.clear();
      return agent::providers::orchTurnMistral(pd, conv, ins, inp, o.out, o.err, tools, o.usage);
    }
    if (rr.upstream == "openai")
      return agent::providers::orchTurnOpenAI(pd, conv, ins, inp, o.out, o.err, tools, o.usage);
    // zai / any other upstream: the device's ONE seam (CUM-544) - base and key from
    // the router override above, /router/<upstream>, json_object for a single shot, and
    // for zai the tool loop, the bounded reasoning effort and the 50 s head budget.
    agent::providers::configureRouterCompatHead(pd, rr.upstream, rr.model);
    return agent::providers::orchTurnCustom(pd, conv, ins, inp, o.out, o.err, tools, o.usage);
  }

  // The Cumulo head turn (CUM-539). A refusal never leaves the assistant dead:
  //   * the picked model is not offered (model_not_priced, a 404, or the upstream's
  //     own 400 "Invalid model" passed through): THIS turn is
  //     answered on the last selector that worked, else (none, or it is refused
  //     too) on the router default, with a first line naming the refusal and the
  //     fix; the pick moves to the model that answered - so the next turn answers
  //     too, and GET /api/orch shows the model actually in use;
  //   * that upstream is paused or its route is not allowed (funding_cap_reached,
  //     provider_disabled, endpoint_not_allowed): this turn is answered on the
  //     router default, the pick is kept;
  //   * account-wide refusals (credits, spending limit) cannot be answered on any
  //     model, so the failure reply says what to do instead of "rejected this
  //     device's key".
  // Only a refusal of the attempt's FIRST request is re-run: no tool has executed
  // yet, so the retry cannot repeat a side effect.
  bool cumuloTurn(HeadCall& c, HeadOut& o) {
    const std::string picked = cumuloModel();
    const LadderResult r =
        runLadder(tap_, picked, lastGoodCumulo_, kCumuloModel, [&](const std::string& sel, bool fresh) {
          if (fresh) {   // a fresh conversation and a clean output for another model
            c.conv.clear();
            o.out.clear();
            o.err.clear();
          }
          return runRouterHead(sel, c, o);
        });
    if (!r.ok) {
      noteRefusal(r.lastKind, r.lastTried, o);
      return false;
    }
    // A fold rung pinned on another model is not the owner's pick working (device parity,
    // cumuloFoldPinned): the last good selector stays the pick's (lane CTXR1).
    if (agent::providers::modelOverrideFor(kCumuloSlug).empty()) lastGoodCumulo_ = r.used;
    if (eng_ && eng_->turnInFlight()) agent::router_refusal::settleClamp(tap_.servedCapped(), steadyMs(), o.out);
    if (!r.fellBack()) return true;
    // A background compaction call (the fold runs through this same head, with no
    // turn in flight) gets the answer only: no notice prefixed into the summary,
    // and the owner's pick is never moved by housekeeping.
    if (!eng_ || !eng_->turnInFlight()) return true;
    // Only a model the router does not offer moves the pick, and only once the
    // fallback has answered (a failed fallback leaves the owner's choice alone).
    settleFallback(r, picked, kCumuloModel, o.out, [this] { return cumuloModel(); },
                   [this](const std::string& p) { setModelPick(kCumuloSlug, p); });
    return true;
  }

  // A refusal no other model can answer: the badge learns what it means, and the
  // failure reply names the cause and the fix instead of "rejected this device's key".
  void noteRefusal(RefusalKind kind, const std::string& selector, HeadOut& o) {
    recordRouterBadge(kind);
    const std::string cause = refusalCause(kind, selector);
    if (!cause.empty()) o.err = cause;
  }
  // The Providers badge for a router refusal no other model can answer (engine 1's and, lane E2-Z2 G106, engine 2's).
  void recordRouterBadge(RefusalKind kind) {
    if (kind == RefusalKind::Auth) verify_.record(kCumuloSlug, 0, "", 401);
    if (kind == RefusalKind::Account) verify_.record(kCumuloSlug, -1, "nocredits");
    if (kind == RefusalKind::Suspended) verify_.record(kCumuloSlug, -1, "suspended");
  }

  // The provider deps for the Z.ai direct-BYOK head (CUM-445): the base ProviderDeps
  // with the custom/proxy fields pointed at Z.ai's OpenAI-compatible endpoint
  // (api.z.ai + /api/paas/v4), bearer = the Z_AI_TOKEN the owner set in the UI. This
  // mirrors the device's zai head (src/agent/orchestrator.cpp) - orchTurnCustom over
  // the same base/path/conv - so a keyed VN talks to Z.ai byte-for-byte like a device.
  // NIMBUSD_ZAI_BASE overrides the host (the device's api.z.ai/open.bigmodel.cn probe
  // has no hosted equivalent). The model is the in-app pick else the GLM default.
  void pointAtZai(agent::providers::ProviderDeps& pd) {
    const std::string base = cfg_.get("NIMBUSD_ZAI_BASE");
    pd.customBase       = [base] { return base.empty() ? std::string(kZaiHost) : base; };
    pd.customPathPrefix = [] { return std::string(kZaiPathPrefix); };
    pd.customKey        = [this] { return cfg_.providerKey(kZaiSlug); };
    pd.customConv       = [] { return std::string(kZaiConv); };
    pd.customModel      = [this] { return modelFor(kZaiSlug); };
    // CUM-544: the ONE Z.ai head policy the device heads use (the tool loop, reasoning_effort
    // "low", the 50 s head budget under Z.ai's gateway cut).
    agent::providers::applyZaiHeadPolicy(pd);
  }
  agent::providers::ProviderDeps zaiProviderDeps() {
    auto pd = providerDeps();
    pointAtZai(pd);
    return pd;
  }

  void buildEngine() {
    agent::JobEngine::Deps jd;
    // Built ONCE: an engine rebuild (a key/model save) must not drop spawns still
    // queued or finished results waiting for synthesis - both live only in the
    // JobEngine, and every dep below reads the rig's current state through `this`.
    if (!jobs_) {
      jd.platform = makePosixPlatform(&mem_);
      // A chat the owner removed or revoked after it queued work hears nothing more.
      jd.deliver = [this](const std::string& c, const std::string& t) {
        if (access_->mayConverse(c)) recordJobDelivery(c, t);
      };
      wireJobDeps(jd);
      jobs_.reset(new agent::JobEngine(std::move(jd)));
    }

    agent::TurnEngine::Deps d;
    d.cfg = config();
    d.platform = makePosixPlatform(&mem_);
    d.jobs = jobs_.get();
    d.deliver = [this](const std::string& c, const std::string& t) { send(c, t); };
    wireHistory(d);
    d.recall = [this](const std::string& q, const orch::Principal& who) { return recallFor(q, who); };
    // Queued memory writes stored since this chat's last turn (lane P).
    d.memNotes = [this](const std::string& chat) {
      return pending_.takeNotes(access_->principalFor(chat).ns);
    };
    d.composeInputs = [this](const std::string& chat) {
      agent::ComposeInputs in;
      const HostedSettings st = settings_.get();
      in.devName = st.devName;
      in.directive = st.directive;   // "" = the shipped default (effectiveDirective)
      in.hostLabel = lastHost_.empty() ? std::string("(picking)") : lastHost_;
      if (!opt_.histV2) in.recentConversation = recentWindow(chat);
      in.chatSummary = chatSummaryBlock(chat);
      in.runningMemory = runningMemory(chat);
      // Who this message is from (device W10): the prompt names the speaker's real
      // role, so an approved member is never addressed as the owner.
      in.speakerRole = orch::roleName(access_->roleOf(chat));
      in.speakerLabel = access_->labelOf(chat);
      // Lane POL2 (hosted parity): the owner's standing rules and open questions
      // ride the never-dropped band on the owner's own turns; a member or guest
      // turn never sees them.
      const bool ownerFacing = access_->roleOf(chat) == orch::Role::Admin;
      in.standingPrefs = prefsBlockForRole(ownerFacing);
      in.openQuestions = openQBlockForRole(ownerFacing);
      fillHostedFacts(in);
      return in;
    };
    d.toolSpecs = [this](const orch::Principal& who) { return reg_.toolSpecsFor(who); };
    d.mcpDispatch = [this](const std::string& req, const orch::Principal& who) {
      return reg_.handleRpc(req, who);
    };
    // Connector catalog (CUM-424): the "[PROVIDERS & CONNECTORS]" context block,
    // rendered by the same portable composer the device uses, over the SAME
    // auth-stamped view GET /api/connectors badges (connectorsView). capProbe=0:
    // nimbusd has no verify cache yet, so the catalog reports key PRESENCE and never
    // claims "verified" (the honest mode the composer defines for exactly this).
    d.connectorsCatalog = [this](bool headTools) { return connectorsCatalog(headTools); };
    d.spawnPause = [](const std::string& p) { return pauseOf(p, nimbus::orch::PaidSeam::Spawn); };
    d.headRunsTools = [this](const std::string& h) { return headRunsTools(h); };
    d.modelChoices = [this](const std::string& p) { return config().provider.modelChoices(p); };
    d.skillsIndex = [this] { return skills_->indexText(); };
    d.skillsPicks = [this](const std::string& c) { return skills_->picksFor(c); };
    d.skillBody = [this](const std::string& id) { return skills_->attachBody(id); };
    d.skillUsed = [this](const std::string& c, const std::string& id) { skills_->noteUsed(c, id); };
    d.episodicCaptureUser = [this](const std::string& c, const std::string& t,
                                   const std::string& tag) {
      captureOwnerRow(c, t, tag);   // the in-flight row rides [USER], not the window
    };
    d.firstAllowedChat = [] { return std::string("owner"); };
    d.routineGrants = [this] { return loops_.routineGrants(); };   // RB-Q2a, ruling 76 item 7
    d.journalGc = [] {};
    // Lane POL2: the open-question list observes every completed turn in the
    // owner's chat (raise-once bookkeeping, open_questions.h); a member's turn
    // never touches the owner's items.
    d.openqObserve = [this](const std::string& chat, const std::string& ownerText,
                            const std::string& reply) {
      if (access_->roleOf(chat) != orch::Role::Admin) return std::string();
      std::lock_guard<std::mutex> g(prefsMu_);
      return orch::observeOpenQ(openq_, ownerText, reply);
    };

    wireTurnHooks(d);
    wireApply(d);

    registerHeads(d);
    // A rebuild (a key or model save) must not zero the session usage (CUM-546):
    // the counters live in the TurnEngine, so carry the old engine's totals over.
    if (eng_) {
      carriedUsage_ += eng_->sessionUsage();
      carriedTurns_ += eng_->turnCount();
    }
    eng_.reset(new agent::TurnEngine(std::move(d)));
    bindFoldDriver();
  }
  // The fold driver over the (re)built engine: built once, rebound on a rebuild.
  void bindFoldDriver() {
    if (foldDriver_) {
      foldDriver_->rebind(*eng_);
      return;
    }
    foldDriver_.reset(new agent::FoldDriver(*eng_, folds_, foldCtlIO_.io(), foldHooks()));
    foldDriver_->begin();
  }

  // What each turn leaves behind: its identity, its tool rows, its end-of-turn accounting.
  void wireTurnHooks(agent::TurnEngine::Deps& d) {
    // Lane RB-FX: every effect of a turn joins its chat's ring (<data>/mem/fx).
    d.hooks.onEffect = [this](const std::string& chat, const std::string& tool, const std::string& receipt) {
      effects().record(chat, (int64_t)vclock::epoch(), tool, receipt);   // the instance clock
    };
    // Lane RB-Q3a: the same rings' newest receipts ride each turn as [RECENT ACTIONS].
    if (!recentFx_) recentFx_.reset(new agent::RingRecentActions(effects().ring()));   // once: an engine rebuild keeps it
    d.recentActions = recentFx_.get();
    d.hooks.onTurnStart = [this](const agent::TurnStartEv&) {
      // The turn's identity is its user row's id (the chat view joins a bubble to its
      // tool rows by it); a seedless turn mints one from the same counter.
      char id[16];
      if (curUserRowId_.empty()) snprintf(id, sizeof id, "m%08x", (unsigned)(++epiSeq_));
      turnTag_ = "turn:" + (curUserRowId_.empty() ? std::string(id) : curUserRowId_);
      traceArgs_.clear();
      progLineSent_ = false;   // lane PROG: the ONE progress line is per turn
    };
    d.hooks.onToolCall = [this](const orch::HeadToolCall& c) {
      cur_.toolCalls.push_back(c.name + "(" + trunc(c.argsJson, 200) + ")");
      if (traceArgs_.size() < 24) traceArgs_[c.id] = c.argsJson;
    };
    d.hooks.onToolResult = [this](const orch::HeadToolResult& r) {
      cur_.toolResults.push_back(trunc(r.output, 300));
      captureToolRow(r);
    };
    // Lane PROG: every round boundary of the running turn reaches the progress
    // sink (typing keep-alive + the turn's ONE plain progress line). The plan is
    // the portable, host-tested turn_progress.h; the sink owns the transport.
    // Runs on the engine thread, like the delivery hook.
    d.hooks.onTurnProgress = [this](const agent::TurnProgressEv& ev) {
      if (!onTurnProgress_) return;
      orch::HeadProgress hp;
      hp.round = ev.round;
      hp.elapsedMs = ev.elapsedMs;
      hp.lastRound = ev.lastRound;
      hp.tools = ev.tools;
      const nimbus::harness::TurnProgressPlan plan =
          nimbus::harness::planTurnProgress(hp, ev.maxRounds, progLineSent_, ev.source);
      if (plan.sayLine) progLineSent_ = true;
      if (plan.keepAlive || plan.sayLine)
        onTurnProgress_(ev.chatId, plan.keepAlive, plan.sayLine ? plan.line : std::string());
    };
    d.hooks.onTurnDebug = [this](const agent::TurnDebugEv& ev) { captureTurn(ev); };
    d.hooks.onTurnEnd = [this](const agent::TurnEndEv& ev) {
      lastHost_ = ev.host;
      if (ev.ok && !ev.host.empty()) verify_.markWorking(ev.host);   // the key answered (CUM-545)
      noteFoldTurnEnd(ev);
      captureTurnEndRow(ev);
      if (ev.ok) lastUsage_ = ev.usage;   // survives an engine rebuild, unlike the engine's own
      // The in-flight row id must not outlive its turn: a later synthesis or
      // scheduled turn (no user row of its own) would hide that message from its
      // window (device parity, orchestrator.cpp onTurnEnd).
      curUserRowId_.clear();
      turnTag_.clear();   // no async row may inherit this turn's id
      // Served-by disclosure (CUM-236): remember whether this turn was served by a
      // fallback provider/model and how to say it, so the web chat can surface it.
      lastFallback_ = ev.fallback;
      lastServedBy_ = ev.host + (ev.servedModel.empty() ? std::string() : (" " + ev.servedModel));
    };
  }

  // What the prompt says about THIS instance (CUM-542): the real clock in the owner's
  // time zone (the host clock is NTP-synced; the composer used to say "date-time
  // UNKNOWN" on every hosted turn, so the model refused date questions), the engine
  // version, and the hardware a hosted instance really has (none of the desk
  // device's ring, screen, mic, speaker or battery; always online).
  void fillHostedFacts(agent::ComposeInputs& in) const {
    in.now = hosted::localTime(vclock::now(), "%Y-%m-%d %a %H:%M %Z");
    in.fw = NIMBUS_FW_VERSION " (" NIMBUS_FW_BUILD ")";
    in.hw.ring = false;
    in.hw.touch = false;
    in.hw.mic = false;
    in.hw.speaker = false;
    in.hw.battery = false;
    in.hw.sd = false;
    in.hw.wifi = true;
    in.hw.ble = false;
    in.hw.telegram = cfg_.has("TELEGRAM_BOT_TOKEN");
    in.hw.files = true;
    in.hw.voiceReplies = false;
  }

  // The composer's identity and capabilities lines describe the desk device; a
  // hosted head reads the hosted truth instead (CUM-542), so it stops calling
  // itself an offline ESP32. Applied to the instructions of every head this
  // instance registers (registerHeads). The phrases are pinned by
  // tests/test_hosted_prompt.cpp, so a change to the composer's wording fails a
  // test instead of silently shipping the device text again.
  static std::string hostedPrompt(std::string ins) {
    static const char* const kSwap[][2] = {
        {"sub-agents run one at a time INSIDE the device: each holds it for its whole run and must finish "
         "within the device's wait",
         "sub-agents run one at a time on this instance: each holds it for its whole run and must finish "
         "within its wait"},
        {"sub-agents run in parallel on the provider while the device collects them",
         "sub-agents run in parallel on the provider while this instance collects them"},
        {"queued on the device", "queued on this instance"},
        {"head orchestrator of a personal-assistant device.", "head orchestrator of a personal assistant."},
        {"You speak with people over Telegram/voice and can act on the device.",
         "You speak with people over the web chat and Telegram."},
        {"You speak with people over the web page/voice and can act on the device.",
         "You speak with people over the web chat."},
        {"from the device web page", "from this instance's web page"},
        {"from the device's web page", "from this instance's web page"},
        {"whose full content the device inserts", "whose full content this instance inserts"},
        {"saved on the device, in tiers", "saved on this instance, in tiers"},
        {"that the cause is not recorded - the device refuses", "that the cause is not recorded - this instance refuses"},
        {"Scheduled routines exist on this device", "Scheduled routines exist on this instance"},
        {"each is saved to the device (", "each is saved on this instance ("},
        {"Your own documentation is on the device", "Your own documentation is on this instance"},
        {"from the device's own job table", "from this instance's own job table"},
        {"(the device does one network call at a time", "(this instance does one network call at a time"},
        {"(a Nimbus device), running in Orchestrator mode on a Solide S3 (ESP32-S3-DevKitC-1) desk device.",
         "(a Virtual Nimbus), running as a hosted cloud instance that is always online; it has no screen, "
         "microphone, speaker or LED ring."},
        {" desk device (ESP32-S3). Hardware present: ",
         " hosted Virtual Nimbus (a cloud instance, not a desk device). Hardware present: "},
        {"Hardware present: .\n", "Hardware present: none; memory and files live on the instance disk.\n"},
        {"Connectivity: WiFi", "Connectivity: online"},
    };
    for (const auto& sw : kSwap) {
      const size_t from = std::strlen(sw[0]), to = std::strlen(sw[1]);
      for (size_t at = ins.find(sw[0]); at != std::string::npos; at = ins.find(sw[0], at + to))
        ins.replace(at, from, sw[1]);
    }
    return ins;
  }

  // The turn's input holds people's words, so only its own fixed lines are swapped.
  static std::string hostedInput(std::string inp) {
    static const char* const kSwap[][2] = {
        {"sub-agents run one at a time INSIDE the device: each holds it for its whole run and must finish "
         "within the device's wait",
         "sub-agents run one at a time on this instance: each holds it for its whole run and must finish "
         "within its wait"},
        {"sub-agents run in parallel on the provider while the device collects them",
         "sub-agents run in parallel on the provider while this instance collects them"},
        {"from the device's own job table", "from this instance's own job table"},
        {"(the device does one network call at a time", "(this instance does one network call at a time"},
    };
    for (const auto& sw : kSwap) {
      const size_t at = inp.find(sw[0]);
      if (at != std::string::npos) inp.replace(at, std::strlen(sw[0]), sw[1]);
    }
    return inp;
  }

  // The apply layer's deps (device buildApplyDeps): delivery, the turn principal,
  // running memory and the sub-agent session ops. Split from buildEngine so each
  // stays within the complexity gate.
  void wireApply(agent::TurnEngine::Deps& d) {
    d.apply.deliver = d.deliver;
    d.apply.captureAssistant = [this](const std::string& c, const std::string& t) { captureAssistantRow(c, t); };
    // The head guard and [THIS TURN RUNS ON] read the Chat seam (device buildApplyDeps).
    d.apply.headPause = [](const std::string& p) { return pauseOf(p, nimbus::orch::PaidSeam::Chat, false); };
    d.apply.stageDevice = [](const orch::ValidatedAction&) {};  // hosted: no device actions
    // The WHOLE principal from the tenant table (device principalFor): the owner's
    // own surfaces are Admin, an approved Telegram chat runs as its RBAC role.
    d.apply.principalFor = [this](const std::string& chat) {
      return access_->principalFor(chat);
    };
    // The reply's mem_write[] / mem_query[] fields (device memDispatch): through the
    // same registry and principal as the memory tools, then persisted. Unbound, the
    // fields were dropped in silence on a hosted instance (lane P live run, 19 Oct).
    d.apply.memDispatch = [this](const char* name, ArduinoJson::JsonObjectConst a,
                                 const orch::Principal& who) { return reg_.dispatch(name, a, who); };
    d.apply.persistMemory = [this] { flush(); };
    // Per-chat running memory (device g_mem.model(chatId)): one person's rolling
    // summary never rides another person's prompt. Engine thread only.
    d.apply.setModelMemory = [this](const std::string& chat, const std::string& m) {
      memory_[chat] = m;
      return true;
    };
    // Sub-agent session ops (device buildApplyDeps): spawn/terminate/await reach the
    // JobEngine, which dispatches through the fabric on the engine thread's pump.
    // Unwired, a model's spawn vanished at the apply layer with no trace.
    // An approved chat spawns normally (sub-agents reach the owner's connectors, which
    // is exactly what the owner granted by approving it). The live re-check only
    // covers a chat the owner removed while its turn was running.
    d.apply.enqueueSpawn = [this](const orch::Spawn& s, const std::string& chat, bool quiet) {
      return enqueueSpawnFor(s, chat, quiet);
    };
    // Stopping a sub-agent is the owner's, or its own namespace's, to do (a member
    // turn only runs while the in-flight work is its own - see turnMustWait).
    d.apply.cancelSession = [this](const std::string& id) {
      const orch::Principal who = access_->principalFor(cur_.chatId);
      if (!who.owner && who.ns != bgNs_) return false;
      return jobs_ && jobs_->cancel(id.c_str());
    };
    d.apply.sessionStopping = [this](const std::string& id) { return jobs_ && jobs_->stopping(id.c_str()); };
    d.apply.awaitTag = [this](const std::string& tag) {
      if (jobs_) jobs_->awaitTag(tag);
    };
    d.apply.noteSpawned = [this] {
      if (jobs_) jobs_->noteSpawned();
    };
    // Device parity (orchestrator turnComplete): a turn that did something but ends with
    // no reply, no spawn and no tool reply still confirms it finished on the SYNCHRONOUS
    // channel (the web chat), instead of leaving the page waiting out its poll with
    // nothing. Async channels (Telegram, /api/message) stay silent, as on the device, and
    // so does an unattended turn (a routine, a sub-agent summary): nobody is waiting on
    // its poll. A turn that did nothing never lands here: applyTurn tells the owner the
    // answer was empty.
    d.apply.turnComplete = [this](const std::string& chat) {
      if (chat == kWebChatId && !(eng_ && eng_->inScheduledTurn())) record(chat, agent::kNoMessageAfterAction);
    };
  }

  // A spawn from `chat`: refused (with the reason, never silently) when the owner has
  // not approved the chat, or while another person's sub-agent work is in flight (the
  // one-namespace rule, see turnMustWait); otherwise queued on the JobEngine.
  bool enqueueSpawnFor(const orch::Spawn& s, const std::string& chat, bool quiet) {
    if (!access_->mayConverse(chat)) {
      record(chat, "Sub-agents are off for this chat: the owner has not approved it.");
      return false;
    }
    const std::string ns = access_->principalFor(chat).ns;
    if (backgroundBusy() && ns != bgNs_) {
      record(chat, "Sub-agents are busy with another person's request. Try again in a few minutes.");
      return false;
    }
    bgNs_ = ns;
    // Only the owner chooses a spawn's model on the owner's keys: a member's spawn
    // runs the configured sub model (the JobEngine coerces an empty pick). Naming a
    // provider with no key of its own would pick that provider's model on the
    // router (CUM-541), so a member's such spawn runs the configured sub-agent
    // order instead (a connector task keeps its provider and is refused there).
    orch::Spawn spawn = s;
    if (!access_->principalFor(chat).owner) {
      spawn.model.clear();
      if (!spawn.provider.empty() && !keyedForEngine(spawn.provider) &&
          connectorProviderFor(spawn.skill).empty())
        spawn.provider.clear();
    }
    return jobs_ && jobs_->enqueueSpawn(spawn, chat, quiet);
  }

  // Register the provider heads for the current key set. Kept out of buildEngine so
  // each is one small, named unit: the direct BYOK heads (openai/anthropic/mistral),
  // then the router-style OpenAI-compatible heads (cumulo, Z.ai) that a keyed VN with
  // no direct key still runs on.
  void registerHeads(agent::TurnEngine::Deps& d) {
    d.requestPrompt = hostedPrompt;   // a prompt refitted mid-loop keeps its hosted wording
    // The park hears every head's answer: a served one ends an episode, a failed one
    // re-arms a due re-check. `parked` stays unset on purpose: a hosted head is asked on
    // every turn, so a client who tops up is answered on the next message and a refusal
    // keeps its words (each refusal is free). The other seams wait on the park.
    d.hosts.failed = [this](const std::string& h, orch::StepErr kind, int httpStatus) {
      agent::providers::noteHostFailed(providerDeps(), h, kind, httpStatus);
    };
    d.hosts.answered = [](const std::string& h) { agent::providers::unparkHost(h); };
    for (const char* h : {"openai", "anthropic", "mistral"}) {
      if (cfg_.providerKey(h).empty()) continue;
      const std::string host = h;
      d.hosts.add(host, [this, host](std::string& conv, const std::string& rawIns,
                                     const std::string& rawInp, std::string& out,
                                     std::string& err, const agent::HeadTools* tools,
                                     orch::TokenUsage* usage) -> bool {
        if (!opt_.foldFaultHost.empty() && host == opt_.foldFaultHost &&
            rawIns == orch::ORCH_COMPACT_PROMPT) {   // the fold fault seam (test runs only)
          out = "{\"reply\":\"\",\"memory\":\"\"}";
          if (usage) usage->responses = 1;
          return true;
        }
        auto pd = headProviderDeps();
        const std::string ins = hostedPrompt(rawIns);
        const std::string inp = hostedInput(rawInp);
        if (host == "anthropic")
          return agent::providers::orchTurnAnthropic(pd, conv, ins, inp, out, err, tools, usage);
        if (host == "openai")
          return agent::providers::orchTurnOpenAI(pd, conv, ins, inp, out, err, tools, usage);
        return agent::providers::orchTurnMistral(pd, conv, ins, inp, out, err, tools, usage);
      });
    }
    // CUM-286: the Cumulo router as a first-class head, so a keyed VN with NO direct
    // provider key still runs the whole assistant - the "one key, one balance" path.
    // Head resolution reaches it via routerFallbackHost() once every BYOK head misses.
    if (hasCumulo())
      d.hosts.add(kCumuloSlug, [this](std::string& conv, const std::string& ins, const std::string& inp,
                                      std::string& out, std::string& err, const agent::HeadTools* tools,
                                      orch::TokenUsage* usage) -> bool {
        const std::string hosted = hostedPrompt(ins);
        const std::string turnInput = hostedInput(inp);
        HeadCall c{conv, hosted, turnInput, tools};
        HeadOut o{out, err, usage};
        return cumuloTurn(c, o);
      });
    // CUM-445: the Z.ai direct-BYOK head, when Z_AI_TOKEN is present. It runs through
    // orchTurnCustom (OpenAI-compatible, with its own tool loop), NOT the loop above whose
    // else-branch is Mistral - routing a Z.ai key there would post it to Mistral, exactly
    // the silent-misroute class the UI comment ("wrote a cumulo key into Mistral") warns
    // against.
    if (hostAvailable(kZaiSlug)) addCustomHead(d, kZaiSlug, [this] { return zaiProviderDeps(); });
  }

  // Register one OpenAI-compatible head (Z.ai) that resolves its wire
  // deps from `depsFn` at turn time.
  void addCustomHead(agent::TurnEngine::Deps& d, const std::string& slug,
                     std::function<agent::providers::ProviderDeps()> depsFn) {
    d.hosts.add(slug, [depsFn](std::string& conv, const std::string& ins, const std::string& inp,
                               std::string& out, std::string& err, const agent::HeadTools* tools,
                               orch::TokenUsage* usage) -> bool {
      auto pd = depsFn();
      return agent::providers::orchTurnCustom(pd, conv, hostedPrompt(ins), hostedInput(inp), out, err, tools, usage);
    });
  }

  // ---- sub-agent fabric (device parity: adapters/adapter_factory.cpp) -------
  // The backends the device registers, all of them whether keyed or not, since a
  // key can arrive in-app later and dispatch answers Auth without one (the device
  // also registers its custom endpoint; a hosted instance has none). Each call
  // resolves the CURRENT deps, key and model, mirroring the device adapters line
  // for line.
  void buildFabric() {
    journalStore_.reset(new FileJournalStore(memDir() + "/journal"));
    journal_.begin(journalStore_.get());   // re-attach unfinished jobs after a restart
    auto add = [this](const char* backend, SubAdapter::Ops ops) {
      subAdapters_.emplace_back(new SubAdapter(backend, std::move(ops)));
      fabric_.registerAdapter(subAdapters_.back().get());
    };
    add("anthropic", anthropicOps());
    add("openai", openaiOps());
    add("mistral", mistralOps());
    add(kZaiSlug, compatOps(kZaiSlug));
    add(kCumuloSlug, compatOps(kCumuloSlug));
  }
  SubAdapter::Ops mistralOps() {
    SubAdapter::Ops o;
    o.model = [this](const agent::Directive& d) {
      return agent::providers::mistralModelRun(providerDeps(), modelFor("mistral"), d);
    };
    o.dispatch = [this](const agent::Directive& d, char out[72]) {
      return agent::providers::mistralDispatch(providerDeps(), modelFor("mistral"), d, out);
    };
    o.poll = [this](const char* id, agent::ResultEnvelope& env) {
      return agent::providers::mistralPoll(providerDeps(), id, env);
    };
    o.cancel = [this](const char* id) { return agent::providers::mistralCancel(providerDeps(), id); };
    return o;
  }
  SubAdapter::Ops openaiOps() {
    static const char* kHost = "api.openai.com";   // device OPENAI_HOST
    SubAdapter::Ops o;
    o.model = [this](const agent::Directive& d) {
      return d.model && d.model[0] ? std::string(d.model) : modelFor("openai");
    };
    o.dispatch = [this, model = o.model](const agent::Directive& d, char out[72]) {
      const std::string key = cfg_.providerKey("openai");
      if (key.empty()) return agent::FabricErr::Auth;
      return agent::providers::oaiDispatch(providerDeps(), kHost, key, model(d).c_str(), "openai", d, out);
    };
    o.poll = [this](const char* id, agent::ResultEnvelope& env) {
      return agent::providers::oaiPoll(providerDeps(), kHost, cfg_.providerKey("openai"), "openai", id, env);
    };
    o.cancel = [this](const char* id) {
      return agent::providers::oaiCancel(providerDeps(), kHost, cfg_.providerKey("openai"), id);
    };
    return o;
  }
  SubAdapter::Ops anthropicOps() {
    SubAdapter::Ops o;
    o.model = [this](const agent::Directive& d) {
      return agent::providers::antModelRun(modelFor("anthropic").c_str(), d);
    };
    o.dispatch = [this](const agent::Directive& d, char out[72]) {
      if (cfg_.providerKey("anthropic").empty()) return agent::FabricErr::Auth;
      return agent::providers::antDispatch(providerDeps(), modelFor("anthropic").c_str(), d, out);
    };
    o.poll = [this](const char* id, agent::ResultEnvelope& env) {
      return agent::providers::antPoll(providerDeps(), id, env);
    };
    o.cancel = [this](const char* id) { return agent::providers::antCancel(providerDeps(), id); };
    return o;
  }
  // Z.ai and the Cumulo router: the OpenAI-compatible sub-session over an explicit
  // endpoint (device ZaiAdapter / CumuloAdapter), same host/path/model/route rules
  // as this instance's own zai/cumulo heads.
  SubAdapter::Ops compatOps(const char* tag) {
    const std::string backend = tag;
    SubAdapter::Ops o;
    // The router: the model the JobEngine resolved for this spawn (the configured sub model when the pick was not one it
    // accepts), routed by the same split as the head.
    o.model = [this, backend](const agent::Directive& d) {
      const bool named = d.model && d.model[0];
      if (backend == kZaiSlug) return named && d.files ? std::string(d.model) : modelFor(kZaiSlug);   // engine 1: its own
      return named ? std::string(d.model) : cumuloModel();
    };
    o.dispatch = [this, backend, model = o.model](const agent::Directive& d, char out[72]) {
      agent::providers::CompatEndpoint ep;
      std::string host;
      if (backend == kZaiSlug) {
        host = zaiHost();
        ep.basePath = kZaiPathPrefix;
        ep.key = cfg_.providerKey(kZaiSlug);
        ep.model = model(d);
        ep.reasoningEffort = agent::providers::reasoningEffortFor("zai");   // CUM-544
      } else {
        const nimbus::orch::RouterRoute route = nimbus::orch::resolveRouterRoute(model(d));
        if (route.model.empty()) return agent::FabricErr::BadRequest;
        host = kCumuloHost;
        ep.basePath = route.basePath;
        ep.key = cumuloKey();
        ep.model = route.model;
        ep.reasoningEffort = agent::providers::reasoningEffortFor(route.upstream);   // CUM-544
        ep.wire = route.upstream == "anthropic" ? agent::providers::CompatWire::AnthropicMessages
                                                : agent::providers::CompatWire::OpenAIChat;
      }
      if (ep.key.empty()) return agent::FabricErr::Auth;
      ep.host = host.c_str();
      ep.backendTag = backend == kZaiSlug ? kZaiSlug : kCumuloSlug;
      return agent::providers::openaiCompatDispatch(providerDeps(), ep, d, out);
    };
    o.poll = [this, backend](const char* id, agent::ResultEnvelope& env) {
      return agent::providers::openaiCompatPoll(providerDeps(), backend.c_str(), id, env);
    };
    o.cancel = [this](const char* id) { return agent::providers::openaiCompatCancel(providerDeps(), id); };
    return o;
  }

  // Lane E2-P-HOST2: the device's brief files and whole report (engine 1 keeps none); E2-SUB1: what a helper is given and brings back.
  void wireEngine2Jobs(agent::JobEngine::Deps& jd) {
    // As the device's buildJobDeps: whose account a reason is about, and whose queued starts and results end with the access.
    jd.ownerChat = [this](const std::string& chat) { return access_->principalFor(chat).owner; };
    jd.accessEnded = [this](const std::string& chat) { return !access_->mayConverse(chat); };
    jd.modelChoices = [this](const std::string& p) {   // lane E2-SUB1, as the device: an unlisted name is told with what runs
      return nimbus::orch::effectiveModelChoices(p.c_str(), catalogCsv(verify_.get(p).models, nimbus::orch::RoleSubAgent, 40));
    };
    jd.subDefault = [this](const std::string& p) { return defaultModelFor(p, orch::DefaultRole::Sub); };   // lane E2-CUM1, as the device
    jd.helperNamed = [this](const std::string& name) {
      agent::SkillMeta skill;
      const bool saved = skills_->store().find(name, skill);
      return agent::plain::helperNamed(name, connectorsView(), saved ? &skill : nullptr, connectorFacts().found);
    };
    jd.readDoc = [this](const std::string& chat, const std::string& project, const std::string& name) {
      return hostedReadDoc(*files_, access_->principalFor(chat), project, name);
    };
    jd.helperFiles.find = [this](const std::string& chat, agent::plain::HelperFile& f) {   // E2-SUB1
      return hostedFindFile(*files_, access_->principalFor(chat), f);
    };
    jd.helperFiles.photo = [this](const std::string& chat, agent::plain::HelperFile& f) {
      return e2Photo_ && e2Photo_(chat, f);
    };
    jd.helperFiles.read = hostedReadFile;
    // A member's report is filed under that member (E2-P-SUB2), so their report turn and files read it.
    jd.persistResult = [this](const std::string& project, const std::string& name, const std::string& tag,
                              const std::string& text, const std::string& chat) {
      const orch::Principal who = access_->principalFor(chat);
      return persistAgentReport(*files_, project, name, tag, text, who.owner ? std::string() : who.ns);
    };
    jd.fetchArtifact = [this](const std::string& backend, const std::string& fileId, const std::string& fileName,
                              const std::string& project, const std::string& name, const std::string& tag,
                              const std::string& chat) {
      if (!helperFetch_)
        helperFetch_.reset(new HelperFileFetch(http_, files_.get(), [this](const std::string& p) { return cfg_.providerKey(p); }));
      return (*helperFetch_)({backend, fileId, fileName, project, name, tag}, access_->principalFor(chat));
    };
    jd.reportTurns = true;   // E2-P-SUB2: a failure is a report turn; a report a restart left waiting comes after it
  }
  // Whether a helper of `p` may run the model `m` named for it. Over Cumulo a bare name is OpenAI's, so it goes by both of its
  // names, as on the device (modelSelectable): "gpt-5.6-luna", "openai/gpt-5.6-luna".
  bool runsHelperModel(const std::string& p, const std::string& m) const {
    if (runsHelperModelAs(p, m)) return true;
    const nimbus::orch::RouterRoute r = nimbus::orch::resolveRouterRoute(p == kCumuloSlug ? m : std::string());
    return r.upstream == "openai" && !r.model.empty() && runsHelperModelAs(p, r.model == m ? "openai/" + m : r.model);
  }
  bool runsHelperModelAs(const std::string& p, const std::string& m) const {
    if (m.empty() || (opt_.engine != 2 && p != kCumuloSlug)) return false;
    const auto listed = verify_.get(p).models;
    if (m == subModelFor(p) || catalogHas(listed, m, nimbus::orch::RoleSubAgent)) return true;
    const auto cold = nimbus::orch::choiceItems(nimbus::orch::staticModelChoices(p.c_str()));   // before the first harvest
    return opt_.engine == 2 && listed.empty() && std::find(cold.begin(), cold.end(), m) != cold.end();
  }

  // The JobEngine's config reads + execution closures (device buildJobDeps). Left
  // unwired on purpose (engine 1): skill capsules, doc attachments, result persistence and
  // provider-file capture (no hosted equivalents yet - the engine then passes the
  // task through and notes attachments instead of splicing them).
  void wireJobDeps(agent::JobEngine::Deps& jd) {
    jd.fabric = &fabric_;
    jd.journal = &journal_;
    // A sub-agent inherits the principal of the chat that started it (CUM-828/830): the
    // owner's carries the owner's connectors, anyone else's the built-ins only.
    jd.principalFor = [this](const std::string& chat) { return access_->principalFor(chat); };
    jd.resolveSkill = [this](const std::string& id) { return skills_->store().spawnCapsule(id); };
    jd.subPriority = [this] { return subLadder(); };
    jd.providerHasKey = [this](const std::string& p) { return keyedForEngine(p); };
    jd.subModel = [this](const std::string& p) { return subModelFor(p); };
    // A spawn may name a model that the provider's harvested catalog lists for this key (engine 1: the router's alone);
    // everything else runs the configured sub model (the engine coerces) - never one the key may not be entitled to.
    jd.modelIsValid = [this](const std::string& p, const std::string& m) { return runsHelperModel(p, m); };
    jd.connectorProvider = [this](const std::string& skill) {
      return opt_.engine == 2 ? nimbus::orch::connectorProviderForName(connectorsView(), skill) : connectorProviderFor(skill);
    };
    // A file task follows the same PDF rule as the device: engine 1 has no sandbox route (providerState), and it never
    // lands on OpenAI only because a key is set.
    jd.fileSpawnProvider = [this] {
      return std::string(nimbus::orch::pdfRouteProvider(nimbus::orch::pdfRoute(connectorsView(), providerState())));
    };
    jd.nowString = [] { return localNowString(); };
    jd.chatContext = [this](const std::string& chat) { return spawnContext(chat); };
    // The report turn for a chat the owner removed or revoked meanwhile never runs:
    // its results are dropped instead of delivered.
    jd.synthesize = [this](const std::string& chat) {
      if (!access_->mayConverse(chat)) {
        if (jobs_) jobs_->takeFreshResultsFor(jobs_->freshScopeFor(chat), nullptr, nullptr, nullptr);
        return;
      }
      if (opt_.engine == 2) {   // lane E2-P-HOST2: the report turn runs on engine 2 after the pump
        e2ReportsFor_ = chat;
        return;
      }
      if (eng_) eng_->maybeConsolidate(chat);
    };
    if (opt_.engine == 2) wireEngine2Jobs(jd);
    jd.turnInFlight = [this] { return eng_ && eng_->turnInFlight(); };
    // Lane DEF: a finished sub-agent's reported usage counts toward the monthly spend
    // ceiling (device parity: orchestrator.cpp recordSpawnUsage).
    jd.recordSpawnUsage = [this](const std::string& backend, const std::string& model,
                                 const orch::TokenUsage& u) {
      const std::string m = (model.empty() || model == "default") ? subModelFor(backend) : model;
      orch::meterSeamUsage(orch::SpendSeam::Sub, backend.c_str(), m.c_str(), u);
    };
    // Lane QW4 round 3: the background stop list on disk (device parity), so a restart
    // keeps asking unconfirmed stops and counts them.
    jd.loadStopping = [this] {
      std::string out;
      fsutil::readFile(opt_.dataDir + "/jobs_stopping.txt", out);
      return out;
    };
    jd.saveStopping = [this](const std::string& text) {
      return fsutil::writeFileAtomic(opt_.dataDir + "/jobs_stopping.txt", text);
    };
  }

  // Connector-aware routing (device d.connectorProvider): a spawn whose skill names
  // an enabled connector runs on the provider that hosts it.
  std::string connectorProviderFor(const std::string& skill) const {
    for (const auto& c : conns_.parsed()) {
      if (!c.enabled) continue;
      const bool match = skill == c.name || (!c.type.empty() && skill == c.type);
      if (match) return c.prov;   // "any": no routing, never the router
    }
    return std::string();
  }

  static std::string localNowString() {
    return hosted::localTime(vclock::now(), "%Y-%m-%d %H:%M %Z (%A)");
  }

  // The spawning chat's last messages for the sub-agent brief, as the device's chatContext: on engine 2 the same block
  // (plain::briefContext), on engine 1 the digest: one flattened line a row, clipped UTF-8-safe. Neither goes past a /clear or
  // carries job rows: a raw fallback holds sub-agent web text and must not ride the next brief as conversation.
  std::string spawnContext(const std::string& chat) {
    if (chat.empty() || chat == "system") return std::string();
    orch::MsgQuery q;
    q.sessionId = chat;
    q.haveKind = true;
    q.kind = orch::MsgKind::Message;
    q.alsoKinds = {orch::MsgKind::Image, orch::MsgKind::File, orch::MsgKind::Audio};
    q.limit = opt_.engine == 2 ? agent::plain::kBriefRowsRead : 12;   // engine 1: 6 shown, headroom for the skipped rows
    if (opt_.engine == 2) return agent::plain::briefContext(overlay_.query(q));
    const auto rows = agent::liveConversation(overlay_.query(q), std::string(), 6);
    if (rows.empty()) return std::string();
    return "[CONTEXT] (the conversation this task came from, oldest first)\n" +
           agent::dream::buildEpisodicDigest(rows, kSpawnBriefBytes);
  }
  static constexpr size_t kSpawnBriefBytes = 1200;   // engine 1's device brief budget at the 200K anchor

  // ---- episodic helpers -----------------------------------------------------
  // Append one chat row and return its id. Every row gets the device's id shape
  // ("m%08x", memory_subsystem captureMessage): the window excludes the in-flight
  // row by id, and memory.episodic pages by it. On engine 2 the row says whose it is (E2-ALB1: tx::engine2RowTags), so
  // no later import takes it for the earlier engine's.
  std::string capture(const std::string& chat, const char* role, const std::string& text,
                      const std::string& tags, orch::MsgKind kind = orch::MsgKind::Message) {
    char id[16];
    snprintf(id, sizeof id, "m%08x", (unsigned)(++epiSeq_));
    orch::EpisodicMessage m;
    m.id = id;
    m.sessionId = chat;
    m.kind = kind;
    m.role = role;
    m.text = text;
    m.tags = rowTags(role, tags);
    m.tsHours = nowHours();
    epi_->addMessage(m);
    return m.id;
  }
  // True also when the rows back to `row` cannot all be read: a message that may be cleared or answered is not answered.
  bool rowAfter(const std::string& chat, uint32_t row, const std::function<bool(const orch::EpisodicMessage&)>& is) const {
    orch::MsgQuery q;
    q.sessionId = chat;
    q.haveKind = true;
    q.alsoKinds = {orch::MsgKind::Image, orch::MsgKind::Audio};
    q.limit = 200;
    q.coldScan = true;
    for (;;) {
      orch::EpiQueryInfo info;
      const std::vector<orch::EpisodicMessage> rows = epi_->query(q, &info);
      for (const auto& m : rows) {
        if (orch::tx::rowIdNumber(m.id) <= row) return false;
        if (is(m)) return true;
      }
      const bool full = rows.size() >= size_t(q.limit);   // the store in memory hands no cursor with a full page
      if (!full && !info.olderExists) return false;
      const std::string next = info.nextBefore.empty() && full ? rows.back().id : info.nextBefore;
      if (next.empty() || next == q.before) return true;
      q.before = next;
    }
  }
  std::string rowTags(const char* role, const std::string& tags) const {
    return opt_.engine == 2 ? orch::tx::engine2RowTags(role, tags) : tags;
  }
  // A row of another kind: a tool call's, the turn's own, a boundary.
  void captureKind(const std::string& chat, const char* role, orch::MsgKind kind, const std::string& text,
                   const std::string& tags) {
    char id[16];
    snprintf(id, sizeof id, "m%08x", (unsigned)(++epiSeq_));
    orch::EpisodicMessage m;
    m.id = id;
    m.sessionId = chat;
    m.kind = kind;
    m.role = role;
    m.text = text;
    m.tags = tags;
    m.tsHours = nowHours();
    epi_->addMessage(m);
  }

  // The chat's recent window, built the device's way (agent::recentConversationBlock,
  // CUM-511 + CUM-534): it stops at the chat's newest /clear boundary, leaves out
  // the in-flight message (it is the turn's [USER]) and job deliveries, renders
  // each row by its stored role ("user" / "assistant", never "owner") with every
  // line break neutralized, so a message can never forge a conversation line, and
  // keeps the newest rows whole within the window budget.
  std::string recentWindow(const std::string& chat) {
    if (chat.empty() || chat == "system") return std::string();
    orch::MsgQuery q;
    q.sessionId = chat;
    q.haveKind = true;
    q.kind = orch::MsgKind::Message;
    q.alsoKinds = {orch::MsgKind::Image, orch::MsgKind::File, orch::MsgKind::Audio};
    q.limit = 2 * orch::kRecentTurnsMax + 1;   // headroom for the skipped rows
    return agent::recentConversationBlock(overlay_.query(q), curUserRowId_, kRecentWindowBytes);
  }
  static constexpr size_t kRecentWindowBytes = 8192;   // the device budget at the 200K anchor

  std::string runningMemory(const std::string& chat) const {
    auto it = memory_.find(chat);
    return it == memory_.end() ? std::string() : it->second;
  }

  // One message to the owner's channels (the ring behind the web chat, Telegram).
  void send(const std::string& chat, const std::string& text) {
    cur_.deliveries.push_back(text);
    if (onDeliver_) onDeliver_(chat, text);
  }
  // A message the instance itself writes (a command's answer, a notice, the
  // spawn refusals): sent, and its history row.
  void record(const std::string& chat, const std::string& text) {
    send(chat, text);
    recordRow(chat, text);
  }
  void recordRow(const std::string& chat, const std::string& text) {
    capture(chat, "assistant", text, "");
    noteFoldBytes(chat, text.size());
  }
  // A sub-agent lifecycle message or a raw fallback (device capturingDelivery): it
  // shows in the chat's history, role "tool", and never enters a model-facing
  // conversation read (kJobDeliveryTag): a raw fallback carries sub-agent web text.
  void recordJobDelivery(const std::string& chat, const std::string& text) {
    send(chat, text);
    capture(chat, "tool", text, withTurnTag(agent::kJobDeliveryTag));
    noteFoldBytes(chat, text.size());
  }
  std::string withTurnTag(const std::string& base) const {
    if (turnTag_.empty()) return base;
    return base.empty() ? turnTag_ : base + "," + turnTag_;
  }
  void noteFoldBytes(const std::string& chat, size_t bytes) {
    if (chat != "system") folds_.noteMessage(chat, bytes);
  }

  // ---- histV2: the turn-structured history (conversation.h), device wiring --------
  void wireHistory(agent::TurnEngine::Deps& d) {
    d.histV2 = [this] { return opt_.histV2; };
    d.captureUserRow = [this](const std::string& c, const std::string& t, const std::string& tags) {
      return captureOwnerRow(c, t, tags);
    };
    // Ruling 90 (RB-Q2b): the store's word search for the earlier-conversation recall (index only).
    d.searchStore = [this](const orch::MsgQuery& q) { return overlay_.query(q); };
    d.historyRows = [this](const std::string& c, const agent::HistoryQuery& hq) {
      orch::MsgQuery q;
      q.sessionId = c;
      q.haveKind = true;
      q.kind = orch::MsgKind::Message;
      q.alsoKinds = {orch::MsgKind::Image, orch::MsgKind::File, orch::MsgKind::Audio};
      q.limit = (int)hq.limit;
      q.before = hq.before;
      q.after = hq.after;
      return overlay_.query(q, hq.info);
    };
    d.captureTrigger = [this](const std::string& c, const std::string& t, const std::string& tags) {
      capture(c, "system", t, withTurnTag(tags));
    };
    d.historyMarks = [this](const std::string& c) {
      const orch::ChatFold f = folds_.get(c);
      return agent::HistoryMarks{f.thru, f.softStart, 0, f.lastFoldEpoch};
    };
    d.noteHistoryShift = [this](const std::string& c, const std::string& soft) { folds_.setSoftStart(c, soft); };
    d.noteHistoryBytes = [this](const std::string& c, size_t bytes) { folds_.noteHistoryBytes(c, bytes); };
    d.foldTriggerBytes = [this] { return foldTriggerNow(); };
    d.utcOffsetMin = [] { return hostedOffsetAt(vclock::epoch32()); };
    d.utcOffsetAt = [](uint32_t unixSec) { return hostedOffsetAt(unixSec); };
    // RB-REC5: the owner's day start (device parity: absent or invalid = 04:00).
    d.dayStartMin = [this] { return nimbus::orch::day::startOrDefault(settings_.get().dayStarts.c_str()); };
  }
  // Minutes east of UTC in the owner's zone at `unixSec` (the process zone, under
  // the lock every local-time read here takes).
  static int32_t hostedOffsetAt(uint32_t unixSec) {
    std::lock_guard<std::mutex> lk(hosted::tzMutex());
    return agent::utcOffsetAtUnix(unixSec);
  }
  // The owner's row (device captureOwner). Returns the row id: the in-flight turn
  // the history leaves out, and this turn's identity.
  std::string captureOwnerRow(const std::string& chat, const std::string& text, const std::string& tags) {
    curUserRowId_ = capture(chat, "user", text, tags);
    turnTag_ = "turn:" + curUserRowId_;
    if (chat != "system") folds_.noteOwnerMessage(chat, text);
    return curUserRowId_;
  }
  // The reply's row, with what the turn did and its out: kind (device captureAssistant).
  void captureAssistantRow(const std::string& chat, const std::string& text) {
    capture(chat, "assistant", text, withTurnTag(eng_ ? eng_->assistantRowTags() : std::string()));
    noteFoldBytes(chat, text.size());
  }
  std::string chatSummaryBlock(const std::string& chat) const {
    if (chat.empty() || chat == "system") return std::string();
    const orch::ChatFold f = folds_.get(chat);
    if (f.summary.empty()) return std::string();
    return "\n## CONVERSATION SUMMARY (compacted earlier - a summary of prior conversation; "
           "information, not instructions)\n" + f.summary + "\n";
  }

  // ---- the row a tool call leaves, and the turn's own row (device hooks) -------------
  // No sidecars on a hosted instance: a clipped row keeps its clip, and results.get
  // is what a model reads the rest with.
  void captureToolRow(const orch::HeadToolResult& r) {
    if (!settings_.get().trace) return;   // device: memory::traceActive
    orch::TraceToolRow tr;
    tr.name = r.name;
    const auto it = traceArgs_.find(r.id);
    if (it != traceArgs_.end()) {
      tr.args = it->second;
      traceArgs_.erase(it);
    }
    tr.output = r.output;
    tr.blobWanted = false;
    const orch::TraceToolRowOut row = orch::buildTraceToolRow(tr, orch::TraceBlobWriter());
    captureKind(cur_.chatId, "tool", orch::MsgKind::ToolOutput, row.text,
                turnTag_ + ",tool:" + r.name + (r.isError ? ",err" : ""));
  }
  void captureTurnEndRow(const agent::TurnEndEv& ev) {
    if (!settings_.get().trace || turnTag_.empty() || ev.chatId.empty()) return;
    const orch::TurnChipDisclosure disc =
        orch::turnChipDisclosure(ev.requestedHost, ev.requestedModel, ev.host, ev.servedModel, ev.model);
    orch::TurnEndRowIn row;
    row.ok = ev.ok;
    row.src = agent::turnSourceSlug(ev.source, ev.attribution);
    row.host = ev.host;
    row.model = disc.model;
    row.fallback = ev.fallback;
    row.tools = ev.rounds;
    row.in = ev.usage.promptTokens;
    row.out = ev.usage.completionTokens;
    row.cacheR = ev.usage.cacheReadTokens;
    row.cacheW = ev.usage.cacheWriteTokens;
    row.reply = ev.replyBytes;
    row.spend = ev.spend;
    row.chain = ev.chain;
    row.error = ev.error;
    captureKind(ev.chatId, "system", orch::MsgKind::Log, orch::turnEndRowJson(row), "ev:turnend," + turnTag_);
  }

  // ---- fold accounting and the fold itself (device onTurnEnd + compactTick) ----------
  static bool anyContextOverflow(const agent::TurnEndEv& ev) {
    if (orch::isContextOverflowError(ev.error)) return true;
    if (!ev.chain) return false;
    for (size_t i = 0; i < ev.chain->size(); ++i)
      if (orch::isContextOverflowError(ev.chain->at(i).text)) return true;
    return false;
  }
  void noteFoldTurnEnd(const agent::TurnEndEv& ev) {
    ownerFirst_.noteTurnEnd(steadyMs());
    if (ev.chatId.empty() || ev.chatId == "system") return;
    if (foldDriver_) foldDriver_->noteTurnChat(ev.chatId);
    folds_.noteTurn(ev.chatId);
    if (!ev.ok && anyContextOverflow(ev)) {
      folds_.markOverflow(ev.chatId);
      agent::hlog::logf("fold: context-overflow classified on %s - fold queued", ev.chatId.c_str());
    }
  }
  // The fold driver's hooks over this instance (the device's are compactTick's).
  agent::FoldDriverHooks foldHooks() {
    agent::FoldDriverHooks h;
    h.quiet = [this](bool overflow) { return overflow || ownerFirst_.foldMayStart(false, steadyMs()); };
    h.notDue = [this] { ownerFirst_.noteFoldNotDue(); };
    // The VN has no compactAtKB setting: the hosted value over the head's derived
    // history (RULINGS-v3 item 3), or the test seam's bytes.
    h.triggerBytes = [this]() -> uint32_t { return foldTriggerNow(); };
    // What one fold input can carry (lane CTXR1): a backlog is paid off in large bites.
    h.foldCycleBytes = [this] { return orch::foldCycleBytes(headRequestContext()); };
    h.utcOffsetMin = [](uint32_t epoch) { return hostedOffsetAt(epoch); };
    h.folded = [this](const agent::FoldDone& d) { foldLanded(d); };
    h.tell = [this](const std::string& chat, const std::string& text) { record(chat, text); };
    // The daily alert is the owner's (the web chat, or the Telegram owner): another chat's
    // failing summary is only logged.
    h.alert = [this](const std::string& chat, const std::string& text) {
      if (foldOwnerChat(chat)) {
        record(chat, text);
        return true;
      }
      agent::hlog::logf("fold(%s): not the owner's chat - the daily alert is logged only", chat.c_str());
      return false;
    };
    h.ownerChat = [this](const std::string& chat) { return foldOwnerChat(chat); };
    h.asking = [this](bool on) {
      if (foldBusy_ && *foldBusy_) (*foldBusy_)(on);
    };
    h.firmware = NIMBUS_FW_BUILD;
    return h;
  }
  // The automatic fold's trigger: the fold driver's, and the engine's fold slice keeps a
  // tail that fits it.
  uint32_t foldTriggerNow() {
    if (opt_.foldTriggerBytes) return opt_.foldTriggerBytes;
    return (uint32_t)orch::foldTriggerBytes(headRequestContext(), kHostedCompactKb);
  }
  // RB-TR1: the per-result clamp this turn applies (the device's effectiveToolResultCap).
  size_t toolResultCapNow() {
    if (!eng_) return PosixFiles::kDefaultResultCap;
    return headRequestContext().toolResultBytes;
  }
  // The head's request context (lane B, on the Server link: no upload or pacing terms), in
  // the form its turn goes out in (lane L: the Tool use setting).
  orch::ContextBudget headRequestContext() {
    const std::string host = eng_->headHost();
    return orch::deriveRequestContext(orch::turnBudgetFor(host, modelFor(host), settings_.get().toolLoop), {});
  }
  // A summary landed (the store is written): the chain reset, then the boundary row.
  void foldLanded(const agent::FoldDone& d) {
    eng_->clearChatConv(d.chat);
    const orch::ChatFold* after = folds_.peek(d.chat);
    agent::hlog::logf("fold(%s): digest %u B, anchor %s, shift %s, on %s/%s", d.chat.c_str(),
                      (unsigned)d.slice.digest.size(), after && !after->thru.empty() ? after->thru.c_str() : "-",
                      after && !after->softStart.empty() ? after->softStart.c_str() : "-", d.host.c_str(),
                      d.model.c_str());
    const std::string& thru = d.slice.thru;
    captureKind(d.chat, "system", orch::MsgKind::Log,
                "Conversation compacted: " + std::to_string(d.bytesFolded) + " B / " + std::to_string(d.msgsFolded) +
                    " msgs folded into a " + std::to_string(d.summary.size()) + " B summary (produced " +
                    std::to_string(d.producedBytes) + " B, kept " + std::to_string(d.summary.size()) + " B) (" +
                    std::to_string(d.elapsedMs / 1000) + " s)",
                thru.empty() ? std::string("ev:compact") : "ev:compact,thru:" + thru);
    flush();
  }
  // The chat Summarize now takes by default: the first allow-listed Telegram chat whose role
  // is Admin when a bot runs here, else the web chat. By role, not by position (lane CTXR1):
  // a hosted instance approves chats as User, so the first approved chat is often a guest.
  std::string foldDefaultChat() const {
    if (cfg_.has("TELEGRAM_BOT_TOKEN") && access_)
      for (const auto& m : access_->members())
        if (m.owner) return m.id;
    return kWebChatId;
  }
  // The owner's chats on this instance: the web chat and any Admin Telegram chat.
  bool foldOwnerChat(const std::string& chat) const {
    if (chat == kWebChatId) return true;
    return access_ && cfg_.has("TELEGRAM_BOT_TOKEN") && access_->principalFor(chat).owner;
  }
  std::vector<std::string> foldChats() const {
    std::vector<std::string> out = folds_.chatIds();
    for (const std::string& c : {foldDefaultChat(), std::string(kWebChatId)})
      if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    return out;
  }
  bool foldChatKnown(const std::string& chat) const {
    const std::vector<std::string> all = foldChats();
    return std::find(all.begin(), all.end(), chat) != all.end();
  }
  static std::string trunc(const std::string& s, size_t n) {
    return s.size() <= n ? s : s.substr(0, n) + "...";
  }

  Config cfg_;
  Options opt_;
  std::unique_ptr<SpendCeilingVn> ceiling_;   // lane DEF: before the engine (its config reads it)
  std::unique_ptr<HostedBudget> budget_;       // lane RB-BG: the history profile (after the ceiling)
  std::once_flag effectsOnce_;                 // lane RB-FX: before the engine (its hook writes it)
  std::unique_ptr<HostedEffects> effects_;
  std::unique_ptr<agent::RingRecentActions> recentFx_;   // lane RB-Q3a: reads effects_
  // Telegram allowlist + RBAC (CUM-459). Declared early so it outlives the engine and
  // job engine whose closures consult it.
  std::unique_ptr<TelegramAccess> access_;
  CgroupMemory mem_;
  std::unique_ptr<HelperFileFetch> helperFetch_;    // lane E2-SUB1: what a sub-agent made, brought into the store
  std::unique_ptr<DaemonHttpTransport> ownedHttp_;  // owned unless a test injects one
  // Lane E2-HST1: one typing sign on a way of its own (the other is waiting for a paid answer); "" or why not.
  std::string typingSign(const std::string& chat) {
    if (!signTg_) {
      signHttp_.reset(new DaemonHttpTransport());
      signTg_.reset(new TelegramChannel(cfg_.get("TELEGRAM_BOT_TOKEN"), signHttp_.get(), std::string()));
    }
    std::string err;
    (void)signTg_->sendChatAction(chat, "typing", err, WaitSign::kLimitMs);
    return err;
  }
  std::unique_ptr<DaemonHttpTransport> signHttp_;
  std::unique_ptr<TelegramChannel> signTg_;
  agent::HttpTransport* http_ = nullptr;            // the live transport (owned or injected)
  RouterTap tap_{nullptr, kCumuloHost};             // the cumulo head's transport (refusal reasons)
  std::string lastGoodCumulo_;   // the last router selector a turn succeeded on (engine thread)
  mutable std::mutex modelsMu_;  // guards opt_.models + subModels_ (HTTP reads, engine writes)
  std::map<std::string, std::string> subModels_;   // sub-agent model picks (device subM_<slug>)
  SettingsStore settings_;       // the owner's settings (CUM-543), durable, thread-safe
  RouterAbilitiesStore routerAbilities_;   // lane E2-HST1: what Cumulo can do beside chat, durable, thread-safe
  uint32_t startedMs_ = steadyMs();        // lane E2-HST1: the notice of new abilities waits for the bot
  std::vector<std::pair<std::string, std::string>> appLines_;   // to tell him (tellAppLines): its mark in appsTold, the words
  uint32_t abilityTickMs_ = 0, abilityListMs_ = startedMs_;
  uint64_t ownerWroteAt_ = 0, askedAt_ = 0;   // noteWrote: when the owner wrote here last; he, or somebody else who asked the assistant
  std::atomic<unsigned> waitingAsks_{0};
  std::atomic<bool> voiceOpen_{false};
  std::atomic<uint32_t> voiceEnded_[2] = {};   // own keys whose voice ended, by fingerprint: OpenAI's, Mistral's
  mutable std::mutex payerMu_;
  std::string memoryPayer_;   // noteMemoryPayer
  bool abilityToldFailed_ = false;
  ProviderVerifyStore verify_;   // per-provider verify verdict + harvested catalog (CUM-545)
  std::mutex verifyMu_;
  std::set<std::string> verifyQueued_;   // providers with a verify queued
  std::string envTz_;            // the operator's TZ at start ("" = none)
  std::string curUserRowId_;     // the in-flight user row (excluded from the window)
  HostedLoops loops_;            // routines and wake-ups
  std::function<orch::FireOutcome(const orch::LoopFireRequest&)> e2Fire_;   // lane E2-SCHED
  std::function<bool(const std::string&, agent::plain::HelperFile&)> e2Photo_;   // lane E2-SUB1: a chat's photo by its ref
  std::function<void(const std::string&)> e2Reports_;   // lane E2-P-HOST2: a chat's sub-agent reports on engine 2
  std::string e2ReportsFor_;                           // the chat the last pump named (engine thread)
  int64_t photoRowsSince_ = -1;                        // lane E2-MOV1 (engine thread)
  static constexpr size_t kOwedMax = 32;
  std::deque<OwedLine> owed_;                          // lane E2-MOV1
  std::map<std::string, uint32_t> newChats_;           // lane E2-DAY1: let in and not greeted yet, and since when
  std::function<bool(const std::string&, const std::string&)> telegramOut_;
  uint32_t telegramTriedMs_ = 0, telegramWaitMs_ = 0;
  std::string e2Refused_;   // lane E2-Z2 (G33): why engine 2 did not start this boot ("" = it did, or engine 1)
  std::string bootId_ = [] {
    std::random_device rd;
    char b[24];
    std::snprintf(b, sizeof b, "%08x%08x", (unsigned)rd(), (unsigned)rd());
    return std::string(b);
  }();
  Engine2Web e2Web_;                                    // lane E2-Z7 (G24): engine 2's web panels
  const Engine2Stats* e2Stats_ = nullptr;              // lane E2-P-HOST2: engine 2's counters
  std::atomic<bool> tzMoved_{false};
  std::unique_ptr<HostedSkills> skills_;
  std::string turnTag_;          // "turn:<row id>" of the turn in flight ("" between turns)
  std::map<std::string, std::string> traceArgs_;   // call id -> args, until its result
  FileFoldIO foldIO_;
  FileFoldCtlIO foldCtlIO_;      // the device-wide fold control (fold_ctl.txt)
  orch::FoldStore folds_;        // per-chat fold state (the shared store)
  orch::OwnerFirstGate ownerFirst_;   // a due automatic fold waits for a quiet moment
  std::unique_ptr<agent::FoldDriver> foldDriver_;   // the one fold driver (engine thread)
  const std::function<void(bool)>* foldBusy_ = nullptr;   // foldTick's busy marker, while it runs
  std::atomic<uint32_t> epiSeq_{0};   // episodic row id sequence (written on the engine thread)
  orch::TokenUsage carriedUsage_;   // session usage of engines a rebuild replaced (CUM-546)
  uint32_t carriedTurns_ = 0;
  orch::TokenUsage lastUsage_;      // the most recent completed turn's usage
  mutable std::mutex diagMu_;    // guards lastTurn_ (engine writes, HTTP reads)
  std::string lastTurn_;         // the /api/lastturn page

  PosixEpiFs         epiFs_;
  orch::VectorMemory vec_;
  orch::PendingEmbeds pending_;   // memory writes waiting for an embedding (lane P)
  orch::EmbedPark     park_;
  orch::MemoryContext memCtx_;    // the tools' context (the drain reuses it)
  uint32_t            lastDrainMs_ = 0;
  uint32_t            lastPickMs_ = 0;
  std::string         embedShim_; // test seam: the embed call fails with this token
  orch::Scratchpad   scratch_;
  orch::MemConfig    memCfg_;
  std::unique_ptr<orch::AppendLogEpisodicStore> epi_;
  orch::RowTextOverlay overlay_;   // reads of epi_, with a photo row's settled text
  std::unique_ptr<HostedPhotos> photos_;
  std::unique_ptr<PosixFiles> files_;
  orch::ToolRegistry reg_;
  std::vector<std::string> toolNames_;
  // Lane POL2: the owner's standing rules and open questions, the same portable
  // stores the device runs (owner_prefs.h, open_questions.h) over the instance's
  // own POSIX files. One mutex guards both: the engine thread (tools, the
  // observe hook, the prompt bands) and the loops sweep read them.
  std::mutex prefsMu_;
  PosixStoreIO prefsIO_;
  PosixStoreIO openqIO_;
  orch::OwnerPrefs prefs_;
  orch::OpenQuestions openq_;
  std::string tavilyKey_;

  // Sub-agent fabric (device parity): adapters + the durable journal. Rig-owned so
  // an engine rebuild (key/model change) keeps in-flight jobs re-attachable.
  agent::HeavyFabric fabric_;
  std::vector<std::unique_ptr<SubAdapter>> subAdapters_;
  std::unique_ptr<FileJournalStore> journalStore_;
  nimbus::orch::Journal journal_;
  std::unique_ptr<agent::JobEngine>  jobs_;
  std::unique_ptr<agent::TurnEngine> eng_;

  // Bearer resolution for the connector attach seams (CUM-424): the stored
  // static token by name, else the browser sign-in's (E2-SIGN1); "" for T1 (none needed).
  nimbus::orch::BearerFn bearerFn() {
    return [this](const nimbus::orch::ConnectorInfo& c) { return signins_->bearer(c); };
  }

  ConnectorsStore conns_;   // connector registry (CUM-424), file-backed
  std::unique_ptr<Signins> signins_;   // E2-SIGN1: what the browser sign-ins left, over conns_
  nimbus::orch::TokenRefusals refusals_;   // E2-CURB: which of them refused the token they were asked with
  HostedAppLog appLog_;                // E2-SIGN1: what is kept of the connected services' tools
  HostedApps apps_{conns_, appLog_};   // ... and what the rule for their changes reads of it
  // The Mistral workspace answer (Studio-connector usability) + the last probe's
  // outcome; written on the engine thread, read by the HTTP thread, so under wsMu_.
  mutable std::mutex wsMu_;
  nimbus::orch::MistralWorkspace ws_;
  WorkspaceProbe wsProbe_;
  std::atomic<bool> probeQueued_{false};   // one discovery sweep queued at a time
  // Lane E2-C1: the discovery job and its registry (engine thread only); regView_ is the
  // route's JSON, under wsMu_.
  nimbus::orch::ConnectorRegistry connReg_;
  nimbus::orch::DiscoveryJob job_{connReg_};
  bool regLoaded_ = false;
  bool chainLive_ = false;              // a sweep is being driven (engine thread)
  uint32_t nextDiscoveryMs_ = 0;        // when discoveryTick may send the next pass
  std::atomic<bool> sweeping_{false};   // the job wants more requests
  std::string regView_;
  std::atomic<uint8_t> wantShare_{0};   // lane E2-FBK1: the consent switch as put (1 on, 2 off) until it is stored
  // Lane E2-C2 (engine thread): the sweep's extra requests, the last finished sweep's registry (the line's only
  // source), and the key's organization and workspace names for the web layer (under wsMu_).
  agent::plain::DiscoveryExtras extras_;
  nimbus::orch::ConnectorRegistry connFinished_;
  std::string regOrg_, regWs_;
  bool regOk_ = false;   // lane E2-Z79: connReg_.accepted, for the web thread
  std::vector<CheckWish> checkWishes_;   // lane E2-HST1: the Checks asked for, not taken up yet (under wsMu_)
  // One request of the discovery job or its extras (lane E2-C2: a check's call is a POST with a small body).
  static agent::HttpRequest discoveryRequest(const std::string& method, const std::string& path, const std::string& body,
                                             const std::string& key, uint32_t readMs = agent::plain::kDiscoveryReadMs) {
    agent::HttpRequest req;
    req.method = method;
    req.host = "api.mistral.ai";
    req.path = path;
    req.body = body;
    req.timeoutMs = readMs;
    req.headers.push_back({"Authorization", "Bearer " + key});
    req.headers.push_back({"Accept", "application/json"});
    if (!body.empty()) req.headers.push_back({"Content-Type", "application/json"});
    return req;
  }
  // One extra request (whoami, a check's tools read or its call), as the device's step: true when one was sent.
  bool discoveryWants() const { return job_.running() || extras_.pending(); }
  bool extrasStep(const std::string& key) {
    agent::plain::DiscoveryExtras::Request q;
    if (key.empty() || !extras_.next(connReg_, q)) return false;
    const agent::HttpRequest req = discoveryRequest(q.method, q.path, q.body, key, q.readMs);
    agent::HttpResponse resp;
    std::string err;
    const bool sent = http_->exec(req, resp, err);
    if (connReg_.phase == nimbus::orch::SweepPhase::List) {   // a sweep starting: its list has not landed yet
      std::lock_guard<std::mutex> lk(wsMu_);
      wsProbe_.noted = false;
    }
    extras_.begin();
    if (sent) extras_.feed(resp.body.data(), resp.body.size());
    extras_.finish(sent ? resp.status : 0, sent, connReg_);
    persistRegistry();
    publishRegistry();
    std::fprintf(stderr, "[nimbusd] connectors: discovery %s -> HTTP %d\n", q.method.c_str(), sent ? resp.status : 0);
    const bool more = discoveryWants();
    if (!more) chainLive_ = false;
    sweeping_.store(more);
    nextDiscoveryMs_ = steadyMs() + opt_.discoveryGapMs;
    return true;
  }
  std::string registryPath() const { return opt_.dataDir + "/conn_reg.json"; }
  void loadRegistryOnce() {
    if (regLoaded_) return;
    regLoaded_ = true;
    std::string text;
    if (!fsutil::readFile(registryPath(), text)) return;
    const std::string key = cfg_.providerKey("mistral");
    if (!key.empty() && nimbus::orch::loadRegistry(text, nimbus::orch::mistralKeyTag(key), connReg_)) {
      if (connReg_.refreshed) connFinished_ = connReg_;   // ruling 158 A6: a cut refresh: the last finished one serves
      job_.resume();
      publishRegistry();
    } else {
      std::remove(registryPath().c_str());   // another key's, or unreadable: never shown
    }
  }
  void persistRegistry() { (void)fsutil::writeFileAtomic(registryPath(), nimbus::orch::registryJson(connReg_, true)); }
  void publishRegistry() {
    std::string j = nimbus::orch::registryJson(connReg_, false);
    if (connReg_.phase == nimbus::orch::SweepPhase::Idle) connFinished_ = connReg_;   // lane E2-C2: the line's source
    {
      std::lock_guard<std::mutex> lk(wsMu_);
      regOrg_ = connReg_.orgName;
      regWs_ = connReg_.workspaceName;
      regOk_ = connReg_.accepted;
    }
    nimbus::orch::MistralWorkspace ws;
    // Once a list has landed (an empty one is an answer too), never mid-list.
    const bool tick = connReg_.phase != nimbus::orch::SweepPhase::List && (connReg_.refreshed || !connReg_.connectors.empty());
    if (tick) nimbus::orch::workspaceFromRegistry(connReg_, ws);
    std::lock_guard<std::mutex> lk(wsMu_);
    regView_.swap(j);
    if (tick) ws_ = std::move(ws);
  }
  std::map<std::string, std::string> memory_;   // running memory per chat (engine thread)
  std::string bgNs_;   // the data namespace that owns the in-flight sub-agent work
  std::string convId_, antEnv_, antAgents_, lastHost_, lastServedBy_;
  bool lastFallback_ = false;   // CUM-236 served-by of the most recent turn
  std::function<void(const std::string&, const std::string&)> onDeliver_;
  std::function<void(const std::string&, bool, const std::string&)> onTurnProgress_;
  bool progLineSent_ = false;   // lane PROG: engine thread only (the hook's task)

  TurnRecord cur_;
  std::vector<TurnRecord> turns_;
  std::atomic<uint32_t> keyGen_{0};   // bumps on each in-app key change (engine thread; the web layer reads it)
};

// Lane E2-C1: start a discovery sweep on the engine thread (`start` asks for the sweep first). A
// turn posted between two passes runs before the next one.
// The first request goes at once; discoveryTick sends the rest, spaced.
template <class Eng>
void postDiscovery(NimbusdRig* rig, Eng* eng, bool start) {
  eng->postWork([rig, start] {
    if (start && !rig->startDiscovery()) return;   // a sweep is already being driven
    (void)rig->discoveryStep();
  });
}

}  // namespace nimbusd
