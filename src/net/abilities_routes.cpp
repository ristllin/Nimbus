// abilities_routes - GET /api/abilities (lane E2-ABL1, design v6.5.0 B6): the Abilities page's cards, one body for a device
// and a hosted Nimbus (nimbus/orch/ability_route.h abilitiesJson). The choices are written through POST /api/orch, as
// every setting. Engine 2 only (tools/engine/engine2_only.txt).
#include "../agent/ability_device.h"   // pageJson
#include "errlog_routes.h"             // registerDeferredWebRoute (self-registration)
#include "web_admission.h"             // sendBody
#include "webui.h"                     // webAuthOk (token gate)

namespace nimbus::net {
namespace {

void handleAbilities(AsyncWebServerRequest* r) {
  if (!webAuthOk(r)) {
    r->send(401, "application/json", "{\"error\":\"Access token required. Scan the Sign-in QR on the device.\"}");
    return;
  }
  admission::sendBody(r, 200, "application/json", String(agent::ability::pageJson().c_str()));
}

const bool s_registered = [] {
  registerDeferredWebRoute([](AsyncWebServer& s) { s.on("/api/abilities", HTTP_GET, handleAbilities); });
  return true;
}();

}  // namespace
}  // namespace nimbus::net
