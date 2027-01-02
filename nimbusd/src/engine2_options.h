#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "daemon_config.h"
#include "engine2_host.h"
#include "engine2_route.h"
#include "hosted_connectors.h"   // lane E2-C2
#include "old_chats.h"   // lane E2-MOV1: the owner's chats of an earlier release
#include "rig.h"

// engine2_options - how the daemon fills the options of its rig and of engine 2 (main.cpp). A header, so that a test runs
// an instance on the very options the daemon gives it (test_cumulo_only_media).
namespace nimbusd {

inline NimbusdRig::Options rigOptionsFor(const Config& cfg) {
  NimbusdRig::Options opt;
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
    std::fprintf(stderr, "[nimbusd] NIMBUSD_FOLD_FAULT=%s - that host's fold answers empty (a test seam)\n",
                 opt.foldFaultHost.c_str());
  opt.embedHost = cfg.get("NIMBUSD_EMBED_HOST", "mistral");
  opt.embeddings = cfg.getInt("NIMBUSD_EMBEDDINGS", 1) != 0;
  opt.embedModel = cfg.get("NIMBUSD_EMBED_MODEL", "mistral-embed");
  opt.embedDims = cfg.getInt("NIMBUSD_EMBED_DIMS", 1024);
  opt.maxVectors = cfg.getInt("NIMBUSD_MAX_VECTORS", 5000);
  opt.engine = engineChoice(cfg, opt.dataDir).engine;   // lane E2-P-HOST2: mem/engine.json, else the env
  return opt;
}

// Lane E2-FIX9: a smaller request body cap for test rigs only, behind the test clock's own gate (the flag, a web token
// and a loopback bind), so a test reaches the overflow ladder at a small cost; 0 (none) otherwise.
inline uint32_t testBodyCap(const Config& cfg) {
  if (!vclock::testClockEnabled() || cfg.get("NIMBUSD_WEB_TOKEN").empty() ||
      cfg.get("NIMBUSD_CONTROL_ADDR", "127.0.0.1") != "127.0.0.1")
    return 0;
  const unsigned long long cap = std::strtoull(cfg.get("NIMBUSD_E2_BODY_CAP").c_str(), nullptr, 10);
  return cap <= 0xFFFFFFFFull ? (uint32_t)cap : 0;
}

// Lane E2-Z64: the device binding's photo caps for a test rig (NIMBUSD_TEST_DEVICE_CAPS=1), behind the test clock's
// own gate (the flag, a web token and a loopback bind); read once at startup, and said either way.
inline bool testDeviceCaps(const Config& cfg) {
  std::string line;
  const bool on = deviceCapsGate(cfg.get("NIMBUSD_TEST_DEVICE_CAPS"), vclock::testClockEnabled(),
                                 cfg.get("NIMBUSD_WEB_TOKEN"), cfg.get("NIMBUSD_CONTROL_ADDR", "127.0.0.1"), line);
  if (!line.empty()) std::fprintf(stderr, "[nimbusd] %s\n", line.c_str());
  return on;
}

// Lane E2-Z9: the hosted halves of lane E2-Z6's binding deps: the owner's directive, open questions and engine-2
// settings from the instance's stores, the truth check's probe key (the probe wire is the Anthropic Messages host
// only), the Members page's principal, the router ladder's default and pick, and the members' held notes.
inline void bindEngine2Z9(NimbusdRig& rig, Engine2Options& o) {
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
  o.routerDefault = kCumuloModel;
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
inline void bindEngine2Parts(NimbusdRig& rig, Engine2Options& o) {
  bindOldOwnerChats(rig, o);   // E2-MOV1: each chat's own /clear, and the summary for its own chat only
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
  bindEngine2Memory(rig, o);   // G38: memory.edit and scope memories on the rig
  o.jobs = &rig.jobs();
  // Lane E2-REP3: the instance's connectors on a direct head, send's chats, the docs group, device_status, and
  // each answered request of a turn as pending spend of the monthly ceiling.
  o.connectors = [&rig] { return rig.connectorsView(); };
  o.bearer = [&rig](const nimbus::orch::ConnectorInfo& c) { return rig.signins().bearer(c); };
  // Lane E2-SIGN1: the owner's tool servers, called by this instance itself.
  o.toolServers.connectors = o.connectors;
  o.toolServers.bearer = [&rig](const nimbus::orch::ConnectorInfo& c, bool renew) { return rig.signins().token(c, renew); };
  o.toolServers.log = &rig.appLog();
  o.toolServers.unread = [&rig](const std::string& name, bool unread) { rig.appUnread(name, unread); };
  o.toolServers.changes = [&rig](const nimbus::orch::ConnectorInfo& c) { rig.appChanges(c); };
  o.toolServers.refusals = &rig.tokenRefusals();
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
  o.docsGet = [&rig](const std::string& path, size_t skip, size_t want, std::string& out, bool& more, std::string& err) {
    agent::HttpRequest req;
    req.method = "GET";
    req.host = nimbus::docs::kOnlineHost;
    req.path = path;
    req.headers.push_back({"User-Agent", "Nimbus/" NIMBUS_FW_VERSION_ENGINE2});
    req.timeoutMs = 20000;
    req.maxResponseBytes = skip + want + 1;   // one byte past the window says whether the page goes on
    agent::HttpResponse resp;
    if (!rig.http().exec(req, resp, err)) return false;
    if (resp.status != 200) {
      err = "HTTP " + std::to_string(resp.status);
      return false;
    }
    out = skip < resp.body.size() ? resp.body.substr(skip, want) : std::string();
    more = resp.body.size() > skip + want;
    return true;
  };
  o.status = [&rig](const std::string& provider, const std::string& model) {
    return engine2StatusJson(rig, provider, model);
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
    for (const char* r : {kCumuloSlug, kZaiSlug})
      if (std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
    return out;
  };
  o.modelFor = [&rig](const std::string& h) { return h == kCumuloSlug ? rig.cumuloModel() : rig.modelFor(h); };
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
    HostedConnectorParts p;
    p.http = rig.httpTransport();
    p.key = [&rig] { return rig.engineKey("mistral"); };
    p.snapshot = [&rig](nimbus::orch::ConnectorRegistry& out) { return rig.connectorSnapshot(out); };
    p.update = [&rig](const std::function<void(nimbus::orch::ConnectorRegistry&)>& fn) { rig.connectorUpdate(fn); };
    p.requestSweep = [&rig] { (void)rig.startDiscovery(); };
    return hostedConnectorDeps(p);
  };
  bindEngine2Z9(rig, o);
}

// What engine 2 runs on in the daemon: everything an instance decides, from its settings and its keys. What needs the
// daemon's own channels (deliver, send.media, turnProgress, stats) is set by its caller.
inline Engine2Options engine2OptionsFor(const Config& cfg, NimbusdRig& rig) {
  Engine2Options o;
  o.dataDir = cfg.get("NIMBUSD_DATA_DIR", "/data");
  o.reportsWaitForQuiet = true;   // lane E2-Z38, E2-Z41: a routine's sub-agent report waits through quiet hours
  o.monthCeilingMicro = [&rig] { return rig.spendCeiling().limitMicro(); };   // lane E2-Z38: the turn's spend cap
  o.files = &rig.files();
  // Lane E2-R8b: the instance's head slot as engine 1 resolves it (a keyed provider, else the Cumulo router),
  // read on every turn so a change in the settings reaches the next turn; its model, sub-agent pick and key.
  o.head = [&rig] { return rig.hostBadge(); };
  o.model = [&rig] {
    const std::string h = rig.hostBadge();
    return h == kCumuloSlug ? rig.cumuloModel() : rig.modelFor(h);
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
  o.routerHost = kCumuloHost;
  o.zaiHost = rig.zaiHost();   // lane E2-Z2 (G105): NIMBUSD_ZAI_BASE as engine 1's verify reduces it
  o.utcOffsetMin = [](uint32_t t) {
    std::lock_guard<std::mutex> lk(hosted::tzMutex());
    return agent::utcOffsetAtUnix(t);
  };
  o.dayStartMin = [&rig] { return nimbus::orch::day::startOrDefault(rig.settings().dayStarts.c_str()); };
  // Lane E2-Z9 (G59): the zone name read on every turn, so a change on the page reaches the next one.
  const std::string envTz = cfg.get("TZ");
  o.timeZoneNow = [&rig, envTz] {
    const std::string tz = rig.settings().devTz;
    if (!tz.empty()) return tz;
    // Lane E2-DAY1: an instance starts in UTC unless its maker chose a zone. Nobody did: the assistant knows then that the
    // owner's "at nine" may be another hour, and where he sets it.
    const bool notSet = envTz.empty() || envTz == "UTC" || envTz == "UTC0" || envTz == "Etc/UTC";
    return notSet ? std::string(closed_here::core::kZoneNotSet) : envTz;
  };
  o.timeZone = o.timeZoneNow();
  // Lane E2-Z9 (G58): NIMBUSD_E2_PROFILE (a test rig's) wins; else the owner's /budget profile (budget.json, the
  // history profile the instance installed), mapped by figure.
  const std::string envProfile = cfg.get("NIMBUSD_E2_PROFILE");
  o.profileNow = [envProfile] {
    return envProfile.empty() ? txProfileOf(nimbus::orch::installedHistoryProfile())
                              : nimbus::orch::tx::profileOf(envProfile);
  };
  o.profile = o.profileNow();
  o.bodyCapLimit = testBodyCap(cfg);
  o.deviceCaps = testDeviceCaps(cfg);
  o.photoDir = rig.photoDir();   // E2-P-PHOTO: an earlier photo's stored copy (hosted_photos.h)
  o.chatId = kWebChatId;
  o.prefsPath = rig.prefsPath();   // lane E2-Z2 (G02): the owner's standing rules
  o.skills = &rig.skills().store();   // lane E2-Z2 (G03): the skill tools
  o.loops = &rig.routines();   // lane E2-SCHED: the schedule tool and the routines' fires
  // Lane E2-CMP: engine 2's turns and its summarizer requests count toward the monthly ceiling, as engine 1's do.
  o.spend = [&rig](const nimbus::orch::TurnSpend& spend, const std::string& tag) {
    rig.spendCeiling().commit(spend, tag != "compact" && tag != "truth");   // a probe never ends the turn in flight
  };
  o.paused = [] { return nimbus::orch::spendFrozen(); };   // lane E2-FIX7: engine 2 fails closed at the ceiling
  bindEngine2Parts(rig, o);
  return o;
}

}  // namespace nimbusd
