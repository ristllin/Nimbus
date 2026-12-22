#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// tls_sessions - the few TLS sessions a new dial may go on from (lane E2-TLS1).
//
// A turn dials the same hosts again and again, one connection at a time, and each whole handshake costs about 600 ms on
// a board: a key exchange, a signature and a certificate chain. A server that gave the device a ticket (RFC 5077) or a
// session id takes it back at the next dial and both go on from the secret they share: one round trip, no public-key
// work, and no certificate. That last point is why the rules here are about trust (docs/security.md has them in
// words). src/sys/tls_resume.cpp is the device's use: it decides what counts as a checked handshake and holds the
// sessions themselves. Portable; host-tested in test_tls_resume, and on mbedTLS's own sources in tools/tls_resume_lab.
//
//   - A session is made by a whole handshake only, and its age counts from there: a short one never renews it.
//   - Offering takes it out. Only a handshake that finishes puts it back, so a server that fails or hangs on it is met
//     with a whole handshake the next time.
//   - Two short handshakes in a row that did not finish: that host gets whole ones for an hour.
//   - Same host and same port, or nothing. A few hosts; the one unused longest goes first.
namespace nimbus::net {

// Plain data, and all zero is an empty table: it lives in PSRAM (psram_static.h). `Kept` is the caller's session.
template <class Kept, size_t N = 4>
class TlsSessions {
 public:
  static constexpr uint32_t kKeepSec = 3600;   // at most this long after the certificate was checked
  static constexpr uint32_t kRestSec = 3600;   // whole handshakes only, after kStrikes that did not finish
  static constexpr uint8_t kStrikes = 2;
  static constexpr size_t kHostMax = 64;       // a longer name is never kept

  // Whatever was kept before `era` changed is gone (another trust setting, another network).
  void enter(uint32_t era) {
    if (era == era_) return;
    wipe(slots_, sizeof slots_);
    era_ = era;
  }

  // The session `who` may try with this host now, or nullptr. It is out until `finished` puts it back.
  const Kept* offer(const char* host, uint16_t port, const void* who, uint32_t nowSec) {
    broke(who, nowSec);   // its last try never said how it ended
    expire(nowSec);
    Slot* s = find(host, port);
    if (!s || !s->live) return nullptr;
    if (s->lent) {   // neither did somebody else's
      strike(*s, nowSec);
      return nullptr;
    }
    s->lent = who;
    s->used = ++clock_;
    return &s->kept;
  }
  // The server went on from it.
  void finished(const void* who) {
    Slot* s = lentTo(who);
    if (!s) return;
    s->lent = nullptr;
    s->strikes = 0;
  }
  // The server did a whole handshake instead: that is no fault, and what was offered is of no use any more.
  void refused(const void* who) {
    if (Slot* s = lentTo(who)) drop(*s);
  }
  // The try failed.
  void broke(const void* who, uint32_t nowSec) {
    if (Slot* s = lentTo(who)) strike(*s, nowSec);
  }

  // Where the session of a whole handshake with a checked certificate goes, zeroed, or nullptr: not to be kept.
  // `lifeSec`: the server's word on how long it takes the session back, 0 if it gave none.
  Kept* claim(const char* host, uint16_t port, uint32_t lifeSec, uint32_t nowSec) {
    if (!host || !*host || std::strlen(host) >= kHostMax) return nullptr;
    expire(nowSec);
    Slot* s = find(host, port);
    if (!s) {
      s = &slots_[0];
      for (Slot& o : slots_)
        if (int32_t(o.used - s->used) < 0) s = &o;   // a free one was used at 0
      wipe(s, sizeof *s);
      std::strcpy(s->host, host);
      s->port = port;
    }
    drop(*s);
    if (s->strikes >= kStrikes) {
      if (nowSec - s->struckSec < kRestSec) return nullptr;
      s->strikes = 0;
    }
    s->live = true;
    s->used = ++clock_;
    s->checkedSec = nowSec;
    s->lifeSec = lifeSec && lifeSec < kKeepSec ? lifeSec : kKeepSec;
    return &s->kept;
  }

  // For the bench: f(host, port, age, life, kept) for each kept session.
  template <class F>
  void each(uint32_t nowSec, F f) {
    for (Slot& s : slots_)
      if (s.live) f(static_cast<const char*>(s.host), s.port, nowSec - s.checkedSec, s.lifeSec, s.kept);
  }

 private:
  struct Slot {
    char host[kHostMax];
    uint16_t port;
    uint8_t strikes;       // tries in a row that did not finish
    bool live;             // `kept` holds a session
    const void* lent;      // the dial that is trying it
    uint32_t used, checkedSec, lifeSec, struckSec;
    Kept kept;
  };

  Slot* find(const char* host, uint16_t port) {
    for (Slot& s : slots_)
      if (host && *host && s.port == port && std::strcmp(s.host, host) == 0) return &s;
    return nullptr;
  }
  Slot* lentTo(const void* who) {
    for (Slot& s : slots_)
      if (who && s.lent == who) return &s;
    return nullptr;
  }
  void expire(uint32_t nowSec) {
    for (Slot& s : slots_)
      if (s.live && nowSec - s.checkedSec >= s.lifeSec) drop(s);
  }
  void strike(Slot& s, uint32_t nowSec) {
    drop(s);
    s.strikes++;
    s.struckSec = nowSec;
  }
  void drop(Slot& s) {
    wipe(&s.kept, sizeof s.kept);
    s.live = false;
    s.lent = nullptr;
  }
  // The secrets are overwritten, also where nobody reads them again (a plain memset may be left out).
  static void wipe(void* p, size_t n) {
    for (volatile unsigned char* b = static_cast<unsigned char*>(p); n; --n) *b++ = 0;
  }

  Slot slots_[N];
  uint32_t clock_, era_;
};

}  // namespace nimbus::net
