#include <unity.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "nimbus/net/test_route.h"
#include "nimbus/net/tls_connect.h"

// The dial seam (nimbus/net/tls_connect.h; src/sys/net_util.h connectHost instantiates it for
// every outbound connection the firmware makes) against a fake client with the framework's
// connect overloads and the framework's rule for the TLS name. Lane SNI.
//
// arduino-esp32 3.3.9, libraries/NetworkClientSecure/src/NetworkClientSecure.cpp:
//   :110-115 connect(ip, port)            -> connect(ip, port, _CA_cert, _cert, _private_key),
//                                            or the PSK form when _pskIdent and _psKey are set
//   :117-120 connect(ip, port, timeout)   -> _timeout = timeout; connect(ip, port)
//   :134-136 connect(ip, port, CA, cert, key) -> connect(ip, port, NULL, CA, cert, key)
//   :147-148 connect(ip, port, host, CA, cert, key) -> start_ssl_client(ssl, ip, port, host,
//            _timeout, CA, _use_ca_bundle, cert, key, NULL, NULL, _use_insecure, _alpn_protos)
//   the const char* host overloads resolve with Network.hostByName inside connect()
// ssl_client.cpp:309 sets the TLS name to `host` when it is not NULL, else ip.toString().
// ssl_client.cpp:203-227 picks the verification mode: the insecure member first, then a CA
// buffer argument, then the bundle member; :275 loads a client certificate only when both the
// cert and key arguments are set.
//
// From e697fe87 (lane CRASH2) the seam dialed connect(ip, port[, timeout]), so the name was the
// address string, the ClientHello carried no SNI and the name check ran against an address: the
// CDN front ends refused every handshake with a fatal alert (-30592, bench B03 on bf40a3ed), and
// the K01 soak on c168797b recorded every provider exchange fail=connect.

void setUp() {}
void tearDown() {}

namespace {

struct Addr {
  uint32_t v = 0;
  bool fromString(const char* s) {   // IPAddress::fromString, for the bench's route
    unsigned a, b, c, d;
    if (std::sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
    v = a << 24 | b << 16 | c << 8 | d;
    return true;
  }
  std::string toString() const {
    char b[20];
    std::snprintf(b, sizeof b, "%u.%u.%u.%u", (unsigned)(v >> 24) & 255u, (unsigned)(v >> 16) & 255u,
                  (unsigned)(v >> 8) & 255u, (unsigned)v & 255u);
    return b;
  }
};

// What one start_ssl_client call got.
struct Dial {
  std::string tlsName;
  bool caArg = false, certArg = false, keyArg = false;
  int32_t timeout = 0;
  uint16_t port = 0;
  uint32_t addr = 0;
};

// NetworkClientSecure's overload set. The members are what the firmware leaves them: tlsSetup()
// and relayTlsSetup() call only setTrust (tls_connect.h), so the CA, certificate, key and
// PSK members stay NULL. The peer is a CDN front end with a certificate for `peerHost`: it
// completes a handshake whose name is that host and refuses any other (an address string, the
// wrong name).
struct FakeSecure {
  const char* caMember = nullptr;
  const char* certMember = nullptr;
  const char* keyMember = nullptr;
  const char* pskIdent = nullptr;
  const char* psKey = nullptr;
  int32_t timeout = 30000;   // NetworkClientSecure.cpp:33
  std::string peerHost;
  std::vector<Dial> dials;
  int dnsInside = 0;         // a host overload ran: Network.hostByName inside connect()
  int pskDials = 0;

  void setConnectionTimeout(uint32_t ms) { timeout = (int32_t)ms; }   // NetworkClient.cpp:351

