#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "nimbus/harness/skill_store.h"   // the /skill table and words (lane E2-P-SKILL)
#include "nimbus/orch/caps.h"                // kLoopPromptMax
#include "nimbus/orch/command.h"
#include "nimbus/orch/file_aids.h"           // detail::join, Txt: text put together piece by piece
#include "nimbus/orch/fetch_policy.h"        // FetchFail: why a download ended unsaved
#include "nimbus/orch/loops.h"               // kWakeupMinSec, kWakeupMaxSec
#include "nimbus/orch/notes.h"              // the held notes /prefs answers
#include "nimbus/orch/prefs_tools.h"        // prefsCommand: engine 1's /prefs
#include "nimbus/orch/schedule_tool.h"      // /remind's plan against the schedule tool's host
#include "nimbus/orch/tx/old_engine.h"   // RulesImportOutcome: what /prefs says after a rule went into the notes
#include "nimbus/orch/tx/log.h"   // TxFiles, kTxRoot - /clear's generation file

// plain/chat_commands.h - where an owner's slash command goes on an engine-2 device (lane E2-CHAT).
// No command reaches the model. Each verb of nimbus::orch::kCommandVerbs has one route:
//   Shared      the handler engine 1 calls (it does not depend on the engine): /help, /start,
//               /update, /ota, /play, /fetch, /loops, /loop, /usage, /model, and /budget with
//               arguments (a limit change and its confirm); /remind (lane E2-SCHED: a reminder
//               made through the schedule tool's own code, as the owner's); /skill and /prefs
//               (lane E2-P-SKILL, plain/chat_skill_tools.h: engine 1's store and rules file; the
//               rules reach engine 2 through the notes, and /prefs answers the held notes); /mcp approve|deny
//               (lane E2-P-CONN1: engine 1's approval, connectors::mcp::approvalCommand);
//   Clear       a new conversation on engine 2 (the stored one is kept on the card);
//   Compact     a compaction of this chat now;
//   BudgetView  a bare /budget: engine 2's budget view (the system prompt in tokens), then the
//               spending text a bare /budget gives on engine 1;
//   NotYet      engine 1 only for now, answered with one plain line: none today (the route stays
//               for a verb engine 2 cannot answer yet);
//   Unknown     a verb the table does not know: the same "try /help" answer as engine 1.
// test_plain_chat_commands walks every verb of the table: a verb added there with no route here
// fails it.
namespace agent {
namespace plain {

enum class ChatCommandRoute : uint8_t { Shared = 0, Clear = 1, Compact = 2, BudgetView = 3, NotYet = 4, Unknown = 5 };

inline const char* chatCommandRouteSlug(ChatCommandRoute r) {
  switch (r) {
    case ChatCommandRoute::Shared: return "shared";
    case ChatCommandRoute::Clear: return "clear";
    case ChatCommandRoute::Compact: return "compact";
    case ChatCommandRoute::BudgetView: return "budget-view";
    case ChatCommandRoute::NotYet: return "not-yet";
    case ChatCommandRoute::Unknown: return "unknown";
  }
  return "unknown";
}

// The route of a parsed command (c.isCommand is the caller's check).
inline ChatCommandRoute chatCommandRoute(const nimbus::orch::Command& c) {
  const std::string& v = c.verb;
  if (!nimbus::orch::findCommandVerb(v)) return ChatCommandRoute::Unknown;
  if (v == "clear") return ChatCommandRoute::Clear;
  if (v == "compact") return ChatCommandRoute::Compact;
  if (v == "budget") return c.args.empty() ? ChatCommandRoute::BudgetView : ChatCommandRoute::Shared;
  return ChatCommandRoute::Shared;
}

// ---- /help on engine 2 (lane E2-PAR1, review par-rules-2) -------------------------------------------------------
// The owner's command lines /help lists, each under its verb; the device (src/agent/commands_plain.cpp helpText)
// and the hosted daemon (nimbusd engine2Command) answer from here, so /clear and /compact say what engine 2 does.
// Owner-facing text (no model reads it). Lane E2-COPYB (the owner's copy pass of 15 Dec 2026): each line is a real
// example with the values filled in, never pipes, angle brackets or programmer words.
inline constexpr char kHelpClearLine[] = "/clear - start a new conversation (the current one stays saved)";
inline constexpr char kHelpCompactLine[] =
    "/compact - summarize older messages now, if replies get slow or costly (the assistant also does this by itself)";
struct HelpLine {
  const char* verb;
  const char* text;
};
inline constexpr HelpLine kHelpLines[] = {
    {"update", "/update - check for a new version and install it"},
    {"update", "/update back - go back to the previous regular version (your files and chats stay)"},
    {"ota", "/ota test - get new versions early (they may have bugs); /ota stable - regular versions only"},
    {"loops", "/loops - see your routines (things the assistant does on a schedule, like reminders)"},
    {"remind", "/remind 30m call Sam - a one-time reminder, here in 30 minutes"},
    {"compact", kHelpCompactLine},
    {"clear", kHelpClearLine},
    {"ok", "/ok 2 - say yes to something that waits for you, by the number in its message; /no 2 drops it"},
    {"mcp", "/mcp - see which of your services wait for your OK; /mcp approve calendar lets the assistant use one (/mcp deny "
            "calendar blocks it)"},
    {"play", "/play - play your music; /play and a file name, like /play song.mp3, plays one song; /play pause or "
             "/play stop"},
    {"loop", "/loop off lp1a2b3c - pause a routine by its ID from /loops (also /loop on, /loop approve, /loop delete; "
             "/routine works the same)"},
    {"loop", "/loop grants on - let routines search the web, make pictures, start sub-agents and use your connected "
             "services (like your calendar) without asking; /loop grants off stops it"},
    {"skill", "/skill list - see the assistant's skills (how-tos it saved); /skill show and a name reads one"},
    {"skill", "/skill approve 2 - turn on a skill the assistant wrote or changed, by its number or its name (also /skill "
              "deny); /skill delete and a name removes one"},
    {"skill", "/skill auto on - let the assistant change its skills without asking; /skill auto off to review first"},
    {"prefs", "/prefs - see the rules the assistant always follows; /prefs add Keep answers short saves one"},
    {"prefs", "/prefs approve note 3 - OK something the assistant wants to remember (/prefs deny note 3 refuses)"},
    {"prefs", "/prefs remove note and its name from /prefs - make the assistant forget one thing"},
    {"fetch", "/fetch approve 4 - allow a download the assistant asked for (/fetch deny 4 refuses)"},
    {"usage", "/usage - what you've spent this month, your limits, and anything paused by a limit"},
    {"budget", "/budget all 30 - set a $30 monthly limit for everything (it asks you to confirm); for one AI service, "
               "/budget and its name from /usage, then the amount (for example /budget openai 30)"},
    {"model", "/model - which AI is answering you, and whether any is paused by a spending limit"},
    {"help", "/help - this list"},
};
// The device's lines, one a line: a verb whose route is "not yet" is left out, so a command is named the day its
// route stops being "not yet" (lane E2-P-SURF).
inline std::string helpCommandLines() {
  std::string out;
  for (const HelpLine& l : kHelpLines) {
    nimbus::orch::Command c;
    c.verb = l.verb;
    c.args = "x";   // a verb with arguments, as /budget <provider> <USD> and /skill list are written
    if (chatCommandRoute(c) == ChatCommandRoute::NotYet) continue;
    if (!out.empty()) out += '\n';
    out += l.text;
  }
  return out;
}
// A hosted instance's /help on engine 2: its own few commands, with engine 2's /clear and /compact.
inline std::string hostedHelpText() {
  return std::string("Commands:\n") + kHelpClearLine + "\n/compact - summarize older messages now" +
         "\n/skill list, /loops, /prefs - what the assistant has, and what waits for you"
         "\n/ok 2 - say yes to something that waits for you, by the number in its message; /no 2 drops it"
         "\n/help - this list\nTo chat, just write your message.";
}

// ---- the command aliases the coordinator ruled (lane E2-COPYB, 15 Dec 2026) ----------------------------------
// /routine is /loop, and "/ota test" is "/ota candidate". The verb table and its machine words are unchanged: the
// alias is turned into the command's own words before the route is chosen. ("/prefs remove" is /prefs's own word for
// rm, and "yes" is /budget's confirm word beside the silent "force": both are parsed where the command is.)
inline void applyCommandAlias(nimbus::orch::Command& c) {
  if (c.verb == "routine") c.verb = "loop";
  if (c.verb != "ota" || c.args.size() != 4) return;
  std::string a = c.args;
  for (char& ch : a) ch = (char)std::tolower((unsigned char)ch);
  if (a == "test") c.args = "candidate";
}

// ---- lines engine 1's own would not make true on engine 2 (lane E2-FIX14) ---------------------------
// Device copy for the owner, never model text. "/loop grants on|off" (lane E2-Z3, G51): a routine turn takes the
// owner's connectors and may start sub-agents when the switch is on (plain_unattended.cpp, lane E2-P-CONN2).
// `hosted`: there the AI provider runs every tool of a service itself (lane E2-ASK2).
inline const char* routineGrantsLine(bool on, bool hosted = false) {
  if (on && hosted)
    return "Done. Routines can now search the web, make pictures, start sub-agents and use your connected services (for "
           "example your calendar or email) without asking each time, also with tools that change something.";
  return on ? "Done. Routines can now search the web, make pictures, start sub-agents and use your connected services (for "
              "example your calendar or email) without asking each time. On a service you added by its address they only read."
            : "Done. Routines now just send you messages. They won't search the web, make pictures, start sub-agents or use "
              "your connected services.";
}
// Engine 1's nightly upkeep record (lane E2-Z3, G103). Engine 2 runs no upkeep: the record stays in
// /data/loops.json for the way back (engine 1 re-ensures it at boot), but /loops, the web Loops tab and
// every /loop action pass it by as no routine.
inline bool routineHidden(const std::string& id) { return id == "dream"; }

// ---- /remind's replies (lane E2-Z3, G99; lane E2-COPYB) -------------------------------------------------------
// Device copy. The refusal is chosen from what the device knows before it asks the schedule tool (never from the
// tool's error words, which are model text): the moment's distance, the clock, the text's length and how many
// routines are stored. Anything else the tool refuses is "not saved" (ref L03).
enum class RemindCheck : uint8_t { Ok = 0, Range = 1, NoClock = 2, TooLong = 3, Full = 4 };
struct RemindFacts {
  bool clockValid = false;
  long aheadSecs = 0, minSecs = 0, maxSecs = 0;
  size_t textBytes = 0, textMax = 0;
  int stored = 0, maxCount = 0;
};
inline RemindCheck remindCheck(const RemindFacts& f) {
  if (!f.clockValid) return RemindCheck::NoClock;
  if (f.aheadSecs < f.minSecs || f.aheadSecs > f.maxSecs) return RemindCheck::Range;
  if (f.textBytes > f.textMax) return RemindCheck::TooLong;
  if (f.stored >= f.maxCount) return RemindCheck::Full;
  return RemindCheck::Ok;
}
inline std::string remindRefusalLine(RemindCheck c, int maxCount) {
  switch (c) {
    case RemindCheck::Range: return "Couldn't set that reminder. Pick a time from 2 minutes to 7 days from now.";
    case RemindCheck::NoClock:
      return "Couldn't set that reminder yet: the device hasn't set its clock. Try again in a minute.";
    case RemindCheck::TooLong: return "That reminder is too long. Shorten it and try again.";
    case RemindCheck::Full:
      return "You already have as many reminders and routines as the device holds (" + std::to_string(maxCount) +
             "). Delete one you no longer need first (see /loops).";
    case RemindCheck::Ok: break;
  }
  return "Couldn't save that reminder. Try again in a minute; if it keeps happening, unplug the power and any battery for "
         "ten seconds, then plug it back in; if it still fails, send /loops or check the memory card on the Health page. "
         "(ref L03)";
}

// The Routines page's answer for a new routine that can't be made (lane E2-SAY1), the device's and an instance's: ""
// when it may be. The checks are the create's own; the instruction is refused whole when it is too long, never cut.
inline std::string routineRefusalLine(ArduinoJson::JsonObjectConst schedule, size_t textBytes,
                                      const nimbus::orch::LoopCaps& caps, size_t stored) {
  using namespace nimbus::orch;
  using aids::detail::join;
  using aids::detail::Num;
  if (!textBytes) return "Say what the routine should do.";
  if (textBytes > (size_t)kLoopPromptMax)
    return join({"The instruction is too long: ", Num(textBytes), " bytes, and ", Num(kLoopPromptMax),
                 " fit. Shorten it and try again."});
  if (stored >= (size_t)caps.maxCount)
    return join({"There are already ", Num(stored), " routines and reminders, as many as fit. Delete one you no longer need first."});
  SchedSpec spec;
  std::string why;   // the parser's own words are for a tool call
  if (parseSpec(schedule, caps, spec, why)) return why.clear(), why;
  return join({"That schedule can't be used. Check the time and the days. The shortest interval is ",
               Num((caps.minIntervalSec + 59) / 60), " minutes."});
}

// /remind's moment and its check, from the schedule tool's own host (lane E2-COPYB, review copyb-03 and copyb-11):
// the asked span is rounded up to the minute, then kept safely inside the tool's bounds (2 s of slack for the tool
// reading its clock again), and read back through the host's local time as the tool reads its "when" (a DST hour
// resolves the same way). The check then agrees with schedule::call on the same table and clock.
struct RemindPlan {
  RemindCheck check = RemindCheck::Ok;
  long aheadSecs = 0;     // the moment, from now
  std::string when;       // "YYYY-MM-DD HH:MM", the tool's form
  std::string clock;      // what the owner reads: "08:30" today, else the date and the time
  int maxCount = 0;
};
inline RemindPlan planReminder(nimbus::orch::schedule::Host& h, long secs, size_t textBytes, uint64_t fallbackNow) {
  using namespace nimbus::orch;
  RemindPlan p;
  const schedule::Clock clk = h.clock();
  const uint64_t now = clk.valid ? clk.now : fallbackNow;
  const long lo = (long)kWakeupMinSec, hi = (long)kWakeupMaxSec;
  uint64_t at = (now + (uint64_t)(secs < 0 ? 0 : secs) + 59) / 60 * 60;
  if (secs >= lo && at < now + (uint64_t)lo + 2) at += 60;
  if (secs <= hi && at > now + (uint64_t)hi) at -= 60;
  CivilTime c = h.epochToLocal(at);
  uint64_t back = 0;
  if (h.localToEpoch(c, back)) at = back;
  int stored = 0;
  h.withTable([&](std::vector<LoopRecord>& t) { stored = schedule::countedEntries(h, t); });
  RemindFacts f;
  f.clockValid = clk.valid;
  f.aheadSecs = at >= now ? (long)(at - now) : -1;
  f.minSecs = lo;
  f.maxSecs = hi;
  f.textBytes = textBytes;
  f.textMax = (size_t)kLoopPromptMax;
  f.stored = stored;
  f.maxCount = p.maxCount = h.maxCount();
  p.check = (secs < lo || secs > hi) && clk.valid ? RemindCheck::Range : remindCheck(f);
  p.aheadSecs = f.aheadSecs;
  char w[24];
  snprintf(w, sizeof w, "%04d-%02d-%02d %02d:%02d", (int)c.year, (int)c.month, (int)c.day, (int)c.hour, (int)c.min);
  p.when = w;
  const CivilTime today = h.epochToLocal(now);
  const bool sameDay = c.year == today.year && c.month == today.month && c.day == today.day;
  p.clock = sameDay ? std::string(w + 11) : std::string(w);
  return p;
}
// "Reminder set for <clock> (in <span>): <note>. To cancel it, send /loop delete <id>." The span from the asked
// seconds: "<m> min" under an hour, "<h> h[ <m> min]" under a day, else "<d> day(s)"; `clock` is the local time the
// caller computed ("08:30", or the date and time when it is not today).
// Third read copyb3-02: the span said is the ASKED one whenever the moment is within a minute of it (the moment is a
// whole minute, a few seconds past the asked span); only a moment moved further (a clock change) says its own.
inline long remindSpanToSay(long asked, long ahead) { return (ahead - asked < 60 && asked - ahead < 60) ? asked : ahead; }

inline std::string remindSetLine(long secs, const std::string& clock, const std::string& note, const std::string& id) {
  // Second read copyb2-03: the moment is a whole minute a few seconds from the asked span, so the span is said to the
  // nearest minute, and in days to the nearest hour ("/remind 7d" is "7 days", never "6 days").
  const long mins = (secs + 30) / 60;
  std::string when;
  if (mins < 60) {
    when = std::to_string(mins) + " min";
  } else if (mins < 24 * 60) {
    when = std::to_string(mins / 60) + " h";
    if (mins % 60) when += " " + std::to_string(mins % 60) + " min";
  } else {
    long d = mins / (24 * 60), h = (mins % (24 * 60) + 30) / 60;
    if (h == 24) d += 1, h = 0;
    when = std::to_string(d) + (d == 1 ? " day" : " days") + (h ? " " + std::to_string(h) + " h" : std::string());
  }
  std::string what = note;
  while (!what.empty() && what.back() == '.') what.pop_back();   // the line adds its own full stop
  return "Reminder set for " + clock + " (in " + when + "): " + what + ". To cancel it, send /loop delete " + id + ".";
}

// The web settings' "Erase memory": engine 2 keeps no separate assistant memory (engine 1's running
// notes), so nothing is erased; the owner's notes and files are his and stay.
inline constexpr char kNoAssistantMemoryLine[] =
    "Nothing to erase here. To make the assistant forget something, delete it under Long-term memory on the Memory page. "
    "Rules are under Standing rules there, or send /prefs.";

// ---- /clear's generation (lane E2-FIX2B, finding P7) ------------------------------------------
// A chat's conversation is the transcript of its generation: 0 is the chat id itself, n is
// "<chat>_c<n>". The number is kept in /mem/tx/<chat>.gen as one decimal line, written whole to
// <chat>.gen.tmp and renamed, so a cut leaves either number whole. Reading it has three answers: a
// value; Absent, only when /mem/tx listed whole and holds neither name (a chat never cleared:
// generation 0); Unknown otherwise (a refused read, a main file there that does not read as a
// number), which the device treats as an error for that turn, never as generation 0. Lane E2-FIX3
// (finding R2): a temp that does not read as a whole line is the leftover of a write that never
// committed (a cut inside it): it is removed (or, if the card refuses, ignored) and the main file,
// or its absence, decides. Only an unreadable main file cannot tell, and /clear still gets out of it
// (freeGeneration).
enum class GenRead : uint8_t { Value = 0, Absent = 1, Unknown = 2 };

inline std::string generationPath(const std::string& chatId) {
  return std::string(nimbus::orch::tx::kTxRoot) + "/" + chatId + ".gen";
}

// Digits, then the line end the writer puts there (`needEnd`), or digits alone (an older build's
// in-place write).
inline bool parseGeneration(const char* buf, size_t n, bool needEnd, uint32_t& g) {
  size_t digits = 0;
  uint64_t v = 0;
  while (digits < n && buf[digits] >= '0' && buf[digits] <= '9' && digits < 10) v = v * 10 + (uint64_t)(buf[digits++] - '0');
  if (!digits || v > UINT32_MAX) return false;
  const bool ended = digits + 1 == n && buf[digits] == '\n';
  if (!(ended || (!needEnd && digits == n))) return false;
  g = (uint32_t)v;
  return true;
}

inline GenRead readGeneration(nimbus::orch::tx::TxFiles& f, const std::string& chatId, uint32_t& g) {
  g = 0;
  const std::string path = generationPath(chatId), tmp = path + ".tmp";
  char buf[16];
  size_t got = 0;
  // The temp holds a whole line only when a cut stopped its rename: then it is the newer number.
  const bool tmpRead = f.readAt(tmp, 0, buf, sizeof buf, got);
  if (tmpRead && parseGeneration(buf, got, true, g)) return GenRead::Value;
  got = 0;
  if (f.readAt(path, 0, buf, sizeof buf, got) && parseGeneration(buf, got, false, g)) return GenRead::Value;
  g = 0;
  std::vector<std::string> names;
  if (!f.list(nimbus::orch::tx::kTxRoot, names)) return GenRead::Unknown;
  const std::string base = chatId + ".gen", baseTmp = base + ".tmp";
  bool torn = false;
  for (const std::string& n : names) {
    if (n == base) return GenRead::Unknown;   // there, and not a number
    if (n == baseTmp && !tmpRead) return GenRead::Unknown;   // there, and not read: it may be whole
    torn = torn || n == baseTmp;
  }
  if (torn) (void)f.remove(tmp);   // read, not whole, never renamed: its number was never in force
  return GenRead::Absent;
}

// The number /clear moves a chat to (lane E2-FIX3, findings R2 and R4): the first n above `from`
// (the number read; 0 when it could not be read) whose transcript "<chat>_c<n>" holds no file, so
// no conversation is ever reused, also after a number that was lost or never stored. False when a
// folder cannot be told (the caller refuses the /clear and says so).
inline constexpr uint32_t kGenerationProbe = 256;
inline bool freeGeneration(nimbus::orch::tx::TxFiles& f, const std::string& chatId, uint32_t from, uint32_t& next) {
  const uint64_t last = std::min<uint64_t>(UINT32_MAX, (uint64_t)from + kGenerationProbe);
  for (uint64_t n = (uint64_t)from + 1; n <= last; ++n) {
    std::vector<std::string> names;
    if (!f.list(std::string(nimbus::orch::tx::kTxRoot) + "/" + chatId + "_c" + std::to_string(n), names)) return false;
    if (names.empty()) {
      next = (uint32_t)n;
      return true;
    }
  }
  return false;
}

// Lane E2-FIX5 (finding L1): a whole temp is the newest number (a rename that was refused or cut,
// perhaps after the main file was already removed), so it is renamed into place before the temp is
// written again: a cut inside the new write then leaves the main file, never no number at all.
inline bool writeGeneration(nimbus::orch::tx::TxFiles& f, const std::string& chatId, uint32_t g) {
  const std::string path = generationPath(chatId), tmp = path + ".tmp";
  char buf[16];
  size_t got = 0;
  uint32_t was = 0;
  if (f.readAt(tmp, 0, buf, sizeof buf, got) && parseGeneration(buf, got, true, was) && !f.rename(tmp, path))
    return false;
  return f.writeWhole(tmp, std::to_string(g) + "\n") && f.rename(tmp, path);
}

// /clear's write (lane E2-FIX3, finding R4): true only when the card holds `g` now. A refused
// rename can leave the whole temp, which reads as `g`: that counts. Anything else did not happen.
inline bool storeGeneration(nimbus::orch::tx::TxFiles& f, const std::string& chatId, uint32_t g) {
  if (writeGeneration(f, chatId, g)) return true;
  uint32_t back = 0;
  return readGeneration(f, chatId, back) == GenRead::Value && back == g;
}

// ---- the boot's conversation numbers (lane E2-Z27) ---------------------------------------------
// A message whose chat number has not been read this boot cannot start while the card does not answer
// (Unknown, never 0): on the board a card that stalled before the first message lost that message. So
// the numbers are read once while the card answers, at the first pass of the poll task: every
// <chat>.gen under /mem/tx, and, when /mem/tx listed whole, the proof that every other chat has none
// (generation 0). /clear's number goes in as it is stored, so the copy stays the card's for the boot.
class GenerationCache {
 public:
  static constexpr size_t kMaxChats = 32;

