#pragma once
#include <cstdint>

// tls_resume - a TLS dial that may go on from the last session with its host (lane E2-TLS1): one round trip instead of
// a certificate chain and a key exchange. Engine 2 only; engine 1 dials as it always did.
//
// A dial is whole unless its caller says GoOn to connectHost (net_util.h). Say it only where all of this holds: a
// person waits for the dial, the host is one the device talks to all day, the caller tries again after a failed connect
// and has the time for it (a short handshake that breaks costs one try), and it reads an answer before it closes, or says
// letGo. Updates, the price file, the cloud link, key tests, MCP servers and web pages stay whole. docs/security.md has
// the rules, nimbus/net/tls_sessions.h the table.
class NetworkClientSecure;   // WiFiClientSecure
class String;
struct mbedtls_ssl_context;

namespace nimbus::tlsresume {

// `now` false: whole all the same (a caller that has only one try this time, and loses a person's words with it: hold to
// talk). `onlyLately`: a caller with one try and little to lose (the check of a reply that is out already) goes on only from a
// session that proved itself in the last two minutes: a connection that went on from it was answered (lane E2-TLS2).
struct GoOn {
  bool now = true;
  bool onlyLately = false;
};

#if (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2) || defined(NIMBUS_TLS_RESUME_HOST)
// Before the connect: this dial may go on, and its session may be kept.
void mark(NetworkClientSecure& c, uint16_t port, bool onlyLately);
// The device closes this client before an answer came, and nothing is wrong (a long poll given up for a waiting turn): no
// failed try, but no proof either, so the next dial is whole.
void letGo(NetworkClientSecure& c);
// The same two for the library's context.
void markDial(mbedtls_ssl_context* ssl, uint16_t port, bool onlyLately = false);
void letGoDial(mbedtls_ssl_context* ssl);
// The trust setting changed: nothing kept before serves a dial after it. Any task, never waits.
void forget();
// The main loop, each pass: once a minute the sessions whose time is over are overwritten.
void tick(uint32_t nowMs);
// Where the device stands (nimbus/net/tls_sessions.h tlsGroundOf): asked when a dial begins and again when its hello
// goes out. The host builds bring their own.
uint32_t groundNow();
#else
inline void mark(NetworkClientSecure&, uint16_t, bool) {}
inline void letGo(NetworkClientSecure&) {}
inline void forget() {}
inline void tick(uint32_t) {}
#endif

#if defined(NIMBUS_TEST)
bool command(const String& arg);   // the console's TLSRESUME on | off | spoil | ?
#endif

}  // namespace nimbus::tlsresume