  int connect(Addr ip, uint16_t port) {
    if (pskIdent && psKey) return connect(ip, port, pskIdent, psKey);
    return connect(ip, port, caMember, certMember, keyMember);
  }
  int connect(Addr ip, uint16_t port, int32_t t) {
    timeout = t;
    return connect(ip, port);
  }
  int connect(const char*, uint16_t) { return ++dnsInside, 0; }
  int connect(const char*, uint16_t, int32_t) { return ++dnsInside, 0; }
  int connect(Addr ip, uint16_t port, const char* ca, const char* cert, const char* key) {
    return connect(ip, port, (const char*)nullptr, ca, cert, key);
  }
  int connect(const char*, uint16_t, const char*, const char*, const char*) { return ++dnsInside, 0; }
  int connect(Addr, uint16_t, const char*, const char*) { return ++pskDials, ++dnsInside, 0; }   // :185-187
  int connect(const char*, uint16_t, const char*, const char*) { return ++pskDials, ++dnsInside, 0; }
  int connect(Addr ip, uint16_t port, const char* host, const char* ca, const char* cert, const char* key) {
    Dial d;
    d.tlsName = host != nullptr ? std::string(host) : ip.toString();
    d.caArg = ca != nullptr;
    d.certArg = cert != nullptr;
    d.keyArg = key != nullptr;
    d.timeout = timeout;
    d.port = port;
    d.addr = ip.v;
    dials.push_back(d);
    return d.tlsName == peerHost ? 1 : 0;
  }
};

// NetworkClient's overload set (NetworkClient.cpp:206-212, :306-307).
struct FakePlain {
  int32_t timeout = 3000;
  std::vector<uint32_t> addrs;
  std::vector<int32_t> timeouts;
  int dnsInside = 0;
  int connect(Addr ip, uint16_t port) { return connect(ip, port, timeout); }
  int connect(Addr ip, uint16_t, int32_t t) {
    timeout = t;
    addrs.push_back(ip.v);
    timeouts.push_back(t);
    return 1;
  }
  int connect(const char*, uint16_t) { return ++dnsInside, 0; }
  int connect(const char*, uint16_t, int32_t) { return ++dnsInside, 0; }
};

struct Lookups {
  std::vector<std::string> asked;
  bool ok = true;
  uint32_t answer = 0xA04F680Au;   // 160.79.104.10
};

// The resolver the device passes (resolveHostLocked), as a value with a pointer to the record.
struct Resolve {
  Lookups* l;
  bool operator()(const char* host, Addr& out) const {
    l->asked.push_back(host ? host : "(null)");
    if (!l->ok) return false;
    out.v = l->answer;
    return true;
  }
};

// Every host the firmware dials over TLS (providers, Telegram, the relay and router, OTA and its
// redirect target, sfx sync, web search), plus one custom provider host given as an address.
const char* const kHosts[] = {
    "api.mistral.ai",        "api.anthropic.com",         "api.openai.com",
    "api.z.ai",              "api.telegram.org",          "relay.cumulo-nimbus.ai",
    "app.cumulo-nimbus.ai",  "github.com",                "objects.githubusercontent.com",
    "raw.githubusercontent.com", "api.tavily.com",        "192.168.50.20",
};

int dialSecure(FakeSecure& c, const char* host, int32_t timeoutMs, Lookups& l) {
  return nimbus::net::connectSecure<Addr>(c, host, 443, timeoutMs, Resolve{&l});
}

}  // namespace

// The plain-dial guard's trait (tls_connect.h): a client type that can carry TLS is marked, so
// connectPlain refuses it at compile time (the static_assert in the template). The device marks
// its Client, NetworkClient, NetworkClientSecure and WiFiClientSecure in src/sys/net_util.h;
// check_tls_sni.py fails the release without those specializations.
namespace nimbus::net {
template <>
struct can_carry_tls<FakeSecure> : std::true_type {};
}  // namespace nimbus::net

// The fake reproduces the defect: the framework's address overloads give the TLS layer the
// address string as the name, and the peer refuses it. Without this, a fake that ignored names
// could let the tests below pass on the broken seam.
void test_an_address_dial_names_the_address_and_the_peer_refuses_it() {
  FakeSecure c;
  c.peerHost = "api.mistral.ai";
  TEST_ASSERT_EQUAL_INT(0, c.connect(Addr{0xA04F680Au}, 443));
  TEST_ASSERT_EQUAL_INT(0, c.connect(Addr{0xA04F680Au}, 443, 12000));
  TEST_ASSERT_EQUAL_size_t(2, c.dials.size());
  TEST_ASSERT_EQUAL_STRING("160.79.104.10", c.dials[0].tlsName.c_str());
  TEST_ASSERT_EQUAL_STRING("160.79.104.10", c.dials[1].tlsName.c_str());
}

// The class: every host, both forms (with a timeout and with the client's own), and the handshake
// completes because the name is the host's.
void test_every_secure_dial_names_its_host_for_sni_and_the_name_check() {
  for (const char* host : kHosts) {
    for (int32_t t : {nimbus::net::kKeepTimeout, (int32_t)10000}) {
      FakeSecure c;
      c.peerHost = host;
      Lookups l;
      TEST_ASSERT_EQUAL_INT_MESSAGE(1, dialSecure(c, host, t, l), host);
      TEST_ASSERT_EQUAL_size_t_MESSAGE(1, c.dials.size(), host);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(host, c.dials[0].tlsName.c_str(), host);
      TEST_ASSERT_EQUAL_UINT16(443, c.dials[0].port);
    }
  }
}

// The verification mode stays the client's: no CA buffer, certificate or key argument (each would
// override or add to the bundle or insecure member start_ssl_client reads), and never the PSK form.
void test_a_secure_dial_keeps_the_clients_verification_mode() {
  for (const char* host : kHosts) {
    FakeSecure c;
    c.peerHost = host;
    Lookups l;
    dialSecure(c, host, 15000, l);
    TEST_ASSERT_EQUAL_size_t(1, c.dials.size());
    TEST_ASSERT_FALSE_MESSAGE(c.dials[0].caArg, host);
    TEST_ASSERT_FALSE_MESSAGE(c.dials[0].certArg, host);
    TEST_ASSERT_FALSE_MESSAGE(c.dials[0].keyArg, host);
    TEST_ASSERT_EQUAL_INT(0, c.pskDials);
  }
}

// ---- whom a client believes (review K1 of lane E2-TLS1) ---------------------------------------
// The core's client as far as trust goes: its members and what each call does to them (NetworkClientSecure.cpp:329-357),
// and what a dial then asks for (ssl_client.cpp:127 and :203-227, in that order). stop() touches none of them.
struct FakeTrust {
  const char* caCert = nullptr;
  bool useInsecure = false, useBundle = false;
  void setInsecure() { caCert = nullptr, useInsecure = true; }
  void setCACert(const char* root) { caCert = root, useInsecure = false; }
  void setCACertBundle(const uint8_t* bundle, size_t size) { useBundle = bundle != nullptr && size > 0; }
  enum Asked { NoDial, VerifyNone, VerifyRequiredByOwnRoot, VerifyRequiredByBundle };
  Asked dial() const {
    if (!caCert && !useInsecure && !useBundle) return NoDial;
    if (useInsecure) return VerifyNone;
    return caCert ? VerifyRequiredByOwnRoot : VerifyRequiredByBundle;
  }
};

// One client through every order of the setting: each dial asks for what the setting says at that dial. Red before: once
// off, for ever off, while the page showed the check as on and the poll's request carried the bot's token.
void test_a_client_that_lives_on_follows_the_setting_both_ways() {
  const uint8_t bundle[4] = {1};
  for (unsigned order = 0; order < 64; ++order) {
    FakeTrust c;
    for (int i = 0; i < 6; ++i) {
      const bool check = (order >> i) & 1u;
      nimbus::net::setTrust(c, check, bundle, sizeof bundle);
      TEST_ASSERT_EQUAL_INT(check ? FakeTrust::VerifyRequiredByBundle : FakeTrust::VerifyNone, c.dial());
    }
  }
}

std::string slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// No client of the firmware is told in another way: the core's calls stand in setTrust alone, so an object that lives
// longer than one dial (the Telegram poll's, the cloud link's) cannot be left half switched.
void test_nobody_tells_a_client_whom_to_believe_but_set_trust() {
  int files = 0;
  for (const char* root : {"src", "lib/core", "lib/harness"})
    for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
      const std::string path = e.path().string(), ext = e.path().extension().string();
      if ((ext != ".cpp" && ext != ".h") || path.find("net/tls_connect.h") != std::string::npos) continue;
      ++files;
      const std::string text = slurp(path);
      for (const char* call : {".setInsecure(", "->setInsecure(", ".setCACertBundle(", "->setCACertBundle(", ".setCACert(",
                               "->setCACert(", "setPreSharedKey("})
        TEST_ASSERT_TRUE_MESSAGE(text.find(call) == std::string::npos, (path + ": " + call).c_str());
    }
  TEST_ASSERT_TRUE(files > 300);
  const std::string net = slurp("src/sys/net_util.h");
  TEST_ASSERT_TRUE(net.find("nimbus::net::setTrust(c, agent::store::tlsVerify(),") != std::string::npos);
  TEST_ASSERT_TRUE(net.find("nimbus::net::setTrust(c, true,") != std::string::npos);
}

