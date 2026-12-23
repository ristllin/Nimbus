// lat_tls.cpp - where a TLS handshake's time goes (lane E2-LAT4; a test image only, see lat_trace.h). The library is the
// shipped one, untouched: the linker hands the calls between its files to the wrappers below (platformio.ini
// lat_trace_flags), which look at the clock. The turn task's dials are timed: name, TCP, the client's setup, then each step
// of the handshake split into work and waiting for the network, and inside the work every certificate read, every
// signature checked and both halves of the key exchange.
#include "lat_trace.h"
#if defined(NIMBUS_TEST) && defined(NIMBUS_LAT_TRACE)
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/platform.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include <cstring>

namespace nimbus::lat {
namespace {

constexpr int kSteps = 17, kSigs = 8;
constexpr uint32_t kDials = 24;

struct Sig {
  uint32_t us;
  uint16_t bits;      // of the key that is asked
  bool ec, chain;     // a curve's, else RSA; one of the certificates', else the server's own over the key exchange
};
struct Dial {
  char host[24];
  uint32_t atMs, nameUs, tcpUs, setupUs, allUs, parseUs, makeUs, secretUs;
  uint32_t workUs[kSteps], waitUs[kSteps];
  uint32_t blocks, small;   // allocations of the library in the handshake, and of them those of 128 B or less
  Sig sig[kSigs];
  uint8_t sigs, certs, curve, done;   // done: 1 whole, 2 short, 0 not finished
};

// What the library allocates its blocks with (main.cpp gives it PSRAM alone); the bench may put the small ones inside.
size_t s_inside = 0;
Dial* s_dials = nullptr;
uint32_t s_n = 0;
Dial* volatile s_now = nullptr;           // the dial being timed
TaskHandle_t volatile s_who = nullptr;    // the turn task, which alone sets the two
bool volatile s_on = false;
uint32_t s_begin = 0, s_mark = 0, s_waitFrom = 0;
int s_waitStep = -1, s_step = 0;
const uint16_t kP256First[] = {MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, MBEDTLS_SSL_IANA_TLS_GROUP_X25519,
                               MBEDTLS_SSL_IANA_TLS_GROUP_SECP384R1, MBEDTLS_SSL_IANA_TLS_GROUP_SECP521R1,
                               MBEDTLS_SSL_IANA_TLS_GROUP_NONE};
bool s_p256First = false;

uint32_t us() { return (uint32_t)esp_timer_get_time(); }
// The dial being timed, for the task it belongs to.
Dial* mine() { return s_who == xTaskGetCurrentTaskHandle() ? s_now : nullptr; }
// The time since the last mark, which moves here.
uint32_t lap() {
  const uint32_t was = s_mark;
  s_mark = us();
  return s_mark - was;
}

void* give(size_t n, size_t each) {
  const size_t bytes = n * each;
  if (Dial* d = mine()) d->blocks++, d->small += bytes <= 128;
  if (bytes <= s_inside)
    if (void* p = heap_caps_calloc(n, each, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) return p;
  return heap_caps_calloc(n, each, MALLOC_CAP_SPIRAM);
}
void asShipped() {
  mbedtls_platform_set_calloc_free([](size_t n, size_t sz) -> void* { return heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM); }, free);
}

void finish(uint8_t how) {
  s_now->allUs = us() - s_begin;
  s_now->done = how;
  s_now = nullptr;
  s_n++;
}

const char* stepName(int i) {
  static const char* const k[kSteps] = {"", "client hello", "server hello", "certificate", "key exchange", "certificate request",
                                        "server done", "own certificate", "own key", "own proof", "own cipher", "own finish",
                                        "server cipher", "server finish", "flush", "wrapup", "ticket"};
  return k[i];
}
const char* curveName(int id) {
  const mbedtls_ecp_curve_info* c = mbedtls_ecp_curve_info_from_grp_id((mbedtls_ecp_group_id)id);
  return c ? c->name : "none";
}

// One dial as a line of JSON, written at once (another task's log would fall into it): tools/lat_report.py tls makes the table.
void show(const Dial& d) {
  char part[420];
  snprintf(part, sizeof part,
           "LAT TLS {\"host\":\"%s\",\"at\":%u,\"done\":\"%s\",\"name\":%u,\"tcp\":%u,\"setup\":%u,\"all\":%u,"
           "\"parse\":%u,\"certs\":%u,\"curve\":\"%s\",\"make\":%u,\"secret\":%u,\"blocks\":%u,\"small\":%u,\"steps\":{",
           d.host, (unsigned)d.atMs, d.done == 1 ? "whole" : d.done == 2 ? "short" : "failed", (unsigned)d.nameUs, (unsigned)d.tcpUs,
           (unsigned)d.setupUs, (unsigned)d.allUs, (unsigned)d.parseUs, (unsigned)d.certs, curveName(d.curve),
           (unsigned)d.makeUs, (unsigned)d.secretUs, (unsigned)d.blocks, (unsigned)d.small);
  String out = part;
  const char* comma = "";
  for (int i = 0; i < kSteps; i++)
    if (d.workUs[i] || d.waitUs[i]) {
      snprintf(part, sizeof part, "%s\"%s\":[%u,%u]", comma, stepName(i), (unsigned)d.workUs[i], (unsigned)d.waitUs[i]);
      out += part;
      comma = ",";
    }
  out += "},\"sigs\":[";
  for (int i = 0; i < d.sigs && i < kSigs; i++) {
    const Sig& s = d.sig[i];
    snprintf(part, sizeof part, "%s[\"%s\",\"%s\",%u,%u]", i ? "," : "", s.chain ? "chain" : "key",
             s.ec ? "EC" : "RSA", (unsigned)s.bits, (unsigned)s.us);
    out += part;
  }
  out += "]}\n";
  Serial.print(out);
  Serial.flush();
}

// ---- what one operation costs on this chip ------------------------------------------------------------------------

int rng(void*, unsigned char* b, size_t n) {
  esp_fill_random(b, n);
  return 0;
}
struct Mpi : mbedtls_mpi {
  Mpi() { mbedtls_mpi_init(this); }
  ~Mpi() { mbedtls_mpi_free(this); }
};
struct Point : mbedtls_ecp_point {
  Point() { mbedtls_ecp_point_init(this); }
  ~Point() { mbedtls_ecp_point_free(this); }
};
struct Group : mbedtls_ecp_group {
  explicit Group(mbedtls_ecp_group_id id) {
    mbedtls_ecp_group_init(this);
    mbedtls_ecp_group_load(this, id);
  }
  ~Group() { mbedtls_ecp_group_free(this); }
};

template <class F>
uint32_t cost(int times, F&& f) {
  esp_task_wdt_reset();
  const uint32_t t0 = us();
  for (int i = 0; i < times; i++) f();
  return (us() - t0) / times;
}

// The device's half of a key exchange (its own key, then the secret), and a signature's check by a key of that curve.
void curve(mbedtls_ecp_group_id id, bool signs) {
  Group g(id);
  Mpi d, d2, z;
  Point q, q2;
  int rc = mbedtls_ecdh_gen_public(&g, &d2, &q2, rng, nullptr);   // the server's
  const uint32_t make = cost(3, [&] { rc |= mbedtls_ecdh_gen_public(&g, &d, &q, rng, nullptr); });
  const uint32_t secret = cost(3, [&] { rc |= mbedtls_ecdh_compute_shared(&g, &z, &q2, &d, rng, nullptr); });
  uint32_t check = 0;
  if (signs) check = cost(2, [&] { rc |= mbedtls_ecp_muladd(&g, &q, &d, &g.G, &d2, &q2); });
  Serial.printf("LAT CURVE inside=%u %s own key %u us, secret %u us, signature check %u us rc=%d\n", (unsigned)s_inside,
                curveName(id), (unsigned)make, (unsigned)secret, (unsigned)check, rc);
}

// x to the 65537 modulo a number of `bits`: an RSA signature's check. The second time the number's own constant is kept.
void rsa(size_t bits) {
  Mpi n, x, e, z, rr;
  int rc = mbedtls_mpi_fill_random(&n, bits / 8, rng, nullptr);
  rc |= mbedtls_mpi_set_bit(&n, 0, 1) | mbedtls_mpi_set_bit(&n, bits - 1, 1) | mbedtls_mpi_lset(&e, 65537);
  rc |= mbedtls_mpi_fill_random(&x, bits / 8 - 1, rng, nullptr);
  const uint32_t first = cost(1, [&] { rc |= mbedtls_mpi_exp_mod(&z, &x, &e, &n, &rr); });
  const uint32_t next = cost(3, [&] { rc |= mbedtls_mpi_exp_mod(&z, &x, &e, &n, &rr); });
  Serial.printf("LAT CURVE inside=%u RSA %u check %u us, of them its constant %u us rc=%d\n", (unsigned)s_inside, (unsigned)bits,
                (unsigned)first, (unsigned)(first > next ? first - next : 0), rc);
}

// 256 by 256 bits, the step every curve is made of: by the chip's multiplier as the library asks it, and by the processor.
void multiply() {
  Mpi a, b, z;
  int rc = mbedtls_mpi_fill_random(&a, 32, rng, nullptr) | mbedtls_mpi_fill_random(&b, 32, rng, nullptr);
  rc |= mbedtls_mpi_set_bit(&a, 255, 1) | mbedtls_mpi_set_bit(&b, 255, 1);
  const uint32_t hw = cost(4, [&] { for (int i = 0; i < 250; i++) rc |= mbedtls_mpi_mul_mpi(&z, &a, &b); });
  uint32_t out[16];
  const uint32_t sw = cost(4, [&] {
    for (int i = 0; i < 250; i++) {
      memset(out, 0, sizeof out);
      for (int j = 0; j < 8; j++) {
        uint32_t carry = 0;
        for (int k = 0; k < 8; k++) {
          const uint64_t t = (uint64_t)a.p[j] * b.p[k] + out[j + k] + carry;
          out[j + k] = (uint32_t)t;
          carry = (uint32_t)(t >> 32);
        }
        out[j + 8] = carry;
      }
      asm volatile("" : : "r"(out) : "memory");
    }
  });
  const bool same = !rc && !memcmp(out, z.p, sizeof out);
  const auto block = [](uint32_t caps) { return cost(4, [&] { for (int i = 0; i < 250; i++) heap_caps_free(heap_caps_calloc(1, 36, caps)); }) * 4; };
  Serial.printf("LAT CURVE multiply 256 bits: the chip's multiplier %u ns, the processor %u ns (same=%d); a block of 36 B: PSRAM %u ns, "
                "internal %u ns\n", (unsigned)(hw * 4), (unsigned)(sw * 4), int(same), (unsigned)block(MALLOC_CAP_SPIRAM),
                (unsigned)block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

bool curves() {
  const size_t was = s_inside;
  mbedtls_platform_set_calloc_free(give, free);
  for (const size_t inside : {size_t{0}, size_t{128}, size_t{600}}) {
    s_inside = inside;
    curve(MBEDTLS_ECP_DP_CURVE25519, false);
    curve(MBEDTLS_ECP_DP_SECP256R1, true);
    curve(MBEDTLS_ECP_DP_SECP384R1, true);
    rsa(2048);
    rsa(4096);
  }
  s_inside = was;
  if (!s_on) asShipped();
  multiply();
  return true;
}

// The setting `arg` names; false: none, or not possible.
bool set(const char* arg) {
  int inside = 0;
  if (sscanf(arg, "inside %d", &inside) == 1) {
    if (inside < 0 || inside > 4096) return false;
    s_inside = (size_t)inside;
    return true;
  }
  if (!strcmp(arg, "p256") || !strcmp(arg, "x25519")) return s_p256First = arg[0] == 'p', true;
  if (!strcmp(arg, "off")) return s_on = false, asShipped(), true;
  if (strcmp(arg, "on") != 0) return false;
  if (!s_dials) s_dials = (Dial*)heap_caps_calloc(kDials, sizeof(Dial), MALLOC_CAP_SPIRAM);
  if (!s_dials) return false;
  s_n = 0;
  s_on = true;
  mbedtls_platform_set_calloc_free(give, free);   // the counting alone, unless "inside" says more
  return true;
}

}  // namespace

bool tlsCommand(const String& arg) {
  if (arg == "CURVE") return curves();
  if (arg == "TLS ?")
    for (uint32_t i = s_n > kDials ? s_n - kDials : 0; i < s_n; i++) show(s_dials[i % kDials]);
  else if (!arg.startsWith("TLS ") || !set(arg.c_str() + 4))
    return false;
  Serial.printf("LAT TLS %s dials=%u first=%s inside=%u\n", s_on ? "on" : "off", (unsigned)s_n, s_p256First ? "p256" : "x25519",
                (unsigned)s_inside);
  Serial.flush();
  return true;
}

// The device's one dial seam (net_util.h): a TLS dial begins, its name not looked up yet.
void dialBegins() {
  if (!s_on || strcmp(pcTaskGetName(nullptr), "tg_poll") != 0) return;
  Dial* const d = &s_dials[s_n % kDials];   // one that never came to its handshake is written over
  memset(d, 0, sizeof *d);
  d->atMs = millis();
  s_who = xTaskGetCurrentTaskHandle();
  s_now = d;
  s_waitStep = -1;
  s_mark = us();
}

}  // namespace nimbus::lat

using namespace nimbus::lat;
extern "C" {
int __real_lwip_connect(int, const struct sockaddr*, socklen_t);
int __real_mbedtls_ctr_drbg_seed(mbedtls_ctr_drbg_context*, int (*)(void*, unsigned char*, size_t), void*, const unsigned char*, size_t);
int __real_mbedtls_ssl_setup(mbedtls_ssl_context*, const mbedtls_ssl_config*);
int __real_mbedtls_ssl_write_client_hello(mbedtls_ssl_context*);
int __real_mbedtls_ssl_handshake_client_step(mbedtls_ssl_context*);
int __real_mbedtls_x509_crt_parse_der(mbedtls_x509_crt*, const unsigned char*, size_t);
int __real_mbedtls_mpi_exp_mod(mbedtls_mpi*, const mbedtls_mpi*, const mbedtls_mpi*, const mbedtls_mpi*, mbedtls_mpi*);
int __real_mbedtls_ecdsa_read_signature(mbedtls_ecdsa_context*, const unsigned char*, size_t, const unsigned char*, size_t);
int __real_mbedtls_ecdh_make_public(mbedtls_ecdh_context*, size_t*, unsigned char*, size_t, int (*)(void*, unsigned char*, size_t), void*);
int __real_mbedtls_ecdh_calc_secret(mbedtls_ecdh_context*, size_t*, unsigned char*, size_t, int (*)(void*, unsigned char*, size_t), void*);

int __wrap_lwip_connect(int fd, const struct sockaddr* to, socklen_t len) {
  if (Dial* d = mine()) d->nameUs = lap();
  return __real_lwip_connect(fd, to, len);
}
int __wrap_mbedtls_ctr_drbg_seed(mbedtls_ctr_drbg_context* c, int (*f)(void*, unsigned char*, size_t), void* e, const unsigned char* p,
                                 size_t n) {
  if (Dial* d = mine(); d && !d->tcpUs) d->tcpUs = lap();   // the first thing done on a connected socket
  return __real_mbedtls_ctr_drbg_seed(c, f, e, p, n);
}
int __wrap_mbedtls_ssl_setup(mbedtls_ssl_context* ssl, const mbedtls_ssl_config* conf) {
  if (s_on && s_p256First) mbedtls_ssl_conf_groups(const_cast<mbedtls_ssl_config*>(conf), kP256First);
  const int rc = __real_mbedtls_ssl_setup(ssl, conf);
  if (Dial* d = mine()) {   // the last thing before the handshake; the core has set the name (ssl_client.cpp start_ssl_client)
    d->setupUs = lap();
    s_begin = s_mark;
    strlcpy(d->host, ssl->hostname ? ssl->hostname : "?", sizeof d->host);
  }
  return rc;
}

// The library's handshake step does its first two states itself (ssl_tls.c mbedtls_ssl_handshake_step, 3.6.5): the hello is
// written here, and the client step below is asked from the server's hello on.
int __wrap_mbedtls_ssl_write_client_hello(mbedtls_ssl_context* ssl) {
  const uint32_t t0 = us();
  const int rc = __real_mbedtls_ssl_write_client_hello(ssl);
  if (Dial* d = mine()) d->workUs[MBEDTLS_SSL_CLIENT_HELLO] += us() - t0;
  return rc;
}
int __wrap_mbedtls_ssl_handshake_client_step(mbedtls_ssl_context* ssl) {
  Dial* d = mine();
  if (!d) return __real_mbedtls_ssl_handshake_client_step(ssl);
  const int step = s_step = ssl->state;
  const uint32_t t0 = us();
  const int rc = __real_mbedtls_ssl_handshake_client_step(ssl);
  const uint32_t t1 = us();
  if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
    if (s_waitStep < 0) s_waitStep = step, s_waitFrom = t0;   // it looked, and nothing was there
    return rc;
  }
  if (s_waitStep >= 0 && s_waitStep < kSteps) d->waitUs[s_waitStep] += t0 - s_waitFrom;
  s_waitStep = -1;
  if (step < kSteps) d->workUs[step] += t1 - t0;
  if (rc != 0) finish(0);
  else if (ssl->state == MBEDTLS_SSL_HANDSHAKE_OVER) finish(ssl->session && !ssl->session->peer_cert ? 2 : 1);
  return rc;
}

int __wrap_mbedtls_x509_crt_parse_der(mbedtls_x509_crt* c, const unsigned char* b, size_t n) {
  const uint32_t t0 = us();
  const int rc = __real_mbedtls_x509_crt_parse_der(c, b, n);
  if (Dial* d = mine()) d->parseUs += us() - t0, d->certs++;
  return rc;
}
// A signature is one power modulo the key's number (RSA) or one sum on the key's curve; what is left of the step around it
// is hashing, names and the search for the root.
static void signature(size_t bits, bool ec, uint32_t took) {
  Dial* d = mine();
  if (!d || (s_step != MBEDTLS_SSL_SERVER_CERTIFICATE && s_step != MBEDTLS_SSL_SERVER_KEY_EXCHANGE)) return;
  if (d->sigs < kSigs) d->sig[d->sigs] = {took, (uint16_t)bits, ec, s_step == MBEDTLS_SSL_SERVER_CERTIFICATE};
  d->sigs++;
}
int __wrap_mbedtls_mpi_exp_mod(mbedtls_mpi* x, const mbedtls_mpi* a, const mbedtls_mpi* e, const mbedtls_mpi* n, mbedtls_mpi* rr) {
  const uint32_t t0 = us();
  const int rc = __real_mbedtls_mpi_exp_mod(x, a, e, n, rr);
  signature(mbedtls_mpi_bitlen(n), false, us() - t0);
  return rc;
}
int __wrap_mbedtls_ecdsa_read_signature(mbedtls_ecdsa_context* key, const unsigned char* h, size_t hn, const unsigned char* s, size_t sn) {
  const uint32_t t0 = us();
  const int rc = __real_mbedtls_ecdsa_read_signature(key, h, hn, s, sn);
  signature(key->grp.pbits, true, us() - t0);
  return rc;
}
int __wrap_mbedtls_ecdh_make_public(mbedtls_ecdh_context* c, size_t* on, unsigned char* b, size_t bn,
                                    int (*f)(void*, unsigned char*, size_t), void* p) {
  const uint32_t t0 = us();
  const int rc = __real_mbedtls_ecdh_make_public(c, on, b, bn, f, p);
  if (Dial* d = mine()) d->makeUs = us() - t0, d->curve = (uint8_t)c->grp_id;
  return rc;
}
int __wrap_mbedtls_ecdh_calc_secret(mbedtls_ecdh_context* c, size_t* on, unsigned char* b, size_t bn,
                                    int (*f)(void*, unsigned char*, size_t), void* p) {
  const uint32_t t0 = us();
  const int rc = __real_mbedtls_ecdh_calc_secret(c, on, b, bn, f, p);
  if (Dial* d = mine()) d->secretUs = us() - t0;
  return rc;
}
}
#endif
