// The rules of src/sys/tls_resume.cpp on the real thing (lane E2-TLS1): mbedTLS's own sources in the version the core
// ships, IDF's own certificate bundle (esp_crt_bundle.c), the client set up as the core's ssl_client.cpp does it, and a
// server in memory. test/support/tls_resume_cases.h has the cases; run.sh builds this. No network, no key of anybody.
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include <esp_crt_bundle.h>
#include <esp_timer.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_cache.h>
#include <mbedtls/ssl_ticket.h>
#include <mbedtls/x509_crt.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <vector>

#include "support/tls_resume_cases.h"

extern "C" {
int __real_mbedtls_ssl_handshake(mbedtls_ssl_context*);
int __wrap_mbedtls_ssl_handshake(mbedtls_ssl_context*);
int __wrap_mbedtls_ssl_read(mbedtls_ssl_context*, unsigned char*, size_t);
void __wrap_mbedtls_ssl_free(mbedtls_ssl_context*);
int esp_crt_verify_callback(void*, mbedtls_x509_crt*, int, uint32_t*);
void lab_give_new_ticket(mbedtls_ssl_context*);
// The bundle linked into an image; the lab hands its own to esp_crt_bundle_set.
extern const uint8_t kLinkedStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t kLinkedEnd[] asm("_binary_x509_crt_bundle_end");
const uint8_t kLinkedStart[1] = {0};
const uint8_t kLinkedEnd[1] = {0};
int64_t esp_timer_get_time() { return tlscases::g_nowSec * 1000000; }
}
uint32_t nimbus::tlsresume::groundNow() { return tlscases::g_ground; }

namespace {

using tlscases::Check;
using tlscases::Dial;
using tlscases::Outcome;

void must(bool ok, const char* what) {
  if (ok) return;
  std::printf("the lab itself failed: %s\n", what);
  std::exit(2);
}

mbedtls_entropy_context g_entropy;
mbedtls_ctr_drbg_context g_rng;
bool g_noMemory = false, g_copying = false;
void* callocOrNot(size_t n, size_t s) { return g_noMemory && g_copying ? nullptr : std::calloc(n, s); }

struct Key {
  mbedtls_pk_context pk;
  Key() {
    mbedtls_pk_init(&pk);
    must(!mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) &&
             !mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(pk), mbedtls_ctr_drbg_random, &g_rng),
         "a key");
  }
};

// A certificate for `name` signed by `issuer`'s key.
struct Cert {
  mbedtls_x509_crt crt;
  Cert(const char* name, Key& own, const char* issuerName, Key& issuer, bool ca) {
    mbedtls_x509write_cert w;
    mbedtls_x509write_crt_init(&w);
    mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_subject_key(&w, &own.pk);
    mbedtls_x509write_crt_set_issuer_key(&w, &issuer.pk);
    mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
    unsigned char serial[1] = {7}, der[2048];
    must(!mbedtls_x509write_crt_set_subject_name(&w, (std::string("CN=") + name).c_str()) &&
             !mbedtls_x509write_crt_set_issuer_name(&w, (std::string("CN=") + issuerName).c_str()) &&
             !mbedtls_x509write_crt_set_serial_raw(&w, serial, 1) &&
             !mbedtls_x509write_crt_set_validity(&w, "20200101000000", "20400101000000") &&
             !mbedtls_x509write_crt_set_basic_constraints(&w, ca, -1),
         "a certificate's fields");
    const int n = mbedtls_x509write_crt_der(&w, der, sizeof der, mbedtls_ctr_drbg_random, &g_rng);
    mbedtls_x509_crt_init(&crt);
    must(n > 0 && !mbedtls_x509_crt_parse_der(&crt, der + sizeof der - n, n), "a certificate");
    mbedtls_x509write_crt_free(&w);
  }
};

