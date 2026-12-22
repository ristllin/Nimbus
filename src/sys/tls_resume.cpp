// tls_resume.cpp - see tls_resume.h. The core's TLS client (NetworkClientSecure) cannot keep or offer a session, so
// the linker hands it this file's mbedtls_ssl_handshake (--wrap in platformio.ini, engine 2's envs), as it does for
// littlefs in lfs_read_bounce.cpp. The handshake itself, every check in it included, is the library's.
//
// Which lock: one flag, asked and never waited for. Two tasks can dial at once (tls_arbiter.h); the one that finds the
// flag taken makes a whole handshake. Nothing sleeps, logs or waits under it; the library's copy of a session in
// mbedtls_ssl_set_session is its one allocation (PSRAM, main.cpp's allocator).
#define MBEDTLS_ALLOW_PRIVATE_ACCESS   // the context's name, state and session have no reader in 3.6
#ifdef ARDUINO
#include <WiFiClientSecure.h>
#include <esp_wifi.h>   // esp_wifi_sta_get_ap_info
#endif
#include <esp_crt_bundle.h>
#include <esp_timer.h>
#include <mbedtls/ssl.h>

#include <atomic>
#include <cstring>

#include "nimbus/net/tls_sessions.h"
#include "psram_static.h"
#include "tls_resume.h"

#if !defined(MBEDTLS_SSL_SESSION_TICKETS) || !defined(MBEDTLS_SSL_KEEP_PEER_CERTIFICATE) || \
    !defined(MBEDTLS_SSL_PROTO_TLS1_2) || defined(MBEDTLS_SSL_PROTO_TLS1_3)
#error "tls_resume.cpp was read against TLS 1.2 alone, with tickets and the kept peer certificate: read it again for this core"
#endif

extern "C" {
int __real_mbedtls_ssl_handshake(mbedtls_ssl_context* ssl);
int __wrap_mbedtls_ssl_handshake(mbedtls_ssl_context* ssl);
int esp_crt_verify_callback(void* buf, mbedtls_x509_crt* crt, int depth, uint32_t* flags);   // the bundle's own check
}

namespace nimbus::tlsresume {
namespace {

constexpr size_t kTicketMax = 1024;
constexpr uint32_t kOffered = 0xFFFFFFFFu;   // a ticket's lifetime while it is only ours: the server's new one has another
constexpr uint32_t kMark = 0xA5000000u;      // a dial's mark: this byte, the era's low byte, the port

// A kept session: the library's struct, its ticket beside it, and no certificate.
struct Kept {
  mbedtls_ssl_session s;
  unsigned char ticket[kTicketMax];
};
using Table = nimbus::net::TlsSessions<Kept>;

Table& s_table = ::nimbus::psramStatic<Table>();
std::atomic_flag s_busy = ATOMIC_FLAG_INIT;
std::atomic<uint32_t> s_era{1};      // counts what forgets everything
std::atomic<uint32_t> s_ground{0};   // the last dial's

// The table, if nobody else is in it.
class Held {
 public:
  Held() : ok_(!s_busy.test_and_set(std::memory_order_acquire)) {
    if (ok_) s_table.enter(s_era.load());
  }
  ~Held() {
    if (ok_) s_busy.clear(std::memory_order_release);
  }
  Held(const Held&) = delete;
  Held& operator=(const Held&) = delete;
  explicit operator bool() const { return ok_; }

