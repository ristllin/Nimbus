// tls_resume.cpp - see tls_resume.h. The core's TLS client (NetworkClientSecure) cannot keep or offer a session, so
// the linker hands it this file's mbedtls_ssl_handshake, _read and _free (--wrap in platformio.ini, engine 2's envs),
// as it does for littlefs in lfs_read_bounce.cpp. The work itself, every check in it included, is the library's.
//
// Read and free are there for one question (review K3): did a short connection ever answer? In a whole handshake the
// server speaks last, so "finished" means it understood. In a short one the device does, and the library says "finished"
// before anybody has read it: a server that breaks there would be met with the same session for an hour. The first
// decrypted byte is the answer; a client that is closed without one failed, whatever ended it (an alert, a plain close, a
// write that does not go, silence): the core closes a client at every error, and every caller waits for an answer.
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
int __real_mbedtls_ssl_read(mbedtls_ssl_context* ssl, unsigned char* buf, size_t len);
void __real_mbedtls_ssl_free(mbedtls_ssl_context* ssl);
int __wrap_mbedtls_ssl_handshake(mbedtls_ssl_context* ssl);
int __wrap_mbedtls_ssl_read(mbedtls_ssl_context* ssl, unsigned char* buf, size_t len);
void __wrap_mbedtls_ssl_free(mbedtls_ssl_context* ssl);
int esp_crt_verify_callback(void* buf, mbedtls_x509_crt* crt, int depth, uint32_t* flags);   // the bundle's own check
}