  // True once the listing was whole (the absence proof holds); false: the card could not tell.
  bool prime(nimbus::orch::tx::TxFiles& f) {
    clear();
    std::vector<std::string> names;
    if (!f.list(nimbus::orch::tx::kTxRoot, names)) return false;
    const std::string ext = ".gen";
    for (const std::string& n : names) {
      if (n.size() <= ext.size() || n.compare(n.size() - ext.size(), ext.size(), ext) != 0) continue;
      const std::string chat = n.substr(0, n.size() - ext.size());
      uint32_t g = 0;
      if (known_.size() >= kMaxChats || readGeneration(f, chat, g) != GenRead::Value) {
        unread_.push_back(chat);   // read again with its message
        continue;
      }
      known_.emplace_back(chat, g);
    }
    for (const std::string& n : names)   // a temp alone: its chat reads again with its message
      if (n.size() > 8 && n.compare(n.size() - 8, 8, ".gen.tmp") == 0) unread_.push_back(n.substr(0, n.size() - 8));
    primed_ = true;
    return true;
  }
  // The chat's number this boot, without the card; false: read it from the card.
  bool known(const std::string& chat, uint32_t& g) const {
    for (const auto& k : known_)
      if (k.first == chat) return g = k.second, true;
    if (!primed_ || std::find(unread_.begin(), unread_.end(), chat) != unread_.end()) return false;
    g = 0;   // the whole listing at boot holds no number for it, and /clear sets one here
    return true;
  }
  void set(const std::string& chat, uint32_t g) {
    unread_.erase(std::remove(unread_.begin(), unread_.end(), chat), unread_.end());
    for (auto& k : known_)
      if (k.first == chat) return void(k.second = g);
    if (known_.size() < kMaxChats) known_.emplace_back(chat, g);
    else unread_.push_back(chat);
  }
  void clear() {
    known_.clear();
    unread_.clear();
    primed_ = false;
  }
  bool primed() const { return primed_; }