// Review L2: the poll's connection is kept open from question to question, so a change of the setting would reach it only
// when something else closes it, and somebody on the way who answered while the check was off could keep it open for ever.
// The poll task remembers how it was dialed and closes it itself, before its next question: at its loop's top, and as the
// connection serves a turn too (lane E2-LAT4, review O5) before "typing", a peek and a file.
void test_an_open_poll_connection_does_not_outlive_the_setting_it_was_dialed_with() {
  const std::string tg = slurp("src/agent/telegram.cpp");
  const size_t open = tg.find("static bool openPollSocket() {"), end = tg.find("\n}", open);
  TEST_ASSERT_TRUE(open != std::string::npos);
  const size_t asked = tg.find("s_pollChecked = store::tlsVerify();", open), dial = tg.find("tlsConnect(g_pollSc)", open);
  TEST_ASSERT_TRUE(asked < dial && dial < end);   // asked before the dial: a change during it counts as one after it
  TEST_ASSERT_EQUAL_size_t(dial, tg.rfind("tlsConnect(g_pollSc)"));   // nobody else dials it
  TEST_ASSERT_EQUAL_size_t(dial, tg.find("tlsConnect(g_pollSc)"));
  const size_t loop = tg.find("void pollTask(void*) {");
  const size_t closes = tg.find("  dropOtherTrust();", loop);
  TEST_ASSERT_TRUE(loop != std::string::npos && closes != std::string::npos);
  TEST_ASSERT_TRUE(closes < tg.find("g_pollSched.plan(", loop) && closes < tg.find("drainAndDispatch(longPollS", loop));
  const auto comes = [](const std::string& in, const char* fn, const char* first, const char* then) {
    const size_t at = in.find(fn), stop = in.find("\n}", at), a = in.find(first, at), b = in.find(then, at);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos && a < b && b < stop, fn);
  };
  comes(tg, "static void dropOtherTrust() {", "if (g_pollScOpen && s_pollChecked != store::tlsVerify())", "closePollSocket();");
  comes(tg, "static bool linkTyping(", "  dropOtherTrust();", "theLink().get(");
  comes(tg, "int turnAckQueued() {", "  dropOtherTrust();", "s_peekGate.due(millis(), g_pollScOpen)");
  comes(tg, "void dropLinkOfOtherTrust() {", "dropOtherTrust();", "}");
  const std::string arc = slurp("src/agent/tg_archive.cpp");
  const size_t file = arc.find("    return net_.open(fileId, resumeAt);");
  const std::string before = "    telegram::dropLinkOfOtherTrust();\n";
  TEST_ASSERT_TRUE(file != std::string::npos && arc.compare(file - before.size(), before.size(), before) == 0);
}

