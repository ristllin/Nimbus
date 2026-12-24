#include "transport_tls.h"

#include <esp_memory_utils.h>   // esp_ptr_dma_capable: which bodies encrypt in place
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include "../sys/agent_log.h"
#include "../sys/heap_watch.h"   // failed-allocation count, local-minimum monitor
#include "../sys/link_time.h"    // lane RB-M2: per-phase bench marks (test builds only; empty otherwise)
#ifdef NIMBUS_TEST
#include "../sys/crash_report.h"   // testPanicPoint (L39 crash-forensics legs)
#endif
#include "../sys/net_util.h"
#include "../sys/poll_watch.h"   // lane TGSTALL: a turn's socket waits are the poll task's beats
#include "../sys/ps_json.h"
#include "../sys/tls_arbiter.h"
#include "agent_config.h"
#include "nimbus/exchange_trace.h"   // the traced exchange: one line on every path
#include "nimbus/fault.h"
#include "nimbus/harness/long_answer.h"   // lane E2-BIG1: an answer over the limit keeps what the model said
#include "nimbus/harness/test_answer_transport.h"   // the bench's scripted answer (test builds)
#include "nimbus/orch/spend_guard.h"   // noteHttpDateHeader - a time base without NTP (lane QW4)
#include "nimbus/orch/key_owner.h"     // lane E2-Z74: the documented key-owner headers (RAM, never logged)
#include "connectors.h"
#include "store.h"