namespace nimbus::tlsresume {
namespace {

constexpr size_t kTicketMax = 1024;
constexpr uint32_t kOffered = 0xFFFFFFFFu;   // a ticket's lifetime while it is only ours: the server's new one has another
// A dial's mark, in the context's own user word: one of these bytes, the era's low byte, the port. A word that is a pointer
// of somebody else has none of them at the top: the S3's memory is mapped below 0x61000000.
constexpr uint32_t kMayGoOn = 0xA5000000u;    // until its handshake ended
constexpr uint32_t kUnproved = 0xA6000000u;   // then, after a short one, until its first answer
constexpr uint32_t kOnlyLately = 0x08000000u;   // beside the first: its caller has one try (GoOn::onlyLately)

// A kept session: the library's struct, its ticket beside it, and no certificate.
struct Kept {
  mbedtls_ssl_session s;
  unsigned char ticket[kTicketMax];
};
using Table = nimbus::net::TlsSessions<Kept>;

Table& s_table = ::nimbus::psramStatic<Table>();
std::atomic_flag s_busy = ATOMIC_FLAG_INIT;
std::atomic<uint32_t> s_era{1};      // counts what forgets everything
std::atomic<uint32_t> s_ground{0};   // where the last dial stood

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

uint32_t markNow(uint32_t kind, uint16_t port) { return kind | (s_era.load() & 0xFFu) << 16 | port; }
uintptr_t wordOf(mbedtls_ssl_context* ssl) { return mbedtls_ssl_get_user_data_n(ssl) & ~uintptr_t{kOnlyLately}; }
bool onlyLately(mbedtls_ssl_context* ssl) { return mbedtls_ssl_get_user_data_n(ssl) & kOnlyLately; }
uint16_t portOf(mbedtls_ssl_context* ssl) { return static_cast<uint16_t>(wordOf(ssl)); }
bool mayGoOn(mbedtls_ssl_context* ssl) { return wordOf(ssl) == markNow(kMayGoOn, portOf(ssl)); }
bool hasMark(mbedtls_ssl_context* ssl, uint32_t kind) { return (wordOf(ssl) & ~uintptr_t{0xFFFFFFu}) == kind; }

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
  const Kept* k = s_table.offer(ssl->hostname, portOf(ssl), ssl, nowSec(), onlyLately(ssl));
  if (!k) return;
  if (mbedtls_ssl_set_session(ssl, &k->s) == 0) {
    ssl->session_negotiate->ticket_lifetime = kOffered;
#if defined(MBEDTLS_SSL_ENCRYPT_THEN_MAC)
    // The server's hello switches it on again. The library never switches it off, and a server that refuses the session
    // and does not agree this either could not read a word (review K5).
    ssl->session_negotiate->encrypt_then_mac = MBEDTLS_SSL_ETM_DISABLED;
#endif
  } else {   // no memory for the ticket: half a session is left, which would make a malformed hello
    mbedtls_ssl_session_free(ssl->session_negotiate);
    s_table.finished(ssl);   // nobody saw it
  }
}

void keep(const mbedtls_ssl_context* ssl, uint16_t port) {
  const mbedtls_ssl_session& now = *ssl->session;
  if (!on() || !checksTheServer(ssl) || now.verify_result != 0) return;
  // The old ticket stands in the new session when the server took it for nothing and gave none.
  const size_t ticket = now.ticket && now.ticket_lifetime != kOffered ? now.ticket_len : 0;
  if (ticket > kTicketMax || (!ticket && !now.id_len)) return;
  Kept* k = s_table.claim(ssl->hostname, port, ticket ? now.ticket_lifetime : 0, nowSec());
  if (!k) return;
  k->s = now;
  k->s.peer_cert = nullptr;   // checked; and a short handshake is told by having none
  k->s.ticket = ticket ? k->ticket : nullptr;
  k->s.ticket_len = ticket;
  if (ticket) std::memcpy(k->ticket, now.ticket, ticket);
}

// The handshake is over: the mark says what is still open.
void ended(mbedtls_ssl_context* ssl, bool ok) {
  const bool wentOn = ok && !ssl->session->peer_cert;
  const uint16_t port = portOf(ssl);
  Held held;   // before the mark is read: what is forgotten from here on is wiped after us (review L3)
  const bool mine = held && mayGoOn(ssl);
  mbedtls_ssl_set_user_data_n(ssl, wentOn ? markNow(kUnproved, port) : 0);
  if (!mine) return;   // what was offered stays out; or everything was forgotten meanwhile
  if (!ok) return s_table.broke(ssl, nowSec());
  if (wentOn) return s_table.finished(ssl);
  s_table.refused(ssl);
  keep(ssl, port);
}

// The library keeps the secret in the open connection too, which the poll's may outlive the hour with (review L1). Nobody
// reads it there after the handshake: mbedTLS 3.6.5 does in mbedtls_ssl_get_session, _session_save, _context_save, _context_load
// and _export_keying_material, and none of the five is in an image (the connection's own keys are in its transform).
void wipeMaster(mbedtls_ssl_session& s) { Table::wipe(s.master, sizeof s.master); }

// A short connection that has not answered yet does, or ends without.
enum class First { Answer, Failed, LetGo };
void first(mbedtls_ssl_context* ssl, First what);

#if defined(NIMBUS_TEST)
// The bench's count (TLSRESUME). A dial's start stands in the config's own user word: its milliseconds, the lowest bit
// for "a session was offered".
struct Tally {
  std::atomic<uint32_t> n{0}, ms{0};
} s_whole, s_short, s_refused, s_failed, s_started, s_unanswered;
void noteUnanswered() { s_unanswered.n++; }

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
void noteUnanswered() {}
#endif

void first(mbedtls_ssl_context* ssl, First what) {
  const uint16_t port = portOf(ssl);
  mbedtls_ssl_set_user_data_n(ssl, 0);
  if (what == First::Failed) noteUnanswered();
  Held held;
  if (!held) return;
  if (what == First::Answer) s_table.proved(ssl->hostname, port, nowSec());
  else s_table.unproved(ssl->hostname, port, what == First::Failed, nowSec());
}

// Another place than the last dial's forgets everything.
void standHere() {
  const uint32_t g = groundNow();
  if (s_ground.exchange(g) != g) forget();
}

}  // namespace

void forget() {
  s_era.fetch_add(1);
  const Held held;   // whoever enters the table after a change overwrites it; at once, if nobody is in it now
}

