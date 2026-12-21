#include "web_page.h"

#include <ESPAsyncWebServer.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "web/page_gz.h"      // GENERATED: the bodies (tools/gen_web_page.py, from include/web/ui_*.h)
#include "web_admission.h"    // big responses trickle or answer busy (internal SRAM)

// The page is stored as gzip and sent as it is stored (lane E2-SIZE1): the bytes go from
// flash into the socket's buffer as it drains, so no copy of the page exists in RAM, packed
// or not. The browser unpacks it. The cloud relay passes Content-Encoding on (http_replay.h),
// and its frame of the script is a third of what it was. There is no plain copy to fall back
// to: a client that asks for none (Accept-Encoding: identity) gets gzip too, so a script that
// reads the page unpacks it (python requests does; curl needs --compressed).
//
// CUM-565: the page goes out as two responses (nimbus/net/page_split.h). Both go through the
// internal-SRAM admission: they trickle, or answer a busy reply when memory is short (and to
// the cloud relay while a turn is in flight); the HTML busy page reloads itself, and the script
// tag reloads the page when app.js fails to load.
//
// no-store on both, so a browser never pairs a fresh page with a script cached before an update.
namespace nimbus::net {
namespace {

void sendStored(AsyncWebServerRequest* r, const char* type, const uint8_t* gz, size_t len, bool html) {
  AwsResponseFiller fill = [gz, len](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
    if (index >= len) return 0;   // past the end: response complete
    const size_t take = std::min(maxLen, len - index);
    std::memcpy(buf, gz + index, take);
    return take;
  };
  if (!admission::admit(r, len, html, fill)) return;
  AsyncWebServerResponse* res = r->beginChunkedResponse(type, fill);
  res->addHeader("Content-Encoding", "gzip");
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

}  // namespace

void sendConfigPage(AsyncWebServerRequest* r) {
  sendStored(r, "text/html", web_page_gz::kHtml, sizeof web_page_gz::kHtml, /*html=*/true);
}

void sendPageScript(AsyncWebServerRequest* r) {
  sendStored(r, "text/javascript; charset=utf-8", web_page_gz::kScript, sizeof web_page_gz::kScript, /*html=*/false);
}

void sendLogo(AsyncWebServerRequest* r) {
  AsyncWebServerResponse* res = r->beginResponse_P(200, "image/svg+xml", web_page_gz::kLogo, sizeof web_page_gz::kLogo);
  res->addHeader("Content-Encoding", "gzip");
  res->addHeader("Cache-Control", "max-age=86400");   // it only changes with a firmware flash
  r->send(res);
}

}  // namespace nimbus::net
