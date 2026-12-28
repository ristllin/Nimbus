// nimbusd - the hosted Nimbus daemon (Virtual Nimbus, Phase 0).
//
// Composes the real Nimbus orchestrator (the same TurnEngine + memory + tools +
// provider adapters the desk device runs) as a long-lived Linux process:
//   * durable POSIX stores under a data dir  -> memory survives restart
//   * an engine thread + request mailbox     -> single-context invariant held
//   * a Telegram channel                     -> the persona, same as the device
//   * a 127.0.0.1 control surface            -> the seam the relay sidecar forwards to
//
// Secrets arrive from the environment (a mounted Secret in the container) and an
// optional non-secret config file; nothing secret is ever logged (masked to 4
// chars). BYOK is the Phase 0 key mode: the operator supplies the provider keys.
//
// Usage:
//   nimbusd                 run the daemon (Telegram + control surface)
//   nimbusd --getme         validate TELEGRAM_BOT_TOKEN via getMe and exit
//   nimbusd --once "text"   run ONE turn against the composed engine, print the
//                           reply, and exit (a keyed smoke check)
//   nimbusd --help
//
// Env / config keys: NIMBUSD_DATA_DIR (/data), NIMBUSD_CONFIG (<data>/config.env),
//   NIMBUSD_CONTROL_ADDR (127.0.0.1), NIMBUSD_CONTROL_PORT (8787),
//   NIMBUSD_WEB_TOKEN, NIMBUSD_DEVICE_NAME, NIMBUSD_PRIORITY,
//   NIMBUSD_SUB_PRIORITY, NIMBUSD_ORCH_HOST, NIMBUSD_TOOL_LOOP (1),
//   TELEGRAM_BOT_TOKEN, OPENAI_API_KEY / ANTHROPIC_API_KEY / MISTRAL_API_KEY,
//   TAVILY_API_KEY, TZ, NIMBUSD_ENGINE (the image sets 2: every approved chat runs on engine 2; 1, and
//   no value at all, is the earlier engine; <data>/mem/engine.json, written by POST /api/engine, wins when it holds 1
//   or 2), NIMBUSD_E2_PROFILE (the owner's pinned engine-2 profile, "" = full), NIMBUSD_E2_BODY_CAP
//   (with NIMBUSD_TEST_CLOCK=1 only: a smaller request body cap in bytes, so a test reaches the overflow
//   ladder at a small cost), NIMBUSD_TEST_PROVIDER (the environment only, with NIMBUSD_TEST_CLOCK=1 only: every
//   request goes to this stand-in on 127.0.0.1).
//   NIMBUSD_TG_CHAT_ID is LEGACY: an optional one-time seed of
//   the Telegram allowlist, which the owner manages in the web app (CUM-459).
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>

#include "daemon_config.h"
#include "daemon_http.h"
#include "docs_pack_e2.h"   // lane E2-Z9: engine 2's docs pack on an engine-2 instance
#include "engine2_host.h"
#include "hosted_connectors.h"   // lane E2-C2
#include "engine2_route.h"   // lane E2-P-HOST2: what engine 2 takes, the commands, the reports
#include "engine_thread.h"
#include "http_control.h"
#include "nimbus/orch/place_words.h"
#include "old_chats.h"   // lane E2-MOV1: the owner's chats of an earlier release
#include "reply_buffer.h"
#include "rig.h"
#include "telegram.h"
#include "tg_inbound.h"