 private:
  std::vector<std::pair<std::string, uint32_t>> known_;
  std::vector<std::string> unread_;
  bool primed_ = false;
};

// ---- /skill and /prefs (lane E2-P-SKILL) -----------------------------------------------------
// /skill: engine 1's sub-commands (parseSkillCmd, skillListText, skillShowText, skillResultText).
// /prefs: engine 1's command over the standing-rules file (prefsCommand); engine 2 reads the rules
// through the owner's notes, and the device copies the file into them again after every change
// (migratedev::importRulesOnce), so a rule applies to the next turn. /prefs also lists the notes held
// for approval (notes.h: a turn that read outside content, or none a person started) and answers
// them: /prefs approve note <id>, /prefs deny note <id>. Owner copy, never sent to a model.
// ---- /skill ----------------------------------------------------------------------------------
// Engine 1's /skill (orchestrator_e1.cpp), over the shared store. The caller holds the store lock.
// `number`: the card of what waits under a name (plain/asks.h AskDesk::listed); null: none are kept.
using WaitingNumber = std::function<uint32_t(const std::string& id)>;
inline std::string skillCommand(SkillStore& st, const std::string& args, bool selfApprove,
                                const std::function<bool(bool)>& setSelfApprove, const WaitingNumber& number = nullptr) {
  std::string arg;
  const SkillCmd sub = parseSkillCmd(args, arg);
  if (sub == SkillCmd::List) return skillListText(st, selfApprove, number);
  if (sub == SkillCmd::Show) return skillShowText(st, arg);
  if (sub == SkillCmd::Auto) {
    if (arg != "on" && arg != "off") return skillCmdUsage();
    if (!setSelfApprove || !setSelfApprove(arg == "on")) return "Couldn't save that setting. Try again in a minute. (ref N01)";
    return arg == "on" ? "Done. The assistant now changes its skills without asking you."
                       : "Done. The assistant now asks you before changing a skill.";
  }
  const SkillCaller owner = SkillCaller::ownerCall();
  if (sub == SkillCmd::Approve) return skillResultText(arg, st.approve(arg, owner));
  if (sub == SkillCmd::Deny) return skillResultText(arg, st.deny(arg, owner));
  if (sub == SkillCmd::Delete) return skillResultText(arg, st.remove(arg, owner));
  return skillCmdUsage();
}

// ---- the held notes --------------------------------------------------------------------------
// E2-Z24 (review item 14): the chats whose /compact is staged, oldest first, each once: a second chat's /compact
// waits its turn instead of being told the first chat's summary is its own. At most kMax chats (the device's
// web chat and its Telegram chats); one more is refused with a true line by the caller.
struct CompactQueue {
  static constexpr size_t kMax = 8;
  std::vector<std::string> chats;
  enum class Stage { Staged, Already, Full };
  Stage stage(const std::string& chat) {
    if (std::find(chats.begin(), chats.end(), chat) != chats.end()) return Stage::Already;
    if (chats.size() >= kMax) return Stage::Full;
    chats.push_back(chat);
    return Stage::Staged;
  }
  bool empty() const { return chats.empty(); }
  std::string take() {
    if (chats.empty()) return std::string();
    std::string c = chats.front();
    chats.erase(chats.begin());
    return c;
  }
};

// One held call as the owner reads it (lane E2-COPYB): 'p1: "key: value"' or 'p2: forget "key"'.
inline std::string heldNoteLine(const nimbus::orch::notes::PendingNote& p) {
  return p.id + ": " + (p.remove ? "forget \"" + p.note.key + "\"" : "\"" + p.note.key + ": " + p.note.value + "\"");
}

// The owner's held notes as a short list; "" with none.
inline std::string heldNotesText(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner,
                                 const WaitingNumber& number = nullptr) {
  std::vector<nimbus::orch::notes::PendingNote> held;
  if (!nb.pending(owner, held) || held.empty()) return std::string();
  std::string out =
      "The assistant wants to remember these, but they came from a web page, file or forwarded message (or from a "
      "routine) rather than from you, so it's checking first:";
  std::string id = held.front().id;
  for (size_t i = 0; i < held.size(); ++i) {
    const uint32_t n = number ? number(held[i].id) : 0;
    std::string line = heldNoteLine(held[i]);
    if (n) line.replace(0, held[i].id.size(), std::to_string((unsigned long)n));
    if (n && i == 0) id = std::to_string((unsigned long)n);
    out += "\n" + line;
  }
  return out + "\nSend /prefs approve note " + id + " or /prefs deny note " + id + ".";
}

// The owner's line for a note change the note tool refused: a full notebook says what frees room (the tool's code,
// never its words); anything else is ref N05.
inline std::string noteRefusedLine(const nimbus::orch::ToolResult& r) {
  if (r.code == nimbus::orch::notes::kCodeNoRoom)
    return "Couldn't change that: the assistant's notes are full. To make room, send /prefs remove note and the name of "
           "a note you no longer need (see /prefs), then try again.";
  if (r.code == nimbus::orch::notes::kCodeRule)   // E2-SAY1: a change kept for his approval before the tool refused it
    return "That's one of your rules. Change it under Standing rules on the Memory page, or send /prefs.";
  return "Couldn't change that. Try again in a minute. (ref N05)";
}

// Lane E2-SAY1: what the owner hears after the rules went into the notes ("" when there is nothing to say): a note that went
// with a rule or gave its place to one, when its words were not the rule's (whole: they stand nowhere else), notes that made
// room for a rule, or rules the assistant cannot see because nothing could, or because the write failed.
inline std::string rulesImportLine(const nimbus::orch::tx::RulesImportOutcome& o) {
  nimbus::orch::aids::detail::Txt t;
  const auto words = [&t](const std::vector<nimbus::orch::notes::Note>& notes, const char* head, const char* tail) {
    for (const nimbus::orch::notes::Note& n : notes)
      t << head << nimbus::orch::notes::importedRuleId(n.key) << tail << n.value << "\"\n";
  };
  words(o.gone, "The assistant had its own version of rule ", ". It's gone with the rule: \"");
  words(o.replaced, "The assistant didn't see rule ", ": a note of its own stood in its place. It sees the rule now. The note said: \"");
  const size_t back = o.gone.size() + o.replaced.size();
  if (back) t << (back == 1 ? "To keep it, send /prefs add with those words.\n" : "To keep one, send /prefs add with its words.\n");
  const char* before = "To make room for your rules, the assistant now looks these notes up only when it needs them: ";
  for (const std::string& key : o.moved) {
    t << before << key;
    before = ", ";
  }
  if (!o.moved.empty()) t << ".\n";
  for (const bool full : {true, false})
    if (const uint32_t n = full ? o.unseen : o.unsaved)
      t << "The assistant doesn't see " << (n == 1 ? std::string("one") : std::to_string(n)) << " of your rules yet because its notes "
        << (full ? "are full. To make room, send /prefs remove note and the name of a note you no longer need (see /prefs).\n"
                 : "couldn't be saved. That's tried again at the next start.\n");
  if (!t.s.empty()) t.s.pop_back();
  return std::move(t.s);
}

// Lane E2-SAY1: the person's line for a download that ended unsaved, by its reason's class alone (as fetchWhy tells the
// assistant): the request's own reason text never reaches it. `site`: the address's host.
inline std::string fetchFailedLine(const std::string& name, const std::string& site, const nimbus::orch::FetchFail& f) {
  using W = nimbus::orch::FetchWhy;
  using nimbus::orch::aids::detail::join;
  const char* why = ". Try again later.";
  switch (f.why) {
    case W::Denied: return join({"Declined. \"", name, "\" won't be downloaded."});
    case W::ScanBlocked: return join({"The assistant didn't save \"", name, "\" from ", site, " because it didn't look safe."});
    case W::Off: why = " because downloads are off. You can turn them on under Assistant, then Safety."; break;
    case W::ScanUnavailable:
      why = " because it can't be checked for safety right now. If you trust it, you can download it yourself and add it on "
            "the Files page.";
      break;
    case W::Network: why = ". The download didn't finish. Try again later, or download it yourself and add it on the Files page."; break;
    case W::Http: why = ". The site answered with an error (HTTP "; break;
    case W::TooLarge: why = " because the file is too large to store here."; break;
    case W::Storage: why = " because it couldn't be saved. Try again in a minute. If it happens again, check the memory card and its "
            "free space."; break;
    case W::Other: break;
  }
  std::string line = join({"Couldn't download \"", name, "\" from ", site, why});
  if (f.why == W::Http) line += join({nimbus::orch::aids::detail::Num(f.http), "). Check the address, or try again later."});
  return line;
}

// Whether held note `id` waits for `owner`; `unread` when the shelf cannot be read.
inline bool heldNoteWaits(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner, const std::string& id,
                          bool unread = false) {
  std::vector<nimbus::orch::notes::PendingNote> held;
  if (!nb.pending(owner, held)) return unread;
  for (const auto& p : held)
    if (p.id == id) return true;
  return false;
}

// "approve note p1" or "deny note p1": the owner's answer. False: `args` is not one. `refused` (when given) is set
// when nothing changed, so a caller never reads the reply's words to know (lane E2-COPYB).
inline bool heldNoteAnswer(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner,
                           const std::string& args, std::string& reply, bool* refused = nullptr) {
  const bool approve = args.rfind("approve note ", 0) == 0;
  if (!approve && args.rfind("deny note ", 0) != 0) return false;
  std::string id = args.substr(approve ? 13 : 10);
  while (!id.empty() && id.back() == ' ') id.pop_back();
  const bool waiting = heldNoteWaits(nb, owner, id);
  nimbus::orch::ToolResult r;
  if (waiting) r = approve ? nb.approve(owner, id) : nb.reject(owner, id);
  const bool done = waiting && r.success;
  if (refused) *refused = !done;
  if (!waiting) reply = "Not changed: there's nothing waiting with that ID. Send /prefs to see them.";
  else if (!done) reply = noteRefusedLine(r);
  else reply = approve ? "Done. The assistant remembers it from your next message." : "Done. The assistant won't keep it.";
  return true;
}

// ---- the owner's notes (lane E2-Z3, G36) ----------------------------------------------------------
// The notes engine 2 keeps for the owner, as he reads them in /prefs and on the Rules page: the pinned
// ones (in every reply) from the pinned block, then the unpinned shelf (found by search). Device copy.
// The imported copy of a standing rule (tx::ruleNoteKey: "rule-p<id>") belongs to the rules file
// (lane E2-Z11): the import keeps it in step with /prefs and the Rules page, so it is listed there as the
// rule and never as a removable note.
using nimbus::orch::notes::importedRuleId;

struct OwnerNote {
  bool pinned = false;
  nimbus::orch::notes::Note note;
};
inline std::vector<OwnerNote> ownerNotes(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner) {
  std::vector<OwnerNote> out;
  const std::string block = nb.pinnedBlock(owner);
  for (size_t a = 0; a < block.size();) {
    size_t e = block.find('\n', a);
    if (e == std::string::npos) e = block.size();
    OwnerNote n;
    n.pinned = true;
    if (nimbus::orch::notes::parseLine(block.substr(a, e - a), n.note) && importedRuleId(n.note.key).empty())
      out.push_back(n);
    a = e + 1;
  }
  std::vector<nimbus::orch::notes::Note> more;
  if (nb.unpinned(owner, more))
    for (const auto& m : more)
      if (importedRuleId(m.key).empty()) out.push_back({false, m});
  return out;
}

// The owner's notes as a short list; "" with none.
inline std::string ownerNotesText(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner) {
  const std::vector<OwnerNote> all = ownerNotes(nb, owner);
  if (all.empty()) return std::string();
  std::string pinned, more;
  for (const OwnerNote& n : all) (n.pinned ? pinned : more) += "\n" + nimbus::orch::notes::formatLine(n.note);
  std::string out;
  if (!pinned.empty()) out += "What the assistant always keeps in mind:" + pinned;
  if (!more.empty()) out += (out.empty() ? "" : "\n\n") + std::string("What it remembers when it's relevant:") + more;
  return out + "\nTo make it forget one, send /prefs remove note and its name.";
}

// The imported rule's text ("" when the note is not there): the owner reads his rule, not its key.
inline std::string importedRuleText(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner,
                                    const std::string& key) {
  const std::string block = nb.pinnedBlock(owner);
  for (size_t a = 0; a < block.size();) {
    size_t e = block.find('\n', a);
    if (e == std::string::npos) e = block.size();
    nimbus::orch::notes::Note n;
    if (nimbus::orch::notes::parseLine(block.substr(a, e - a), n) && n.key == key) return n.value;
    a = e + 1;
  }
  return std::string();
}
inline bool hasOwnerNote(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner, const std::string& key) {
  for (const OwnerNote& n : ownerNotes(nb, owner))
    if (n.note.key == key) return true;
  return false;
}

// "remove note <key>": the owner removes one of his notes, as an attended call of the note tool.
// False: `args` is not one. `refused` (when given) is set when nothing changed (lane E2-COPYB: the caller never
// reads the reply's words to know).
inline bool ownerNoteAnswer(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner,
                            const std::string& args, std::string& reply, bool* refused = nullptr) {
  if (args.rfind("remove note ", 0) != 0) return false;
  std::string key = args.substr(12);
  while (!key.empty() && key.back() == ' ') key.pop_back();
  if (refused) *refused = true;
  const std::string rule = importedRuleId(key);
  if (!rule.empty()) {
    const std::string text = importedRuleText(nb, owner, key);
    reply = "That's your rule" + (text.empty() ? std::string() : " \"" + text + "\"") + ". To remove it, send /prefs remove " +
            rule + ".";
    return true;
  }
  if (!hasOwnerNote(nb, owner, key)) {
    reply = "Couldn't find \"" + key + "\". Send /prefs to see what the assistant remembers.";
    return true;
  }
  ArduinoJson::JsonDocument a;
  a["op"] = "remove";
  a["key"] = key;
  const nimbus::orch::ToolResult r =
      nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, nimbus::orch::notes::Origin::Attended);
  if (refused) *refused = !r.success;
  reply = r.success ? "Done. The assistant has forgotten \"" + key + "\"." : noteRefusedLine(r);
  return true;
}

// Leftover a (E2-Z8, G36): the owner edits one of his notes from the Rules page: the same key, kind and pin,
// the new value (the note tool's own rules and refusals; a note that is an imported standing rule is changed
// on the rule, as a remove is).
inline bool ownerNoteEdit(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner, const std::string& key,
                          const std::string& value, std::string& reply, bool* refused = nullptr) {
  if (refused) *refused = true;
  const std::string rule = importedRuleId(key);
  if (!rule.empty()) {
    reply = "That's one of your rules. Change it under Standing rules on the Memory page, or send /prefs.";
    return true;
  }
  if (!nimbus::orch::notes::validValue(value)) {   // the tool's own rule, said before it refuses
    reply = "That note can't be saved: keep it to one line of up to about " +
            std::to_string(nimbus::orch::notes::kValueMax) + " characters.";
    return true;
  }
  for (const OwnerNote& n : ownerNotes(nb, owner)) {
    if (n.note.key != key) continue;
    ArduinoJson::JsonDocument a;
    a["op"] = "set";
    a["key"] = key;
    a["value"] = value;
    a["kind"] = n.note.kind == nimbus::orch::notes::Kind::Rule ? "rule" : "fact";
    a["pin"] = n.pinned;
    const nimbus::orch::ToolResult r =
        nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, nimbus::orch::notes::Origin::Attended);
    if (refused) *refused = !r.success;
    reply = r.success ? "Done. The assistant now remembers \"" + key + ": " + value + "\"."
                      : noteRefusedLine(r);
    return true;
  }
  reply = "Couldn't find \"" + key + "\". It may have been removed already.";
  return true;
}

