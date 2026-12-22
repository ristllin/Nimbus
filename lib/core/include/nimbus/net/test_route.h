#pragma once
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// test_route - the bench's HOSTVIA (lane E2-LAN1): a host name dials a server on the local network
// instead of the address its name resolves to, until it is taken back or the device restarts. A few
// names at once: a chat's photos can have copies at two providers. For a paid step the bench's own server holds the provider key and passes the request
// on, so no real key is ever stored on a board; the board does everything else as it always does
// (the same TLS client, name, headers, body and timeouts).
//
// Test builds only: src/sys/net_util.h includes this file under NIMBUS_TEST and a product image
// holds nothing of it (tools/release_gate/check_no_harness_lines.py looks for the word).
// Portable, so test_tls_connect runs the code the device runs.
namespace nimbus::net::testroute {

struct Route {
  std::string host, addr;   // the name as dialed; a dotted private IPv4 address
  uint16_t port = 0;
};

constexpr size_t kMaxRoutes = 4;

// The routes in force, read whole. A dial on another task may still read the list before, so a
// replaced list is left where it is: a test command, a few bytes, gone at the restart.
inline std::atomic<const std::vector<Route>*>& inForce() {
  static std::atomic<const std::vector<Route>*> r{nullptr};
  return r;
}

// 10/8, 172.16/12, 192.168/16: a provider's request can only be sent to the bench's own network.
inline bool privateAddress(unsigned a, unsigned b, unsigned c, unsigned d) {
  if (a > 255 || b > 255 || c > 255 || d > 255) return false;
  return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}

// "<host> <address>:<port>". False, and `out` untouched, for anything else.
inline bool parse(const std::string& line, Route& out) {
  char host[65], tail = 0;
  unsigned a, b, c, d, port;
  if (std::sscanf(line.c_str(), "%64s %u.%u.%u.%u:%u %c", host, &a, &b, &c, &d, &port, &tail) != 6) return false;
  if (!privateAddress(a, b, c, d) || port == 0 || port > 65535) return false;
  out.host = host;
  for (char& ch : out.host) ch = (char)std::tolower((unsigned char)ch);
  char addr[16];
  std::snprintf(addr, sizeof addr, "%u.%u.%u.%u", a, b, c, d);
  out.addr = addr;
  out.port = (uint16_t)port;
  return true;
}

// A line for a host that has a route replaces it; one host too many is refused.
inline bool set(const std::string& line) {
  Route r;
  if (!parse(line, r)) return false;
  const std::vector<Route>* now = inForce().load();
  std::vector<Route> next = now ? *now : std::vector<Route>();
  size_t i = 0;
  while (i < next.size() && next[i].host != r.host) ++i;
  if (i == kMaxRoutes) return false;
  if (i == next.size()) next.push_back(r);
  next[i] = r;
  inForce().store(new std::vector<Route>(next));
  return true;
}
inline void clear() { inForce().store(nullptr); }

inline bool sameName(const char* host, const std::string& lower) {
  size_t i = 0;
  for (; host[i] && i < lower.size(); ++i)
    if (std::tolower((unsigned char)host[i]) != lower[i]) return false;
  return host[i] == '\0' && i == lower.size();
}

// The route of `host` (a whole name, any letter case), or nullptr.
inline const Route* routeOf(const char* host) {
  const std::vector<Route>* all = inForce().load();
  if (!all || !host) return nullptr;
  for (const Route& r : *all)
    if (sameName(host, r.host)) return &r;
  return nullptr;
}

// The two things a dial takes from a route: the port, and the address in place of the lookup. The
// name stays the host's, so the TLS session is still named after it.
inline uint16_t portOf(const char* host, uint16_t port) {
  const Route* r = routeOf(host);
  return r ? r->port : port;
}
template <class Resolve>
struct Routed {
  Resolve lookup{};
  template <class Addr>
  bool operator()(const char* host, Addr& out) const {
    const Route* r = routeOf(host);
    return r ? out.fromString(r->addr.c_str()) : lookup(host, out);
  }
};

}  // namespace nimbus::net::testroute
