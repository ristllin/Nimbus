#pragma once
// tools_plain_lights.h - device_control's led and lights actions on engine 2 as written, never coerced (lane
// E2-OWN1, B1c). Its words are texts.h's (tool_results); the literals here are the action's own field names and
// values, the declaration's words.
#include <ArduinoJson.h>

#include <cstring>
#include <initializer_list>
#include <string>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/device_actions.h"

namespace agent {
namespace plaindevice {

namespace tr = plain::texts::tool_results;

// ---- led and lights, nothing coerced (E2-OWN1, B1c) ----------------------------------------------------------
// Bench 15 Dec: {"led":"blink"} and {"type":"led","color":"blue","mode":"blink"} were "applied" as a solid default
// blue, and the replies said "flashing". The validator (shared with engine 1) coerces; engine 2 refuses first, with
// the action's own words (controlKeys), and says what was applied.
inline constexpr const char* kLedModes[] = {"solid", "spinner", "pulse", "flash", "rainbow", "off"};
inline constexpr const char* kLedNumbers[] = {"r", "g", "b", "brightness"};

inline bool oneOf(const char* v, std::initializer_list<const char*> set) {
  for (const char* s : set)
    if (v && std::strcmp(v, s) == 0) return true;
  return false;
}

// What of a led's fields no executor would read as written: "" when all are read. `o` holds the fields (the flat
// form with "type", or the keyed form's object).
inline std::string ledUnread(ArduinoJson::JsonObjectConst o) {
  for (ArduinoJson::JsonPairConst kv : o) {
    const char* k = kv.key().c_str();
    if (!std::strcmp(k, "type")) continue;
    if (!std::strcmp(k, "mode")) {
      const char* m = kv.value() | "";
      bool known = false;
      for (const char* s : kLedModes) known = known || !std::strcmp(m, s);
      if (!known) return std::string(tr::kLedMode) + (kv.value().is<const char*>() ? m : "?");
      continue;
    }
    bool number = false;
    for (const char* s : kLedNumbers) number = number || !std::strcmp(k, s);
    if (!number) return std::string(tr::kLed) + k;
    const long v = kv.value() | -1L;
    if (!kv.value().is<long>() || v < 0 || v > 255) return std::string(tr::kLed) + k + " 0-255";
  }
  return std::string();
}

// The part of a led or lights action that would be coerced or dropped, "" for any other action.
inline std::string lightUnread(ArduinoJson::JsonVariantConst action) {
  const char* type = action["type"] | "";
  if (!std::strcmp(type, "led")) return ledUnread(action.as<ArduinoJson::JsonObjectConst>());
  if (!std::strcmp(type, "lights")) {
    for (ArduinoJson::JsonPairConst kv : action.as<ArduinoJson::JsonObjectConst>())
      if (std::strcmp(kv.key().c_str(), "type") && std::strcmp(kv.key().c_str(), "value"))
        return std::string(tr::kLights) + kv.key().c_str();
    if (!action["value"].isNull() && !oneOf(action["value"] | "", {"full", "off"})) return std::string(tr::kLights) + "value";
    return std::string();
  }
  if (*type) return std::string();
  if (!action["led"].isNull())
    return action["led"].is<ArduinoJson::JsonObjectConst>() ? ledUnread(action["led"].as<ArduinoJson::JsonObjectConst>())
                                                            : std::string(tr::kLed) + "action";
  if (!action["lights"].isNull() && !oneOf(action["lights"] | "", {"full", "off"})) return std::string(tr::kLights) + "action";
  return std::string();
}

// What a staged led or lights action shows, in the result: kind, mode, colour, brightness; and where, on a device
// with no LED ring (the ring is drawn on the status screen).
inline std::string lightApplied(const nimbus::orch::ValidatedAction& va, bool ring) {
  using nimbus::orch::ActionKind;
  std::string out;
  if (va.kind == ActionKind::Lights) {
    out = std::string(tr::kLights) + (va.lightsOff ? "off" : "full");
  } else {
    out = std::string(tr::kLed) + kLedModes[(int)va.mode];
    if (va.mode != nimbus::orch::LedMode::Rainbow)
      out += tr::kLedColour + std::to_string(va.r) + "," + std::to_string(va.g) + "," + std::to_string(va.b);
    if (va.hasBrightness) out += tr::kLedBrightness + std::to_string(va.brightness);
  }
  return ring ? out : out + tr::kControlScreenRing;
}

}  // namespace plaindevice
}  // namespace agent