// A timeout given to the seam is the one the socket and the reads run with, as
// connect(ip, port, timeout) set it. With none, the client's own setting stands (the callers set
// setConnectionTimeout before they dial).
void test_the_timeout_reaches_the_socket_and_none_keeps_the_clients() {
  FakeSecure a;
  a.peerHost = "api.telegram.org";
  Lookups l;
  dialSecure(a, "api.telegram.org", 8000, l);
  TEST_ASSERT_EQUAL_INT32(8000, a.dials.at(0).timeout);

  FakeSecure b;
  b.peerHost = "api.openai.com";
  b.setConnectionTimeout(15000);
  dialSecure(b, "api.openai.com", nimbus::net::kKeepTimeout, l);
  TEST_ASSERT_EQUAL_INT32(15000, b.dials.at(0).timeout);
}

// CRASH2's guarantee stays: the name is resolved once, by the device's resolver (under the core
// lock on the device), and connect() gets the address, so no DNS runs inside it.
void test_the_name_is_resolved_once_outside_connect() {
  FakeSecure c;
  c.peerHost = "api.anthropic.com";
  Lookups l;
  l.answer = 0x0A000005u;
  TEST_ASSERT_EQUAL_INT(1, dialSecure(c, "api.anthropic.com", 12000, l));
  TEST_ASSERT_EQUAL_size_t(1, l.asked.size());
  TEST_ASSERT_EQUAL_STRING("api.anthropic.com", l.asked[0].c_str());
  TEST_ASSERT_EQUAL_INT(0, c.dnsInside);
  TEST_ASSERT_EQUAL_UINT32(0x0A000005u, c.dials.at(0).addr);
}