// The device HttpTransport - the socket mechanics that used to live inside each
// provider adapter's antRequestCore/requestCore/mistralRequestCore/custRequest,
// now in ONE place behind the portable seam. Behavior preserved verbatim:
//
//   - tls_arbiter work-slot around the whole exchange (10 s acquire; busy =>
//     transport failure - the pre-split adapters' -1 and 0 returns were both
//     "network" at every call site, so they collapse into status 0 here).
//   - tlsSetup (CA bundle vs setInsecure) + 12 s handshake bound + 3x connect
//     retry with a 400 ms settle (rapid consecutive handshakes to the same host
//     intermittently fail; a fresh socket clears it). Plain-HTTP requests (the
//     custom http:// endpoint) use WiFiClient and a normal stop(); TLS gets the
//     RST-close (no lingering TIME_WAIT PCBs - see net_util.h).
//   - HTTP/1.0 + Connection: close => Content-Length framing, NO chunked
//     encoding to decode (none of the pre-split adapters ever handled chunks).
//   - The request body arrives as ONE contiguous string (never chunked
//     serialization: per-chunk TLS records + lwIP pbufs collapsed internal heap
//     30 KB -> 5 KB, measured live) and goes out as 4,096 B slices of it - the
//     record size the TLS client cuts one big write into anyway, so the wire is
//     unchanged, but a failure now says how many bytes left ("after N of M"),
//     where one write reported "0/M" after an unknown number of records. The
//     string's storage is PSRAM-backed on this firmware: main.cpp calls
//     heap_caps_malloc_extmem_enable(128), so any malloc >=128 B spills to PSRAM.
//   - Every exchange that took the slot writes exactly one trace line on every
//     path out (nimbus/exchange_trace.h): heap at four phases, fail=, af=, min=.
//   - The response body is read whole into out.body (same PSRAM spill) and
//     filter-parsed by the PORTABLE side - the pre-split code stream-parsed off
//     the socket; the trade is one PSRAM-resident copy of the response for a
//     host-testable wire layer. A 256 KB cap bounds a runaway body (the parse
//     then fails clean on the truncated JSON - same failure class as the old
//     read-deadline truncation).
namespace agent {

namespace {

// RB-G0: below this bound a request's timeout covers its whole exchange (see exec).
constexpr uint32_t kShortBoundMs = 12000;
// What is left of a short bound since `startMs` (at least 1 ms, so a late slot still fails
// fast instead of waiting a default).
uint32_t shortBoundLeft(uint32_t boundMs, uint32_t startMs) {
  const uint32_t spent = millis() - startMs;
  return spent >= boundMs ? 1 : boundMs - spent;
}

#ifdef NIMBUS_TEST
// Bench A10 (test images only): which suite each provider host negotiates and where its TLS
// record buffer sits. esp-aes encrypts a record from that buffer by DMA, and an output buffer
// that is in PSRAM and not cache-line aligned bounces through one MALLOC_CAP_DMA chunk of
// min(1,600 B, the record) per record (esp_aes_dma_core.c esp_aes_process_dma_ext_ram):
// "outMsg=psram+13" on a host means every record of its upload allocates from the DMA pool.
struct TlsPeek : WiFiClientSecure {
  static void log(WiFiClientSecure& c, const char* host) {
    const auto member = &TlsPeek::sslclient;
    sslclient_context* ctx = (c.*member).get();
    if (!ctx) return;
    mbedtls_ssl_context* ssl = &ctx->ssl_ctx;
    const unsigned char* out = ssl->MBEDTLS_PRIVATE(out_msg);
    const char* where = esp_ptr_external_ram(out) ? "psram" : (esp_ptr_dma_capable(out) ? "dma" : "internal");
    alogf("transport: tls %s suite=%s expansion=%d maxOut=%d outMsg=%s+%u", host, mbedtls_ssl_get_ciphersuite(ssl),
          mbedtls_ssl_get_record_expansion(ssl), mbedtls_ssl_get_max_out_record_payload(ssl), where,
          (unsigned)((uintptr_t)out & 63));
  }
};
#endif

constexpr size_t kMaxResponseBody = 256 * 1024;
// The streaming path bounds the RETAINED document instead (the old whole-body path
// had kMaxResponseBody): nimbus::heapwatch::kMaxRetainedBytes and retainedTooLarge()
// in nimbus/exchange_trace.h, host-tested there.

// A read-only Arduino Stream over a Client whose read() BLOCKS until a byte is
// available or the connection truly closes / the deadline passes - so ArduinoJson
// can stream-parse a TLS response without mistaking a momentary socket stall for
// end-of-input (a bare WiFiClient::read() returns -1 immediately when idle).
class BlockingClientReader : public Stream {
 public:
  BlockingClientReader(Client* c, uint32_t deadline) : c_(c), deadline_(deadline) {}
  int available() override { return c_->available(); }
  int peek() override { return c_->peek(); }
  int read() override {
    for (;;) {
      int v = c_->read();
      if (v >= 0) return v;
      if (!c_->connected() && c_->available() == 0) return -1;  // real EOF
      if ((int32_t)(millis() - deadline_) >= 0) return -1;      // timed out (wrap-safe)
      nimbus::pollwatch::beat("provider read");
      delay(1);
    }
  }
  size_t write(uint8_t) override { return 0; }  // read-only sink
 private:
  Client* c_;
  uint32_t deadline_;
};

// One "Name: value" header line -> the caller's error-header capture, when it
// asked for this one (the shared rule in http.h: error status + name prefix). The
// rule is checked on the raw line first, so a healthy response allocates nothing.
void keepErrHeader(const HttpRequest& req, int code, const String& line) {
  if (!wantsErrHeader(req, code, line.c_str())) return;
  const int colon = line.indexOf(':');
  if (colon <= 0) return;
  String value = line.substring(colon + 1);
  value.trim();
  captureErrHeader(req, code, std::string(line.c_str(), size_t(colon)),
                   std::string(value.c_str()));
}

using nimbus::heapwatch::ExchangeTrace;
using nimbus::heapwatch::HeapSample;
using nimbus::heapwatch::Stage;

// Lane W: one durable line for a large body's upload, rate-limited (exchange_trace.h
// upLineDue). noinline (lane STACK): its string stays out of execCore's frame.
__attribute__((noinline)) void logUpload(const ExchangeTrace& t) {
  static uint32_t lastUpMs = 0;   // exchanges are serialized (one TLS work slot)
  const uint32_t now = millis();
  if (!nimbus::heapwatch::upLineDue(t, now, lastUpMs)) return;
  lastUpMs = now ? now : 1;
  alogf("%s", nimbus::heapwatch::upLine(t).c_str());
}

HeapSample sampleHeap() {
  return HeapSample{
      (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
      (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)};
}

// The socket phases of one exchange, driven by nimbus::heapwatch::runExchange (the
// portable sequencer that records where an exchange stopped). Behavior per phase is
// the pre-trace transport's, verbatim, except the body write: 4,096 B slices.
struct TlsIo {
  const HttpRequest& req;
  Client* client;
  WiFiClientSecure& tls;
  WiFiClient& plain;
  HttpResponse* out;
  JsonDocument* doc;
  const JsonDocument* filter;
  uint32_t deadline;   // F25: the WHOLE operation (connect retries + I/O) rides one clock
  std::string parseWhy;   // the parser's reason when readBody() fails
  std::string tooLarge;   // set when the body parsed whole but was over the retained cap
  uint8_t* slice = nullptr;   // R1: one PSRAM slice buffer a spliced/external body is encoded into
  uint32_t pacedMs = 0;       // time spent waiting for internal headroom between slices
  uint32_t bodyStartMs = 0;   // lane W: when the first body slice started, and the last one ended
  uint32_t bodyEndMs = 0;

  ~TlsIo() {
    free(slice);
    if (pacedMs) alogf("transport: %s%s paced %u ms for internal headroom", req.host.c_str(), req.path.c_str(),
                       (unsigned)pacedMs);
  }

  // R1 (http.h paceSlice): let the TCP window drain before the next slice when the
  // pool is short, instead of failing an allocation mid-body. THE POOL IS THE
  // DMA-CAPABLE ONE (photo-DMA regression): the record's own 1,600 B esp-aes
  // chunks and the TCP pbufs allocate from MALLOC_CAP_DMA, while a fragmented
  // heap's INTERNAL readings are carried by the ~7.6 KB of free internal memory
  // above SOC_DMA_HIGH that DMA cannot reach - waiting on that reading starved
  // the chunks the slices themselves needed (bench unit L, the 21.5 KB photo
  // leg: internal largest 7,156 B steady while the DMA pool fragmented below
  // 1,600 B and every esp-aes chunk alloc failed). A drain shows in FREE even
  // where the largest never moves, and the cap scales with the body.
  void paceForHeadroom() {
    auto largest = [] { return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_8BIT); };
    auto free8 = [] { return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_8BIT); };
    auto sleep = [](uint32_t ms) {
      nimbus::pollwatch::beat("provider write");
      vTaskDelay(pdMS_TO_TICKS(ms));
    };
    paceSlice(pacedMs, paceCapForBody(req.timeoutMs, bodyLength(req)), kDmaChunkFloor,
              SliceIo{largest, free8, sleep, [this] { return expired(); }});
  }

