#pragma once
// Host stand-in for ESPAsyncWebServer, only what the page routes (src/net/web_page.cpp) call: a request keeps the
// response it was sent, and wire() writes that response as the library puts it on the socket (HTTP/1.1, a chunked
// body for a filler), asking the filler for `offer` bytes at a time.
#include <Arduino.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using AwsResponseFiller = std::function<size_t(uint8_t*, size_t, size_t)>;
constexpr size_t RESPONSE_TRY_AGAIN = 0xFFFFFFFF;

class AsyncWebServerResponse {
 public:
  int code = 200;
  std::string type;
  std::vector<std::pair<std::string, std::string>> headers;
  AwsResponseFiller fill;      // a chunked response
  std::string body;            // a one-piece response
  bool addHeader(const char* name, const char* value, bool = true) {
    headers.emplace_back(name, value);
    return true;
  }
  std::string wire(size_t offer) const {
    std::string out = "HTTP/1.1 " + std::to_string(code) + " OK\r\nContent-Type: " + type + "\r\n";
    for (const auto& h : headers) out += h.first + ": " + h.second + "\r\n";
    if (!fill) return out + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    out += "Transfer-Encoding: chunked\r\n\r\n";
    std::vector<uint8_t> buf(offer);
    for (size_t at = 0;;) {
      const size_t n = fill(buf.data(), offer, at);
      if (n == RESPONSE_TRY_AGAIN) continue;
      char head[16];
      std::snprintf(head, sizeof head, "%x\r\n", (unsigned)n);
      out += head;
      out.append(reinterpret_cast<const char*>(buf.data()), n);
      out += "\r\n";
      at += n;
      if (!n) return out;
    }
  }
};

class AsyncWebParameter {
 public:
  std::string text;
  const std::string& value() const { return text; }
};

class AsyncWebServerRequest {
 public:
  std::map<std::string, AsyncWebParameter> query;   // what stands after the ? of the address
  bool hasParam(const char* name) const { return query.count(name) != 0; }
  const AsyncWebParameter* getParam(const char* name) const { return hasParam(name) ? &query.at(name) : nullptr; }
  std::unique_ptr<AsyncWebServerResponse> sent;   // what the route answered; null: it sent nothing
  AsyncWebServerResponse* beginChunkedResponse(const char* type, AwsResponseFiller fill) {
    auto* r = new AsyncWebServerResponse;
    r->type = type;
    r->fill = std::move(fill);
    return r;
  }
  AsyncWebServerResponse* beginResponse_P(int code, const char* type, const uint8_t* data, size_t len) {
    auto* r = new AsyncWebServerResponse;
    r->code = code;
    r->type = type;
    r->body.assign(reinterpret_cast<const char*>(data), len);
    return r;
  }
  void send(AsyncWebServerResponse* r) { sent.reset(r); }
};