void test_a_failed_lookup_never_dials() {
  FakeSecure c;
  c.peerHost = "api.mistral.ai";
  Lookups l;
  l.ok = false;
  TEST_ASSERT_EQUAL_INT(0, dialSecure(c, "api.mistral.ai", 12000, l));
  TEST_ASSERT_TRUE(c.dials.empty());
  TEST_ASSERT_EQUAL_INT(0, c.dnsInside);
}

// A secure dial with no name is refused before any lookup: it could only reach the peer by address.
void test_a_secure_dial_without_a_name_is_refused() {
  for (const char* host : {(const char*)nullptr, ""}) {
    FakeSecure c;
    c.peerHost = "api.mistral.ai";
    Lookups l;
    TEST_ASSERT_EQUAL_INT(0, dialSecure(c, host, 12000, l));
    TEST_ASSERT_TRUE(c.dials.empty());
    TEST_ASSERT_TRUE(l.asked.empty());
  }
}

// A plain TCP dial (a custom http:// provider, an http MCP server) goes by address with its timeout
// and no DNS inside; there is no TLS layer to name.
void test_a_plain_dial_goes_by_address_with_its_timeout() {
  Lookups l;
  FakePlain p;
  TEST_ASSERT_EQUAL_INT(1, nimbus::net::connectPlain<Addr>(p, "192.168.50.20", 8080, nimbus::net::kKeepTimeout, Resolve{&l}));
  TEST_ASSERT_EQUAL_INT(1, nimbus::net::connectPlain<Addr>(p, "mcp.local", 80, 5000, Resolve{&l}));
  TEST_ASSERT_EQUAL_size_t(2, p.addrs.size());
  TEST_ASSERT_EQUAL_INT32(3000, p.timeouts[0]);
  TEST_ASSERT_EQUAL_INT32(5000, p.timeouts[1]);
  TEST_ASSERT_EQUAL_INT(0, p.dnsInside);
  TEST_ASSERT_EQUAL_size_t(2, l.asked.size());

  FakePlain q;
  l.ok = false;
  TEST_ASSERT_EQUAL_INT(0, nimbus::net::connectPlain<Addr>(q, "mcp.local", 80, 5000, Resolve{&l}));
  TEST_ASSERT_TRUE(q.addrs.empty());
}

// The plain-dial guard's trait: a client that can carry TLS is marked (the device marks its
// Client, NetworkClient, NetworkClientSecure and WiFiClientSecure in src/sys/net_util.h), so
// connectPlain's static_assert refuses it; a plain client is not marked.
void test_the_plain_dial_guard_marks_tls_capable_clients() {
  TEST_ASSERT_TRUE(nimbus::net::can_carry_tls<FakeSecure>::value);
  TEST_ASSERT_FALSE(nimbus::net::can_carry_tls<FakePlain>::value);
}