  bool expired() const { return (int32_t)(millis() - deadline) >= 0; }
  void close() { if (req.tls) tlsClose(tls); else plain.stop(); }
  HeapSample sample() { return sampleHeap(); }

  // 3x connect with a 400 ms settle (rapid consecutive handshakes to the same host
  // intermittently fail; a fresh socket clears it). The dial names the client by its real
  // type: through `client` (a Client*) it reached the overload that cannot carry the host,
  // and every provider handshake went out with no SNI (lane SNI). A short bound has time for one
  // try (the check of a reply), so it goes on only from a session that was answered a moment ago (tls_resume.h, GoOn).
  bool connect() {
    const nimbus::tlsresume::GoOn goOn{true, req.timeoutMs < kShortBoundMs};
    for (int a = 0; a < 3 && !expired(); a++) {
      nimbus::pollwatch::beat("provider connect");
      const int ok = req.tls ? connectHost(tls, req.host.c_str(), req.port, nimbus::net::kKeepTimeout, goOn)
                             : connectHost(plain, req.host.c_str(), req.port);
#ifdef NIMBUS_TEST
      if (ok && req.tls) TlsPeek::log(tls, req.host.c_str());
#endif
      if (ok) return true;
      close();
      if (a < 2) vTaskDelay(pdMS_TO_TICKS(400));
    }
    return false;
  }

