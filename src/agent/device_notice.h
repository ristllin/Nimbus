#pragma once
// device_notice.h - the one route of every message the device itself sends a person (lane E2-NTC1, PRD v6.1.0 N1).
//
// It sends the message exactly as the site sent it before (Telegram's reply queue, the web chat, the common
// deliver()), then, on engine 2, records it in the chat it went to: a day-stream row tagged e2 (the durable record;
// never imported as an assistant item) and a "[device sent <stamp>] <words>" note in that chat's transcript, appended
// at once when the chat is resident and idle, else replayed from the row at the chat's next turn (also after a
// restart). Words from outside the device are fenced (outside = true). A notice raised on a task other than tg_poll is
// staged in fixed slots and sent and recorded on tg_poll (nothing allocates, logs or blocks in the spinlock).
// The progress line never comes here: it is edited in place and has no store (plain/deliver.h ProgressDeps).
//
// Engine 1 keeps its behavior byte for byte: the send only, to the site's own resolver (`legacy`), at once.
#include <Arduino.h>

namespace agent {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
namespace orchestrator {
// orchestrator_plain.cpp (engine 2's seam): a device-authored message that went to `chatId`, recorded in that chat's
// conversation (a day-stream row tagged e2, then a device note in its transcript, at once when the chat is resident
// and idle, else at its next turn). tg_poll only.
void recordNotice(const String& chatId, const String& text, const char* ownTag, bool outside);
// Lane E2-SPD1: a device line to `chatId` now (sent and recorded, as the seam's own refusal lines): the spending
// proposal and changes the assistant asked for. tg_poll only (a turn's tool runs there).
bool tellChat(const String& chatId, const String& text);
// Lane E2-FIX610: who may write changed (the allowlist, a role): tg_poll deletes the photo copies at the provider of every
// chat that has no access now. Any task.
void noteAccessChanged();
// Lane E2-SML2: `chat` when it is not the owner's (plain::chatOnDevice), else "": where a photo's note goes (notReadWords).
const char* otherChat(const char* chat);
}  // namespace orchestrator
#else
namespace orchestrator {
inline const char* otherChat(const char*) { return ""; }   // engine 1: the same words in every chat
}  // namespace orchestrator
#endif
namespace notice {

// The chat every device notice to the owner goes to (finding E, three resolvers before): on engine 2 the explicit
// owner still on the allowlist, else the first person on it (telegram::ownerChat; tg_poll reads). "" = none: no person
// is on the list, or he was revoked (E2-SML2).
String ownerChat();

// The resolver a site used before this lane, kept for engine 1 alone.
using Resolver = String (*)();

// The owner chat a site sends to: engine 2 the one resolver (ownerChat, tg_poll), engine 1 the site's own `legacy`.
String ownerOr(Resolver legacy);

// A device message to the owner, from any task. Engine 2: on tg_poll it is resolved, sent and recorded at once;
// on another task it is staged (true when staged) and done at the next drain. Engine 1: legacy(), then the send.
// With no owner's chat, engine 2 writes it to the web chat's history: the web page is the owner's (E2-SML2 Y4).
// Returns whether it was queued (or staged, or written).
bool toOwner(const String& text, Resolver legacy, bool block = false, bool outside = false);
// Would toOwner reach him: always on engine 2; a chat of his on engine 1.
bool reachesOwner(Resolver legacy);

// A device message to a named chat, sent on Telegram and recorded (tg_poll on engine 2).
bool toChat(const String& chatId, const String& text, bool block = false, bool outside = false);

// Record only: the message already went another way (the common deliver(), a route of its own). `own` is the row's
// own tag ("ev:spend"; "" none). Engine 2, tg_poll; a no-op on engine 1.
void record(const String& chatId, const String& text, const char* own = "", bool outside = false);

// A notice the site kept as an assistant row of `chatId` tagged `own` (the web copies of the spend, budget and card
// notices, routeNotice's row): engine 2 records it (the row tagged e2 as well, so no import adds it a second time);
// engine 1 writes the row it always wrote.
void recordRow(const String& chatId, const String& text, const char* own);

// tg_poll: the notices staged on other tasks, each resolved, sent and recorded.
void drainStaged();

}  // namespace notice
}  // namespace agent