struct Roots {
  Key known, stranger, leaf;
  Cert knownCrt{"Lab Root", known, "Lab Root", known, true};
  std::vector<uint8_t> bundle;
  // IDF's format (esp_crt_bundle.c): offsets, then for each root the lengths, the subject and the public key.
  Roots() {
    unsigned char key[512];
    const int n = mbedtls_pk_write_pubkey_der(&known.pk, key, sizeof key);
    const mbedtls_x509_buf& subject = knownCrt.crt.subject_raw;
    must(n > 0, "the root's key");
    const auto put = [this](uint32_t v, int bytes) {
      for (int i = 0; i < bytes; ++i) bundle.push_back(uint8_t(v >> (8 * i)));
    };
    put(4, 4);
    put(uint32_t(subject.len), 2);
    put(uint32_t(n), 2);
    bundle.insert(bundle.end(), subject.p, subject.p + subject.len);
    bundle.insert(bundle.end(), key + sizeof key - n, key + sizeof key);
    must(esp_crt_bundle_set(bundle.data(), bundle.size()) == ESP_OK, "the bundle");
  }
};
Roots* g_roots = nullptr;

struct Pipe {
  std::deque<unsigned char> toServer, toClient;
  std::function<void()> late;   // runs in the last step of a whole handshake: the server's end of it arrives
  const mbedtls_ssl_context* client = nullptr;
};
int put(std::deque<unsigned char>& q, const unsigned char* b, size_t n) {
  q.insert(q.end(), b, b + n);
  return int(n);
}
int take(std::deque<unsigned char>& q, unsigned char* b, size_t n) {
  if (q.empty()) return MBEDTLS_ERR_SSL_WANT_READ;
  size_t k = 0;
  for (; k < n && !q.empty(); q.pop_front()) b[k++] = q.front();
  return int(k);
}
int clientSend(void* p, const unsigned char* b, size_t n) { return put(static_cast<Pipe*>(p)->toServer, b, n); }
int clientRecv(void* p, unsigned char* b, size_t n) {
  Pipe& pipe = *static_cast<Pipe*>(p);
  const int at = pipe.client->state;
  if (pipe.late && !pipe.toClient.empty() && at >= MBEDTLS_SSL_SERVER_CHANGE_CIPHER_SPEC && at < MBEDTLS_SSL_HANDSHAKE_OVER) pipe.late();
  return take(pipe.toClient, b, n);
}
int serverSend(void* p, const unsigned char* b, size_t n) { return put(static_cast<Pipe*>(p)->toClient, b, n); }
int serverRecv(void* p, unsigned char* b, size_t n) { return take(static_cast<Pipe*>(p)->toServer, b, n); }
int ended(void*, unsigned char*, size_t) { return MBEDTLS_ERR_SSL_CONN_EOF; }
int closed(void*, unsigned char*, size_t) { return 0; }   // a plain close, as mbedtls_net_recv says it
int reset(void*, const unsigned char*, size_t) { return -0x0050; }   // MBEDTLS_ERR_NET_CONN_RESET

int ownCallback(void* p, mbedtls_x509_crt* c, int d, uint32_t* f) { return esp_crt_verify_callback(p, c, d, f); }

struct Lib {
  struct Server {
    tlscases::Spec spec;
    tlscases::ServerNow now;
    Cert crt;
    mbedtls_ssl_config conf;
    mbedtls_ssl_ticket_context keys;
    mbedtls_ssl_cache_context cache;
    bool offered = false, took = false;

