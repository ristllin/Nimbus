#pragma once
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <sys/statvfs.h>

#include "engine2_host.h"
#include "engine_thread.h"
#include "hosted_asks.h"
#include "nimbus/harness/plain/agents.h"          // deliverReports
#include "nimbus/harness/plain/chat_commands.h"   // chatCommandRoute
#include "nimbus/orch/command.h"
#include "rig.h"

// engine2_route - lane E2-P-HOST2: which messages engine 2 takes on a hosted instance and how, built once at
// start while engine 2 runs (main.cpp startEngine2):
//   * every approved chat: the owner's (the web chat and the owner's Telegram chats, one conversation) and each
//     member's (a conversation of their own, on their role; Engine2Host::say);
//   * the slash commands as on the device (commands_plain.cpp, plain::chatCommandRoute): /clear, /compact and a
//     bare /budget act on engine 2 for the owner; every other command, and a member's owner verb, gets the
//     instance's own engine-agnostic answer (NimbusdRig::handleCommand), never a model turn;
//   * a finished sub-agent's report as an engine-2 turn in the chat that started it (plain::deliverReports).
namespace nimbusd {

// Lane E2-REP3: the instance's live state for engine 2's device.status (hosted_e2_device.h), `provider` and `model` the head the chats run on.
inline std::string engine2StatusJson(NimbusdRig& rig, const std::string& provider, const std::string& model) {
  JsonDocument d;
  d["name"] = rig.settings().devName;
  d["host"] = "nimbusd";
  d["fw"] = NIMBUS_FW_VERSION_ENGINE2;
  d["engine"] = 2;
  JsonObject clock = d["clock"].to<JsonObject>();
  clock["local"] = hosted::localTime(vclock::now(), "%Y-%m-%d %H:%M");
  clock["tz"] = rig.clockTz();
  JsonObject head = d["head"].to<JsonObject>();
  head["provider"] = provider;
  head["model"] = model;
  JsonObject disk = d["disk"].to<JsonObject>();
  struct statvfs v;
  if (::statvfs(rig.dataDir().c_str(), &v) == 0) {
    disk["totalBytes"] = (uint64_t)v.f_blocks * v.f_frsize;
    disk["freeBytes"] = (uint64_t)v.f_bavail * v.f_frsize;
  }
  JsonDocument spend;
  if (deserializeJson(spend, rig.spendCeiling().stateJson()) == DeserializationError::Ok)
    d["spend"] = spend.as<JsonObject>();
  if (const Engine2Stats* s = rig.engine2Stats()) d["turnCount"] = s->turns.load();
  std::string out;
  serializeJson(d, out);
  return out;
}

using Engine2Deliver = std::function<void(const std::string& chat, const std::string& text)>;

// Lane E2-Z2 (G02): /prefs as on the device: the rules and the held notes, answered on engine 2's notes, each with its number.
inline std::string engine2Prefs(NimbusdRig& rig, Engine2Host& host, const std::string& args, HostedAsks* asks) {
  if (asks) asks->look();
  return host.prefsCommand(rig.prefsContext(), args,
                           [asks](const std::string& id) { return asks ? asks->number(agent::plain::AskKind::Note, id) : 0; });
}

// One slash command on engine 2. The owner is the web chat or an Admin chat.
inline void engine2Command(NimbusdRig& rig, Engine2Host& host, const Engine2Deliver& deliver, const std::string& chat,
                           const std::string& text, HostedAsks* asks = nullptr) {
  const nimbus::orch::Command c = nimbus::orch::parseCommand(text);
  const bool owner = deliver && rig.telegramAccess().principalFor(chat).owner;
  using R = agent::plain::ChatCommandRoute;
  const R route = agent::plain::chatCommandRoute(c);
  std::fprintf(stderr, "[nimbusd] engine2: /%s from %s: %s\n", c.verb.c_str(), chat.c_str(),
               agent::plain::chatCommandRouteSlug(route));
  // The page draws its chat from the stored rows a second after an answer: one without a row would be gone.
  const auto answer = [&](const std::string& line) {
    if (chat == kWebChatId) (void)rig.captureEngine2Row(chat, "system", line, "e2");
    deliver(chat, line);
  };
  if (owner && route == R::Clear) return answer(host.clearCommand(c.args));
  if (owner && route == R::Compact) return answer(host.compactCommand());
  std::string answered;   // lane E2-ASK2: what waits for him, by its number or its name
  if (owner && asks && asks->command(c, chat[0] == '-', answered)) return answer(answered);
  if (owner && c.verb == "prefs") return answer(engine2Prefs(rig, host, c.args, asks));
  if (owner && route == R::BudgetView) {
    const std::string view = host.budgetViewText(chat);
    return answer(view.empty() ? std::string(kNoStartLine) : view);
  }
  (void)rig.handleCommand(chat, text);
}

// Lane E2-HST1: a voice note's turn, as the device's (telegram.cpp processVoice): what was heard goes back to its sender,
// then it is the turn's words. It is what a person said, so it is never a command: "/clear yes" said aloud clears nothing.
// `words`: what the note's own words run as when nothing could be heard ("" when it had none).
// False: the stop of the daemon cut the wait for what was said, and nobody was told anything (Engine2Route::cut).
inline bool engine2Voice(NimbusdRig& rig, Engine2Host& host, const Engine2Deliver& deliver, const std::string& chat,
                         const std::string& words, const PhotoIn& p) {
  if (host.paused()) return deliver(chat, host.pausedLineFor(chat)), true;   // past the ceiling nothing is paid, this neither
  host.showTyping(chat);
  const HostedEar::Heard h = rig.hearVoice(p.bytes ? *p.bytes : std::string(), chat);
  if (h.text.empty() && gDaemonStop.load()) return false;
  if (!rig.telegramAccess().mayConverse(chat)) return true;   // it lost its access while the note was heard: not a word more
  if (h.text.empty()) {
    deliver(chat, host.limitChatOf(chat).owner && !h.ownerLine.empty() ? h.ownerLine : h.line);
    if (!words.empty()) (void)host.say(chat, words, "tg");
    return true;
  }
  deliver(chat, "\xF0\x9F\x8E\xA4 " + h.text);
  (void)host.say(chat, voiceWords(*p.note, h.text), "tg");
  return true;
}

// Lane E2-HST1: search, pictures and voice over the one ability table (NimbusdRig::abilityView).
inline void bindEngine2Abilities(NimbusdRig& rig, Engine2Options& o) {
  o.abilityState = [&rig](nimbus::orch::Ability a) { return rig.abilityState(a); };
  o.mouth = [&rig](const std::string& signTo) { return rig.mouth(signTo); };
  o.makePicture = [&rig](const HostedImage::Ask& ask, const nimbus::orch::Principal& who, const std::string& signTo) {
    return rig.makePicture(ask, who, signTo);
  };
  o.codeState = [&rig] { return rig.codeState(); };   // E2-HAB1
  o.runCode = [&rig](const CodeAsk& ask, const std::string& signTo) { return rig.runCode(ask, signTo); };
  o.roomFor = [&rig](const nimbus::orch::Principal& who, size_t n, std::string& err) { return rig.roomFor(who, n, err); };
  o.closedHere = [&rig] { return rig.closedHere(); };
  o.speaksAll = [&rig](const std::string& chat) { return rig.speaksAll(chat); };   // E2-DAY1
}

// G38 (E2-Z18, tested since E2-Z21): memory.edit and scope memories over this instance's long-term memories,
// through engine 1's handlers on the rig (editMemoryFor: its archive op lists or searches the cold archive, which
// a hosted instance does not keep, so it says so in engine 1's words).
inline void bindEngine2Memory(NimbusdRig& rig, Engine2Options& o) {
  bindEngine2Abilities(rig, o);
  o.memoryEdit = [&rig](const nimbus::orch::Principal& who, const std::string& op, const std::string& id,
                        const std::string& text, std::string& out) { return rig.editMemoryFor(who, op, id, text, out); };
  o.memories = [&rig](const nimbus::orch::Principal& who, const std::string& q, std::string& out) {
    return rig.searchMemoriesFor(who, q, out);
  };
}

// Lane E2-ASK2: the instance's desk of what waits for the owner.
inline std::shared_ptr<HostedAsks> engine2Asks(NimbusdRig& rig, Engine2Host& host, const Engine2Deliver& deliver, AskTelegram telegram) {
  HostedAskParts p;
  p.dataDir = rig.dataDir();
  p.webChat = kWebChatId;
  p.skills = &rig.skills();
  p.loops = &rig.routines();
  p.host = &host;
  p.apps = &rig.apps();
  p.keepAnswer = [&rig](const std::string& name, const std::string& bytes, const std::string& chat) {
    std::string err;
    return rig.files().put("inbox", name, bytes, err, rig.telegramAccess().principalFor(chat).owner ? std::string() : rig.telegramAccess().principalFor(chat).ns);
  };
  p.ownerChat = [&rig] { return rig.ownerTelegramChat(); };
  p.owner = [&rig](const std::string& chat) { return rig.telegramAccess().principalFor(chat).owner; };
  p.who = [&rig](const std::string& chat) {
    const bool his = chat.empty() || chat == kWebChatId || chat == rig.ownerTelegramChat();
    return his ? std::string() : agent::plain::keptPerson(rig.telegramAccess().labelOf(chat), chat);
  };
  p.members = [&rig] {
    std::vector<agent::plain::HeldMember> out;
    for (const auto& m : rig.telegramAccess().members())
      if (!m.owner) out.push_back({m.id, m.name});
    return out;
  };
  p.deliver = deliver;
  p.telegram = std::move(telegram);
  const auto asks = std::make_shared<HostedAsks>(std::move(p));
  const std::weak_ptr<HostedAsks> w = asks;   // the route holds it
  Engine2Host::AskHooks h;
  h.keep = [w](const agent::plain::TurnCtx& t, const agent::plain::ToolCall& c) {
    const auto a = w.lock();
    return a ? a->keep(t, c) : agent::plain::Status::fail(nimbus::orch::tx::Err::InvalidArgument, "e2.rails.other");
  };
  h.droppedLately = [w] { const auto a = w.lock(); return a && a->droppedLately(); };
  h.waits = [w] { if (const auto a = w.lock()) a->dirty(); };
  h.app = [w](const std::string& tool) { const auto a = w.lock(); return a ? a->app(tool) : agent::plain::AppTool{}; };
  h.listsMarked = [w] { const auto a = w.lock(); return a && a->listsMarked(); };
  host.setAsks(std::move(h));
  return asks;
}

inline bool isNoteOf(const std::vector<PhotoIn>& photos) { return !photos.empty() && photos[0].note; }   // a voice note

inline Engine2Route engine2Route(NimbusdRig& rig, Engine2Host& host, Engine2Deliver deliver, AskTelegram telegram = {}) {
  Engine2Route r;
  const std::shared_ptr<HostedAsks> asks = engine2Asks(rig, host, deliver, std::move(telegram));
  r.tap = [asks](const nimbus::tg::Tap& t) { asks->onTap(t); };
  r.takes = [&rig](const std::string& chat, const std::string&, bool) {
    return chat == kWebChatId || rig.telegramAccess().mayConverse(chat);
  };
  r.opens = [&rig](const std::string& chat, const std::string& text, const std::vector<PhotoIn>& photos) {
    const nimbus::orch::Command typed = nimbus::orch::parseCommand(text);
    rig.openAbilities(chat, !isNoteOf(photos) && typed.isCommand && typed.verb != "compact");   // E2-DAY1; /compact asks the model
  };
  const auto cut = std::make_shared<bool>(false);
  r.cut = [cut] { return std::exchange(*cut, false); };
  r.say = [&rig, &host, deliver, cut, asks](const std::string& chat, const std::string& text, const std::vector<PhotoIn>& photos) {
    const nimbus::orch::Command typed = nimbus::orch::parseCommand(text);
    if (isNoteOf(photos)) {
      *cut = !engine2Voice(rig, host, deliver, chat, text, photos[0]);
      return;
    }
    if (typed.isCommand) return engine2Command(rig, host, deliver, chat, text, asks.get());
    if (!host.anyKey()) return rig.tellNoService(chat, text);   // E2-DAY1
    const char* ch = chat == kWebChatId ? "web" : "tg";
    if (photos.empty()) {
      (void)host.say(chat, text, ch);
      return;
    }
    // E2-P-PHOTO: the photos as engine 1's channel offers them (kept, rows written), taken by engine 2. Lane E2-Z46:
    // the offer runs inside say, where the turn is taken, and its rows carry "e2" when an engine-2 turn takes them.
    (void)host.say(chat, text, ch, [&rig, &chat, &text, &photos](const std::string& tags) {
      return rig.offerPhotoTurn(chat, text, photos, tags);
    });
    nimbus::orch::dropTurnImages();   // a set the turn never took
  };
  r.idle = [&rig, &host, asks](bool waiting) {
    const bool asked = asks->pump();
    rig.noteWaiting(asks->open());
    return host.idle(waiting) || asked;
  };
  r.bootAnswer = [&host] { return host.takeBootAnswer(); };
  r.bootRefused = [&host] { return host.takeBootRefused(); };
  r.bootMember = [&host](const std::string& chat) { host.bootMember(chat); };
  r.recheck = [&host] { return host.parkUpkeep(); };
  r.mcp = [&host](const std::string& rpc, const nimbus::orch::Principal& who) { return host.mcpCall(rpc, who); };   // G26   // lane E2-Z2 (G01): engine 2's re-check and back line
  NimbusdRig::Engine2Web web;   // lane E2-Z7 (G24): the web panels read engine 2
  web.ask = [&host](int kind, const std::string& chat, uint64_t arg, size_t round) {
    return host.webAsk(kind, chat, arg, round);
  };
  web.tools = [&host] { return &host.registry(); };
  web.heldRows = [&host] { return host.heldNoteRows(); };
  web.answerHeld = [&host](bool approve, const std::string& row) { return host.answerHeldNote(approve, row); };
  web.clear = [&host, deliver] {   // as the device's: a clear that did not start is told in the chat, with its cause
    const std::string line = host.clearCommand("yes");
    if (deliver && !host.cleared()) deliver(kWebChatId, line);
  };
  rig.setEngine2Web(std::move(web));
  rig.setEngine2Photo([&host](const std::string& chat, agent::plain::HelperFile& f) { return host.chatPhoto(chat, f); });
  rig.setEngine2Reports([&rig, &host](const std::string& chat) {
    int ran = 0;
    const agent::plain::Status st = agent::plain::deliverReports(
        rig.jobs(), chat, [&host](const std::string& c, std::vector<agent::JobEngine::FreshResult>& r) { return host.reportTurn(c, r); }, ran);
    if (ran || !st.ok())
      std::fprintf(stderr, "[nimbusd] engine2: agent reports for %s: %d ran, %s\n", chat.c_str(), ran,
                   nimbus::orch::tx::errSlug(st.err));
  });
  return r;
}

}  // namespace nimbusd