namespace {

std::atomic<bool>& g_stop = nimbusd::gDaemonStop;   // E2-HST1: a picture's wait reads it too
void onSignal(int) { g_stop.store(true); }

void logLine(const std::string& s) { std::fprintf(stderr, "[nimbusd] %s\n", s.c_str()); }

nimbusd::NimbusdRig::Options buildOptions(const nimbusd::Config& cfg) {
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = cfg.get("NIMBUSD_DATA_DIR", "/data");
  opt.devName = cfg.get("NIMBUSD_DEVICE_NAME", "Nimbus");
  opt.priority = cfg.get("NIMBUSD_PRIORITY", "mistral,openai,anthropic");
  // Device parity: the sub-agent ladder ("" -> same as NIMBUSD_PRIORITY) and an
  // explicit head pin ("" -> the first keyed provider in NIMBUSD_PRIORITY).
  opt.subPriority = cfg.get("NIMBUSD_SUB_PRIORITY");
  opt.orchHost = cfg.get("NIMBUSD_ORCH_HOST");
  // Device parity (store::orchToolLoop, default on): 0 runs single-shot head turns,
  // which is also the only head path a Mistral key without chat-completions access
  // can use (the tool loop runs on /v1/chat/completions, single-shot on
  // /v1/conversations, where Studio connectors attach to the head turn itself).
  opt.toolLoop = cfg.getInt("NIMBUSD_TOOL_LOOP", 1) != 0;
  opt.role = "admin";  // a hosted instance is single-owner by construction
  // Embeddings default to Mistral (cheapest). Each call resolves its route from the
  // CURRENT keys (a direct key, else the Cumulo router on the same upstream, CUM-540),
  // so a keyless instance still runs (recall simply returns nothing) and a key set
  // in the app later turns memory on without a restart. NIMBUSD_EMBEDDINGS=0 turns
  // embeddings off entirely. The web app's embedding settings, once saved, win
  // over these defaults (<data>/mem/embed.txt).
  opt.histV2 = cfg.getInt("NIMBUSD_HISTV2", 1) != 0;
  opt.foldFaultHost = cfg.get("NIMBUSD_FOLD_FAULT");   // a test seam: "" in production
  if (!opt.foldFaultHost.empty())
    logLine("NIMBUSD_FOLD_FAULT=" + opt.foldFaultHost + " - that host's fold answers empty (a test seam)");
  opt.embedHost = cfg.get("NIMBUSD_EMBED_HOST", "mistral");
  opt.embeddings = cfg.getInt("NIMBUSD_EMBEDDINGS", 1) != 0;
  opt.embedModel = cfg.get("NIMBUSD_EMBED_MODEL", "mistral-embed");
  opt.embedDims = cfg.getInt("NIMBUSD_EMBED_DIMS", 1024);
  opt.maxVectors = cfg.getInt("NIMBUSD_MAX_VECTORS", 5000);
  opt.engine = nimbusd::engineChoice(cfg, opt.dataDir).engine;   // lane E2-P-HOST2: mem/engine.json, else the env
  return opt;
}

// Validate TELEGRAM_BOT_TOKEN via getMe. Returns 0 on success.
int cmdGetMe(nimbusd::Config& cfg) {
  const std::string token = cfg.get("TELEGRAM_BOT_TOKEN");
  if (token.empty()) { logLine("no TELEGRAM_BOT_TOKEN set"); return 2; }
  nimbusd::DaemonHttpTransport http;
  nimbusd::TelegramChannel ch(token, &http, "/tmp/nimbusd-getme-offset");
  std::string user, err;
  if (!ch.getMe(user, err)) {
    logLine("getMe FAILED for token " + nimbusd::Config::mask(token) + ": " + err);
    return 1;
  }
  logLine("getMe OK: bot @" + user + " (token " + nimbusd::Config::mask(token) + ")");
  return 0;
}

// One reply out (on the engine thread, inside a turn), whichever engine wrote it. False: Telegram did not take it.
std::function<bool(const std::string&, const std::string&)> replyDelivery(
    nimbusd::ReplyBuffer& replies, nimbusd::EngineThread& eng, std::atomic<nimbusd::TelegramChannel*>* sender) {
  return [&replies, &eng, sender](const std::string& chat, const std::string& text) {
    // Tag the channel (so web matches only its own) AND the web turn this reply
    // answers (currentWebTurn, 0 for Telegram/non-web) so the web chat surface
    // pairs each turn to its own reply by id, not ring position (CUM-293).
    replies.push("assistant", text, chat, eng.currentWebTurn());
    // The web chat has no Telegram side: only a real chat id goes to the bot.
    nimbusd::TelegramChannel* s = sender->load(std::memory_order_acquire);
    std::string e;
    return chat == nimbusd::kWebChatId || (s && s->sendMessage(chat, text, e));
  };
}

// A running turn's round signals to its Telegram chat (engine 1 and, lane E2-P-HOST1, engine 2).
std::function<void(const std::string&, bool, const std::string&)> turnProgressTo(
    std::atomic<nimbusd::TelegramChannel*>* sender) {
  return [sender](const std::string& chat, bool keepAlive, const std::string& line) {
    nimbusd::TelegramChannel* s = sender->load(std::memory_order_acquire);
    if (!s || chat == nimbusd::kWebChatId) return;
    std::string e;
    // The signals ride the daemon log too, so a hosted run (the persona rig)
    // can assert what the chat surface actually showed its owner.
    if (keepAlive) {
      s->sendChatAction(chat, "typing", e);
      agent::hlog::logf("turnprog: keep-alive (typing) to %s", chat.c_str());
    }
    if (!line.empty()) {
      s->sendMessage(chat, line, e);
      agent::hlog::logf("turnprog: line to %s: %s", chat.c_str(), line.c_str());
    }
  };
}

// A line of the instance's own to a Telegram chat (rig.h tellTelegram): false when it did not go out, and it comes again
// later. The page has its own copy.
std::function<bool(const std::string&, const std::string&)> noticeDelivery(std::atomic<nimbusd::TelegramChannel*>* sender) {
  return [sender](const std::string& chat, const std::string& text) {
    nimbusd::TelegramChannel* s = sender->load(std::memory_order_acquire);
    std::string e;
    return s && s->sendNotice(chat, text, e);
  };
}

// Wire the engine's reply delivery: record every reply in the ring that backs
// the web chat page, and forward it to Telegram when a bot sender is configured.
// `sender` is a pointer-to-pointer so the daemon can fill it in afterwards,
// without re-installing the hook.
void installReplyDelivery(nimbusd::NimbusdRig& rig, nimbusd::ReplyBuffer& replies,
                          nimbusd::EngineThread& eng,
                          std::atomic<nimbusd::TelegramChannel*>* sender) {
  // Runs on the engine thread. `sender` is filled in before that thread starts.
  // Lane PROG: the running turn's round-boundary signals (engine thread, the
  // same transport the delivery hook uses): a typing keep-alive between every
  // provider request and the turn's ONE plain progress line, so a long turn
  // never looks frozen on the chat it is answering.
  rig.setTurnProgress(turnProgressTo(sender));
  rig.setDeliver(replyDelivery(replies, eng, sender));
  rig.setTelegramOut(noticeDelivery(sender));
}

// The startup switch NIMBUSD_ENGINE=2 (lane E2-HOST): the owner's chats (the web chat and every
// Telegram chat whose person is the owner) run on engine 2 through the device's ChatBinding, photo turns included
// (lanes E2-P-PHOTO, E2-P-HOST1); lane E2-P-HOST2: members, the slash commands and sub-agent reports too
// (engine2_route.h); the engine comes from <data>/mem/engine.json, else NIMBUSD_ENGINE.
// "" when engine 2 is off or started, else the
// one plain line why it did not (engine 1 then runs that boot, lane E2-Z2 G33).
// Lane E2-FIX9: a smaller request body cap for test rigs only, behind the test clock's own gate (the flag, a web token
// and a loopback bind), so a test reaches the overflow ladder at a small cost; 0 (none) otherwise.
uint32_t testBodyCap(const nimbusd::Config& cfg) {
  if (!nimbusd::vclock::testClockEnabled() || cfg.get("NIMBUSD_WEB_TOKEN").empty() ||
      cfg.get("NIMBUSD_CONTROL_ADDR", "127.0.0.1") != "127.0.0.1")
    return 0;
  const unsigned long long cap = std::strtoull(cfg.get("NIMBUSD_E2_BODY_CAP").c_str(), nullptr, 10);
  return cap <= 0xFFFFFFFFull ? (uint32_t)cap : 0;
}

// Lane E2-Z64: the device binding's photo caps for a test rig (NIMBUSD_TEST_DEVICE_CAPS=1), behind the test clock's
// own gate (the flag, a web token and a loopback bind); read once at startup, and said either way.
bool testDeviceCaps(const nimbusd::Config& cfg) {
  std::string line;
  const bool on = nimbusd::deviceCapsGate(cfg.get("NIMBUSD_TEST_DEVICE_CAPS"), nimbusd::vclock::testClockEnabled(),
                                          cfg.get("NIMBUSD_WEB_TOKEN"), cfg.get("NIMBUSD_CONTROL_ADDR", "127.0.0.1"), line);
  if (!line.empty()) std::fprintf(stderr, "[nimbusd] %s\n", line.c_str());
  return on;
}

// Lane E2-MOV1: the stand-in for every service of a test instance (daemon_http.h testProviderGate), said either way.
void useTestProvider(const nimbusd::Config& cfg) {
  const char* base = std::getenv("NIMBUSD_TEST_PROVIDER");
  std::string line;
  if (nimbusd::testProviderGate(base ? base : "", nimbusd::vclock::testClockEnabled(), cfg.get("NIMBUSD_WEB_TOKEN"),
                                cfg.get("NIMBUSD_CONTROL_ADDR", "127.0.0.1"), line))
    nimbusd::testProviderBase() = base;
  if (!line.empty()) logLine(line);
}

// Lane E2-MOV1: engine 2 runs, so the earlier engine's working notes go once into project export-pre-v2.
void exportEarlierNotes(nimbusd::NimbusdRig& rig, const std::string& dataDir) {
  std::vector<nimbus::orch::OpenQEntry> open;
  (void)rig.openQContext().withOpenQ([&open](nimbus::orch::OpenQuestions& q) { open = q.entries(); });
  nimbusd::exportEarlierNotes(dataDir, rig.files(), rig.scratchpad(), open);
}

// Lane E2-Z9: the hosted halves of lane E2-Z6's binding deps: the owner's directive, open questions and engine-2
// settings from the instance's stores, the truth check's probe key (the probe wire is the Anthropic Messages host
// only), the Members page's principal, the router ladder's default and pick, and the members' held notes.
void bindEngine2Z9(nimbusd::NimbusdRig& rig, nimbusd::Engine2Options& o) {
  o.directive = [&rig] { return rig.settings().directive; };
  o.connectorsToAdd = [&rig] { return rig.connectorsToAdd(); };   // E2-Z32
  o.openQuestions = [&rig] { return rig.openQBlock(); };
  o.observeOpenQ = [&rig](const std::string& ownerText, const std::string& reply) {
    const std::string line = rig.observeOwnerOpenQ(ownerText, reply);
    if (!line.empty()) std::fprintf(stderr, "[nimbusd] engine2: open questions: %s\n", line.c_str());
  };
  o.openQ = rig.openQContext();
  o.e2Settings = [&rig] { return rig.settings().e2; };
  o.truthKey = [&rig](const std::string& provider) {   // the probe wire is Anthropic Messages only (truth::probeWire)
    return provider == "anthropic" ? rig.engineKey("anthropic") : std::string();
  };
  o.principalFor = [&rig](const std::string& chat) { return rig.telegramAccess().principalFor(chat); };
  o.routerDefault = nimbusd::kCumuloModel;
  o.routerPickMoved = [&rig](const std::string& used) { rig.setRouterPick(used); };
  o.heldMembers = [&rig] {
    std::vector<agent::plain::HeldMember> out;
    for (const auto& m : rig.telegramAccess().members())
      if (!m.owner) out.push_back({m.id, m.name});
    return out;
  };
}

// Lane E2-P-HOST1: the earlier engine's owner conversation (the web chat and every owner Telegram chat,
// never a member's) for the import, its fold record, web search and the device name.
void bindEngine2Parts(nimbusd::NimbusdRig& rig, nimbusd::Engine2Options& o) {
  nimbusd::bindOldOwnerChats(rig, o);   // E2-MOV1: each chat's own /clear, and the summary for its own chat only
  o.webSearch = rig.webSearchDeps();
  o.webSearchOpen = [&rig] { return rig.webSearchOpen(); };
  o.deviceName = rig.settings().devName;
  // Lane E2-P-HOST2: members on their own conversation and role, engine 1's rows of their chat for the import,
  // the rows of each engine-2 turn in engine 1's day stream (the way back), scope memories, the sub-agents.
  o.roleOf = [&rig](const std::string& chat) { return rig.telegramAccess().roleOf(chat); };
  o.memberRows = [&rig](const std::string& chat, const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    nimbus::orch::MsgQuery own = q;
    own.sessionId.clear();
    own.sessionAllow = {chat};
    return rig.episodic().query(own, &info);
  };
  o.captureRow = [&rig](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
    return rig.captureEngine2Row(chat, role, text, tags);
  };
  o.captureTurnEnd = [&rig](const std::string& chat, const std::string& json, const std::string& tags) {   // E2-Z18 G57
    rig.captureEngine2Log(chat, json, tags);
  };
  nimbusd::bindEngine2Memory(rig, o);   // G38: memory.edit and scope memories on the rig
  o.jobs = &rig.jobs();
  // Lane E2-REP3: the instance's connectors on a direct head, send's chats, the docs group, device_status, and
  // each answered request of a turn as pending spend of the monthly ceiling.
  o.connectors = [&rig] { return rig.connectorsView(); };
  o.bearer = [&rig](const nimbus::orch::ConnectorInfo& c) { return rig.connectors().bearerForName(c.name); };
  o.send.allowed = [&rig](const std::string& chat) {
    return rig.telegramAccess().roleOf(chat) != nimbus::orch::Role::Unknown;
  };
  o.send.ownerChat = [&rig] {
    for (const auto& m : rig.telegramAccess().members())
      if (m.owner) return m.id;
    return std::string();
  };
  o.tellTelegram = [&rig](const std::string& line) { rig.tellTelegram(line, /*row=*/false); };
  o.e1Tools = &rig.registry();
  o.status = [&rig](const std::string& provider, const std::string& model) {
    return nimbusd::engine2StatusJson(rig, provider, model);
  };
  o.pendingSpend = [&rig](const nimbus::orch::TurnSpend& s) {
    rig.spendCeiling().addPending(rig.spendCeiling().price(s));
  };
  // Lane E2-Z2 (G01): fail-over and the stand-in over the instance's priority, then the router keys (engine 1's
  // routerFallbackHost: Cumulo, then Z.ai), each on its head model.
  o.priority = [&rig] {
    std::vector<std::string> out;
    const std::string pri = rig.settings().provPrio;
    for (size_t at = 0; at <= pri.size();) {
      size_t end = pri.find(',', at);
      if (end == std::string::npos) end = pri.size();
      std::string p = pri.substr(at, end - at);
      p.erase(0, p.find_first_not_of(' '));
      p.erase(p.find_last_not_of(' ') + 1);
      if (!p.empty()) out.push_back(p);
      at = end + 1;
    }
    for (const char* r : {nimbusd::kCumuloSlug, nimbusd::kZaiSlug})
      if (std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
    return out;
  };
  o.modelFor = [&rig](const std::string& h) { return h == nimbusd::kCumuloSlug ? rig.cumuloModel() : rig.modelFor(h); };
  // G104: a photo's copy on a direct head that takes file ids, and the copies deleted between turns.
  o.uploadPhotos = [&rig](nimbus::orch::TurnImages& set, int& status) {
    return agent::providers::uploadTurnPhotos(rig.photoUploadDeps(), set, &status);
  };
  o.deleteUploads = [&rig](uint32_t nowMs) { return agent::providers::uploadDeleteStep(rig.photoUploadDeps(), nowMs); };
  // G106: the Providers badge after an engine-2 head's refusal or answer, as engine 1's head turns record it.
  o.headRefused = [&rig](const std::string& slot, int status, bool, const std::string& body) {
    rig.notePlainRefusal(slot, status, body);
  };
  o.headWorked = [&rig](const std::string& slot) { rig.notePlainWorked(slot); };
  // Lane E2-C2: the connector line from the last finished sweep and the working cards, the two tools over the
  // instance's own client and registry (engine thread: the turn runs there), and the owner's switch.
  o.connectorFacts = [&rig] { return rig.connectorFacts(); };
  o.connectorShare = [&rig](const std::string& p) { return rig.connectorShare(p); };
  o.connectorToolDeps = [&rig] {
    nimbusd::HostedConnectorParts p;
    p.http = rig.httpTransport();
    p.key = [&rig] { return rig.engineKey("mistral"); };
    p.snapshot = [&rig](nimbus::orch::ConnectorRegistry& out) { return rig.connectorSnapshot(out); };
    p.update = [&rig](const std::function<void(nimbus::orch::ConnectorRegistry&)>& fn) { rig.connectorUpdate(fn); };
    p.requestSweep = [&rig] { (void)rig.startDiscovery(); };
    return nimbusd::hostedConnectorDeps(p);
  };
  bindEngine2Z9(rig, o);
}

std::string startEngine2(const nimbusd::Config& cfg, nimbusd::NimbusdRig& rig, nimbusd::EngineThread& eng,
                         std::function<bool(const std::string&, const std::string&)> deliver,
                         std::atomic<nimbusd::TelegramChannel*>* sender, std::unique_ptr<nimbusd::Engine2Host>& out) {
  if (rig.engineNumber() != 2) return std::string();   // lane E2-P-HOST2: mem/engine.json, else NIMBUSD_ENGINE
  if (!nimbusd::moveInRefusal().empty()) return nimbusd::moveInRefusal();   // lane E2-MOV1: its import would miss rows
  nimbusd::Engine2Options o;
  o.dataDir = cfg.get("NIMBUSD_DATA_DIR", "/data");
  nimbusd::keepAssistantModel(rig, o.dataDir);
  o.reportsWaitForQuiet = true;   // lane E2-Z38, E2-Z41: a routine's sub-agent report waits through quiet hours
  o.monthCeilingMicro = [&rig] { return rig.spendCeiling().limitMicro(); };   // lane E2-Z38: the turn's spend cap
  o.files = &rig.files();
  // Lane E2-R8b: the instance's head slot as engine 1 resolves it (a keyed provider, else the Cumulo router),
  // read on every turn so a change in the settings reaches the next turn; its model, sub-agent pick and key.
  o.head = [&rig] { return rig.hostBadge(); };
  o.model = [&rig] {
    const std::string h = rig.hostBadge();
    return h == nimbusd::kCumuloSlug ? rig.cumuloModel() : rig.modelFor(h);
  };
  o.summarizerModel = [&rig] { return rig.subModelFor(rig.hostBadge()); };
  // Lane E2-Z7 (G85): the summarizer ladder over the owner's sub-agent order, each on its sub-agent model.
  o.summarizerOrder = [&rig] {
    std::vector<std::string> out;
    const std::string pri = rig.subPriority();
    for (size_t at = 0; at <= pri.size();) {
      size_t end = pri.find(',', at);
      if (end == std::string::npos) end = pri.size();
      std::string p = pri.substr(at, end - at);
      p.erase(0, p.find_first_not_of(' '));
      p.erase(p.find_last_not_of(' ') + 1);
      if (!p.empty()) out.push_back(p);
      at = end + 1;
    }
    return out;
  };
  o.subModelFor = [&rig](const std::string& p) { return rig.subModelFor(p); };
  o.key = [&rig] { return rig.engineKey(rig.hostBadge()); };
  o.keyFor = [&rig](const std::string& slot) { return rig.engineKey(slot); };   // lane E2-REP3
  o.routerHost = nimbusd::kCumuloHost;
  o.zaiHost = rig.zaiHost();   // lane E2-Z2 (G105): NIMBUSD_ZAI_BASE as engine 1's verify reduces it
  o.utcOffsetMin = [](uint32_t t) {
    std::lock_guard<std::mutex> lk(nimbusd::hosted::tzMutex());
    return agent::utcOffsetAtUnix(t);
  };
  o.dayStartMin = [&rig] { return nimbus::orch::day::startOrDefault(rig.settings().dayStarts.c_str()); };
  // Lane E2-Z9 (G59): the zone name read on every turn, so a change on the page reaches the next one.
  const std::string envTz = cfg.get("TZ");
  o.timeZoneNow = [&rig, envTz] {
    const std::string tz = rig.settings().devTz;
    return tz.empty() ? envTz : tz;
  };
  o.timeZone = o.timeZoneNow();
  // Lane E2-Z9 (G58): NIMBUSD_E2_PROFILE (a test rig's) wins; else the owner's /budget profile (budget.json, the
  // history profile the instance installed), mapped by figure.
  const std::string envProfile = cfg.get("NIMBUSD_E2_PROFILE");
  o.profileNow = [envProfile] {
    return envProfile.empty() ? nimbusd::txProfileOf(nimbus::orch::installedHistoryProfile())
                              : nimbus::orch::tx::profileOf(envProfile);
  };
  o.profile = o.profileNow();
  o.bodyCapLimit = testBodyCap(cfg);
  o.deviceCaps = testDeviceCaps(cfg);
  o.photoDir = rig.photoDir();   // E2-P-PHOTO: an earlier photo's stored copy (hosted_photos.h)
  o.send.deliver = deliver;
  o.deliver = std::move(deliver);
  o.chatId = nimbusd::kWebChatId;
  o.prefsPath = rig.prefsPath();   // lane E2-Z2 (G02): the owner's standing rules
  o.skills = &rig.skills().store();   // lane E2-Z2 (G03): the skill tools
  o.loops = &rig.routines();   // lane E2-SCHED: the schedule tool and the routines' fires
  // Lane E2-CMP: engine 2's turns and its summarizer requests count toward the monthly ceiling, as engine 1's do.
  o.spend = [&rig](const nimbus::orch::TurnSpend& spend, const std::string& tag) {
    rig.spendCeiling().commit(spend, tag != "compact" && tag != "truth");   // a probe never ends the turn in flight
  };
  o.paused = [] { return nimbus::orch::spendFrozen(); };   // lane E2-FIX7: engine 2 fails closed at the ceiling
  bindEngine2Parts(rig, o);
  o.send.hasBot = [sender] { return sender->load(std::memory_order_acquire) != nullptr; };
  o.send.media = [sender](const std::string& chat, const std::string& kind, const std::string& name,
                          const std::string& bytes, const std::string& caption) {
    nimbusd::TelegramChannel* s = sender->load(std::memory_order_acquire);
    std::string e;
    const nimbus::net::TgSend sent = s ? s->sendMedia(chat, kind, name, bytes, caption, e) : nimbus::net::TgSend::NotSent;
    if (sent != nimbus::net::TgSend::Ok)
      agent::hlog::logf("engine2: send %s to %s failed: %s", kind.c_str(), chat.c_str(), s ? e.c_str() : "no bot");
    return sent;
  };
  o.turnProgress = turnProgressTo(sender);
  static nimbusd::Engine2Stats stats;   // lane E2-P-HOST2: /api/state's engine-2 counters
  o.stats = &stats;
  rig.setEngine2Stats(&stats);
  out.reset(new nimbusd::Engine2Host(o));
  const std::string why = out->start();
  if (!why.empty()) return why;
  exportEarlierNotes(rig, o.dataDir);
  nimbusd::useEngine2Docs();   // lane E2-Z9 (E2-Z3 leftover): engine 2 serves its own docs pack
  nimbusd::Engine2Host* host = out.get();
  rig.setEngine2Fire([host](const nimbus::orch::LoopFireRequest& r) { return host->fire(r); });
  eng.setEngine2(nimbusd::engine2Route(rig, *host, o.deliver));   // lane E2-P-HOST2: every approved chat, the commands
  logLine("engine 2: every approved chat runs on engine 2 (" + host->head().slot.provider + " " + host->head().slot.model +
          ", transcript " + o.dataDir + "/mem/tx/owner)");
  return std::string();
}

// Run one turn and print the reply (a keyed smoke check).
int cmdOnce(nimbusd::Config& cfg, const std::string& text) {
  nimbusd::NimbusdRig rig(cfg, buildOptions(cfg));
  rig.refreshMistralWorkspace();   // same startup probe the daemon runs
  auto t = rig.say("owner", text);
  std::printf("%s\n", t.reply.empty() ? "(no reply)" : t.reply.c_str());
  return t.reply.empty() ? 1 : 0;
}

// How long-term memory embeds at start (CUM-540): a direct key, the Cumulo router,
// or waiting for a key (each call re-resolves, so a key set later turns it on).
std::string embedStatus(const nimbusd::NimbusdRig::Options& opt, bool directKey, bool cumuloKey) {
  if (!opt.embeddings) return "off (NIMBUSD_EMBEDDINGS=0)";
  if (directKey) return "on (" + opt.embedHost + ", direct key)";
  if (cumuloKey) return "on (" + opt.embedHost + " through the Cumulo router)";
  return "waiting for a key (" + opt.embedHost + ")";
}

// Boot log: the data layout plus each provider's key presence (masked). The
// Cumulo router key (CUM-286, the flagship one-key path) is reported like any
// other provider so a keyed instance's boot log tells the honest story.
void logStartupConfig(const nimbusd::Config& cfg, const nimbusd::NimbusdRig::Options& opt) {
  logLine("starting nimbusd: data=" + opt.dataDir + " name=" + opt.devName +
          " priority=" + opt.priority +
          " subPriority=" + (opt.subPriority.empty() ? "(same)" : opt.subPriority) +
          " orchHost=" + (opt.orchHost.empty() ? "(first keyed)" : opt.orchHost) +
          " toolLoop=" + (opt.toolLoop ? "on" : "off"));
  for (const char* h : {"openai", "anthropic", "mistral"})
    logLine(std::string("provider ") + h + ": " +
            (cfg.providerKey(h).empty() ? "no key" : nimbusd::Config::mask(cfg.providerKey(h))));
  const std::string ck = cfg.get(nimbusd::kCumuloEnvKey);
  logLine(std::string("provider cumulo (router): ") +
          (ck.empty() ? "no key" : nimbusd::Config::mask(ck)));
  logLine("embeddings: " + embedStatus(opt, !cfg.providerKey(opt.embedHost).empty(), !ck.empty()));
}

// Background checks queued on the engine thread at start, before any turn:
//  * one connector discovery sweep (lane E2-C1): what the Mistral key reaches, and the
//    hand-entered Studio cards tick from it, without anyone pressing verify (a no-op
//    without a Mistral key);
//  * verify every keyed provider once (CUM-545): the badge and the model pickers
//    read the verdict and the harvested catalog (unmetered model-list reads).
void queueStartupChecks(nimbusd::NimbusdRig& rig, nimbusd::EngineThread& eng) {
  if (rig.claimProbe()) nimbusd::postDiscovery(&rig, &eng, /*start=*/true);   // lane E2-C1
  for (size_t i = 0; i < nimbus::orch::kProviderSlotCount; i++) {
    const std::string slug = nimbus::orch::kProviderSlots[i].slug;
    if (rig.keyedForEngine(slug) && rig.claimVerify(slug))
      eng.postWork([&rig, slug] { rig.verifyProvider(slug); });
  }
}

// Does engine 2 serve this start: its host is there and it was not refused.
bool served(const std::unique_ptr<nimbusd::Engine2Host>& host, const std::string& refused) { return host && refused.empty(); }

// What an update from Telegram becomes. The refusal rides the POLL transport, which the poll thread owns.
nimbusd::TgInboundIo telegramIo(nimbusd::EngineThread& eng, nimbusd::TelegramChannel& poll, bool engine2Serves) {
  nimbusd::TgInboundIo io;
  io.forwardsAsData = engine2Serves;   // E2-SML2 W1: the earlier engine's turns are as they were
  // E2-HST1: from here on it waits on the volume, so Telegram need not send it again; before anything else is said.
  const auto keep = [&eng, &poll](const std::string& chat, const std::string& text, const std::vector<nimbusd::PhotoIn>& photos) {
    const bool kept = eng.postMessage(chat, text, 0, nullptr, photos, nimbusd::TgUpdateId{poll.bot(), poll.serving()});
    poll.taken();
    return kept;
  };
  io.turn = [&eng, &poll, keep](const std::string& chat, const std::string& text) {
    // Lane PROG: a message that arrives while a turn runs is queued behind
    // it; the sender is told so at once instead of waiting in silence.
    const bool waits = eng.busy();
    const bool kept = keep(chat, text, {});
    if (!waits) return;
    std::string e;
    poll.sendMessage(chat, kept ? "Got it. The assistant answers this after what it's working on now."
                                : nimbusd::kNotKeptLine, e);
    agent::hlog::logf("turnprog: queued ack to %s%s", chat.c_str(), kept ? "" : " (not kept on the volume)");
  };
  io.photoTurn = [&eng, &poll, keep](const std::string& chat, const std::string& text, const std::vector<nimbusd::PhotoIn>& photos) {
    const bool waits = eng.busy();
    if (keep(chat, text, photos) || !waits) return;
    std::string e;
    poll.sendMessage(chat, nimbusd::kNotKeptLine, e);
  };
  io.fetchFile = [&poll](const std::string& id, std::string& bytes, std::string& e) {
    return poll.fetchFile(id, nimbus::orch::kImagePartBytes, bytes, e);
  };
  io.send = [&poll](const std::string& chat, const std::string& text) {
    std::string e;
    if (!poll.sendMessage(chat, text, e)) logLine("telegram: refusal to " + chat + " not sent: " + e);
  };
  io.begin = [&poll](int32_t first, int32_t last) { return poll.begin(first, last); };
  io.taken = [&poll] { poll.taken(); };
  io.stopping = [] { return g_stop.load(); };
  return io;
}

// What the process before this one left on the volume runs before the first new message, and Telegram is not asked for
// it again (E2-HST1).
void takeUpWaiting(nimbusd::EngineThread& eng, nimbusd::TelegramChannel& poll) {
  poll.waitsAlready(eng.newestLeft(poll.bot()));
  eng.resumeWaiting();
}

// The poll thread. Every update goes through the device trust model (CUM-459): an approved chat
// becomes a turn; anyone else is queued for the owner's approval and told so.
void pollTelegram(nimbusd::NimbusdRig& rig, nimbusd::EngineThread& eng, nimbusd::TelegramChannel& poll, bool engine2Serves) {
  logLine("telegram long-poll started");
  nimbusd::TgInboundIo io = telegramIo(eng, poll, engine2Serves);
  io.voiceLine = [&rig] { return rig.voiceLine(); };   // E2-HST1
  io.keepLine = [&rig, &eng](const std::string& chat, const std::string& line) {   // E2-IN1
    eng.postWork([&rig, chat, line] { (void)rig.captureEngine2Row(chat, "assistant", line, std::string()); });
  };
  io.fetchVoice = [&poll](const std::string& id, std::string& bytes, std::string& e) { return poll.fetchFile(id, nimbusd::kVoiceNoteMax, bytes, e); };   // E2-HST1
  while (!g_stop.load()) {
    std::vector<nimbus::tg::Update> ups;
    std::string err;
    if (!poll.poll(25, ups, err)) {
      if (!g_stop.load()) { logLine("telegram poll error: " + err); std::this_thread::sleep_for(std::chrono::seconds(3)); }
      continue;
    }
    const auto st = nimbusd::routeTelegramUpdates(ups, rig.telegramAccess(), io, nimbusd::vclock::now());
    if (st.refused)
      logLine("telegram: refused " + std::to_string(st.refused) +
              " update(s) from unapproved chats (waiting for the owner's approval)");
  }
}

int runDaemon(nimbusd::Config& cfg) {
  useTestProvider(cfg);
  auto opt = buildOptions(cfg);
  logStartupConfig(cfg, opt);

  nimbusd::NimbusdRig rig(cfg, opt);
  nimbusd::EngineThread eng(&rig);

  // The reply ring that backs the web chat page (GET /api/replies). Every reply
  // the engine produces is recorded here and, when a bot is configured, also
  // forwarded to Telegram. The delivery hook is set once, before any turn runs,
  // so no reply is lost; `sender` is filled in below, before the engine starts, if a bot token is present.
  nimbusd::ReplyBuffer replies(/*cap=*/50);
  std::atomic<nimbusd::TelegramChannel*> sender{nullptr};
  installReplyDelivery(rig, replies, eng, &sender);
  std::unique_ptr<nimbusd::Engine2Host> engine2;
  const std::string e2Refused = startEngine2(cfg, rig, eng, replyDelivery(replies, eng, &sender), &sender, engine2);
  if (!e2Refused.empty()) {
    // Lane E2-Z2 (G33): no crash loop: engine 1 runs this boot and the page says why (POST /api/engine engine=1 is
    // there to switch back). The host stays, unrouted: the routines table holds its schedule registry.
    logLine(e2Refused + " (engine 1 runs this start; the instance keeps its engine choice)");
    rig.refuseEngine2(e2Refused);
  }
  // E2-MOV1: a Stop or a kill loses no message that waits. A page message that could not be kept says so on the page (a
  // Telegram one in its chat, below).
  eng.keepWaitingIn(opt.dataDir + "/waiting", [&replies](const std::string& chat) {
    if (chat == nimbusd::kWebChatId) replies.push("assistant", nimbusd::kNotKeptLine, chat, 0);
  });
  // Telegram: separate transports for the long-poll and for sends so a held
  // long-poll never blocks a reply.
  const std::string tgToken = cfg.get("TELEGRAM_BOT_TOKEN");
  std::unique_ptr<nimbusd::DaemonHttpTransport> pollHttp, sendHttp;
  std::unique_ptr<nimbusd::TelegramChannel> tgPoll, tgSend;
  std::thread pollThread;
  if (!tgToken.empty()) {
    pollHttp.reset(new nimbusd::DaemonHttpTransport());
    sendHttp.reset(new nimbusd::DaemonHttpTransport());
    tgPoll.reset(new nimbusd::TelegramChannel(tgToken, pollHttp.get(), opt.dataDir + "/tg_offset"));
    tgSend.reset(new nimbusd::TelegramChannel(tgToken, sendHttp.get(), opt.dataDir + "/tg_send_unused"));
    // Lane E2-MOV1: what the engine says in its first moments (a reminder that is due) goes out too; it does not wait for
    // getMe below.
    sender.store(tgSend.get(), std::memory_order_release);
  }
  eng.start();
  // What waits runs before the first new message, the page's too: the page opens below.
  if (tgPoll) takeUpWaiting(eng, *tgPoll);
  else eng.resumeWaiting();
  queueStartupChecks(rig, eng);

  // Control surface (loopback), token-gated.
  const std::string webToken = cfg.get("NIMBUSD_WEB_TOKEN");
  nimbusd::HttpControl http(&eng, cfg.get("NIMBUSD_CONTROL_ADDR", "127.0.0.1"),
                           cfg.getInt("NIMBUSD_CONTROL_PORT", 8787), webToken,
                           &replies, &rig);
  const int port = http.start();
  if (port < 0) { logLine("FAILED to bind the control surface"); eng.stop(); return 1; }
  logLine("control surface on " + cfg.get("NIMBUSD_CONTROL_ADDR", "127.0.0.1") + ":" +
          std::to_string(port) + (webToken.empty() ? " (UNGATED - set NIMBUSD_WEB_TOKEN)" : " (token-gated)"));

  if (!tgToken.empty()) {
    // Device parity (telegram.cpp poll start): the allowlist fails CLOSED, so say
    // loudly when nobody is approved yet.
    if (rig.telegramAccess().allowEmpty())
      logLine("telegram: allowlist EMPTY - every chat is refused until the owner approves "
              "one in the web app (Assistant, Connectors, Telegram)");
    std::string user, err;
    if (tgPoll->getMe(user, err)) logLine("telegram: bot @" + user + " validated");
    else logLine("telegram: getMe failed (" + err + ") - poll loop will still retry");

    pollThread = std::thread([&] { pollTelegram(rig, eng, *tgPoll, served(engine2, e2Refused)); });
  } else {
    logLine("telegram: no TELEGRAM_BOT_TOKEN - running control-surface only");
  }

  std::signal(SIGINT, onSignal);
  std::signal(SIGTERM, onSignal);
  logLine("nimbusd ready");

  while (!g_stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(200));

  logLine("shutting down (flushing memory)");
  if (pollThread.joinable()) pollThread.join();
  http.stop();
  eng.stop();          // joins the engine thread
  rig.flush();         // final durable flush (dtor also flushes)
  logLine("stopped cleanly");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGPIPE, SIG_IGN);   // a page that gave up on its answer ends that answer, not the daemon
  nimbus::orch::setPlace(nimbus::orch::Place::Instance);   // before any line is built (place_words.h)
  nimbusd::Config cfg;
  // Load the config file (env still wins per-key). Default path lives under the
  // data dir so a mounted config travels with the volume.
  const char* dataEnv = std::getenv("NIMBUSD_DATA_DIR");
  const std::string dataDir = dataEnv && *dataEnv ? dataEnv : "/data";
  const char* cfgEnv = std::getenv("NIMBUSD_CONFIG");
  cfg.loadFile(cfgEnv && *cfgEnv ? cfgEnv : (dataDir + "/config.env"));

  std::string cmd, arg;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "--help" || a == "-h") {
      std::puts("nimbusd - the hosted Nimbus daemon\n"
                "  nimbusd                 run the daemon\n"
                "  nimbusd --getme         validate TELEGRAM_BOT_TOKEN and exit\n"
                "  nimbusd --once \"text\"   run one turn, print the reply, exit\n");
      return 0;
    }
    if (a == "--getme") cmd = "getme";
    else if (a == "--once") { cmd = "once"; if (i + 1 < argc) arg = argv[++i]; }
  }

  if (cmd == "getme") return cmdGetMe(cfg);
  if (cmd == "once") return cmdOnce(cfg, arg);
  return runDaemon(cfg);
}
