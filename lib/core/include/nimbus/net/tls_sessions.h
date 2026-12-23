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
//   - Offering takes it out. A handshake that finishes puts it back, so a server that fails or hangs on it is met with a
//     whole handshake the next time.
//   - A short connection has proved itself when its first answer is read, not at its handshake: the device speaks last
//     there, and nobody has said yet that it was understood. One that ends before is a try that failed too.
//   - Two tries in a row that failed: that host gets whole handshakes for an hour, whatever other hosts come and go.
//   - Same host and same port, or nothing. A few hosts; the one unused longest goes first.
namespace nimbus::net {

// What must hold still while a session is kept, as one number: the access point, and whether the clock was ever set. At
// another value every session is forgotten.
constexpr uint32_t tlsGroundOf(const uint8_t (&bssid)[6], int64_t epoch) {
  uint32_t g = 0;
  for (const uint8_t b : bssid) g = g * 33 + b;
  return g * 2 + (epoch >= 1600000000);
}

// Plain data, and all zero is an empty table: it lives in PSRAM (psram_static.h). `Kept` is the caller's session.
template <class Kept, size_t N = 8>
class TlsSessions {
 public:
  static constexpr uint32_t kKeepSec = 3600;   // at most this long after the certificate was checked
  static constexpr uint32_t kRestSec = 3600;   // whole handshakes only, after kStrikes tries that failed
  static constexpr uint8_t kStrikes = 2;
  static constexpr uint32_t kLatelySec = 120;   // a session proved itself "a moment ago"
  static constexpr size_t kHostMax = 64;       // a longer name is never kept

  // Whatever was kept before `era` changed is gone (another trust setting, another network).
  void enter(uint32_t era) {
    if (era == era_) return;
    wipe(slots_, sizeof slots_);
    era_ = era;
  }
  // Sessions whose time is over are overwritten.
  void expire(uint32_t nowSec) {
    for (Slot& s : slots_)
      if (s.live && nowSec - s.checkedSec >= s.lifeSec) drop(s);
  }

  // The session `who` may try with this host now, or nullptr. It is out until `finished` puts it back. `onlyLately`: only one
  // that a short connection has proved in the last kLatelySec, for a caller with time for one try (lane E2-TLS2).
  const Kept* offer(const char* host, uint16_t port, const void* who, uint32_t nowSec, bool onlyLately = false) {
    broke(who, nowSec);   // its last try never said how it ended
    expire(nowSec);
    Slot* s = find(host, port);
    if (!s || !s->live || s->lent) return nullptr;   // or another dial is at it now: no fault of anybody
    if (onlyLately && !(s->proved && nowSec - s->provedSec < kLatelySec)) return nullptr;
    s->lent = who;
    s->used = ++clock_;
    return &s->kept;
  }
  // The server went on from it: the next dial may try it too. Nothing is proved yet.
  void finished(const void* who) {
    if (Slot* s = lentTo(who)) s->lent = nullptr;
  }
  // The server did a whole handshake instead: that is no fault, and what was offered is of no use any more.
  void refused(const void* who) {
    if (Slot* s = lentTo(who)) drop(*s);
  }
  // The handshake failed, or never ended.
  void broke(const void* who, uint32_t nowSec) {
    if (Slot* s = lentTo(who)) strike(*s, nowSec);
  }

  // The first answer on a short connection was read.
  void proved(const char* host, uint16_t port, uint32_t nowSec) {
    Slot* s = find(host, port);
    if (!s) return;
    s->strikes = 0;
    s->proved = s->live;   // or a newer one of the same host, which another dial put in its place meanwhile
    s->provedSec = nowSec;
  }
  // It ended before one: a try that failed (`failed`), or one the device gave up itself with nothing wrong.
  void unproved(const char* host, uint16_t port, bool failed, uint32_t nowSec) {
    Slot* s = find(host, port);
    if (!s) return;
    if (failed) strike(*s, nowSec);
    else drop(*s);
  }

  // Where the session of a whole handshake with a checked certificate goes, zeroed, or nullptr: not to be kept.
  // `lifeSec`: the server's word on how long it takes the session back, 0 if it gave none.
  Kept* claim(const char* host, uint16_t port, uint32_t lifeSec, uint32_t nowSec) {
    if (!host || !*host || std::strlen(host) >= kHostMax) return nullptr;
    expire(nowSec);
    Slot* s = find(host, port);
    if (!s) {
      s = &toGiveUp(nowSec);
      wipe(s, sizeof *s);
      std::strcpy(s->host, host);
      s->port = port;
    }
    drop(*s);
    if (s->strikes >= kStrikes) {
      if (struckLately(*s, nowSec)) return nullptr;
      s->strikes = 0;
    }
    s->live = true;
    s->used = ++clock_;
    s->checkedSec = nowSec;
    s->lifeSec = lifeSec && lifeSec < kKeepSec ? lifeSec : kKeepSec;
    return &s->kept;
  }

  // Secrets are overwritten, also where nobody reads them again (a plain memset may be left out).
  static void wipe(void* p, size_t n) {
    for (volatile unsigned char* b = static_cast<unsigned char*>(p); n; --n) *b++ = 0;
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
    uint8_t strikes;       // tries in a row that failed
    bool live;             // `kept` holds a session
    bool proved;           // and a short connection from it was answered, at provedSec
    const void* lent;      // the dial that is trying it
    uint32_t used, checkedSec, lifeSec, struckSec, provedSec;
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
  static bool struckLately(const Slot& s, uint32_t nowSec) { return s.strikes && nowSec - s.struckSec < kRestSec; }
  // The place of a new host: a free one (used at 0), else the one unused longest; one that remembers a failed try only
  // when all do.
  Slot& toGiveUp(uint32_t nowSec) {
    Slot* best = nullptr;
    for (Slot& s : slots_) {
      const bool kept = struckLately(s, nowSec), bestKept = best && struckLately(*best, nowSec);
      if (!best || kept < bestKept || (kept == bestKept && int32_t(s.used - best->used) < 0)) best = &s;
    }
    return *best;
  }
  void strike(Slot& s, uint32_t nowSec) {
    drop(s);
    if (s.strikes < 0xFF) s.strikes++;
    s.struckSec = nowSec;
  }
  void drop(Slot& s) {
    wipe(&s.kept, sizeof s.kept);
    s.live = s.proved = false;
    s.lent = nullptr;
  }
  Slot slots_[N];
  uint32_t clock_, era_;
};

}  // namespace nimbus::net