  // Request head (HTTP/1.0 + close => Content-Length framing, no chunking). Both
  // write results are CHECKED: a short write used to read as "no response" after the
  // server waited forever for the announced Content-Length.
  bool writeHead() {
    LINKTIME_MARK(conn);   // lane RB-M2 (test builds): the handshake ended; the head goes out next
    String head = String(req.method.c_str()) + " " + req.path.c_str() + " HTTP/1.0\r\n" +
                  "Host: " + req.host.c_str() + "\r\n";
    for (const auto& h : req.headers)
      head += String(h.first.c_str()) + ": " + h.second.c_str() + "\r\n";
    head += "Content-Length: " + String((unsigned)bodyLength(req)) + "\r\nConnection: close\r\n\r\n";
    const bool ok = client->print(head) == head.length();
    LINKTIME_MARK(head);
    return ok;
  }

  // One body slice (the sequencer passes 4,096 B: the record size the TLS client
  // already cuts a big write into, so no small records and no chunked serialization).
  // The TLS client returns 0 on any hard error after an unknown number of records,
  // so slicing is what lets the failure say how many bytes went out.
  size_t writeBody(size_t off, size_t want) {
#ifdef NIMBUS_TEST
    if (off == 0) nimbus::crash::testPanicPoint();   // L39: an armed panic lands here, before any body byte
#endif
    nimbus::pollwatch::beat("provider write");
    if (off == 0) bodyStartMs = millis();
    if (off > 0) paceForHeadroom();
    const size_t wrote = writeSlice(off, want);
    bodyEndMs = millis();
    return wrote;
  }

  // One slice onto the socket (writeBody's write, after its pacing).
  size_t writeSlice(size_t off, size_t want) {
    // In place only when the AES engine can read the bytes directly (a plain body
    // in internal DMA-capable memory, the ordinary small request): zero copies.
    // Everything else - a spliced body (the photo's PSRAM copy) or a body string
    // the >=128 B PSRAM spill parked outside - is encoded through ONE PSRAM
    // slice buffer, so a 2 MB album costs 4 KB of working memory, never
    // internal heap (R1: the per-record AES chunks that bounce such bytes through
    // DMA buffers are transient and small, and the pacing below holds room for
    // them).
    if (req.splices.empty() && esp_ptr_dma_capable(req.body.data()))
      return client->write((const uint8_t*)req.body.data() + off, want);
    if (want > nimbus::heapwatch::kBodySliceBytes) want = nimbus::heapwatch::kBodySliceBytes;
    if (!slice) slice = (uint8_t*)heap_caps_malloc(nimbus::heapwatch::kBodySliceBytes, MALLOC_CAP_SPIRAM);
    if (!slice) return 0;   // no PSRAM for the slice: the body fails "after N of M", typed by the caller
    const size_t n = bodyRead(req, off, slice, want);
    return n ? client->write(slice, n) : 0;
  }

  // Status line: "HTTP/1.0 200 ...".
  int readStatus() {
    String status;
    while (!expired()) {
      if (client->available()) { char c = client->read(); if (c == '\n') break; if (c != '\r') status += c; }
      else if (!client->connected() && !client->available()) break;
      else { nimbus::pollwatch::beat("provider read"); delay(2); }
    }
    LINKTIME_MARK(status);
    int code = 0;
    int sp = status.indexOf(' ');
    if (sp > 0 && (int)status.length() >= sp + 4) code = status.substring(sp + 1, sp + 4).toInt();
    return code;
  }

