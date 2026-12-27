// Lane E2-TLS1: a TLS dial that goes on from the last session with its host (src/sys/tls_resume.cpp, compiled whole
// here; nimbus/net/tls_sessions.h). The rules stand in support/tls_resume_cases.h and run here against a stand-in of
// mbedTLS that does what the library was seen to do: a refused ticket stays in the new session when the server gives
// none, and a failed copy leaves half a session that makes a malformed hello. tools/tls_resume_lab runs the same cases
// on the library's own sources.
#include <unity.h>

#include <algorithm>
#include <atomic>
#include <sstream>   // before the line below: the library's own headers keep their words
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#define NIMBUS_TLS_RESUME_HOST
#define private public   // the table's slots: whether a secret is still in one
#include "nimbus/net/tls_sessions.h"
#undef private
#include "sys/tls_resume.cpp"

#include "support/tls_resume_cases.h"

void setUp() {}
void tearDown() {}

namespace {

using tlscases::Check;
using tlscases::Dial;
using tlscases::Outcome;

mbedtls_x509_crt g_bundleDummy{0}, g_ownRoot{1};
std::atomic<uint32_t> g_secrets{1};   // each whole handshake makes a new one, each server's ticket key too
std::atomic<int> g_crossed{0};        // a session that came to another host than its own
bool g_noMemory = false;
bool g_verdictSpoiled = false;        // the library says "finished" with a verdict that is not clean

bool named(const std::string& cert, const std::string& host) {
  if (cert[0] != '*') return cert == host;
  const size_t dot = host.find('.');
  std::string rest = dot == std::string::npos ? "" : host.substr(dot);
  return rest == cert.substr(1);
}

struct Lib {
  struct Server {
    tlscases::Spec spec;
    tlscases::ServerNow now;
    uint32_t keys = 0;   // no two servers have the same
    explicit Server(const tlscases::Spec& s) : spec(s) { loseKeys(); }
    void loseKeys() { keys = g_secrets++; }
  };
  struct Client {
    mbedtls_ssl_context c;
    mbedtls_ssl_config conf;
  };
  struct Wire {
    Server* server;
    const Dial* dial;
    bool cut = false, offered = false, shorter = false;
    size_t answer = 0;   // decrypted bytes that wait for the client
    Dial::Then then = Dial::Answer;
    int reads = 0;
  };

  void noMemory(bool on) { g_noMemory = on; }

  Outcome dial(Server& s, const Dial& d) {
    Wire wire{&s, &d};
    at_ ^= !d.sameClient;
    clients_[at_] = Client();
    mbedtls_ssl_config& conf = clients_[at_].conf;
    mbedtls_ssl_context& c = clients_[at_].c;
    mbedtls_ssl_session fresh{};
    std::string host = d.host;
    setUp(conf, c, d.check);
    c.conf = &conf;
    c.hostname = &host[0];
    c.session_negotiate = &fresh;
    c.wire = &wire;
    tlscases::g_ground = d.ground;
    if (d.goOn) nimbus::tlsresume::markDial(&c, d.port, d.lately);
    else mbedtls_ssl_set_user_data_n(&c, tlscases::kForeignMark);
    tlscases::g_ground = d.groundAtHello;

    int r = __wrap_mbedtls_ssl_handshake(&c);
    TEST_ASSERT_EQUAL_INT(MBEDTLS_ERR_SSL_WANT_READ, r);
    if (d.midway) d.midway();
    wire.cut = d.end == Dial::Cut;
    if (d.end == Dial::Finish || d.end == Dial::Cut) r = __wrap_mbedtls_ssl_handshake(&c);
    Outcome out;
    out.secret = r == 0 && tlscases::hasSecret(*c.session);
    if (r == 0 && d.unanswered) d.unanswered();
    out.ok = r == 0 && aWordEachWay(c, wire.shorter ? d.then : Dial::Answer);
    out.offered = wire.offered;
    out.shorter = out.ok && wire.shorter;
    if (d.end != Dial::Vanish) __wrap_mbedtls_ssl_free(&c);
    if (!d.goOn) TEST_ASSERT_TRUE_MESSAGE(mbedtls_ssl_get_user_data_n(&c) == tlscases::kForeignMark, "another library's word was touched");
    release(c.session_negotiate);
    release(c.session);
    return out;
  }
  static void setUp(mbedtls_ssl_config& conf, mbedtls_ssl_context& c, Check check) {
    static int own = 0;
    conf.authmode = check == Check::Off ? MBEDTLS_SSL_VERIFY_NONE
                                        : check == Check::Optional ? MBEDTLS_SSL_VERIFY_OPTIONAL : MBEDTLS_SSL_VERIFY_REQUIRED;
    conf.ca_chain = check == Check::Off ? nullptr : check == Check::OwnRoot ? &g_ownRoot : &g_bundleDummy;
    if (check != Check::Off && check != Check::OwnRoot) conf.f_vrfy = esp_crt_verify_callback;
    if (check == Check::OwnRootToo) conf.ca_chain = &g_ownRoot;
    if (check == Check::OwnCallback) conf.f_vrfy = other;
    if (check == Check::OwnContextCallback) c.f_vrfy = other;
    if (check == Check::OwnCertificate) conf.key_cert = &own;
  }

