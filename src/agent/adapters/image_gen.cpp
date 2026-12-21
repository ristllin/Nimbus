#include "image_gen.h"

#include <WiFiClientSecure.h>

#include "nimbus/orch/image_gen.h"   // portable wire builder (single source of truth)
#include "nimbus/orch/seam_meter.h"   // the paid-call gate and the meter (monthly spend ceiling)
#include "../../sys/net_util.h"      // tlsSetup / tlsClose
#include "../../sys/tls_arbiter.h"   // single-TLS arena
#include "../store.h"
#include "../provider_gate.h"         // the one per-provider park (lane K2)
#include "../../sys/agent_log.h"
#include "b64_stream.h"              // shared base64 socket->file stream decoder

namespace agent {
namespace imagegen {

bool available() { return store::hasOpenaiKey(); }

// An image the provider billed: its reported usage when the answer holds one, else the
// per-image price at the requested quality (lane DEF; lane QW4: also a request sent with
// no answer, which the provider may well have generated and billed).
static void meterImageAt(const char* model, const char* quality, const char* usage) {
  const char* m = (model && *model) ? model : "gpt-image-1";
  const char* q = (quality && *quality) ? quality : (strcmp(m, "gpt-image-1") == 0 ? "low" : "");
  nimbus::orch::meterImage("openai", m, q, usage);
}

uint8_t* generateToBuffer(const String& prompt, const char* model, const char* size,
                          const char* quality, size_t& outLen, String& errOut, bool& account) {
  outLen = 0;
  account = false;
  if (prompt.length() == 0) { errOut = "empty prompt"; return nullptr; }
  // At the monthly spend ceiling no image is generated (before the key, the buffer and
  // the TLS slot: the refusal costs nothing).
  if (!nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::ImageGen)) {
    account = true;
    errOut = nimbus::orch::kSpendFrozenError;
    alog("imagegen: refused - monthly spend ceiling reached");
    return nullptr;
  }
  const String key = store::openaiKey();
  if (key.length() == 0) { account = true; errOut = "no OpenAI key"; return nullptr; }
  // The one per-provider park: a provider out of credit, with a rejected key, or paused
  // (by the owner or the ceiling) is not asked.
  const nimbus::orch::ParkVerdict gv = gate::check("openai", nimbus::orch::PaidSeam::ImageGen, key);
  if (!gv.open) {
    account = true;
    errOut = gate::words("openai", gv);
    alogf("imagegen: refused - %s", errOut.c_str());
    return nullptr;
  }

  const std::string body = nimbus::orch::imageGenRequestBody(
      std::string(prompt.c_str()), model ? std::string(model) : std::string(),
      size ? std::string(size) : std::string(),
      quality ? std::string(quality) : std::string());

  // The whole image decodes into PSRAM - never the ~266 KB internal heap, and never
  // the SD during the read (see the header). Allocate before the TLS so a failure
  // here costs no provider call.
  uint8_t* buf = (uint8_t*)ps_malloc(kGenMaxBytes);
  if (!buf) {
    gate::handBack("openai");
    errOut = "out of memory";
    alog("imagegen: ps_malloc failed");
    return nullptr;
  }

  arbiter::WorkSlot slot(10000);
  if (!slot) {
    gate::handBack("openai");
    free(buf);
    errOut = "device busy";
    alog("imagegen: arbiter busy");
    return nullptr;
  }
  WiFiClientSecure c;
  tlsSetup(c);
  c.setHandshakeTimeout(12);
  // Generation is slow server-side (gpt-image-1 can take 30-90 s) THEN a multi-MB
  // base64 download - ride ONE generous wall clock over connect + I/O so a half-open
  // NAT can't wedge the turn. MUST run on the turn task (tg_poll), never AsyncTCP.
  const uint32_t deadline = millis() + 120000;
  c.setConnectionTimeout(120000);
  const char* host = "api.openai.com";
  bool connected = false;
  for (int a = 0; a < 3 && !connected && (int32_t)(millis() - deadline) < 0; a++) {
    if (connectHost(c, host, 443)) { connected = true; break; }
    tlsClose(c);
    if (a < 2) vTaskDelay(pdMS_TO_TICKS(400));
  }
  if (!connected) { free(buf); slot.release(); errOut = "connect failed"; alogf("imagegen: connect failed heap=%u", ESP.getFreeHeap()); return nullptr; }

