#include "provider_file_fetch.h"

#include <Arduino.h>
#include <WiFiClientSecure.h>

#include <cstdint>

#include "../../sys/agent_log.h"     // alog / alogf
#include "../../sys/net_util.h"      // tlsSetup / tlsClose
#include "../../sys/tls_arbiter.h"   // single-TLS work slot
#include "../store.h"                // store::mistralKey
#include "../files_subsystem.h"      // binaryWriteBegin / writeChunk / finishWrite
#include "nimbus/orch/capture.h"     // the address, the name, captureFitsCap + captureVerdict (host-tested)
#include "nimbus/orch/file_aids.h"   // join
#include "nimbus/orch/file_store.h"  // FileStore::validSegment + Limits

namespace agent {
namespace {

constexpr uint16_t    kTlsPort     = 443;
// Bound the fetch: the per-file cap (host-tested in nimbus::orch) so a runaway or
// hostile file can't stream forever, plus a generous-but-finite WiFi window.
constexpr size_t      kMaxFetchBytes = nimbus::orch::kProviderFileCapBytes;
constexpr uint32_t    kFetchTimeoutMs = 120000;

static bool before(uint32_t deadline) { return (int32_t)(millis() - deadline) < 0; }

// Streaming byte sink -> the open file session. Bounded; stops on a write error.
struct SinkCtx { size_t bytes = 0; bool writeErr = false; };
bool chunkSink(const uint8_t* d, size_t n, void* ctx) {
  SinkCtx* c = (SinkCtx*)ctx;
  if (!nimbus::orch::captureFitsCap(c->bytes, n, kMaxFetchBytes)) { c->writeErr = true; return false; }
  if (!agent::files::writeChunk(d, n)) { c->writeErr = true; return false; }
  c->bytes += n;
  return true;
}

// Bearer GET <host><path> streamed to `sink` - the shared download engine for
// provider-produced files (Mistral /v1/files/<id>/content, OpenAI
// /v1/containers/<cid>/files/<fid>/content - BOTH verified live 2026-08-08:
// raw bytes, 200, NO redirect; a 3xx is treated as failure). Mirrors
// src/sys/ota_update.cpp's httpsGetOnce: HTTP/1.0 + Connection: close, a small
// fixed read buffer, one wall-clock deadline. The caller holds the TLS work
// slot. `outExpected` = the Content-Length (SIZE_MAX when the server sent
// none); `outEof` = the body ended in a clean EOF (vs the deadline) - the
// caller uses both to refuse to register a TRUNCATED download as saved.
int httpsGetToSink(const char* host, const std::string& path, const std::string& key,
                   bool (*sink)(const uint8_t*, size_t, void*), void* ctx,
                   size_t* outExpected, bool* outEof, bool anthropicAuth = false) {
  if (outExpected) *outExpected = SIZE_MAX;
  if (outEof) *outEof = false;
  const uint32_t deadline = millis() + kFetchTimeoutMs;
  WiFiClientSecure client;
  tlsSetup(client);
  client.setHandshakeTimeout(12);
  client.setConnectionTimeout(15000);
  bool connected = false;
  for (int a = 0; a < 2 && !connected && before(deadline); a++) {
    if (connectHost(client, host, kTlsPort)) { connected = true; break; }
    tlsClose(client);
    if (a < 1) vTaskDelay(pdMS_TO_TICKS(400));
  }
  if (!connected) return 0;

  // Anthropic authenticates the Files API with x-api-key + version, not a Bearer
  // token; a managed-agent session's output files download with the Files and the
  // Managed Agents beta together (verified live 2026-10-22).
  String auth = anthropicAuth
                    ? (String("x-api-key: ") + key.c_str() +
                       "\r\nanthropic-version: " + nimbus::orch::kCaptureVersion +
                       "\r\nanthropic-beta: " + nimbus::orch::kCaptureBeta + "\r\n")
                    : (String("Authorization: Bearer ") + key.c_str() + "\r\n");
  String req = String("GET ") + path.c_str() + " HTTP/1.0\r\n" +
               "Host: " + host + "\r\n" + auth +
               "User-Agent: nimbus-fw\r\n" + "Connection: close\r\n\r\n";
  if (client.print(req) != req.length()) { tlsClose(client); return 0; }

  // Status line.
  int code = 0;
  String line;
  while (before(deadline)) {
    if (client.available()) { char c = client.read(); if (c == '\n') break; if (c != '\r') line += c; }
    else if (!client.connected() && !client.available()) break;
    else delay(2);
  }
  int sp = line.indexOf(' ');
  if (sp > 0 && (int)line.length() >= sp + 4) code = line.substring(sp + 1, sp + 4).toInt();

  // Read headers up to the blank line, capturing Content-Length - with
  // HTTP/1.0 + close it is the ONLY signal that separates a complete body from
  // a link drop mid-transfer.
  line = "";
  bool headersDone = false;
  while (!headersDone && before(deadline)) {
    if (client.available()) {
      char c = client.read();
      if (c == '\n') {
        if (line.length() == 0) { headersDone = true; }
        else {
          String low = line; low.toLowerCase();
          if (low.startsWith("content-length:") && outExpected) {
            long v = low.substring(15).toInt();
            if (v >= 0) *outExpected = (size_t)v;
          }
        }
        line = "";
      }
      else if (c != '\r') line += c;
    } else if (!client.connected() && !client.available()) break;
    else delay(2);
  }
  if (!headersDone) { tlsClose(client); return 0; }

  bool sinkOk = true;
  if (code == 200 && sink) {
    uint8_t buf[1024];
    while (before(deadline)) {
      int n = client.read(buf, sizeof(buf));
      if (n > 0) { if (!sink(buf, (size_t)n, ctx)) { sinkOk = false; break; } }
      else if (!client.connected() && !client.available()) {
        if (outEof) *outEof = true;   // server closed - body ended (vs deadline)
        break;
      }
      else delay(2);
    }
  }
  tlsClose(client);
  return sinkOk ? code : 0;
}

// The outcome line of a file that did not arrive.
std::string failed(std::string_view why) { return nimbus::orch::aids::detail::join({"[file FAILED: ", why, "]"}); }

}  // namespace

std::string captureProviderFile(const std::string& backend, const std::string& fileId,
                                const std::string& fileName, const std::string& project,
                                const std::string& nameHint, const std::string& tag,
                                const std::string& ownerNs) {
  if (fileId.empty()) return std::string();
  if (!files::available()) return failed("no SD card");

  // Where it is fetched, from the one table: every id that rides the request line is checked first (it carries the key).
  const nimbus::orch::CaptureSource from = nimbus::orch::captureSource(backend, fileId);
  if (!from.host) return *from.why ? failed(from.why) : std::string();
  const std::string key = (backend == "mistral" ? store::mistralKey() : backend == "openai" ? store::openaiKey()
                                                                                            : store::anthropicKey()).c_str();
  if (key.empty()) return failed("no provider key");

  std::string prj = project;
  if (prj.empty() || !nimbus::orch::FileStore::validSegment(
                          prj, nimbus::orch::FileStore::Limits{}.maxProjectLen))
    prj = "files";   // never lose a file to a missing/invalid project tag
  std::string name = nimbus::orch::captureName(nameHint, fileName, tag);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-SUB1: never over a file that is there. Two CSVs of one helper had one name, and the second replaced the first.
  for (unsigned n = 1; !files::absPath(prj, name).empty() && n < 100; ++n) name = nimbus::orch::captureName(nameHint, fileName, tag, n);
#endif

  std::string err;
  if (!files::binaryWriteBegin(prj, name, 0, ownerNs, err))
    return failed(files::refusalForHead(err));
  files::OpenWrite session;   // aborted if the download unwinds (L24)

  arbiter::WorkSlot slot(10000);
  if (!slot) {
    session.finished();
    files::finishWrite(false, err);            // discard the .part
    return failed("busy");
  }
  SinkCtx sc;
  size_t expected = SIZE_MAX;
  bool eof = false;
  const int code =
      httpsGetToSink(from.host, from.path, key, chunkSink, &sc, &expected, &eof, from.anthropic);
  slot.release();

  // A partial file registered as saved is a LIE the head then repeats to the
  // owner (prism v4.1 #9): the portable, host-tested verdict requires a clean EOF
  // (not the deadline) AND, when the server declared a Content-Length, an exact
  // byte match - plus HTTP 200, no write error, and a non-empty body.
  const nimbus::orch::CaptureVerdict v =
      nimbus::orch::captureVerdict(code, sc.bytes, expected, eof, sc.writeErr);
  session.finished();
  if (!files::finishWrite(v.ok, err)) return failed(v.ok ? files::refusalForHead(err) : v.reason);
  alogf("files: captured %s/%s (%u B) from %s file %s", prj.c_str(), name.c_str(),
        (unsigned)sc.bytes, backend.c_str(), fileId.c_str());
  return nimbus::orch::aids::detail::join({"[file saved: ", prj, "/", name, "]"});
}

}  // namespace agent