  // As the core does it (ssl_client.cpp data_to_read, get_ssl_receive): what is there is asked with an empty read.
  static bool aWordEachWay(mbedtls_ssl_context& c, Dial::Then then) {
    Wire& w = *static_cast<Wire*>(c.wire);
    w.then = then;
    if (then == Dial::WriteFails) return false;   // the core closes the client
    int r = MBEDTLS_ERR_SSL_WANT_READ;
    for (int i = 0; i < 3 && r == MBEDTLS_ERR_SSL_WANT_READ; ++i) r = __wrap_mbedtls_ssl_read(&c, nullptr, 0);
    if (then == Dial::LetGo) nimbus::tlsresume::letGoDial(&c);
    return then != Dial::Unread && r == 0 && mbedtls_ssl_get_bytes_avail(&c) && __wrap_mbedtls_ssl_read(&c, nullptr, 4) == 4;
  }

  static int other(void*, mbedtls_x509_crt*, int, uint32_t*) { return 0; }
  static void release(mbedtls_ssl_session* s) {
    if (s) mbedtls_ssl_session_free(s);
  }

  // A ticket: the key it is under, the secret, the host it was made for.
  static constexpr size_t kTicket = 4 + 48 + 64;
  static void giveTicket(mbedtls_ssl_session& n, const Server& s, const std::string& host) {
    delete[] n.ticket;
    n.ticket_len = kTicket + s.spec.pad;
    n.ticket = new unsigned char[n.ticket_len]();
    std::memcpy(n.ticket, &s.keys, 4);
    std::memcpy(n.ticket + 4, n.master, 48);
    std::snprintf(reinterpret_cast<char*>(n.ticket) + 52, 64, "%s", host.c_str());
    n.ticket_lifetime = s.spec.hint;
    n.id_len = 0;
  }
  static bool takes(const Server& s, const mbedtls_ssl_session& n, const std::string& host) {
    const bool byTicket = n.ticket && n.ticket_len;
    if (byTicket ? !s.spec.tickets || std::memcmp(n.ticket, &s.keys, 4) != 0 : !s.spec.ids) return false;
    if (byTicket && std::strcmp(reinterpret_cast<const char*>(n.ticket) + 52, host.substr(0, 63).c_str()) != 0) ++g_crossed;
    if (byTicket && std::memcmp(n.ticket + 4, n.master, 48) != 0) ++g_crossed;   // a ticket beside another secret
    return true;
  }

