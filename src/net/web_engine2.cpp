#include "web_engine2.h"

#include <Arduino.h>

#include <algorithm>
#include <memory>
#include <string>

#include "nimbus/harness/plain/surface.h"

namespace nimbus::net::e2web {
namespace {

namespace surf = agent::plain::surface;

// Lane E2-Z72 (P-B): one answer per request, never a held response. The ask is staged by the first request; the
// turn task answers it between turns; a later request of the same page takes the answer. Meanwhile the page is told
// the truth with 503 and Retry-After (the page's script asks again): being prepared, or a turn is running. The held
// chunked response this replaces ended with 0 bytes after about 5.3 s on the classic (its filler was not called
// again once it answered "try again"), and the next read found the box still live (503).
void serve(AsyncWebServerRequest* r, const surf::AskReq& q, bool json) {
  surf::AskAnswer a;
  const surf::AskBox::Poll p = surf::askBox().poll(q, millis(), a);
  const char* type = json ? "application/json" : "text/plain; charset=utf-8";
  if (p == surf::AskBox::Poll::Ready) {
    std::shared_ptr<std::string> body(new std::string(std::move(a.body)));
    AsyncWebServerResponse* res = r->beginChunkedResponse(type, [body](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
      if (index >= body->size()) return 0;
      const size_t take = std::min(maxLen, body->size() - index);
      memcpy(buf, body->data() + index, take);
      return take;
    });
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("X-Content-Type-Options", "nosniff");   // untrusted model and tool text
    r->send(res);
    return;
  }
  const char* line = p == surf::AskBox::Poll::Waiting   ? (json ? surf::kPreparingFoldJson : surf::kPreparingText)
                     : p == surf::AskBox::Poll::TurnBusy ? (json ? surf::kBusyFoldJson : surf::kBusyText)
                                                         : "Another page is being read. Try again in a moment.\n";
  // Closing round: the summary card renders its busy state from a 200 (as before this lane), so TurnBusy stays a
  // 200 there; every other answer is a 503 (Waiting carries Retry-After: the page asks again).
  const int code = json && p == surf::AskBox::Poll::TurnBusy ? 200 : 503;
  AsyncWebServerResponse* res =
      r->beginResponse(code, json && p != surf::AskBox::Poll::Other ? "application/json" : "text/plain", line);
  if (p == surf::AskBox::Poll::Waiting) res->addHeader("Retry-After", "1");
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

uint64_t rowOf(const String& id) {   // "m<hex>": the day-stream row a turn's message mirrors
  if (id.length() < 2 || id[0] != 'm') return 0;
  return (uint64_t)strtoull(id.c_str() + 1, nullptr, 16);
}

}  // namespace

void lastTurn(AsyncWebServerRequest* r) {
  surf::AskReq q;
  q.kind = surf::Ask::LastTurn;
  if (r->hasParam("round")) q.round = (size_t)r->getParam("round")->value().toInt();
  serve(r, q, false);
}

void trace(AsyncWebServerRequest* r) {
  surf::AskReq q;
  q.kind = surf::Ask::Trace;
  if (r->hasParam("turn")) q.arg = rowOf(r->getParam("turn")->value());
  serve(r, q, false);
}

void foldStatus(AsyncWebServerRequest* r) {
  surf::AskReq q;
  q.kind = surf::Ask::Fold;
  if (r->hasParam("chat")) q.chat = r->getParam("chat")->value().c_str();
  serve(r, q, true);
}

}  // namespace nimbus::net::e2web