// ---- HOSTVIA (test builds, nimbus/net/test_route.h; lane E2-LAN1), composed as src/sys/net_util.h does it ----
namespace tr = nimbus::net::testroute;
using Routed = tr::Routed<Resolve>;

int dialRouted(FakeSecure& c, const char* host, Lookups* l) {
  return nimbus::net::connectSecure<Addr>(c, host, tr::portOf(host, 443), 5000, Routed{Resolve{l}});
}

void test_a_routed_host_dials_the_bench_server_under_its_own_name() {
  tr::clear();
  TEST_ASSERT_TRUE(tr::set("api.anthropic.com 192.168.50.145:8444"));
  Lookups l;
  FakeSecure c;
  c.peerHost = "api.anthropic.com";
  TEST_ASSERT_EQUAL_INT(1, dialRouted(c, "api.anthropic.com", &l));
  TEST_ASSERT_EQUAL_size_t(1, c.dials.size());
  TEST_ASSERT_EQUAL_STRING("api.anthropic.com", c.dials[0].tlsName.c_str());
  TEST_ASSERT_EQUAL_HEX32(0xC0A83291u, c.dials[0].addr);
  TEST_ASSERT_EQUAL_UINT16(8444, c.dials[0].port);
  TEST_ASSERT_EQUAL_INT32(5000, c.dials[0].timeout);
  TEST_ASSERT_FALSE(c.dials[0].caArg || c.dials[0].certArg || c.dials[0].keyArg);
  TEST_ASSERT_TRUE(l.asked.empty());
  FakeSecure upper;
  upper.peerHost = "API.Anthropic.com";
  TEST_ASSERT_EQUAL_INT(1, dialRouted(upper, "API.Anthropic.com", &l));   // DNS names have no letter case
  TEST_ASSERT_EQUAL_UINT16(8444, upper.dials[0].port);
}

// Every other host the firmware dials, and names that only look like the routed one, go where they always go; so does
// the routed host once the route is taken back or replaced.
void test_no_other_host_and_no_later_dial_takes_the_route() {
  tr::clear();
  TEST_ASSERT_TRUE(tr::set("api.anthropic.com 10.0.0.7:9000"));
  for (const char* host : {"api.openai.com", "api.anthropic.com.evil.example", "xapi.anthropic.com", "api.anthropic.co",
                           "anthropic.com", "api.telegram.org", "app.cumulo-nimbus.ai", "192.168.50.20"}) {
    Lookups l;
    FakeSecure c;
    c.peerHost = host;
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, dialRouted(c, host, &l), host);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(1, l.asked.size(), host);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(l.answer, c.dials[0].addr, host);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(443, c.dials[0].port, host);
  }
  TEST_ASSERT_TRUE(tr::set("api.openai.com 10.0.0.7:9000"));
  tr::clear();   // all of them
  TEST_ASSERT_NULL(tr::routeOf("api.anthropic.com"));
  Lookups l;
  FakeSecure c;
  c.peerHost = "api.openai.com";
  TEST_ASSERT_EQUAL_INT(1, dialRouted(c, "api.openai.com", &l));
  TEST_ASSERT_EQUAL_UINT16(443, c.dials[0].port);
  TEST_ASSERT_EQUAL_size_t(1, l.asked.size());
}

