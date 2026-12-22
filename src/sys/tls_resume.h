#pragma once
#include <cstdint>

// tls_resume - a TLS dial that may go on from the last session with its host (lane E2-TLS1): one round trip instead of
// a certificate chain and a key exchange. Engine 2 only; engine 1 dials as it always did.
//
// A dial is whole unless its caller says GoOn to connectHost (net_util.h). Say it only where all of this holds: a
// person waits for the dial, the host is one the device talks to all day, and the caller tries again after a failed
// connect (a short handshake that breaks costs one try). Updates, the price file, the cloud link, key tests, MCP
// servers and web pages stay whole. docs/security.md has the rules, nimbus/net/tls_sessions.h the table.
class NetworkClientSecure;   // WiFiClientSecure
class String;
struct mbedtls_ssl_context;

namespace nimbus::tlsresume {

struct GoOn {};

#if (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2) || defined(NIMBUS_TLS_RESUME_HOST)
// Before the connect: this dial may go on, and its session may be kept.
void mark(NetworkClientSecure& c, uint16_t port);
// The same for the library's context. `ground` is what must hold still while a session is kept (the access point,
// whether the clock is set): another value than the last dial's forgets every session.
void markDial(mbedtls_ssl_context* ssl, uint16_t port, uint32_t ground);
// The trust setting changed: nothing kept before serves a dial after it. Any task, never waits.
void forget();
#else
inline void mark(NetworkClientSecure&, uint16_t) {}
inline void forget() {}
#endif

#if defined(NIMBUS_TEST)
bool command(const String& arg);   // the console's TLSRESUME on | off | spoil | ?
#endif

}  // namespace nimbus::tlsresume