    explicit Server(const tlscases::Spec& s)
        : spec(s), crt(s.name, g_roots->leaf, "Lab Root", s.trusted ? g_roots->known : g_roots->stranger, false) {
      mbedtls_ssl_config_init(&conf);
      must(!mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT),
           "the server's defaults");
      mbedtls_ssl_conf_max_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
      mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &g_rng);
      must(!mbedtls_ssl_conf_own_cert(&conf, &crt.crt, &g_roots->leaf.pk), "the server's certificate");
      mbedtls_ssl_ticket_init(&keys);
      mbedtls_ssl_cache_init(&cache);
      newKeys();
      static const int cbc[] = {MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256, 0};
      if (spec.cbc) mbedtls_ssl_conf_ciphersuites(&conf, cbc);
      if (spec.tickets) mbedtls_ssl_conf_session_tickets_cb(&conf, write, parse, this);
      if (spec.ids) mbedtls_ssl_conf_session_cache(&conf, this, get, set);
    }
    ~Server() {
      mbedtls_ssl_config_free(&conf);
      mbedtls_ssl_ticket_free(&keys);
      mbedtls_ssl_cache_free(&cache);
      mbedtls_x509_crt_free(&crt.crt);
    }
    void newKeys() {
      must(!mbedtls_ssl_ticket_setup(&keys, mbedtls_ctr_drbg_random, &g_rng, MBEDTLS_CIPHER_AES_256_GCM, 86400), "ticket keys");
    }
    void loseKeys() {
      mbedtls_ssl_ticket_free(&keys);
      mbedtls_ssl_ticket_init(&keys);
      newKeys();
    }

    static int write(void* p, const mbedtls_ssl_session* s, unsigned char* b, const unsigned char* end, size_t* n, uint32_t* life) {
      auto& me = *static_cast<Server*>(p);
      if (me.now.givesNone) return MBEDTLS_ERR_SSL_ALLOC_FAILED;   // the library then sends an empty ticket
      const int r = mbedtls_ssl_ticket_write(&me.keys, s, b, end, n, life);
      if (r) return r;
      std::memset(b + *n, 0, me.spec.pad);
      *n += me.spec.pad;
      *life = me.spec.hint;
      return 0;
    }
    static int parse(void* p, mbedtls_ssl_session* s, unsigned char* b, size_t n) {
      auto& me = *static_cast<Server*>(p);
      me.offered = true;
      const int r = mbedtls_ssl_ticket_parse(&me.keys, s, b, n - me.spec.pad);
      me.took = r == 0;
      if (me.now.pretends) s->master[0] ^= 1;
      return r;
    }
    static int get(void* p, unsigned char const* id, size_t n, mbedtls_ssl_session* s) {
      auto& me = *static_cast<Server*>(p);
      me.offered = true;
      const int r = mbedtls_ssl_cache_get(&me.cache, id, n, s);
      me.took = r == 0;
      return r;
    }
    static int set(void* p, unsigned char const* id, size_t n, const mbedtls_ssl_session* s) {
      return mbedtls_ssl_cache_set(&static_cast<Server*>(p)->cache, id, n, s);
    }
  };

  double wholeUs = 0, shortUs = 0;
  int wholes = 0, shorts = 0;

  void noMemory(bool on) { g_noMemory = on; }
  void count(bool shorter, double us) { (shorter ? shortUs : wholeUs) += us, ++(shorter ? shorts : wholes); }

  // ssl_client.cpp start_ssl_client, from the defaults to the bio.
  void client(mbedtls_ssl_context& c, mbedtls_ssl_config& conf, const Dial& d, Pipe& pipe) {
    must(!mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT),
         "the client's defaults");
    if (d.check == Check::Off) {
      mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
    } else if (d.check == Check::OwnRoot) {
      mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
      mbedtls_ssl_conf_ca_chain(&conf, &g_roots->knownCrt.crt, nullptr);
    } else {
      must(esp_crt_bundle_attach(&conf) == ESP_OK, "the bundle's attach");
    }
    if (d.check == Check::Optional) mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    if (d.check == Check::OwnRootToo) mbedtls_ssl_conf_ca_chain(&conf, &g_roots->knownCrt.crt, nullptr);
    if (d.check == Check::OwnCallback) mbedtls_ssl_conf_verify(&conf, ownCallback, nullptr);
    if (d.check == Check::OwnCertificate) must(!mbedtls_ssl_conf_own_cert(&conf, &g_roots->knownCrt.crt, &g_roots->known.pk), "own");
    must(!mbedtls_ssl_set_hostname(&c, d.host.c_str()), "the name");
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &g_rng);
    must(!mbedtls_ssl_setup(&c, &conf), "the client");
    if (d.check == Check::OwnContextCallback) mbedtls_ssl_set_verify(&c, ownCallback, nullptr);
    mbedtls_ssl_set_bio(&c, &pipe, clientSend, clientRecv, nullptr);
  }

  static int serverGoesOn(mbedtls_ssl_context& c, Server& s) {
    if (s.now.renews && c.state <= MBEDTLS_SSL_CLIENT_HELLO) {
      int r = 0;
      while (!r && c.state <= MBEDTLS_SSL_CLIENT_HELLO) r = mbedtls_ssl_handshake_step(&c);
      if (r) return r;
      lab_give_new_ticket(&c);
    }
    return __real_mbedtls_ssl_handshake(&c);
  }
  // As the core does it (ssl_client.cpp data_to_read, get_ssl_receive): what is there is asked with an empty read.
  static bool aWordEachWay(mbedtls_ssl_context& c, mbedtls_ssl_context& s, Pipe& pipe, Dial::Then then,
                           const std::function<void()>& before) {
    if (before) before();
    const unsigned char word[] = "ping";
    unsigned char at[8] = {}, back[8] = {};
    if (then == Dial::WriteFails) mbedtls_ssl_set_bio(&c, &pipe, reset, clientRecv, nullptr);
    if (mbedtls_ssl_write(&c, word, 4) != 4) return false;
    if (__wrap_mbedtls_ssl_read(&c, nullptr, 0) != MBEDTLS_ERR_SSL_WANT_READ) return false;   // nothing yet
    if (then == Dial::Alert) mbedtls_ssl_send_alert_message(&s, MBEDTLS_SSL_ALERT_LEVEL_FATAL, MBEDTLS_SSL_ALERT_MSG_DECRYPT_ERROR);
    if (then == Dial::Close) mbedtls_ssl_set_bio(&c, &pipe, clientSend, closed, nullptr);
    if (then == Dial::Answer || then == Dial::Unread) must(mbedtls_ssl_read(&s, at, 4) == 4 && mbedtls_ssl_write(&s, at, 4) == 4, "the server's word");
    if (__wrap_mbedtls_ssl_read(&c, nullptr, 0) != 0 || !mbedtls_ssl_get_bytes_avail(&c)) {
      if (then == Dial::LetGo) nimbus::tlsresume::letGoDial(&c);
      return false;
    }
    return then != Dial::Unread && __wrap_mbedtls_ssl_read(&c, back, 4) == 4 && !std::memcmp(back, word, 4);
  }

  // One connection, step by step: what each end's handshake last said, and the client's time in it.
  struct Talk {
    mbedtls_ssl_context &c, &v;
    Pipe& pipe;
    Server& s;
    const Dial& d;
    int a = MBEDTLS_ERR_SSL_WANT_READ, b = MBEDTLS_ERR_SSL_WANT_READ;
    double us = 0;

    void clientStep(bool first) {
      const auto t0 = std::chrono::steady_clock::now();
      g_copying = first;   // only the copy of an offered session allocates before the hello is out
      a = __wrap_mbedtls_ssl_handshake(&c);
      g_copying = false;
      us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    }
    void nothingMoreComes() { mbedtls_ssl_set_bio(&c, &pipe, clientSend, ended, nullptr); }
    bool goesOn(bool first) {
      if (a) clientStep(first);
      if (first && d.midway) {   // it may dial the same server itself
        const bool offered = s.offered, took = s.took;
        d.midway();
        s.offered = offered, s.took = took;
      }
      if (a && a != MBEDTLS_ERR_SSL_WANT_READ) return false;
      if (b) b = serverGoesOn(v, s);
      if (d.end == Dial::Hang || d.end == Dial::Vanish) return false;
      if (d.end == Dial::Cut) nothingMoreComes();
      if (!b || b == MBEDTLS_ERR_SSL_WANT_READ) return a || b;
      clientStep(false);   // the server gave up: the client reads its alert, or the end
      nothingMoreComes();
      if (a == MBEDTLS_ERR_SSL_WANT_READ) clientStep(false);
      return false;
    }
  };

  Outcome dial(Server& s, const Dial& d) {
    Pipe pipe;
    s.offered = s.took = false;
    pipe.late = d.late;
    at_ ^= !d.sameClient;
    mbedtls_ssl_context& c = clients_[at_].c;
    mbedtls_ssl_config& conf = clients_[at_].conf;
    pipe.client = &c;
    mbedtls_ssl_context v;
    mbedtls_ssl_init(&c);
    mbedtls_ssl_init(&v);
    mbedtls_ssl_config_init(&conf);
    tlscases::g_ground = d.ground;
    if (d.goOn) nimbus::tlsresume::markDial(&c, d.port, d.lately);
    else mbedtls_ssl_set_user_data_n(&c, tlscases::kForeignMark);
    client(c, conf, d, pipe);
    tlscases::g_ground = d.groundAtHello;
    mbedtls_ssl_conf_encrypt_then_mac(&s.conf, s.now.etm ? MBEDTLS_SSL_ETM_ENABLED : MBEDTLS_SSL_ETM_DISABLED);
    must(!mbedtls_ssl_setup(&v, &s.conf), "the server");
    mbedtls_ssl_set_bio(&v, &pipe, serverSend, serverRecv, nullptr);

    Talk t{c, v, pipe, s, d};
    for (int i = 0; i < 40 && t.goesOn(i == 0); ++i) {
    }
    Outcome out;
    out.offered = s.offered;
    const bool wentOn = !t.a && !c.session->peer_cert, done = !t.a && !t.b;
    must(!done || wentOn == s.took, "both ends say the same about what it was");
    must(d.goOn || mbedtls_ssl_get_user_data_n(&c) == tlscases::kForeignMark, "another library's word is left alone");
    out.secret = done && tlscases::hasSecret(*c.session);
    out.ok = done && aWordEachWay(c, v, pipe, wentOn ? d.then : Dial::Answer, d.unanswered);
    out.shorter = out.ok && wentOn;
    if (out.ok) count(out.shorter, t.us);
    (d.end == Dial::Vanish ? mbedtls_ssl_free : __wrap_mbedtls_ssl_free)(&c);
    mbedtls_ssl_free(&v);
    mbedtls_ssl_config_free(&conf);
    return out;
  }

 private:
  struct {
    mbedtls_ssl_context c;
    mbedtls_ssl_config conf;
  } clients_[2];   // so a new client is at another address, unless the case says it is the same
  int at_ = 0;
};

int g_cases = 0, g_failed = 0;
void report(const char* what, bool held) {
  ++g_cases;
  g_failed += !held;
  std::printf("%s  %s\n", held ? "ok  " : "FAIL", what);
}

}  // namespace

int main() {
  mbedtls_platform_set_calloc_free(callocOrNot, std::free);
  mbedtls_entropy_init(&g_entropy);
  mbedtls_ctr_drbg_init(&g_rng);
  must(!mbedtls_ctr_drbg_seed(&g_rng, mbedtls_entropy_func, &g_entropy, nullptr, 0), "random numbers");
  Roots roots;
  g_roots = &roots;
  Lib lib;
  tlscases::Cases<Lib>(lib, report).all();
  std::printf("client work on this machine: whole %.0f us (%d), short %.0f us (%d)\n", lib.wholeUs / lib.wholes, lib.wholes,
              lib.shortUs / lib.shorts, lib.shorts);
  std::printf("%d cases on mbedTLS %s, %d failed\n%s\n", g_cases, MBEDTLS_VERSION_STRING, g_failed,
              g_failed ? "TLS RESUME LAB RED" : "TLS RESUME LAB GREEN");
  return g_failed ? 1 : 0;
}