void tick(uint32_t nowMs) {
  static uint32_t lastMs = 0;
  if (nowMs - lastMs < 60000) return;
  lastMs = nowMs;
  if (Held held; held) s_table.expire(nowSec());
}

void markDial(mbedtls_ssl_context* ssl, uint16_t port, bool onlyLately) {
  standHere();
  mbedtls_ssl_set_user_data_n(ssl, markNow(kMayGoOn, port) | (onlyLately ? kOnlyLately : 0));
}

void letGoDial(mbedtls_ssl_context* ssl) {
  if (hasMark(ssl, kUnproved)) first(ssl, First::LetGo);
}

}  // namespace nimbus::tlsresume

extern "C" int __wrap_mbedtls_ssl_handshake(mbedtls_ssl_context* ssl) {
  using namespace nimbus::tlsresume;
  // Not mayGoOn: a dial that everything was forgotten in keeps nothing, but its secret is wiped below too.
  if (!hasMark(ssl, kMayGoOn)) return __real_mbedtls_ssl_handshake(ssl);
  if (ssl->state == MBEDTLS_SSL_HELLO_REQUEST) {
    standHere();   // the name's lookup and the connect took a while: the network may be another one (review K10)
    if (mayGoOn(ssl)) offer(ssl);
    noteStart(ssl);
  }
  const int ret = __real_mbedtls_ssl_handshake(ssl);
  if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) return ret;
  noteEnd(ssl, ret == 0);
  ended(ssl, ret == 0);
  if (ret == 0) wipeMaster(*ssl->session);
  return ret;
}

// The core also reads with length 0 and then asks what is there. A plain close is 0 too, with nothing there.
extern "C" int __wrap_mbedtls_ssl_read(mbedtls_ssl_context* ssl, unsigned char* buf, size_t len) {
  using namespace nimbus::tlsresume;
  const int ret = __real_mbedtls_ssl_read(ssl, buf, len);
  if (hasMark(ssl, kUnproved) && (ret > 0 || (ret == 0 && mbedtls_ssl_get_bytes_avail(ssl) > 0))) first(ssl, First::Answer);
  return ret;
}

// The client is done with it: a handshake that never ended, or a short connection that never answered.
extern "C" void __wrap_mbedtls_ssl_free(mbedtls_ssl_context* ssl) {
  using namespace nimbus::tlsresume;
  if (ssl && hasMark(ssl, kUnproved)) first(ssl, First::Failed);
  if (ssl && hasMark(ssl, kMayGoOn)) ended(ssl, false);
  __real_mbedtls_ssl_free(ssl);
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

}  // namespace

uint32_t groundNow() {
  wifi_ap_record_t ap = {};
  esp_wifi_sta_get_ap_info(&ap);
  return nimbus::net::tlsGroundOf(ap.bssid, time(nullptr));
}

void mark(NetworkClientSecure& c, uint16_t port, bool onlyLately) {
  if (mbedtls_ssl_context* ssl = Peek::of(c)) markDial(ssl, port, onlyLately);
}
void letGo(NetworkClientSecure& c) {
  if (mbedtls_ssl_context* ssl = Peek::of(c)) letGoDial(ssl);
}

#if defined(NIMBUS_TEST)
bool command(const String& arg) {
  if (arg == "on" || arg == "off") {
    s_on = arg == "on";
    forget();
    for (Tally* t : {&s_whole, &s_short, &s_refused, &s_failed, &s_started, &s_unanswered}) t->n = 0, t->ms = 0;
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
  Serial.printf("TLSRESUME %s whole=%lu/%lums short=%lu/%lums refused=%lu failed=%lu unanswered=%lu open=%lu%s\n", on() ? "on" : "off",
                (unsigned long)w, (unsigned long)s_whole.ms, (unsigned long)h, (unsigned long)s_short.ms,
                (unsigned long)s_refused.n, (unsigned long)f, (unsigned long)s_unanswered.n, (unsigned long)(b - w - h - f),
                kept.c_str());
  Serial.flush();
  return true;
}
#endif

}  // namespace nimbus::tlsresume
#endif
