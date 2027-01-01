#pragma once
#include <functional>
#include <string>

#include "nimbus/harness/plain/texts.h"   // kVoiceOnNotes
#include "nimbus/orch/ability_route.h"

// hosted_closed - the one line of the owner's request that says what the assistant cannot do on this instance now, why, and
// where the owner changes it (lane E2-HAB1). A tool that is not there is left out of every list, so without this line the
// assistant knows of no web search, no pictures and no code at all, and can only say no. Nothing is said of what is there,
// but for spoken replies, which are a way of `send` and no tool of their own (E2-DAY1).
namespace nimbusd {
namespace closed_here {
namespace core {
inline constexpr char kHead[] = "Not available on this Nimbus now, each with its reason and where the owner changes it on the page: ";
inline constexpr char kSearch[] = "web search";
inline constexpr char kPictures[] = "pictures";
inline constexpr char kCode[] = "code in a sandbox, reading PDFs yourself";
inline constexpr char kVoiceNotes[] = "voice notes";
inline constexpr char kSpoken[] = "spoken replies";
inline constexpr char kOff[] = " (off: Assistant > Abilities)";
inline constexpr char kNoKey[] = " (no key for it: Assistant > Models)";
inline constexpr char kNoCumuloKey[] = " (no Cumulo key: Assistant > Models)";
inline constexpr char kNotOffered[] = " (Cumulo doesn't offer it for this key yet)";
inline constexpr char kNotTold[] = " (not open yet: the owner is told its price first)";
inline constexpr char kNotRead[] = " (not open yet: Cumulo has not said yet what this key may do)";
inline constexpr char kAllSpoken[] = "Every reply in the owner's Telegram chat is also sent as a voice note of the same words (/voice off ends it).";
inline constexpr char kPaused[] = " (paused: its service is out of credit, at a limit or not answering)";
}  // namespace core

inline std::string whyOf(nimbus::orch::AbilityState s, const char* noKey) {
  using nimbus::orch::AbilityState;
  switch (s) {
    case AbilityState::Off: return core::kOff;
    case AbilityState::NoKey:
    case AbilityState::Ended: return noKey;
    case AbilityState::NotOffered: return core::kNotOffered;
    case AbilityState::Paused: return core::kPaused;
    case AbilityState::NotTold: return core::kNotTold;
    case AbilityState::NotRead: return core::kNotRead;
    default: return std::string();   // it is there
  }
}
// The line of the owner's request; "" when everything is there.
inline std::string lineOf(const std::function<nimbus::orch::AbilityState(nimbus::orch::Ability)>& state, nimbus::orch::AbilityState code) {
  using nimbus::orch::Ability;
  std::string out;
  const auto add = [&out](const char* what, const std::string& why) {
    if (!why.empty()) out += (out.empty() ? "" : ", ") + (what + why);
  };
  add(core::kSearch, whyOf(state(Ability::Search), core::kNoKey));
  add(core::kPictures, whyOf(state(Ability::ImageMake), core::kNoKey));
  add(core::kCode, whyOf(code, core::kNoCumuloKey));
  add(core::kVoiceNotes, whyOf(state(Ability::VoiceIn), core::kNoKey));
  add(core::kSpoken, whyOf(state(Ability::VoiceOut), core::kNoKey));
  return out.empty() ? out : core::kHead + out + ".";
}
// Lane E2-DAY1: and how the owner's replies are spoken, where somebody can speak.
inline std::string withSpoken(const std::string& line, nimbus::orch::AbilityState voice, bool all) {
  if (!whyOf(voice, core::kNoKey).empty()) return line;
  return (line.empty() ? line : line + "\n") + (all ? core::kAllSpoken : agent::plain::texts::core::kVoiceOnNotes);
}
}  // namespace closed_here

}  // namespace nimbusd