// ---- /prefs ----------------------------------------------------------------------------------
// Engine 1's /prefs over the rules file, plus the held notes: listed with the rules, answered with
// approve note / deny note. The device copies the rules into the notes after a change.
inline std::string prefsCommandPlain(const nimbus::orch::PrefsToolContext& ctx, nimbus::orch::notes::Notebook& nb,
                                     const nimbus::orch::Principal& owner, const std::string& args,
                                     const WaitingNumber& number = nullptr) {
  std::string reply;
  if (heldNoteAnswer(nb, owner, args, reply)) return reply;
  if (ownerNoteAnswer(nb, owner, args, reply)) return reply;   // G36
  reply = nimbus::orch::prefsCommand(ctx, args);
  if (!args.empty() && args != "list") return reply;
  const std::string notes = ownerNotesText(nb, owner);
  if (!notes.empty()) reply += "\n\n" + notes;
  const std::string held = heldNotesText(nb, owner, number);
  return held.empty() ? reply : reply + "\n\n" + held;
}

// Lane E2-SML4: the owner's one line when notes were kept for his approval in other people's chats since the last one; in
// his quiet hours it waits for their end. None of the notes' words stand in it. `book` runs a function on the notebook under
// its lock, `send` says whether the line was accepted: refused, it is tried again at the next call.
template <typename Book, typename Send>
void tellOthersNotes(bool quiet, Book book, Send send) {
  using nimbus::orch::notes::Notebook;
  bool waits = false;
  if (!quiet) book([&waits](Notebook& nb) { waits = nb.othersWaiting(); });
  if (waits && send("A note from another person's chat waits for your approval. The Rules page shows every note that waits."))
    book([](Notebook& nb) { nb.othersTold(); });
}

