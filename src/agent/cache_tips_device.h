#pragma once
// cache_tips_device - the device side of the daily check's setting suggestions (lane E2-DRM1, v6.1.0 item D1; the
// rules: lib/core nimbus/orch/cache_tips.h). Engine 2 only (tools/engine/engine2_only.txt). Everything runs on tg_poll.
//
// The records live in RAM (at most 512, 20 B each: a start time, a duration, a chat hash, a head model hash and token
// counts; no text and no chat id) and go to /data/cache_use.bin (about 10 KB) as one atomic write at most once an hour
// and at the daily check, so a power cut loses at most an hour of them. The suggestion state is /data/cache_tips.txt.
// Both are read back at the first tick after boot; a missing, short or unreadable file is the fresh state. With the
// owner's switch off nothing is recorded or written and the record file is deleted.
#include <cstdint>
#include <string>

#include "nimbus/orch/cache_tips.h"

namespace agent {
namespace cachetips {

// After every turnFor turn (person messages, routine and wake-up fires in a chat, sub-agent reports, resumes): the
// turn's record when it has one (a counted turn or a touch), and the quiet clock.
void noteTurn(const nimbus::orch::cachetips::TurnOf& t);

// From pollJobs: once a minute, the hourly write and the daily check (09:00 to 21:00 local, quiet, not in a turn).
void tick(bool inTurn);

// device.status: the last check of this boot as a JSON object into `out` ("null" before one ran; {"off":true} with
// the switch off).
void statusJson(char* out, size_t n);

#ifdef NIMBUS_TEST
// The console's CACHETIPS DRILL (test builds): queue `n` synthetic person turns of the owner chat on the current head,
// `gapS` seconds apart and ending now, made by the product recorder (makeRec), then one check on tg_poll that skips
// only the hours and quiet gate (the switch and the cool-off hold). Any task; the console's reply line.
const char* requestDrill(uint16_t n, uint32_t gapS);
#endif

}  // namespace cachetips
}  // namespace agent
