#include "fold_routes.h"

#include <ArduinoJson.h>

#include <string>

#include "web_admission.h"   // bodyResponse, sendBody - a large body never in one piece (E2-OWN1)
#include "errlog_routes.h"            // registerDeferredWebRoute (self-registration)
#include "webui.h"                    // nimbus::net::webAuthOk (token gate)
#include "../agent/orchestrator.h"    // stageManualFold, foldStatusJsonFor
#include "../agent/telegram.h"        // ownerChat - the chats Summarize now may run for
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "web_engine2.h"            // lane E2-P-SURF: engine 2's summary card
#include "nimbus/harness/plain/surface.h"   // foldRunChat (E2-Z15 item 13)
#endif

namespace nimbus::net {
namespace {

bool authBlocked(AsyncWebServerRequest* r) {
  if (webAuthOk(r)) return false;
  r->send(401, "application/json",
          "{\"error\":\"Access token required. Scan the Sign-in QR on the device.\"}");
  return true;
}

// The chat a request names: a form field on POST, a query parameter on GET.
std::string chatParam(AsyncWebServerRequest* r, bool post) {
  if (r->hasParam("chat", post)) return std::string(r->getParam("chat", post)->value().c_str());
  return std::string();
}

void sendNoChat(AsyncWebServerRequest* r) {
  r->send(404, "application/json", "{\"error\":\"No conversation by that name on this device.\"}");
}

void handleStatus(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return e2web::foldStatus(r);   // the conversation's current summary and when it was written
#endif
  std::string body;
  if (!agent::orchestrator::foldStatusJsonFor(chatParam(r, false), body)) return sendNoChat(r);
  AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", String(body.c_str()));
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

void handleRun(AsyncWebServerRequest* r) {
  if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // G92: engine 2 stages the chat's compaction for the turn task (the arena is that task's), as /clear's
  // handoff; the turn task runs it for a chat the device knows ("" = the conversation it holds).
  {
    // Review of wave 2: the chat the page posts (the form field, else the query), the owner's when none; only the
    // web chat or the owner's (engine 1's known chats): any other is refused, never replaced by the resident one.
    const std::string chat = agent::plain::surface::foldRunChat(chatParam(r, true), chatParam(r, false),
                                                                 agent::telegram::ownerChat().c_str());
    if (chat.empty()) return sendNoChat(r);
    if (!agent::orchestrator::stageManualFold(chat.c_str())) {
      r->send(429, "application/json", "{\"error\":\"Other summaries are waiting. Try again in a few minutes.\"}");
      return;
    }
    JsonDocument d;
    d["ok"] = true;
    d["queued"] = true;
    d["chat"] = chat;
    String body;
    serializeJson(d, body);
    nimbus::net::admission::sendBody(r, 202, "application/json", body);
    return;
  }
#endif
  std::string status;
  // Only a conversation the device knows (it has a fold state, or it is the owner's or
  // the web chat): a summary's notices go to that chat, never to a stranger's id.
  if (!agent::orchestrator::foldStatusJsonFor(chatParam(r, true), status)) return sendNoChat(r);
  JsonDocument st;
  const std::string chat = deserializeJson(st, status) ? std::string() : std::string(st["chat"] | "");
  if (chat.empty()) {
    r->send(500, "application/json", "{\"error\":\"Couldn't read the summary state. Try again.\"}");
    return;
  }
  if (!agent::orchestrator::stageManualFold(chat.c_str())) {
    r->send(429, "application/json", "{\"error\":\"Other summaries are waiting. Try again in a few minutes.\"}");
    return;
  }
  JsonDocument d;
  d["ok"] = true;
  d["queued"] = true;
  d["chat"] = chat;
  String body;
  serializeJson(d, body);
  nimbus::net::admission::sendBody(r, 202, "application/json", body);
}

}  // namespace

void registerFoldRoutes(AsyncWebServer& server) {
  server.on("/api/fold/status", HTTP_GET, handleStatus);
  server.on("/api/fold/run", HTTP_POST, handleRun);
}

// Self-register into the deferred-route registry at static-init time.
namespace {
struct FoldRouteReg {
  FoldRouteReg() { registerDeferredWebRoute(&registerFoldRoutes); }
};
FoldRouteReg g_foldRouteReg;
}  // namespace

}  // namespace nimbus::net