  // Skip headers up to the blank line. An error response keeps the headers the
  // caller asked for (HttpRequest::errHeaders, e.g. a 429's x-ratelimit-* quota
  // window); a healthy response keeps nothing.
  bool readHeaders(int code) {
    String line;
    while (!expired()) {
      if (client->available()) {
        char c = client->read();
        if (c == '\n') {
          if (line.length() == 0) { LINKTIME_MARK(hdrs); return true; }
          keepErrHeader(req, code, line);
          // Lane QW4 round 3: the server's date stands in for a clock that never set (no
          // NTP), so the monthly spend ceiling still rolls its month.
          if (req.tls && line.length() > 5 && strncasecmp(line.c_str(), "Date:", 5) == 0 &&
              nimbus::orch::trustedDateHost(req.host))
            nimbus::orch::noteHttpDateHeader(line.c_str() + 5, millis());
          // Lane E2-Z74: the organization / workspace a documented provider names for the
          // key this request carried, kept in RAM for the Models page (one compare elsewhere).
          if (req.tls) nimbus::orch::keyowner::noteResponseHeader(req.host, req.headers, line.c_str(), line.length());
          line = "";
        }
        else if (c != '\r') line += c;
      } else if (!client->connected() && !client->available()) return false;
      else { nimbus::pollwatch::beat("provider read"); delay(2); }
    }
    return false;
  }

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-BIG1: a model's answer over the limit keeps what the model said: its longest strings are shortened.
  bool readAnswer() {
    uint8_t buf[512];
    LongAnswer answer(out->body, kMaxResponseBody);
    bool room = true;
    while (room && !expired()) {
      const int n = client->read(buf, sizeof(buf));
      if (n > 0) room = answer.add((const char*)buf, (size_t)n);
      else if (!client->connected() && !client->available()) break;
      else { nimbus::pollwatch::beat("provider read"); delay(2); }
    }
    out->tooLong = !room || answer.shortened();
    out->arrived = answer.arrived();
    return true;
  }
#endif

  bool readBody() {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    if (!doc && req.shortenTexts) return readAnswer();
#endif
    if (!doc) {
      uint8_t buf[512];
      while (!expired() && out->body.size() < kMaxResponseBody) {
        int n = client->read(buf, sizeof(buf));
        if (n > 0) out->body.append((const char*)buf, (size_t)n);
        else if (!client->connected() && !client->available()) break;
        else { nimbus::pollwatch::beat("provider read"); delay(2); }
      }
      return true;
    }
    // STREAMING filter-parse off the socket. The parser pulls bytes as it goes
    // (draining lwIP RX pbufs continuously) and stores ONLY the filter-retained
    // fields - the fat response body never fully resides, so any response size is
    // safe on the ~47 K internal-heap budget.
    uint32_t heapBefore = ESP.getFreeHeap();
    BlockingClientReader rdr(client, deadline);
    // ArduinoJson reads a Stream one byte at a time through readBytes(), which retries
    // read() in a busy loop for Stream's own timeout (1 s by default) once read() reports
    // the end. read() above already waits (yielding) until a byte, the end or the deadline,
    // so that second wait could only spin the poll task without yielding. It is reached
    // only when the parser asks for a byte past the end of the input: a truncated or
    // early-closed response, or an empty body. A complete document is never read past its
    // closing brace (checked with a host probe against ArduinoJson 7.4.3, this filter and
    // nesting limit). So this removes a 1 s spin per cut-off or empty response, not per
    // response (lane TGSTALL).
    rdr.setTimeout(0);
    DeserializationError derr =
        deserializeJson(*doc, rdr, DeserializationOption::Filter(*filter),
                        DeserializationOption::NestingLimit(kResponseNestingLimit));
    // A parse break is NOT cosmetic: ArduinoJson keeps whatever it read before the
    // break, so without this the caller cannot tell a truncated response from a
    // complete one and happily uses the fragment. EmptyInput is excluded so an empty
    // 200/204 behaves like the host path, which skips the parse entirely.
    if (derr && derr.code() != DeserializationError::EmptyInput) {
      parseWhy = derr.c_str();
      alogf("transport: stream-parse %s (heap %u->%u)", derr.c_str(),
            (unsigned)heapBefore, (unsigned)ESP.getFreeHeap());
      return false;
    }
    // Guard against unbounded retained fields (hostile/buggy provider): the
    // filter keeps only small fields, but bound what it kept. Measured as the kept
    // document's serialized size (ArduinoJson 7's memoryUsage() always returns 0).
    // Named, never silent: a 2xx the device could not hold used to read as an
    // empty answer (a "stalled" round, a job polled forever); wire::exchange
    // turns the error text into a transport failure the step can classify. The
    // exchange itself completed, so the trace keeps fail=none.
    if (!derr) {
      const size_t kept = measureJson(*doc);
      tooLarge = nimbus::heapwatch::retainedTooLarge(kept);
      if (!tooLarge.empty()) {
        alogf("transport: retained %u B over cap -> drop", (unsigned)kept);
        doc->clear();
      }
    }
    return true;
  }
};

class TlsTransport : public HttpTransport {
 public:
  bool exec(const HttpRequest& req, HttpResponse& out, std::string& err) override {
    out.status = execCore(req, &out, nullptr, nullptr, err);
    return out.status != 0;
  }