  // Encrypt-then-MAC of a CBC suite: the client only ever switches it on, when the server's hello says so.
  static bool agreesOnMac(mbedtls_ssl_session& n, const Server& s) {
    if (s.spec.cbc && s.now.etm) n.encrypt_then_mac = MBEDTLS_SSL_ETM_ENABLED;
    return !s.spec.cbc || (n.encrypt_then_mac == MBEDTLS_SSL_ETM_ENABLED) == s.now.etm;
  }
  static void hello(mbedtls_ssl_context* c) {
    const mbedtls_ssl_session& n = *c->session_negotiate;
    static_cast<Wire*>(c->wire)->offered = (n.ticket && n.ticket_len) || n.id_len;
  }
  static int serve(mbedtls_ssl_context* c) {
    Wire& w = *static_cast<Wire*>(c->wire);
    if (w.dial->late) w.dial->late();
    Server& s = *w.server;
    mbedtls_ssl_session& n = *c->session_negotiate;
    if (w.cut) return -0x7280;
    if (!n.ticket && n.ticket_len) return -0x7700;   // a malformed hello
    if (w.offered && takes(s, n, w.dial->host)) {
      if (s.now.pretends) return -0x7180;   // the Finished message does not fit
      if (!agreesOnMac(n, s)) return -0x7780;
      w.shorter = true;
      if (s.now.renews) giveTicket(n, s, w.dial->host);
      return 0;
    }
    return whole(*c->conf, s, n, w.dial->host);
  }
  static int whole(const mbedtls_ssl_config& conf, const Server& s, mbedtls_ssl_session& n, const std::string& host) {
    if (!named(s.spec.name, host) || (!s.spec.trusted && conf.authmode == MBEDTLS_SSL_VERIFY_REQUIRED)) return -0x2700;
    if (!agreesOnMac(n, s)) return -0x7780;
    static mbedtls_x509_crt shown{2};
    n.peer_cert = &shown;
    n.verify_result = conf.authmode == MBEDTLS_SSL_VERIFY_NONE ? 0x80 : g_verdictSpoiled ? 0x04 : 0;
    const uint32_t secret = g_secrets++;
    std::memset(n.master, 0, sizeof n.master);
    std::memcpy(n.master, &secret, 4);
    n.id_len = s.spec.ids ? 32 : 0;
    std::memcpy(n.id, &secret, 4);
    if (s.spec.tickets && !s.now.givesNone) giveTicket(n, s, host);   // else the old one stays, as in the library
    return 0;
  }

