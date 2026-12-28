#pragma once
// tools_plain_lights.h - device_control's led and lights actions on engine 2 as written, never coerced (lane
// E2-OWN1, B1c). Its words are texts.h's (tool_results); the literals here are the action's own field names and
// values, the declaration's words.
#include <ArduinoJson.h>

#include <cstring>
#include <initializer_list>
#include <string>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/plain/arg_types.h"   // argTypeText - a number sent as text
#include "nimbus/orch/device_actions.h"
#include "nimbus/orch/file_aids.h"             // detail::Txt
#include "nimbus/power/bright_cap.h"           // clampBright - the brightness shown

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

// The modes the validator reads as written: the five patterns, and the off words it maps to lights off on purpose
// (orch_device_actions.cpp isLedOffWord; review args-5).
inline bool ledModeRead(const char* m) {
  return oneOf(m, {"solid", "spinner", "pulse", "flash", "rainbow", "off", "none", "clear", "dark", "black"});
}

// One led field as written: "" when it is read; a null field is unset (review args-8).
inline std::string ledFieldUnread(const char* k, ArduinoJson::JsonVariantConst v) {
  if (v.isNull() || !std::strcmp(k, "type")) return std::string();
  if (!std::strcmp(k, "mode"))
    return ledModeRead(v | "") ? std::string() : std::string(tr::kLedMode) + (v.is<const char*>() ? (v | "") : "?");
  bool number = false;
  for (const char* s : kLedNumbers) number = number || !std::strcmp(k, s);
  if (!number) return std::string(tr::kLed) + k;
  if (!v.is<long>()) return plain::argTypeText(std::string(tr::kLed) + k, "integer", "0-255");   // "5" or 5.5
  const long n = v | -1L;
  return n < 0 || n > 255 ? std::string(tr::kLed) + k + " 0-255" : std::string();
}

// What of a led's fields no executor would read as written: "" when all are read. `o` holds the fields (the flat
// form with "type", or the keyed form's object).
inline std::string ledUnread(ArduinoJson::JsonObjectConst o) {
  for (ArduinoJson::JsonPairConst kv : o) {
    const std::string why = ledFieldUnread(kv.key().c_str(), kv.value());
    if (!why.empty()) return why;
  }
  return std::string();
}

// A top-level key beside the keyed form's own ("led" or "lights") is never read: named (review args-6, args-7).
inline std::string keyedSibling(ArduinoJson::JsonVariantConst action, const char* own) {
  for (ArduinoJson::JsonPairConst kv : action.as<ArduinoJson::JsonObjectConst>())
    if (std::strcmp(kv.key().c_str(), own)) return kv.key().c_str();
  return std::string();
}

// The keyed form {"led":{...}} or {"lights":"full"}: what of it is not read as written.
inline std::string keyedUnread(ArduinoJson::JsonVariantConst action) {
  if (!action["led"].isNull()) {
    if (!action["led"].is<ArduinoJson::JsonObjectConst>()) return std::string(tr::kLed) + "action";
    const std::string why = ledUnread(action["led"].as<ArduinoJson::JsonObjectConst>());
    return why.empty() ? keyedSibling(action, "led") : why;
  }
  if (action["lights"].isNull()) return std::string();
  if (!oneOf(action["lights"] | "", {"full", "off"})) return std::string(tr::kLights) + "action";
  return keyedSibling(action, "lights");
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
  return keyedUnread(action);   // an unknown "type" beside a keyed led is checked too, and named
}

// Where a staged led or lights action shows (review item 11): the LED ring; the ring drawn on the status screen,
// which can show it now; or neither (a ringless device whose screen is down): nothing is said about where.
enum class LightPlace : uint8_t { LedRing = 0, DrawnRing, NotShown };

// What a staged led or lights action shows, in the result: kind, mode, colour, and the brightness the device will
// show (the 60% cap unless the owner's override is on; review args-4); how long a led pattern holds (`holdMs`, 0: not
// known; lane E2-SAY1); where, on a device with no LED ring.
inline std::string lightApplied(const nimbus::orch::ValidatedAction& va, LightPlace place, bool brightOvr, uint32_t holdMs = 0) {
  nimbus::orch::aids::detail::Txt out;   // one piece at a time: a fraction of a chain of '+'
  if (va.kind == nimbus::orch::ActionKind::Lights) {
    out << tr::kLights << (va.lightsOff ? "off" : "full");
  } else {
    out << tr::kLed << kLedModes[(int)va.mode];
    if (va.mode != nimbus::orch::LedMode::Rainbow)
      out << tr::kLedColour << uint64_t(va.r) << "," << uint64_t(va.g) << "," << uint64_t(va.b);
    if (va.hasBrightness)
      out << tr::kLedBrightness << uint64_t(nimbus::power::clampBright((uint8_t)va.brightness, brightOvr));
    if (holdMs) out << tr::kLightHold << uint64_t(holdMs / 1000) << tr::kLightHoldEnd;
  }
  if (place == LightPlace::DrawnRing) out << tr::kControlScreenRing;
  return std::move(out.s);
}

}  // namespace plaindevice
}  // namespace agent