 private:
  const bool ok_;
};

uint32_t nowSec() { return static_cast<uint32_t>(esp_timer_get_time() / 1000000); }

uint32_t markNow(uint16_t port) { return kMark | (s_era.load() & 0xFFu) << 16 | port; }
uint16_t portOf(mbedtls_ssl_context* ssl) { return static_cast<uint16_t>(mbedtls_ssl_get_user_data_n(ssl)); }
bool marked(mbedtls_ssl_context* ssl) { return mbedtls_ssl_get_user_data_n(ssl) == markNow(portOf(ssl)); }

// The dial asks for the check, the bundle's roots and callback do it, and the device shows no certificate of its own.
bool checksTheServer(const mbedtls_ssl_context* ssl) {
  const mbedtls_ssl_config* c = ssl->conf;
  return c->authmode == MBEDTLS_SSL_VERIFY_REQUIRED && esp_crt_bundle_in_use(c->ca_chain) &&
         c->f_vrfy == esp_crt_verify_callback && !ssl->f_vrfy && !c->key_cert;
}

#if defined(NIMBUS_TEST)
std::atomic<bool> s_on{true};
bool on() { return s_on.load(); }
#else
constexpr bool on() { return true; }
#endif

void offer(mbedtls_ssl_context* ssl) {
  if (!on() || !checksTheServer(ssl)) return;
  Held held;
  if (!held) return;
  const Kept* k = s_table.offer(ssl->hostname, portOf(ssl), ssl, nowSec());
  if (!k) return;
  if (mbedtls_ssl_set_session(ssl, &k->s) == 0) {
    ssl->session_negotiate->ticket_lifetime = kOffered;
  } else {   // no memory for the ticket: half a session is left, which would make a malformed hello
    mbedtls_ssl_session_free(ssl->session_negotiate);
    s_table.finished(ssl);   // nobody saw it
  }
}

void keep(mbedtls_ssl_context* ssl) {
  const mbedtls_ssl_session& now = *ssl->session;
  if (!on() || !checksTheServer(ssl) || now.verify_result != 0) return;
  // The old ticket stands in the new session when the server took it for nothing and gave none.
  const size_t ticket = now.ticket && now.ticket_lifetime != kOffered ? now.ticket_len : 0;
  if (ticket > kTicketMax || (!ticket && !now.id_len)) return;
  Kept* k = s_table.claim(ssl->hostname, portOf(ssl), ticket ? now.ticket_lifetime : 0, nowSec());
  if (!k) return;
  k->s = now;
  k->s.peer_cert = nullptr;   // checked; and a short handshake is told by having none
  k->s.ticket = ticket ? k->ticket : nullptr;
  k->s.ticket_len = ticket;
  if (ticket) std::memcpy(k->ticket, now.ticket, ticket);
}

void ended(mbedtls_ssl_context* ssl, bool ok) {
  Held held;
  if (!held || !marked(ssl)) return;   // what was offered stays out; or everything was forgotten meanwhile
  if (!ok) return s_table.broke(ssl, nowSec());
  if (!ssl->session->peer_cert) return s_table.finished(ssl);
  s_table.refused(ssl);
  keep(ssl);
}

#if defined(NIMBUS_TEST)
// The bench's count (TLSRESUME). A dial's start stands in the config's own user word: its milliseconds, the lowest bit
// for "a session was offered".
struct Tally {
  std::atomic<uint32_t> n{0}, ms{0};
} s_whole, s_short, s_refused, s_failed, s_started;

void noteStart(mbedtls_ssl_context* ssl) {
  const uint32_t offered = ssl->session_negotiate && ssl->session_negotiate->ticket_lifetime == kOffered;
  const_cast<mbedtls_ssl_config*>(ssl->conf)->user_data.n = (millis() & ~1u) | offered;
  s_started.n++;
}
void noteEnd(mbedtls_ssl_context* ssl, bool ok) {
  const uint32_t began = ssl->conf->user_data.n, ms = millis() - (began & ~1u);
  const bool shorter = ok && !ssl->session->peer_cert, refused = ok && !shorter && (began & 1u);
  for (Tally* t : {ok ? (shorter ? &s_short : &s_whole) : &s_failed, refused ? &s_refused : nullptr})
    if (t) t->n++, t->ms += ms;
  // Straight to the console: the log's own way (a file on the card) is deeper than a handshake on this task's stack.
  Serial.printf("tls: %s:%u %s %lu ms\n", ssl->hostname ? ssl->hostname : "?", (unsigned)portOf(ssl),
                !ok ? "failed" : shorter ? "short" : refused ? "whole, session refused" : "whole", (unsigned long)ms);
}
#else
void noteStart(mbedtls_ssl_context*) {}
void noteEnd(mbedtls_ssl_context*, bool) {}
#endif

}  // namespace

void forget() { s_era.fetch_add(1); }

void markDial(mbedtls_ssl_context* ssl, uint16_t port, uint32_t ground) {
  if (s_ground.exchange(ground) != ground) forget();
  mbedtls_ssl_set_user_data_n(ssl, markNow(port));
}

}  // namespace nimbus::tlsresume

