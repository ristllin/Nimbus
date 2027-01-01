#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/place_words.h"   // thePage

// hosted_hello - what a person reads first on a hosted instance (lane E2-DAY1): what the assistant can do here, from what
// is really open, with three things to try; and the words of /voice. For a person only, never for the assistant. Pure.
namespace nimbusd {
namespace hosted {

// What is there now: open, or only paused.
struct CanDo {
  bool keyed = true;   // some AI service has a key
  bool search = false, pictures = false, hears = false, speaks = false, code = false;
};
inline bool isThere(nimbus::orch::AbilityState s) {
  using nimbus::orch::AbilityState;
  return s == AbilityState::Ok || s == AbilityState::Paused || s == AbilityState::NotTold;   // its price comes with the next message
}

inline std::string pageAt(const char* where) {
  return std::string("under ") + where + " on " + nimbus::orch::thePage(nimbus::orch::Place::Instance);
}
inline std::string noServiceYet() {
  return "Your assistant has no AI service yet. Add a Cumulo key " + pageAt("Assistant > Models") + ", then write here again.";
}

// Three lines and three examples. In Telegram a tap on an example copies it.
inline std::string helloText(const CanDo& c) {
  if (!c.keyed) return noServiceYet();
  std::string s = "Your assistant is ready. It can:\n- answer questions, ";
  if (c.search) s += "search the web, ";
  s += c.pictures ? "look at photos, make pictures" : "look at photos";
  if (c.hears) s += c.speaks ? ", listen to voice notes and answer with one" : ", listen to voice notes";
  else if (c.speaks) s += ", answer with a voice note";
  s += c.code ? "\n- read files you send (PDF, Word, Excel, PowerPoint, text) and make PDFs, charts, Word and Excel files"
              : "\n- read files you send (Word, Excel, PowerPoint, text) and make PDFs";
  s += "\n- remember things, remind you, and give longer jobs to helpers\n\nTry one of these (tap to copy):\n`";
  s += c.search ? "What's in the news today?" : "Explain how a heat pump works in three sentences.";
  s += c.pictures ? "`\n`Make me a picture of a lighthouse at night.`" : "`\n`Make a PDF with a packing list for a weekend trip.`";
  return s + "\n`Remind me in 10 minutes to drink some water.`\n\n/help lists the commands.";
}

// ---- /voice ----
// "about 11 credits a minute of speech"; "" when nobody can speak or the price is not known.
inline std::string speechPrice(const nimbus::orch::AbilityRoute& r) {
  if (!r.known) return std::string();
  if (r.who == nimbus::orch::Who::Cumulo && !r.charged) return "included with your Cumulo key";
  if (r.credits) return "about " + std::to_string(r.credits) + (r.credits == 1 ? " credit" : " credits") + " a minute of speech";
  if (!r.unitMicroUsd || r.who == nimbus::orch::Who::Cumulo) return std::string();
  char b[48];
  std::snprintf(b, sizeof b, "about $%u.%03u a minute of speech", unsigned(r.unitMicroUsd / 1000000), unsigned(r.unitMicroUsd / 1000 % 1000));
  return b;
}
inline constexpr char kVoiceOwnerOnly[] = "Only the owner can change how replies are sent. You can still ask for a voice note.";
inline constexpr char kNotSaved[] = "Couldn't save that. Try again in a minute.";
// This instance's own lines in /help.
inline std::string helpLines(const std::string& price) {
  return "\n/start - what your assistant can do here\n/voice on - every reply in Telegram also as a voice note" + (price.empty() ? std::string() : " (" + price + ")") +
         "; /voice off ends it";
}
// What stands in the way of a spoken reply, or "".
inline std::string voiceBlocked(nimbus::orch::AbilityState s) {
  using nimbus::orch::AbilityState;
  switch (s) {
    case AbilityState::NoKey: return "Spoken replies need a Cumulo key. Add one " + pageAt("Assistant > Models") + ".";
    case AbilityState::Ended: return "The voice that was picked is no longer offered. Choose another one " + pageAt("Assistant > Abilities") + ".";
    case AbilityState::NotOffered: return "Cumulo doesn't offer spoken replies for this key yet.";
    case AbilityState::NotRead: return "Cumulo couldn't be asked what this key can do. Try again in a minute.";
    case AbilityState::Paused: return "Right now nobody can speak them: the service is out of credit, at a limit or not answering.";
    default: return std::string();
  }
}
// How spoken replies stand. `on`: the assistant may speak; `all`: it speaks every reply.
inline std::string voiceText(bool on, bool all, nimbus::orch::AbilityState s, const std::string& price) {
  std::string t;
  if (!on) t = "Spoken replies are off. /voice on turns them on for every reply. To get one only when you ask, turn on Spoken replies " + pageAt("Assistant > Abilities") + ".";
  else if (all) t = "Every reply in Telegram also comes as a voice note. /voice off ends that; then you get one when you ask for it.";
  else t = "You get a voice note when you ask for one. /voice on sends every reply in Telegram as a voice note too.";
  if (!price.empty()) t += " It's " + price + ".";
  const std::string stops = on ? voiceBlocked(s) : std::string();
  return stops.empty() ? t : t + " " + stops;
}

}  // namespace hosted
}  // namespace nimbusd
