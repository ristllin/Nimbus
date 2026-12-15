// commands_plain.cpp - the owner's slash commands on engine 2 (lane E2-CHAT; commands_plain.h).
//
// The shared verbs call what engine 1's dispatcher calls (orchestrator_e1.cpp handleMessage), with
// the same gate (a Telegram member may converse, not run an owner verb; web, serial and voice are
// the owner's own channels) and the same replies, each tagged with the device name and version.
#include "commands_plain.h"

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "commands_plain.cpp is engine 2's: build it only in an env with -DNIMBUS_ENGINE=2"
#endif

#include <time.h>

#include <string>

#include "../sfx/music.h"           // /play (CUM-40)
#include "../sys/agent_log.h"
#include "../sys/config_nvs.h"      // sys::deviceName - the reply tag
#include "../sys/ota_update.h"      // /ota (RB-OTA2)
#include "budget_command.h"         // /usage, /budget, /model (lane BUD)
#include "connectors.h"             // /mcp (CUM-33, engine 1's approval; E2-P-CONN1)
#include "files_subsystem.h"        // /fetch (W18)
#include "loops_subsystem.h"        // /loops, /loop
#include "memory_subsystem.h"       // captureMessage - a budget change's copy for the web chat
#include "nimbus/harness/plain/chat_commands.h"
#include "nimbus/orch/command.h"
#include "nimbus/orch/media.h"      // validMusicName
#include "nimbus/orch/rbac.h"
#include "nimbus/ota/ota_channel.h"
#include "nimbus/ota/way_back.h"    // /update back (lane E2-P-REL)
#include "orchestrator.h"           // roleOfChat, isChatAllowed, setOtaInstallHook's hook
#include "orchestrator_common.h"    // deliver
#include "schedule_device.h"        // /remind through the schedule tool, /loop delete's state (E2-SCHED)
#include "telegram.h"               // turnMessageDate, turnIsVoiceNote
#include "tools_plain_skills.h"     // /skill, /prefs (lane E2-P-SKILL)
#include "version.h"