extern "C" int __wrap_mbedtls_ssl_handshake(mbedtls_ssl_context* ssl) {
  using namespace nimbus::tlsresume;
  if (!marked(ssl)) return __real_mbedtls_ssl_handshake(ssl);
  if (ssl->state == MBEDTLS_SSL_HELLO_REQUEST) {
    offer(ssl);
    noteStart(ssl);
  }
  const int ret = __real_mbedtls_ssl_handshake(ssl);
  if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) return ret;
  noteEnd(ssl, ret == 0);
  ended(ssl, ret == 0);
  mbedtls_ssl_set_user_data_n(ssl, 0);   // once
  return ret;
}

#ifdef ARDUINO
namespace nimbus::tlsresume {
namespace {

// The client's library context, where the core keeps it.
struct Peek : WiFiClientSecure {
  static mbedtls_ssl_context* of(WiFiClientSecure& c) {
    const auto member = &Peek::sslclient;
    sslclient_context* x = (c.*member).get();
    return x ? &x->ssl_ctx : nullptr;
  }
};

// The access point, and whether the clock was ever set.
uint32_t groundNow() {
  wifi_ap_record_t ap = {};
  esp_wifi_sta_get_ap_info(&ap);
  uint32_t g = 0;
  for (const uint8_t b : ap.bssid) g = g * 33 + b;
  return g * 2 + (time(nullptr) >= 1600000000);
}

}  // namespace

void mark(NetworkClientSecure& c, uint16_t port) {
  if (mbedtls_ssl_context* ssl = Peek::of(c)) markDial(ssl, port, groundNow());
}

#if defined(NIMBUS_TEST)
bool command(const String& arg) {
  if (arg == "on" || arg == "off") {
    s_on = arg == "on";
    forget();
    for (Tally* t : {&s_whole, &s_short, &s_refused, &s_failed, &s_started}) t->n = 0, t->ms = 0;
  } else if (arg != "?" && arg != "spoil") {
    return false;
  }
  String kept;
  if (Held held; held)
    s_table.each(nowSec(), [&](const char* host, uint16_t port, uint32_t age, uint32_t life, Kept& k) {
      unsigned char* const b = k.s.ticket ? k.ticket : k.s.id;
      const unsigned len = k.s.ticket ? k.s.ticket_len : k.s.id_len;
      if (arg == "spoil") b[len / 2] ^= 0x5A;   // what a server that lost its keys sees
      kept += String("\nTLSRESUME kept ") + host + ":" + port + (k.s.ticket ? " ticket=" : " id=") + len + "B age=" + age +
              "s life=" + life + "s";
    });
  const uint32_t w = s_whole.n, h = s_short.n, f = s_failed.n, b = s_started.n;
  Serial.printf("TLSRESUME %s whole=%lu/%lums short=%lu/%lums refused=%lu failed=%lu open=%lu%s\n", on() ? "on" : "off",
                (unsigned long)w, (unsigned long)s_whole.ms, (unsigned long)h, (unsigned long)s_short.ms,
                (unsigned long)s_refused.n, (unsigned long)f, (unsigned long)(b - w - h - f), kept.c_str());
  Serial.flush();
  return true;
}
#endif

}  // namespace nimbus::tlsresume
#endif