  // Size-transparent JSON exec - STREAM-parse the response off the socket into
  // `doc` through `filter`. Only the filter-retained fields are stored; the fat
  // body (a big connector-write response) never fully resides in RAM. This is the
  // core crash fix for heavy connector writes.
  int execJson(const HttpRequest& req, JsonDocument& doc, const JsonDocument& filter,
               std::string& err) override {
    return execCore(req, nullptr, &doc, &filter, err);
  }

 private:
  // ONE core exchange. When `doc` is set the body is stream-parsed off the socket
  // into it through `filter` (size-transparent); otherwise the whole body is read
  // into out->body (legacy path, kept for any non-JSON caller). Returns the HTTP
  // status (0 on transport failure, with `err` set).
  int execCore(const HttpRequest& req, HttpResponse* out, JsonDocument* doc,
               const JsonDocument* filter, std::string& err) {
    err.clear();
    if (out) { out->status = 0; out->body.clear(); }
    if (doc) doc->clear();

    // FAULT provider (TEST-only; active() is constant-false in production):
    // simulate a total LLM-provider outage - the exact "no response" a dead
    // network produces - for every direct LLM API host (openai / anthropic /
    // mistral / the probed Z.ai base), so Telegram keeps working and the
    // failure path's owner-visible messages remain observable by HIL. The host
    // list lives in nimbus::fault::providerOutageHost so a provider added
    // later joins the seam in one place (bench D01, v5-28813029: Z.ai was
    // missing here and the dream failed over instead of failing).
    if (nimbus::fault::active(nimbus::fault::PROVIDER) &&
        nimbus::fault::providerOutageHost(req.host.c_str(), agent::store::zaiBase().c_str())) {
      err = "no response";
      return 0;
    }

    // RB-G0: a request with a short bound (the truth probe's 8 s) spends it on the whole
    // exchange, the wait for a work slot and the handshake included; a provider request
    // (30 s and more) keeps the 10 s slot wait and 12 s handshake and its full read window.
    const uint32_t startMs = millis();
    const bool shortBound = req.timeoutMs < kShortBoundMs;
    arbiter::WorkSlot slot(shortBound ? req.timeoutMs : 10000);   // a guard: an exception unwinding below gives it back (L24)
    if (!slot) { err = "tls work-slot busy"; return 0; }
    const uint32_t leftMs = shortBound ? shortBoundLeft(req.timeoutMs, startMs) : req.timeoutMs;

    // The exchange trace (heap F1): ONE line on every path out of here, with the
    // internal heap at four phase boundaries (free/largest; divergence =
    // fragmentation, a drop at `conn` = the handshake's cost, a drop that survives
    // `done` = memory kept per request), where it stopped (fail=), the failed
    // allocations of any task during it (af=), and its local minimum free (min=,
    // monitored only inside the slot: one global monitor, serialized by it).
    ExchangeTrace trace;
    trace.host = req.host.c_str();
    trace.path = req.path.c_str();
    trace.body = (uint32_t)bodyLength(req);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    trace.question = req.method == "GET";
#endif
    trace.pre = sampleHeap();
    trace.atMs = millis();
    LINKTIME_BEGIN(trace.atMs);
    const uint32_t afStart = nimbus::heapwatch::allocFails();
    const bool monitored = nimbus::heapwatch::monitorStart();
    nimbus::heapwatch::tlsIoBegin("transport");
    // The heap monitor and the TLS I/O mark end in finish; until it runs (a failed
    // allocation before the exchange starts), this undoes them on the way out.
    struct Marks {
      bool monitored, open = true;
      ~Marks() {
        if (!open) return;
        nimbus::heapwatch::tlsIoEnd();
        nimbus::heapwatch::monitorStop(monitored);
      }
    } marks{monitored};

    // CUM-404 v2: without allocation evidence, a failure reads as MEMORY pressure only
    // when this exchange BEGAN below the handshake's largest-block need (the same
    // floor the chat gate uses). Enough contiguous memory to start means a connect /
    // write / parse failure is a genuine network or provider error that MUST still
    // fail over (CUM-41 ladder) and be reported honestly - the CYD/freenove keeps its
    // largest internal block near the floor (a persistent ~5 KB DMA bounce buffer),
    // and sampling at the failure turned every provider outage into a fake "low
    // memory". With evidence (a failed allocation during the exchange) the failure is
    // memory-caused whatever the block was at the start (heap F4).
    const bool startedStarved = trace.pre.largest < (uint32_t)ORCH_TURN_MIN_LARGEST_BLOCK;

    WiFiClient plain;
    WiFiClientSecure tls;
    Client* client;
    if (req.tls) {
      tlsSetup(tls);
      tls.setHandshakeTimeout(shortBound ? (leftMs + 999) / 1000 : 12);   // bound a failed handshake; retry below
      // F25: setTimeout() is a NO-OP on this client (it writes Stream::_timeout,
      // which NetworkClientSecure never reads - the socket ran at the hardcoded
      // 30 s default). setConnectionTimeout() is the real API: it drives
      // SO_RCVTIMEO/SO_SNDTIMEO so a half-open NAT read can't hang past this.
      tls.setConnectionTimeout(leftMs);
      client = &tls;
    } else {
      plain.setConnectionTimeout(leftMs);
      client = &plain;
    }
    TlsIo io{req, client, tls, plain, out, doc, filter, millis() + leftMs, {}, {}};

    const int code = nimbus::heapwatch::tracedExchange(io, trace, [&](ExchangeTrace& t) {
      marks.open = false;
      io.close();
      nimbus::heapwatch::tlsIoEnd();
      t.minFree = nimbus::heapwatch::monitorStop(monitored);
      t.durMs = millis() - t.atMs;
      // Lane RB-M2 (test builds): the bench record is complete before the slot is free.
      LINKTIME_SET(body0, io.bodyStartMs);
      LINKTIME_SET(body1, io.bodyEndMs);
      LINKTIME_SET(paced, io.pacedMs);
      LINKTIME_SET(done, t.atMs + t.durMs);
      LINKTIME_END();
      slot.release();
      t.af = nimbus::heapwatch::allocFails() - afStart;
      t.done = sampleHeap();
      // Lane W: the upload and the pacing inside it, the two terms a round's time fit
      // predicts (the heaptrace line's last fields; the durable line for a large body).
      t.wms = io.bodyEndMs - io.bodyStartMs;
      t.pms = io.pacedMs;
      // Forensic window (heap F1.5): a healthy exchange's trace stays in the RAM ring and
      // serial; a failed one, one with a failed allocation, or one that took internal
      // memory near its floor is durable evidence.
      alogLevelf(t.abnormal() ? nimbus::errlog::Level::Warn : nimbus::errlog::Level::Info, "%s",
                 t.line().c_str());
      logUpload(t);
    });

    if (trace.fail != Stage::None) {
      nimbus::heapwatch::FailRecord last;
      const bool haveLast = trace.af && nimbus::heapwatch::lastFail(last);
      err = nimbus::heapwatch::stageError(trace, io.parseWhy.c_str(), haveLast ? &last : nullptr,
                                          startedStarved);
    } else if (!io.tooLarge.empty()) {
      err = io.tooLarge;   // a whole 2xx the device could not hold: wire::exchange types it
    }
    if (code <= 0) return 0;
    if (out) out->status = code;
    return code;
  }
};

}  // namespace