// ---- the held notes on the Rules page (lane E2-REP2) ------------------------------------------
// The page's rows for the notes held for the owner, the owner's own and each member's, and the owner's
// answers to them. An answer is queued (the page runs on another task) and applied by pump() on the
// notes' only writer; until then the row says the answer was sent, and a refusal stays on the row with
// the device's reason, so the page never says "Approved" before the device has applied it.
struct HeldMember {
  std::string chatId;
  std::string label;
};
struct HeldRow {
  std::string id;     // "note-p1" (the owner's), "note-<chat>/p1" (a member's)
  std::string text;
  std::string value;  // one of the owner's notes: its value, which the page edits (leftover a, E2-Z8)
};

class HeldNoteWeb {
 public:
  static constexpr const char* kPrefix = "note-";
  static bool isRow(const std::string& id) { return id.rfind(kPrefix, 0) == 0; }
  // The owner's own notes (G36): "pin-<key>" (in every reply) and "more-<key>" (kept for search).
  static bool isNoteRow(const std::string& id) { return id.rfind("pin-", 0) == 0 || id.rfind("more-", 0) == 0; }

  // One active row per note of the owner; a remove sent from the page says so until it is applied.
  std::vector<HeldRow> noteRows(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner) {
    std::vector<HeldRow> out;
    for (const OwnerNote& n : ownerNotes(nb, owner)) {
      HeldRow r;
      r.id = (n.pinned ? "pin-" : "more-") + n.note.key;
      r.text = (n.pinned ? "Always kept in mind: " : "Remembered when relevant: ") + nimbus::orch::notes::formatLine(n.note);
      r.value = n.note.value;
      std::lock_guard<std::mutex> g(mu_);
      auto it = sent_.find(r.id);
      if (it != sent_.end())
        r.text += it->second.empty() ? " (your answer is on its way)"
                                     : " (" + it->second + ")";
      out.push_back(r);
    }
    return out;
  }