namespace agent {
namespace orchestrator {

String otaInstallReply();   // orchestrator_plain.cpp: the hook the web route set

namespace e2cmd {

namespace {

namespace plain = agent::plain;

// Device copy (owner-facing, never model text). PC-0177; lane E2-COPYB (the owner's copy pass of 15 Dec 2026).
constexpr const char* kNotYetLine = "That command isn't available on this device yet.";
// The same words as orchestrator_plain.cpp's line for a chat the assistant could not start (ref E01).
constexpr const char* kNoStartLine =
    "The assistant couldn't start this conversation. Restart the device (unplug it and plug it back in), then try "
    "again. (ref E01)";

// The web chat, the serial console and voice are the device's own: no prefix there. A Telegram reply carries the
// device's name ("<name>: "), never its version (lane E2-COPYB, the coordinator's ruling).
bool ownChannel(const String& chatId) { return chatId == "web" || chatId == "serial" || chatId == "voice"; }
String selfTag(const String& chatId) {
  return ownChannel(chatId) ? String() : String(nimbus::sys::deviceName().c_str()) + ": ";
}

void say(const String& chatId, const String& body) { deliver(chatId, body, /*system=*/true); }

// /play, as engine 1 answers it.
void play(const String& chatId, const std::string& args) {
  String arg = String(args.c_str());
  arg.trim();
  String low = arg;
  low.toLowerCase();
  if (low == "stop") {
    music::stop();
    say(chatId, selfTag(chatId) + "Music stopped.");
    return;
  }
  if (low == "pause") {
    music::pause();
    say(chatId, selfTag(chatId) + "Music paused. Send /play to start again.");
    return;
  }
  if (arg.length() == 0) {
    const int n = music::playAll();
    say(chatId, selfTag(chatId) + (n ? ("Playing " + String(n) + (n == 1 ? " song" : " songs") + " from your music.")
                                     : String("There's no music on the device yet. Copy .mp3 files to the music "
                                              "folder on the memory card.")));
    return;
  }
  if (!nimbus::orch::validMusicName(arg.c_str())) {
    say(chatId, selfTag(chatId) + "Couldn't find a song called \"" + arg + "\". Send /play to hear everything.");
    return;
  }
  music::playNow({std::string(arg.c_str())});
  say(chatId, selfTag(chatId) + "Playing " + arg + ".");
}

// One /loop action on routine `id`, the whole reply ("" for an action it does not know).
String loopAction(const String& action, const String& id) {
  const String none = "There's no routine " + id + ". Send /loops to see them.";
  if (plain::routineHidden(id.c_str())) return none;   // engine 1's upkeep record (G103)
  if (action == "approve")
    return loops::approveLoop(id) ? "Done. Routine " + id + " is approved and runs on its schedule." : none;
  if (action == "deny" || action == "kill" || action == "delete")
  {
    if (loops::isReservedId(id))
      return "Routine " + id + " is built in and can't be deleted. To pause it, send /loop off " + id + ".";
    if (!loops::cancelLoop(id)) return none;
    scheduledev::forget(std::string(id.c_str()));   // its state file goes with it (lane E2-SCHED)
    return "Done. Routine " + id + " is deleted.";
  }
  if (action == "off" || action == "pause")
    return loops::setEnabled(id, false) ? "Done. Routine " + id + " is paused. Send /loop on " + id + " to start it again."
                                        : none;
  if (action == "on" || action == "resume")
    return loops::setEnabled(id, true) ? "Done. Routine " + id + " is running again." : none;
  return String();
}

// /loop's usage, one line for every call site.
constexpr const char* kLoopUsage =
    "To change a routine, send /loop off, on, approve or delete with its ID from /loops, for example /loop off r3.";

// /loop, as engine 1 answers it (the routines table is engine-neutral; routines fire again once the
// schedule lane binds them).
void loop(const String& chatId, const std::string& args) {
  String rest = String(args.c_str());
  const int sp = rest.indexOf(' ');
  String action = (sp < 0) ? rest : rest.substring(0, sp);
  String id = (sp < 0) ? String("") : rest.substring(sp + 1);
  id.trim();
  if (action.length() == 0) {
    say(chatId, selfTag(chatId) + kLoopUsage);
    return;
  }
  if (action == "grants" && (id == "on" || id == "off")) {
    loops::setRoutineGrants(id == "on");
    say(chatId, selfTag(chatId) + plain::routineGrantsLine(id == "on"));   // E2-Z3 (G51), E2-COPYB
    return;
  }
  const String msg = id.length() ? loopAction(action, id) : String();
  say(chatId, selfTag(chatId) + (msg.length() ? msg : String(kLoopUsage)));
}

// /remind <when> <what> (lane E2-SCHED): engine 1's words and duration forms; the reminder is made
// by the schedule tool's own code (schedule::call, kind reminder) as the owner's: approved, and
// engine 1 reads it as its own /remind record. The moment is rounded up to the minute.
void remind(const String& chatId, const std::string& args) {
  String rest = String(args.c_str());
  rest.trim();
  const int sp = rest.indexOf(' ');
  const String dur = (sp < 0) ? rest : rest.substring(0, sp);
  String note = (sp < 0) ? String("") : rest.substring(sp + 1);
  note.trim();
  const long secs = nimbus::orch::parseDurationSecs(std::string(dur.c_str()));
  if (secs < 0 || note.length() == 0) {
    say(chatId, selfTag(chatId) + "To set a reminder, send /remind, how long from now, then what. For example: /remind "
                                  "30m take the cake out. Use m, h or d, from 2 minutes to 7 days.");
    return;
  }
  // Lane E2-COPYB: the refusal is chosen from what the device knows here, never from the tool's (model) words.
  nimbus::orch::schedule::Host& sh = scheduledev::host();
  const nimbus::orch::schedule::Clock clock = sh.clock();
  const uint64_t now = clock.valid ? clock.now : (uint64_t)time(nullptr);
  const uint64_t at = (now + (uint64_t)secs + 59) / 60 * 60;
  int stored = 0;
  sh.withTable([&stored](std::vector<nimbus::orch::LoopRecord>& t) { stored = (int)t.size(); });
  plain::RemindFacts facts;
  facts.clockValid = clock.valid;
  facts.aheadSecs = (long)(at - now);
  facts.minSecs = (long)nimbus::orch::kWakeupMinSec;
  facts.maxSecs = (long)nimbus::orch::kWakeupMaxSec;
  facts.textBytes = note.length();
  facts.textMax = (size_t)nimbus::orch::kLoopPromptMax;
  facts.stored = stored;
  facts.maxCount = sh.maxCount();
  const plain::RemindCheck check = plain::remindCheck(facts);
  if (check != plain::RemindCheck::Ok) {
    say(chatId, selfTag(chatId) + String(plain::remindRefusalLine(check, sh.maxCount()).c_str()));
    return;
  }
  const nimbus::orch::CivilTime c = loops::localOf(at);
  const nimbus::orch::CivilTime today = loops::localOf(now);
  char when[24];
  snprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d", (int)c.year, (int)c.month, (int)c.day, (int)c.hour,
           (int)c.min);
  // The clock the owner reads: "08:30" today, else the date and the time.
  const bool sameDay = c.year == today.year && c.month == today.month && c.day == today.day;
  const std::string clockText = sameDay ? std::string(when + 11) : std::string(when);
  JsonDocument a;
  a["op"] = "create";
  a["kind"] = "reminder";
  a["when"] = when;
  a["text"] = note.c_str();
  nimbus::orch::schedule::CallCtx ctx;
  ctx.origin = nimbus::orch::notes::Origin::Attended;
  ctx.chatId = chatId.c_str();
  ctx.owner = true;
  const nimbus::orch::ToolResult r = nimbus::orch::schedule::call(scheduledev::host(), a.as<JsonObjectConst>(), ctx);
  if (!r.success) {
    alogf("remind: not saved (ref L03): %s", r.error.c_str());
    say(chatId, selfTag(chatId) + String(plain::remindRefusalLine(plain::RemindCheck::Ok, sh.maxCount()).c_str()));
    return;
  }
  // "stored <id> reminder <when>: <text>"
  const std::string& o = r.output;
  const size_t idAt = o.find(' ') + 1, idEnd = o.find(' ', idAt);
  const std::string id = o.substr(idAt, idEnd - idAt);
  say(chatId, selfTag(chatId) + String(plain::remindSetLine(secs, clockText, note.c_str(), id).c_str()));
}

// /fetch, as engine 1 answers it.
constexpr const char* kNoDownload = "There's no download waiting with that number.";
void fetch(const String& chatId, const std::string& args) {
  String rest = String(args.c_str());
  const int sp = rest.indexOf(' ');
  String action = (sp < 0) ? rest : rest.substring(0, sp);
  String id = (sp < 0) ? String("") : rest.substring(sp + 1);
  id.trim();
  const uint32_t n = (uint32_t)id.toInt();
  if (action == "approve" && n)
    say(chatId, selfTag(chatId) + (files::fetchApprove(n) ? "Approved. Downloading now; you'll get a message when it's done."
                                                          : kNoDownload));
  else if (action == "deny" && n)
    say(chatId, selfTag(chatId) + (files::fetchDeny(n) ? "Declined. It won't be downloaded." : kNoDownload));
  else
    say(chatId, selfTag(chatId) + "To answer a download request, send /fetch approve and its number, or /fetch deny and "
                                  "its number, for example /fetch approve 4.");
}

// /usage, /budget <...>, /model: lane BUD's module, as engine 1 calls it.
String spending(const nimbus::orch::Command& cmd, const String& chatId, bool owner, bool pseudo) {
  nimbus::orch::BudgetMsg facts;
  if (!pseudo) {
    facts.date = telegram::turnMessageDate();
    facts.voiceNote = telegram::turnIsVoiceNote();
  }
  const budget::Reply r = budget::handle(cmd.verb, cmd.args, chatId, owner, facts);
  if (!r.mirror.empty() && chatId != "web")
    memory::captureMessage("web", "assistant", nimbus::orch::MsgKind::Message, String(r.mirror.c_str()), "", "ev:budget");
  return String(r.text.c_str());
}

// The assistant's greeting (first person: the persona). A member or guest gets the greeting alone: the commands are
// the owner's (lane E2-COPYB).
String helpText(bool owner) {
  const String name = String(nimbus::sys::deviceName().c_str());
  if (!owner) return "Hi, I'm " + name + ". Just write to me here and I'll reply. Send /help any time to see this again.";
  String out = "Hi, I'm " + name + " (version " NIMBUS_FW_VERSION "). Just write to me here. You can also use these commands:";
  out += "\n";
  out += plain::helpCommandLines().c_str();   // E2-PAR1: one table with the hosted daemon (plain/chat_commands.h)
  return out;
}

void help(const String& chatId, bool owner) { say(chatId, helpText(owner)); }

// /update back [yes]: the way back to the earlier engine (lane E2-P-REL, nimbus/ota/way_back.h).
// The device first leaves the candidate channel (fail closed: a failed switch is stable too), so
// the check and the install both read the stable manifest only. tg_poll only, like every verb.
bool s_backChecked = false;   // a check this verb started on the stable channel (RAM: a restart asks again)

String updateBack(bool confirm) {
  if (otaupd::channel() != nimbus::ota::Channel::Stable) {
    (void)otaupd::setChannel(nimbus::ota::Channel::Stable);
    s_backChecked = false;
  }
  const String latest = otaupd::latestSeen();
  nimbus::ota::BackAsk ask;
  ask.confirm = confirm;
  ask.installing = otaupd::installing() || otaupd::pollJob() == nimbus::ota::OtaJob::Install;
  ask.checkedOnStable = s_backChecked;
  ask.state = otaupd::statusStr();
  ask.running = NIMBUS_FW_VERSION;
  ask.latest = latest.c_str();
  ask.needPower = confirm && otaupd::installNeedsPower();   // E2-REP4: as a normal install
  ask.type = otaupd::releaseType();   // E2-Z65: named when the stable release has no image for it
  ask.settle = otaupd::lastSettle();   // E2-Z65: why the check settled, not a version an earlier check left
  const nimbus::ota::BackStep step = nimbus::ota::backStep(ask);
  const char* why = "";
  if (step == nimbus::ota::BackStep::StartCheck) {
    if (!otaupd::requestCheck(&why)) return nimbus::ota::checkRefusalCopy(why);
    s_backChecked = true;
  } else if (step == nimbus::ota::BackStep::CheckFailed) {
    s_backChecked = false;
  } else if (step == nimbus::ota::BackStep::Install) {
    if (!otaupd::requestInstall(/*dry=*/false, /*force=*/true, &why)) {
      alogf("ota: way back not started (ref U03): %s", why && why[0] ? why : "busy");
      return String("Couldn't start the update. Try again in a few minutes. (ref U03)");
    }
    alogf("ota: way back to %s requested by the owner", latest.c_str());
  }
  return String(nimbus::ota::backLine(step, latest.c_str(), NIMBUS_FW_VERSION, ask.type).c_str());
}

// /update, /update back, /update back yes.
String update(const std::string& args) {
  String arg = String(args.c_str());
  arg.trim();
  arg.toLowerCase();
  if (arg == "back" || arg == "back yes") return updateBack(arg == "back yes");
  return args.empty() ? otaInstallReply() : String("To update, send /update on its own.");
}

// /skill and /prefs (E2-P-SKILL: engine 1's store and rules file), /mcp (E2-P-CONN1: engine 1's approval).
bool storeVerb(const std::string& v) { return v == "skill" || v == "prefs" || v == "mcp"; }

String storeCommand(const std::string& v, const std::string& args) {
  if (v == "mcp") return String(connectors::mcp::approvalCommand(args).c_str());
  return agent::tools::skillsplain::command(v, args);
}

void shared(const nimbus::orch::Command& cmd, const String& chatId, bool owner, bool pseudo) {
  const std::string& v = cmd.verb;
  if (v == "help" || v == "start") return help(chatId, owner);
  if (v == "update") return say(chatId, selfTag(chatId) + update(cmd.args));
  if (v == "ota") {
    say(chatId, selfTag(chatId) + nimbus::ota::channelCommandReply(cmd.args.data(), cmd.args.size(), otaupd::channelOps()));
    return;
  }
  if (v == "play") return play(chatId, cmd.args);
  if (v == "fetch") return fetch(chatId, cmd.args);
  if (v == "loops") return say(chatId, selfTag(chatId) + loops::loopsText());
  if (v == "loop") return loop(chatId, cmd.args);
  if (v == "remind") return remind(chatId, cmd.args);
  if (storeVerb(v)) return say(chatId, selfTag(chatId) + storeCommand(v, cmd.args));
  if (v == "usage" || v == "budget" || v == "model") return say(chatId, selfTag(chatId) + spending(cmd, chatId, owner, pseudo));
  alogf("e2: /%s has no shared handler", v.c_str());   // the route table and this list disagree
  say(chatId, selfTag(chatId) + kNotYetLine);
}

// PC-0177: the question and the answer of engine 2's /clear.
void clear(const nimbus::orch::Command& cmd, const String& chatId, const EngineOps& ops) {
  String arg = String(cmd.args.c_str());
  arg.trim();
  arg.toLowerCase();
  if (arg != "yes" && arg != "confirm") {
    say(chatId, selfTag(chatId) + "Start a new conversation? The current one stays saved on the device, but the "
                                  "assistant won't remember it in the new one. Send /clear yes to go ahead.");
    return;
  }
  String why;
  const bool started = ops.clear && ops.clear(chatId, why);
  if (!started && why.isEmpty()) why = kNoStartLine;
  say(chatId, selfTag(chatId) + (started ? String("Done. New conversation started. The earlier one stays saved on the device.") : why));
}

void routed(plain::ChatCommandRoute route, const nimbus::orch::Command& cmd, const String& chatId, const EngineOps& ops,
            bool owner, bool pseudo) {
  using R = plain::ChatCommandRoute;
  if (route == R::Shared) return shared(cmd, chatId, owner, pseudo);
  if (route == R::NotYet) return say(chatId, selfTag(chatId) + kNotYetLine);
  if (route == R::Clear) return clear(cmd, chatId, ops);
  if (route == R::Compact) {
    // G100, E2-Z15 item 10: the acknowledgment comes from compactChat once the run really starts.
    if (!ops.compact || !ops.compact(chatId)) say(chatId, selfTag(chatId) + kNoStartLine);
    return;
  }
  if (route == R::BudgetView) {
    const String view = ops.budgetView ? ops.budgetView(chatId) : String();
    const String spend = spending(cmd, chatId, owner, pseudo);
    return say(chatId, selfTag(chatId) + (view.length() ? view + "\n\n" + spend : spend));
  }
  say(chatId, selfTag(chatId) + "There's no /" + String(cmd.verb.c_str()) +
                  " command. Send /help to see the commands, or just write your message.");
}

}  // namespace

bool handle(const String& text, const String& chatId, const EngineOps& ops) {
  nimbus::orch::Command cmd = nimbus::orch::parseCommand(std::string(text.c_str()));
  plain::applyCommandAlias(cmd);   // /routine, /ota test (lane E2-COPYB)
  // Lane BUD: a waiting /budget change is cancelled by any other message from that chat.
  budget::noteMessage(chatId, cmd);
  const bool pseudo = chatId == "web" || chatId == "serial" || chatId == "voice";
  if (!cmd.isCommand || !(pseudo || isChatAllowed(chatId))) return false;
  const bool owner = pseudo || nimbus::orch::mayRunOwnerCommands(roleOfChat(chatId));
  if (nimbus::orch::isOwnerVerb(cmd.verb) && !owner) {
    say(chatId, selfTag(chatId) + "Only the device's owner can use that command. You're welcome to keep chatting with me here.");
    return true;
  }
  const plain::ChatCommandRoute route = plain::chatCommandRoute(cmd);
  alogf("e2: /%s from %s: %s", cmd.verb.c_str(), chatId.c_str(), plain::chatCommandRouteSlug(route));
  routed(route, cmd, chatId, ops, owner, pseudo);
  return true;
}

String compactNotStagedLine() { return String("ERR compact: not staged, one waits already"); }

}  // namespace e2cmd
}  // namespace orchestrator
}  // namespace agent