  c.printf("POST /v1/images/generations HTTP/1.0\r\n");
  c.printf("Host: %s\r\n", host);
  c.printf("Authorization: Bearer %s\r\n", key.c_str());
  c.print("Content-Type: application/json\r\n");
  c.printf("Content-Length: %u\r\n", (unsigned)body.length());
  c.print("Connection: close\r\n\r\n");
  c.print(body.c_str());

  char line[512];
  auto readLine = [&](char* b, int cap) -> int {
    int i = 0;
    while ((int32_t)(millis() - deadline) < 0 && i < cap - 1) {
      if (c.available()) { char ch = c.read(); if (ch == '\n') break; if (ch != '\r') b[i++] = ch; }
      else if (!c.connected()) break;
      else vTaskDelay(1);
    }
    b[i] = 0; return i;
  };
  int status = 0;
  if (readLine(line, sizeof(line)) > 0) { const char* sp = strchr(line, ' '); if (sp) status = atoi(sp + 1); }
  while (readLine(line, sizeof(line)) > 0) { /* skip headers */ }
  if (status < 200 || status >= 300) {
    char errb[200] = {}; int n = 0;
    while ((int32_t)(millis() - deadline) < 0 && n < (int)sizeof(errb) - 1 && (c.available() || c.connected())) {
      if (c.available()) errb[n++] = c.read(); else vTaskDelay(1);
    }
    free(buf); tlsClose(c); slot.release();
    gate::noteAnswer("openai", nimbus::orch::PaidSeam::ImageGen, key, status, errb);
    if (status == 0) meterImageAt(model, quality, nullptr);   // sent, no answer: counted (CUM-776)
    account = status == 401 || status == 402 || status == 403;
    errOut = "HTTP " + String(status);
    alogf("imagegen: HTTP %d: %.140s", status, errb);
    return nullptr;
  }
  gate::noteAnswer("openai", nimbus::orch::PaidSeam::ImageGen, key, status, "");

  // Body is {"created":..,"data":[{"b64_json":"<base64 png>"}], ...} - find the key
  // TOLERANT of whitespace after the colon (compact and pretty JSON differ), then
  // decode the value into PSRAM.
  size_t total = 0;
  bool clean = false;
  String head;
  while ((int32_t)(millis() - deadline) < 0 && head.length() < 2048) {
    if (c.available()) head += (char)c.read();
    else if (!c.connected()) break;
    else { vTaskDelay(1); continue; }
    int k = head.indexOf("\"b64_json\"");
    if (k < 0) continue;
    int colon = head.indexOf(':', k + 10);
    if (colon < 0) continue;                    // need more bytes: colon not read yet
    int q = head.indexOf('"', colon + 1);       // opening quote of the value
    if (q < 0) continue;                         // need more bytes: value quote not read yet
    total = b64decodeToBuffer(c, buf, kGenMaxBytes, head.substring(q + 1), deadline, clean);
    break;
  }
  // Lane DEF: a 2xx is a billed image. Its usage object follows the image data (read the
  // short rest of the body), else it may have come before it; with none, the per-image
  // price at the requested quality counts.
  String rest;
  while (clean && (int32_t)(millis() - deadline) < 0 && rest.length() < 1024) {
    if (c.available()) rest += (char)c.read();
    else if (!c.connected()) break;
    else vTaskDelay(1);
  }
  tlsClose(c);
  slot.release();
  {
    const String& src = rest.indexOf("\"usage\"") >= 0 ? rest : head;
    const int u = src.indexOf("\"usage\"");
    const int brace = u >= 0 ? src.indexOf('{', u) : -1;
    meterImageAt(model, quality, brace >= 0 ? src.c_str() + brace : nullptr);
  }
  if (total == 0) {
    free(buf);
    errOut = "no image data in response";
    // Log the response head so an unexpected shape is diagnosable without a reflash.
    alogf("imagegen: no b64_json; head=%.180s", head.c_str());
    return nullptr;
  }
  if (!clean) {
    free(buf);
    errOut = (total >= kGenMaxBytes) ? "image too large" : "image download truncated";
    alogf("imagegen: incomplete decoded=%u clean=0 (cap=%u)", (unsigned)total, (unsigned)kGenMaxBytes);
    return nullptr;
  }
  outLen = total;
  alogf("imagegen: decoded %u bytes (PSRAM)", (unsigned)total);
  return buf;   // caller writes it to SD under a brief lock, then free()s it
}

}  // namespace imagegen
}  // namespace agent