  std::vector<HeldRow> rows(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner,
                            const std::vector<HeldMember>& members) {
    std::vector<HeldRow> out;
    add(out, nb, owner, "", "");
    for (const HeldMember& m : members)
      add(out, nb, nimbus::orch::principalForRole(m.chatId, nimbus::orch::Role::User), m.chatId,
          m.label.empty() ? m.chatId : m.label);
    return out;
  }

  // Queue the owner's answer (`edit`: one of his notes' new value, E2-Z8); false when too many wait.
  bool queue(bool approve, const std::string& rowId, const std::string& edit = std::string()) {
    std::lock_guard<std::mutex> g(mu_);
    if (todo_.size() >= 16) return false;
    todo_.push_back({approve, rowId, edit});
    sent_[rowId] = std::string();
    return true;
  }

  // Run the queued answers. Returns the refusals, one line each (the owner is told them).
  std::vector<std::string> pump(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner) {
    std::vector<Answer> run;
    {
      std::lock_guard<std::mutex> g(mu_);
      run.swap(todo_);
    }
    std::vector<std::string> refused;
    for (Answer& a : run) {
      std::string id;
      a.waited = a.approve && !isNoteRow(a.row) && heldNoteWaits(nb, whose(a.row, owner, id), id);
    }
    for (const Answer& a : run) {
      std::string reply;
      bool refusedHere = false;
      if (isNoteRow(a.row) && !a.edit.empty()) {   // the owner edits one of his notes (leftover a, E2-Z8)
        (void)ownerNoteEdit(nb, owner, a.row.substr(a.row.find('-') + 1), a.edit, reply, &refusedHere);
      } else if (isNoteRow(a.row)) {   // the owner removes one of his notes (G36)
        (void)ownerNoteAnswer(nb, owner, "remove note " + a.row.substr(a.row.find('-') + 1), reply, &refusedHere);
      } else {
        answerHeld(nb, owner, run, a, reply, refusedHere);
      }
      std::lock_guard<std::mutex> g(mu_);
      if (refusedHere) {   // the outcome, never the reply's words (lane E2-COPYB)
        sent_[a.row] = reply;   // the row stays and says why
        refused.push_back(reply);
      } else {
        sent_.erase(a.row);     // applied: the note left the shelf
      }
    }
    return refused;
  }

