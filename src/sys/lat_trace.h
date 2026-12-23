#pragma once
// Where a turn's time goes (lane E2-LAT1). A test image only, and only one built with NIMBUS_LAT_TRACE (the test-cyd images):
// every 10 ms the turn task's call stack, and each file's open to close with its bytes and milliseconds, kept in PSRAM
// while `LAT on` is armed. `GET /api/test/lat?what=stacks|files` gives the rows, tools/lat_report.py reads them.
#if defined(NIMBUS_TEST) && defined(NIMBUS_LAT_TRACE)
#include <Arduino.h>

namespace nimbus::lat {

// Where a TLS handshake's time goes (lane E2-LAT4, lat_tls.cpp): the console's LAT TLS on | off | ? (a line of JSON a dial of
// the turn task, for tools/lat_report.py tls) | p256 | x25519 (which curve is offered first) | inside <bytes> (the library's
// blocks up to that size from internal memory), and LAT CURVE (what each operation costs on this chip).
bool tlsCommand(const String& arg);
void dialBegins();   // net_util.h's one dial seam

// The console's LAT on | off | ? | FILL <days> <rows a day> (a made-up usage history, then a restart) |
// FLASH (what one small read of the flash costs into internal memory and into PSRAM). False: not done.
bool command(const String& arg);
// The kept rows (the caller sends LAT off first).
const uint8_t* rows(bool files, size_t& bytes);

}  // namespace nimbus::lat
#endif
