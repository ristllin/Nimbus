#include "nimbus/orch/turn_journal.h"

#include <ArduinoJson.h>

#include "nimbus/net/tg_dup_guard.h"   // kPoisonMaxTries: crash resets before the poison guard skips a request
#include "nimbus/sys/log_window.h"

namespace nimbus::orch {

namespace {

bool startsWith(const std::string& s, const char* p) {
  size_t i = 0;
  for (; p[i]; ++i)
    if (i >= s.size() || s[i] != p[i]) return false;
  return true;
}

std::string capped(const std::string& s, size_t cap) { return s.size() > cap ? s.substr(0, cap) : s; }

// The noun the notice uses for an owner request, or "" for a background kind.
const char* requestNoun(const std::string& kind) {
  if (kind == "photo") return "photo";
  if (kind == "file") return "file";
  if (kind == "voice") return "voice message";
  if (kind == "message") return "message";
  if (kind == "console") return "console request";
  return "";
}

}  // namespace

std::string turnKindFor(int source, const std::string& chat, const std::string& textHead) {
  if (source == kTurnSourceLoop) return "routine";
  if (source == kTurnSourceSynthesis) return "background";
  if (source == kTurnSourceSerial) return "console";
  if (startsWith(textHead, "[image]")) return "photo";
  if (startsWith(textHead, "[file]")) return "file";
  if (chat == "voice") return "voice";
  return "message";
}

static const char* const kKinds[] = {"photo", "file", "voice", "message", "routine", "background", "console"};

bool journalWriteAllowed(uint32_t intFree, uint32_t intLargest) {
  return intFree >= nimbus::sys::kForensicMinFree && intLargest >= nimbus::sys::kForensicMinLargest;
}

std::string turnMark(const std::string& kind, int round) {
  std::string m = capped(kind, 12);
  if (round > 0) m += "/r" + std::to_string(round);
  return m;
}

std::string kindFromTurnMark(const std::string& mark) {
  const std::string kind = mark.substr(0, mark.find('/'));
  for (const char* k : kKinds)
    if (kind == k) return kind;
  return {};
}

std::string renderTurnJournal(const TurnJournal& j) {
  JsonDocument d;
  d["v"] = 1;
  d["chat"] = capped(j.chat, 32);
  d["kind"] = capped(j.kind, 12);
  d["at"] = j.at;
  d["up"] = j.upMs;
  d["round"] = j.round;
  std::string out;
  serializeJson(d, out);
  return out;
}

bool parseTurnJournal(const std::string& json, TurnJournal& out) {
  if (json.empty() || json.size() > 512) return false;
  JsonDocument d;
  if (deserializeJson(d, json)) return false;
  if ((d["v"] | 0) != 1) return false;
  const char* kind = d["kind"] | "";
  if (!kind[0]) return false;
  TurnJournal j;
  j.chat = capped(d["chat"] | "", 32);
  j.kind = capped(kind, 12);
  j.at = d["at"] | (uint64_t)0;
  j.upMs = d["up"] | (uint32_t)0;
  j.round = d["round"] | 0;
  out = j;
  return true;
}

// The owner's copy pass of 15 Dec 2026 (lane E2-COPYA): "the device" (never its name), what the person lost and the
// one next step, the support reference last. The crash's own cause stays in the log and the timeline. The journal
// keeps no routine or task name, so those lines say "one of your routines" (deferred: the journal would carry it).
std::string crashNotice(const std::string& deviceName, const TurnJournal* j,
                        const std::string& hhmm, const std::string& cause) {
  (void)deviceName;
  (void)cause;
  const std::string msg = "The device had a problem and restarted";
  if (!j) return msg + " by itself. Nothing was in progress, so no reply was lost. (ref R01)";
  const std::string from = hhmm.empty() ? std::string() : " from " + hhmm;
  const char* noun = requestNoun(j->kind);
  if (noun[0]) {
    // v4.6.3 (the 29 Oct boba mechanism): a crashed MESSAGE turn was already
    // received and may have partly done its work (a row may be logged) before
    // the crash took the reply. Telling the owner to send it again is what
    // logged the same row twice; the receipt says what may already be done.
    const std::string lost = msg + " while answering your " + noun + from + ", so the reply was lost.";
    if (j->kind == "message")
      return lost + " Part of what you asked may already be done, so check before you send it again. (ref R02)";
    return lost + " Send it again if you still need it. (ref R02)";
  }
  if (j->kind == "routine") return msg + " during one of your routines, so this run didn't finish. (ref R03)";
  return msg + " while working on something for you, so it didn't finish. Ask again if you still need it. (ref R03)";
}

bool isTelegramChatId(const std::string& chat) {
  const size_t from = (!chat.empty() && chat[0] == '-') ? 1 : 0;
  if (chat.size() <= from) return false;
  for (size_t i = from; i < chat.size(); ++i)
    if (chat[i] < '0' || chat[i] > '9') return false;
  return true;
}

bool lostTurnRunsAgain(const TurnJournal& j, const StallReplay& r) {
  return isTelegramChatId(j.chat) && r.telegramPolling && r.poisonTries < nimbus::net::kPoisonMaxTries;
}

std::string stallNotice(const std::string& deviceName, const TurnJournal* j, const std::string& hhmm,
                        const StallReplay& r) {
  (void)deviceName;
  if (!j) {
    // Telegram keeps what was sent meanwhile on its server and serves it now; the web page
    // and on-device voice queue in RAM, which the restart emptied.
    const std::string stuck = "The device was stuck for a few minutes and restarted.";
    if (r.telegramPolling && r.poisonTries < nimbus::net::kPoisonMaxTries)
      return stuck + " It's answering what you sent here meanwhile. Anything you typed on the web page or said aloud "
                     "in that time was lost; please repeat it. (ref R04)";
    return stuck + " If a reply doesn't come soon, send your message again. (ref R04)";
  }
  const std::string from = hhmm.empty() ? std::string() : " from " + hhmm;
  const char* noun = requestNoun(j->kind);
  if (noun[0]) {
    const std::string msg = std::string("The device got stuck on your ") + noun + from + " and restarted";
    // A message that was logging something may have saved its row before it stuck (the
    // 29 Oct boba mechanism): a retry could save it again, a re-send too.
    if (lostTurnRunsAgain(*j, r)) {
      if (j->kind == "message")
        return msg + ". It's trying again now. If it was saving something for you, check it wasn't saved twice. "
                     "(ref R04)";
      return msg + ". It's trying again now; if no reply comes in a few minutes, send it again. (ref R04)";
    }
    if (j->kind == "message")
      return msg + ", so the reply was lost. Part of it may already be done, so check before you send it again. "
                   "(ref R04)";
    return msg + ", so the reply was lost. Send it again if you still need it. (ref R04)";
  }
  if (j->kind == "routine")
    return "The device got stuck during one of your routines and restarted, so this run didn't finish. (ref R04)";
  return "The device got stuck while working on something for you and restarted, so it didn't finish. Ask again if "
         "you still need it. (ref R04)";
}

std::string restartCutNotice(const std::string& deviceName, const TurnJournal& j, const std::string& hhmm,
                             const StallReplay& r) {
  (void)deviceName;
  const char* noun = requestNoun(j.kind);
  if (!noun[0] || lostTurnRunsAgain(j, r)) return std::string();
  const std::string from = hhmm.empty() ? std::string() : " from " + hhmm;
  return std::string("The device restarted just as your ") + noun + from + " arrived, so it was missed. Please send it "
         "again.";
}

}  // namespace nimbus::orch