HttpTransport& deviceTransport() {
#if defined(NIMBUS_TEST)
  // The bench's scripted provider answer (PROVFAULT) answers at the transport's
  // seat: under the RouterTap the cumulo head holds over this transport, inside the
  // wire's resend loop, so a scripted refusal walks the production path - the clamp
  // 402 resends once capped, and no scripted answer can bypass that machinery the
  // way the old wire-level override did (lane CLAMP, bench row S10).
  static TlsTransport real;
  static agent::TestAnswerTransport scripted(&real);
  return scripted;
#else
  static TlsTransport t;
  return t;
#endif
}

providers::ProviderDeps deviceProviderDeps() {
  providers::ProviderDeps pd;
  pd.http = &deviceTransport();
  pd.key = [](const char* host) -> std::string {
    if (!strcmp(host, "openai"))    return std::string(store::openaiKey().c_str());
    if (!strcmp(host, "anthropic")) return std::string(store::anthropicKey().c_str());
    if (!strcmp(host, "mistral"))   return std::string(store::mistralKey().c_str());
    if (!strcmp(host, "custom"))    return std::string(store::customKey().c_str());
    // The router heads: the adapters never read these (each builds its own deps),
    // but the provider park fingerprints every head's key, so a new key un-parks it.
    if (!strcmp(host, "zai"))       return std::string(store::zaiKey().c_str());
    if (!strcmp(host, "cumulo"))    return std::string(store::cumuloKey().c_str());
    return std::string();
  };
  pd.orchModel = [](const char* host) {
    std::string pinned = providers::modelOverrideFor(host);   // a fold rung on its own model
    if (!pinned.empty()) return pinned;
    String m = store::orchModel(host);
    // The Z.ai head's default when nothing is picked: the fabric files spend under this.
    if (!m.length() && !strcmp(host, "zai")) m = ZAI_MODEL;
    return std::string(m.c_str());
  };
  pd.toolLoopOn = [] { return store::orchToolLoop(); };
  // The Z.ai head's endpoint, key and policy: its own head and its fabric rounds.
  pd.zaiHead = [](providers::ProviderDeps& z) {
    z.customBase       = [] { String b = store::zaiBase();
                              return std::string((b.length() ? b : String(ZAI_HOST_PRIMARY)).c_str()); };
    z.customPathPrefix = [] { return std::string(ZAI_BASE_PATH); };
    z.customKey        = [] { return std::string(store::zaiKey().c_str()); };
    z.customConv       = [] { return std::string("openai"); };
    z.customModel      = [] { String m = store::orchModel("zai");
                              return std::string((m.length() ? m : String(ZAI_MODEL)).c_str()); };
    // CUM-495: a single shot uses json_object, since Z.ai answers 200 but IGNORES
    // json_schema. CUM-544: GLM always reasons; reasoning_effort "low" + the 50 s budget
    // keep a substantive turn inside Z.ai's ~60 s gateway cut.
    providers::applyZaiHeadPolicy(z);
  };
  pd.antEnvId = [] { return std::string(store::antEnvId().c_str()); };
  pd.setAntEnvId = [](const std::string& v) { store::setAntEnvId(v.c_str()); };
  pd.antAgentMap = [] { return std::string(store::antAgentMap().c_str()); };
  pd.setAntAgentMap = [](const std::string& v) { store::setAntAgentMap(v.c_str()); };
  pd.customBase = [] { return std::string(store::customBase().c_str()); };
  pd.customKey = [] { return std::string(store::customKey().c_str()); };
  pd.customConv = [] { return std::string(store::customConv().c_str()); };
  pd.customModel = [] { return std::string(store::customModel().c_str()); };
  pd.attachOpenAI = [](JsonDocument& d) { connectors::attachOpenAI(d); };
  pd.attachMistral = [](JsonDocument& d) { connectors::attachMistral(d); };
  pd.attachAnthropic = [](JsonDocument& d) { connectors::attachAnthropic(d); };
  pd.nowMs = [] { return (uint32_t)millis(); };
  pd.monoMs = [] { return (uint32_t)millis(); };   // lane QW4: a request's held time
  // CUM-477: every head loop's one resend of an unsent request may wait (bounded)
  // for the internal heap to recover - on the calling task, no new task.
  pd.delayMs = [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); };
  pd.freeHeap = [] { return (uint32_t)ESP.getFreeHeap(); };
  pd.largestBlock = [] {
    return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  };
  // Lane W: the pool the transport paces its slices on (paceForHeadroom); under
  // kDmaChunkFloor at round start, the round's time fit counts the pacing.
  pd.dmaLargestBlock = [] {
    return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  };
  pd.alloc = &PsramJsonAllocator::instance();
  return pd;
}

}  // namespace agent