// Two providers of one chat's photo copies are routed at once, each to its own server; a new line moves one host only.
void test_each_routed_host_has_its_own_server() {
  tr::clear();
  TEST_ASSERT_TRUE(tr::set("api.anthropic.com 192.168.50.145:8444"));
  TEST_ASSERT_TRUE(tr::set("api.openai.com 192.168.50.146:8445"));
  auto at = [](const char* host, uint32_t addr, uint16_t port) {
    Lookups l;
    FakeSecure c;
    c.peerHost = host;
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, dialRouted(c, host, &l), host);
    TEST_ASSERT_EQUAL_HEX32_MESSAGE(addr, c.dials[0].addr, host);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(port, c.dials[0].port, host);
  };
  at("api.anthropic.com", 0xC0A83291u, 8444);
  at("api.openai.com", 0xC0A83292u, 8445);
  TEST_ASSERT_TRUE(tr::set("API.anthropic.com 192.168.50.145:9"));   // the same host: replaced, not added
  at("api.anthropic.com", 0xC0A83291u, 9);
  at("api.openai.com", 0xC0A83292u, 8445);
  TEST_ASSERT_TRUE(tr::set("c.example 10.0.0.1:1"));
  TEST_ASSERT_TRUE(tr::set("d.example 10.0.0.1:1"));
  TEST_ASSERT_FALSE(tr::set("e.example 10.0.0.1:1"));   // four hosts at most
  TEST_ASSERT_NULL(tr::routeOf("e.example"));
  TEST_ASSERT_TRUE(tr::set("d.example 10.0.0.2:2"));
  TEST_ASSERT_EQUAL_UINT16(2, tr::portOf("d.example", 443));
  tr::clear();
}

// A route goes to the bench's own network only, and a line that is not one changes nothing.
void test_only_a_private_address_and_port_is_a_route() {
  tr::clear();
  for (const char* line : {"api.anthropic.com 160.79.104.10:443", "api.anthropic.com 172.32.0.1:443", "api.anthropic.com 127.0.0.1:443",
                           "api.anthropic.com 192.168.1.300:443", "api.anthropic.com 192.168.1.3:0", "api.anthropic.com 192.168.1.3:70000",
                           "api.anthropic.com 192.168.1.3", "api.anthropic.com bench.local:443", "api.anthropic.com", "", "192.168.1.3:443",
                           "api.anthropic.com 192.168.1.3:443 more"}) {
    TEST_ASSERT_FALSE_MESSAGE(tr::set(line), line);
    TEST_ASSERT_NULL_MESSAGE(tr::routeOf("api.anthropic.com"), line);
  }
  TEST_ASSERT_TRUE(tr::set("api.anthropic.com 172.16.0.1:8444"));
  TEST_ASSERT_FALSE(tr::set("api.anthropic.com 8.8.8.8:443"));
  TEST_ASSERT_EQUAL_STRING("172.16.0.1", tr::routeOf("api.anthropic.com")->addr.c_str());   // the one before stays
  TEST_ASSERT_NULL(tr::routeOf(nullptr));
  tr::clear();
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_an_address_dial_names_the_address_and_the_peer_refuses_it);
  RUN_TEST(test_every_secure_dial_names_its_host_for_sni_and_the_name_check);
  RUN_TEST(test_a_secure_dial_keeps_the_clients_verification_mode);
  RUN_TEST(test_a_client_that_lives_on_follows_the_setting_both_ways);
  RUN_TEST(test_nobody_tells_a_client_whom_to_believe_but_set_trust);
  RUN_TEST(test_an_open_poll_connection_does_not_outlive_the_setting_it_was_dialed_with);
  RUN_TEST(test_the_timeout_reaches_the_socket_and_none_keeps_the_clients);
  RUN_TEST(test_the_name_is_resolved_once_outside_connect);
  RUN_TEST(test_a_failed_lookup_never_dials);
  RUN_TEST(test_a_secure_dial_without_a_name_is_refused);
  RUN_TEST(test_a_plain_dial_goes_by_address_with_its_timeout);
  RUN_TEST(test_the_plain_dial_guard_marks_tls_capable_clients);
  RUN_TEST(test_a_routed_host_dials_the_bench_server_under_its_own_name);
  RUN_TEST(test_no_other_host_and_no_later_dial_takes_the_route);
  RUN_TEST(test_each_routed_host_has_its_own_server);
  RUN_TEST(test_only_a_private_address_and_port_is_a_route);
  return UNITY_END();
}