 private:
  struct Answer {
    bool approve;
    std::string row;
    std::string edit;
    bool waited = false;   // an approval whose note waited when the pass began
  };
  // The person whose kept note a row is, and the note's id.
  static nimbus::orch::Principal whose(const std::string& row, const nimbus::orch::Principal& owner, std::string& id) {
    const std::string rest = row.substr(std::string(kPrefix).size());
    const size_t slash = rest.find('/');
    id = slash == std::string::npos ? rest : rest.substr(slash + 1);
    return slash == std::string::npos || !slash ? owner
                                                : nimbus::orch::principalForRole(rest.substr(0, slash), nimbus::orch::Role::User);
  }
  // Lane E2-SML4 (review S7): an approval whose note an earlier one of this pass saved with it (the same words, kept twice) is
  // done, not refused; one he turned down before is refused as ever.
  static void answerHeld(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& owner, std::vector<Answer>& run,
                         const Answer& a, std::string& reply, bool& refused) {
    std::string id;
    const nimbus::orch::Principal who = whose(a.row, owner, id);
    if (!a.waited || heldNoteWaits(nb, who, id, /*unread=*/true))
      (void)heldNoteAnswer(nb, who, (a.approve ? "approve note " : "deny note ") + id, reply, &refused);
    for (Answer& b : run) b.waited = b.waited && (a.approve || b.row != a.row);
  }
  void add(std::vector<HeldRow>& out, nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& who,
           const std::string& chat, const std::string& label) {
    std::vector<nimbus::orch::notes::PendingNote> held;
    if (!nb.pending(who, held)) return;
    for (const auto& p : held) {
      HeldRow r;
      r.id = std::string(kPrefix) + (chat.empty() ? "" : chat + "/") + p.id;
      r.text = "Waiting for your OK" + (label.empty() ? std::string() : ", from " + label) + ": " + heldNoteLine(p) +
               (p.why == "outside" ? " (from something it read)" : " (from a routine)");
      std::lock_guard<std::mutex> g(mu_);
      auto it = sent_.find(r.id);
      if (it != sent_.end())
        r.text += it->second.empty() ? " (your answer is on its way)"
                                     : " (" + it->second + ")";
      out.push_back(r);
    }
  }
  std::mutex mu_;
  std::vector<Answer> todo_;
  std::map<std::string, std::string> sent_;   // row id -> "" (sent) or the device's refusal
};

}  // namespace plain
}  // namespace agent