 private:
  Client clients_[2];   // so a new client is at another address, unless the case says it is the same
  int at_ = 0;
};

std::string slurp(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

}  // namespace

uint32_t nimbus::tlsresume::groundNow() { return tlscases::g_ground; }

extern "C" {
int64_t esp_timer_get_time() { return tlscases::g_nowSec * 1000000; }
bool esp_crt_bundle_in_use(const mbedtls_x509_crt* ca) { return ca == &g_bundleDummy; }
int esp_crt_verify_callback(void*, mbedtls_x509_crt*, int, uint32_t*) { return 0; }

void mbedtls_ssl_session_free(mbedtls_ssl_session* s) {
  delete[] s->ticket;
  *s = mbedtls_ssl_session{};
}
int mbedtls_ssl_set_session(mbedtls_ssl_context* ssl, const mbedtls_ssl_session* from) {
  mbedtls_ssl_session& to = *ssl->session_negotiate;
  mbedtls_ssl_session_free(&to);
  to = *from;
  to.ticket = nullptr;
  if (!from->ticket) return 0;
  if (g_noMemory) return -0x7F00;
  to.ticket = new unsigned char[from->ticket_len];
  std::memcpy(to.ticket, from->ticket, from->ticket_len);
  return 0;
}
int __real_mbedtls_ssl_handshake(mbedtls_ssl_context* c) {
  if (c->state == MBEDTLS_SSL_HELLO_REQUEST) {
    Lib::hello(c);
    c->state = MBEDTLS_SSL_SERVER_HELLO;
    return MBEDTLS_ERR_SSL_WANT_READ;
  }
  const int r = Lib::serve(c);
  if (r) return r;
  c->state = MBEDTLS_SSL_HANDSHAKE_OVER;
  c->session = c->session_negotiate;
  c->session_negotiate = nullptr;
  return 0;
}
int __real_mbedtls_ssl_read(mbedtls_ssl_context* c, unsigned char*, size_t len) {
  Lib::Wire& w = *static_cast<Lib::Wire*>(c->wire);
  if (w.answer) {
    if (len) w.answer = 0;
    return (int)len;
  }
  if (++w.reads < 2 || w.then == Dial::Silence || w.then == Dial::LetGo) return MBEDTLS_ERR_SSL_WANT_READ;
  if (w.then == Dial::Alert) return -0x7780;
  if (w.then == Dial::Close) return 0;
  w.answer = 4;
  return 0;
}
size_t mbedtls_ssl_get_bytes_avail(const mbedtls_ssl_context* c) { return static_cast<const Lib::Wire*>(c->wire)->answer; }
void __real_mbedtls_ssl_free(mbedtls_ssl_context*) {}   // the dial releases the sessions itself
}

static void test_the_rules() {
  Lib lib;
  tlscases::Cases<Lib>(lib, [](const char* what, bool held) { TEST_ASSERT_TRUE_MESSAGE(held, what); }).all();
  TEST_ASSERT_EQUAL_INT(0, g_crossed.load());
}

// The library ends a required check with a clean verdict or not at all; the table looks at the verdict all the same.
static void test_a_verdict_that_is_not_clean_keeps_nothing() {
  Lib lib;
  Lib::Server s{tlscases::Spec()};
  nimbus::tlsresume::forget();
  g_verdictSpoiled = true;
  TEST_ASSERT_TRUE(lib.dial(s, Dial()).ok);
  TEST_ASSERT_FALSE(lib.dial(s, Dial()).offered);
  g_verdictSpoiled = false;
}

// What is forgotten is overwritten: no byte of a secret or a ticket is left in the table after the next dial.
static void test_what_is_forgotten_is_overwritten() {
  Lib lib;
  tlscases::Spec any;
  any.name = "*.example.com";
  Lib::Server s(any);
  Dial d;
  const auto fill = [&] {
    for (const char* h : {"a.example.com", "b.example.com", "c.example.com", "d.example.com"}) {
      d.host = h;
      TEST_ASSERT_TRUE(lib.dial(s, d).ok);
    }
  };
  auto& table = nimbus::tlsresume::s_table;
  const auto secrets = [&] {   // the kept sessions' bytes, their tickets included
    size_t n = 0;
    for (const auto& slot : table.slots_)
      for (size_t i = 0; i < sizeof slot.kept; ++i) n += reinterpret_cast<const unsigned char*>(&slot.kept)[i] != 0;
    return n;
  };
  // A changed setting: at once, with no dial after it.
  nimbus::tlsresume::forget();
  fill();
  TEST_ASSERT_TRUE(secrets() > 4 * 20);
  nimbus::tlsresume::forget();
  TEST_ASSERT_EQUAL_size_t(0, secrets());
  // Its hour is over: at the main loop's next tick, with no dial after it. Not before, and not more than once a minute.
  uint32_t ms = 60000;
  fill();
  nimbus::tlsresume::tick(ms);
  TEST_ASSERT_TRUE(secrets() > 4 * 20);
  tlscases::g_nowSec += 3600;
  nimbus::tlsresume::tick(ms += 59999);
  TEST_ASSERT_TRUE(secrets() > 4 * 20);
  nimbus::tlsresume::tick(ms += 1);
  TEST_ASSERT_EQUAL_size_t(0, secrets());
  // A try that hung: when its client is closed.
  fill();
  d.end = Dial::Hang;
  for (const char* h : {"a.example.com", "b.example.com", "c.example.com", "d.example.com"}) {
    d.host = h;
    TEST_ASSERT_TRUE(lib.dial(s, d).offered);
  }
  TEST_ASSERT_EQUAL_size_t(0, secrets());
}

// Review L3. Everything is forgotten just when a handshake has ended and its session is about to be kept: a word is
// written between the two, and another task's change comes there. The session goes with the rest.
static void test_forgotten_while_a_session_is_being_kept() {
  Lib lib;
  Lib::Server s{tlscases::Spec()};
  nimbus::tlsresume::forget();
  Dial d;
  d.late = [] {
    fake_mbedtls_word_set = [] {
      fake_mbedtls_word_set = nullptr;
      nimbus::tlsresume::forget();
    };
  };
  TEST_ASSERT_TRUE(lib.dial(s, d).ok);
  TEST_ASSERT_TRUE(!fake_mbedtls_word_set);   // it came
  const Outcome next = lib.dial(s, Dial());
  TEST_ASSERT_TRUE(next.ok && !next.offered);
  TEST_ASSERT_TRUE(lib.dial(s, Dial()).shorter);
}

// Review K9. Another access point, or a clock that was set meanwhile, is another place; the same is the same.
static void test_where_the_device_stands() {
  using nimbus::net::tlsGroundOf;
  const uint8_t home[6] = {0x9c, 0xc9, 0xeb, 0x12, 0x34, 0x56};
  const int64_t unset = 1599999999, set = 1600000000;
  TEST_ASSERT_EQUAL_UINT32(tlsGroundOf(home, set), tlsGroundOf(home, set + 1000000));
  TEST_ASSERT_EQUAL_UINT32(tlsGroundOf(home, 0), tlsGroundOf(home, unset));
  TEST_ASSERT_TRUE(tlsGroundOf(home, unset) != tlsGroundOf(home, set));
  for (size_t i = 0; i < 6; ++i)
    for (int bit = 0; bit < 8; ++bit) {   // a neighbour's address differs in one bit, a virtual one too
      uint8_t other[6];
      std::memcpy(other, home, 6);
      other[i] ^= uint8_t(1 << bit);
      TEST_ASSERT_TRUE(tlsGroundOf(other, set) != tlsGroundOf(home, set));
    }
}

// A name that does not fit is not written anywhere.
static void test_a_long_name_touches_nothing() {
  Lib lib;
  tlscases::Spec any;
  any.name = "*.example.com";
  Lib::Server s(any);
  nimbus::tlsresume::forget();
  Dial d;
  d.host = "a.example.com";
  TEST_ASSERT_TRUE(lib.dial(s, d).ok);
  auto& table = nimbus::tlsresume::s_table;
  const std::string before(reinterpret_cast<const char*>(&table), sizeof table);
  for (const size_t n : {size_t(64), size_t(65), size_t(100), size_t(255)}) {
    d.host = std::string(n - 12, 'x') + ".example.com";
    TEST_ASSERT_TRUE(lib.dial(s, d).ok);
    TEST_ASSERT_TRUE(!nimbus::tlsresume::s_table.find(d.host.c_str(), 443));
    TEST_ASSERT_TRUE(before == std::string(reinterpret_cast<const char*>(&table), sizeof table));
  }
}

// Two tasks at once, with somebody changing the setting: every dial ends as it should, and no session ever comes to a
// host it was not made for, or a ticket beside another secret.
static void test_two_tasks_at_once() {
  tlscases::Spec any;
  any.name = "*.example.com";
  Lib::Server s(any);
  std::atomic<int> wrong{0}, shorter{0};
  g_crossed = 0;
  const auto task = [&](unsigned seed) {
    Lib lib;
    for (unsigned i = 0; i < 20000; ++i) {
      seed = seed * 1103515245u + 12345u;
      Dial d;
      d.host = std::string(1, char('a' + (seed >> 16) % 6)) + ".example.com";
      if ((seed >> 20) % 61 == 0) d.end = Dial::Cut;
      else if ((seed >> 20) % 67 == 0) d.then = Dial::Alert;
      if ((seed >> 20) % 199 == 0) nimbus::tlsresume::forget();
      if ((seed >> 20) % 97 == 0) nimbus::tlsresume::tick(60000u * i);
      const Outcome o = lib.dial(s, d);
      if (o.ok != (d.end == Dial::Finish && !(d.then != Dial::Answer && o.offered))) wrong += o.ok || d.then == Dial::Answer;
      shorter += o.shorter;
    }
  };
  std::thread one(task, 1u), two(task, 77u);
  one.join();
  two.join();
  TEST_ASSERT_EQUAL_INT(0, wrong.load());
  TEST_ASSERT_EQUAL_INT(0, g_crossed.load());
  TEST_ASSERT_TRUE(shorter.load() > 1000);
}

// R11: who may go on. Each caller tries again after a failed connect; the update path is not among them.
static void test_who_may_go_on() {
  const std::set<std::string> may = {"src/agent/telegram.cpp",        "src/agent/tg_archive.cpp",
                                     "src/agent/transport_tls.cpp",   "src/agent/adapters/http_multipart.cpp",
                                     "src/agent/adapters/audio_tts.cpp", "src/agent/adapters/embeddings.cpp"};
  const std::vector<std::string> mayNot = {
      "src/sys/ota_update.cpp",        "src/net/relay_client.cpp",        "src/net/cloud_mint.cpp",
      "src/agent/provider_verify.cpp", "src/agent/connectors.cpp",        "src/agent/connector_tools_dev.cpp",
      "src/sfx/sfx_sync.cpp",          "src/agent/adapters/url_fetch.cpp", "src/agent/adapters/moderation.cpp",
      "src/agent/adapters/image_gen.cpp", "src/agent/adapters/provider_file_fetch.cpp", "src/agent/adapters/tts_voices.cpp",
      "src/agent/adapters/image_make.cpp"};
  for (const std::string& f : may) TEST_ASSERT_TRUE_MESSAGE(slurp(f).find("tlsresume::GoOn") != std::string::npos, f.c_str());
  for (const std::string& f : mayNot) {
    const std::string src = slurp(f);
    TEST_ASSERT_TRUE_MESSAGE(src.find("connectHost(") != std::string::npos, f.c_str());
    TEST_ASSERT_TRUE_MESSAGE(src.find("tlsresume") == std::string::npos, f.c_str());
  }
  // Three of them are in a hurry at times, with one try: whole then (review K12), the provider transport where the host was
  // not answering on that very session a moment ago (lane E2-TLS2).
  TEST_ASSERT_TRUE(slurp("src/agent/adapters/embeddings.cpp").find("nimbus::tlsresume::GoOn{!web})") != std::string::npos);
  TEST_ASSERT_TRUE(slurp("src/agent/transport_tls.cpp").find("GoOn goOn{true, req.timeoutMs < kShortBoundMs};") != std::string::npos);
  TEST_ASSERT_TRUE(slurp("src/agent/adapters/http_multipart.cpp").find("GoOn goOn{connectBudgetMs == 0};") != std::string::npos);
  // The provider transport's other users go on with it, and the document for the owner says so (review K13).
  for (const char* f : {"src/agent/adapters/tavily.cpp", "src/agent/safety_activity_store.cpp"})
    TEST_ASSERT_TRUE_MESSAGE(slurp(f).find("deviceTransport()") != std::string::npos, f);
  const std::string doc = slurp("docs/security.md");
  for (const char* named : {"web search", "safety report"})
    TEST_ASSERT_TRUE_MESSAGE(doc.find(named, doc.find("**Only where a person waits")) != std::string::npos, named);
}

// The seam: marked with the port that is really dialed, before the connect; the trust setting and the test route forget;
// nothing of it reaches NVS, a file or a product image's log; engine 1 has none of it.
static void test_the_seam() {
  const std::string net = slurp("src/sys/net_util.h");
  const size_t at = net.find("nimbus::tlsresume::GoOn goOn) {"), mark = net.find("nimbus::tlsresume::mark(c, to, goOn.onlyLately);", at);
  TEST_ASSERT_TRUE(at != std::string::npos && mark != std::string::npos);
  TEST_ASSERT_TRUE(net.find("const uint16_t to = nimbus_net_detail::securePort(host, port);", at) < mark);
  TEST_ASSERT_TRUE(mark < net.find("connectSecure<IPAddress>(c, host, to,", at));
  TEST_ASSERT_EQUAL_size_t(mark, net.rfind("nimbus::tlsresume::mark("));
  const std::string store = slurp("src/agent/store.cpp"), console = slurp("src/test_console.cpp");
  const size_t set = store.find("setTlsVerify(bool v) {"), put = store.find("putBoolDef(AKEY_TLS_VERIFY", set);
  TEST_ASSERT_TRUE(put != std::string::npos && put < store.find("nimbus::tlsresume::forget();", set));
  TEST_ASSERT_TRUE(store.find("nimbus::tlsresume::forget();", set) < store.find("\n}", set));
  const size_t via = console.find("void hostVia(String arg)");
  TEST_ASSERT_TRUE(console.find("nimbus::tlsresume::forget();", via) < console.find("tr::clear();", via));

  const std::string src = slurp("src/sys/tls_resume.cpp") + slurp("lib/core/include/nimbus/net/tls_sessions.h");
  for (const char* word : {"nvs_", "putString", "LittleFS", "fopen", "SD.", "RTC_"})
    TEST_ASSERT_TRUE_MESSAGE(src.find(word) == std::string::npos, word);
  TEST_ASSERT_TRUE(slurp("tools/engine/engine2_only.txt").find("\nsrc/sys/tls_resume.cpp\n") != std::string::npos);
  const std::string ini = slurp("platformio.ini");
  const size_t two = ini.find("\n[engine2]\n"), next = ini.find("\n[", two + 1);
  TEST_ASSERT_TRUE(ini.find("${engine2.tls_wrap_flags}", two) < next);
  std::string flags = ini;   // one blank after each: the bench's profile wraps a step of the handshake by a longer name
  std::replace(flags.begin(), flags.end(), '\n', ' ');
  for (const char* f : {"handshake ", "read ", "free "}) {
    const std::string wrap = std::string("-Wl,--wrap=mbedtls_ssl_") + f;
    TEST_ASSERT_TRUE_MESSAGE(flags.find(wrap) > two && flags.find(wrap) < next, f);
    TEST_ASSERT_EQUAL_size_t(flags.find(wrap), flags.rfind(wrap));
  }
  // Where the device stands is read from the radio and the clock (K9), when a dial begins and at its hello (K10); the
  // poll says when it gives up an answer itself; the main loop wipes what is over.
  const std::string glue = slurp("src/sys/tls_resume.cpp");
  const size_t ground = glue.find("uint32_t groundNow() {");
  TEST_ASSERT_TRUE(ground != std::string::npos && glue.find("esp_wifi_sta_get_ap_info(&ap);", ground) < glue.find("\n}", ground));
  TEST_ASSERT_TRUE(glue.find("return nimbus::net::tlsGroundOf(ap.bssid, time(nullptr));", ground) < glue.find("\n}", ground));
  const std::string poll = slurp("src/agent/telegram.cpp");
  const size_t yielded = poll.find("if (ans == PollAnswer::Yielded) {");
  TEST_ASSERT_TRUE(poll.find("nimbus::tlsresume::letGo(g_pollSc);", yielded) < poll.find("closePollSocket();", yielded));
  const std::string main = slurp("src/main.cpp");
  TEST_ASSERT_TRUE(main.find("  nimbus::tlsresume::tick(millis());", main.find(" static void loopPass() {")) != std::string::npos);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_rules);
  RUN_TEST(test_a_verdict_that_is_not_clean_keeps_nothing);
  RUN_TEST(test_what_is_forgotten_is_overwritten);
  RUN_TEST(test_forgotten_while_a_session_is_being_kept);
  RUN_TEST(test_where_the_device_stands);
  RUN_TEST(test_a_long_name_touches_nothing);
  RUN_TEST(test_two_tasks_at_once);
  RUN_TEST(test_who_may_go_on);
  RUN_TEST(test_the_seam);
  return UNITY_END();
}
