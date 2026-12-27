#pragma once
// tg_message - the parts of one Telegram message the parser reads beside its text and its file (lane E2-IN1): a place, a
// contact and a poll in words, the addresses behind linked words and under buttons, and the message it replies to.
// Internal to lib/core/src (tg_updates.cpp); the new engine's image and every host build (NIMBUS_TG_EVERY_KIND).
#include <ArduinoJson.h>

#include <cstdint>
#include <string>

#include "nimbus/tg_updates.h"

#ifdef NIMBUS_TG_EVERY_KIND
namespace nimbus::tg::msgjson {

// The fields `fill` reads, added to the filter of a "message" object.
void keep(ArduinoJson::JsonObject message);
// Completes `up`, whose ids, text, caption and file the parser has set: the words of a message without text, the links,
// the reply, and the kind of a message nothing else named. A group's service messages stay None without words.
void fill(ArduinoJson::JsonObjectConst message, int64_t botId, Update& up);

// Who wrote a forwarded message first, by the fields of either Bot API, one line of at most kForwardedNameMax bytes; ""
// when Telegram does not say.
std::string forwardName(ArduinoJson::JsonObjectConst message);

}  // namespace nimbus::tg::msgjson
#endif
