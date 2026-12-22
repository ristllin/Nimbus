#pragma once
// Host stand-in for what src/sys/tls_resume.cpp touches of mbedTLS 3.6 (the library's names and values). How it behaves
// is in test/test_tls_resume; tools/tls_resume_lab runs the same cases on the library itself.
#include <cstddef>
#include <cstdint>

#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_SESSION_TICKETS
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_ETM_DISABLED 0
#define MBEDTLS_SSL_ETM_ENABLED 1
#define MBEDTLS_ERR_SSL_WANT_READ -0x6900
#define MBEDTLS_ERR_SSL_WANT_WRITE -0x6880
#define MBEDTLS_SSL_VERIFY_NONE 0
#define MBEDTLS_SSL_VERIFY_OPTIONAL 1
#define MBEDTLS_SSL_VERIFY_REQUIRED 2
enum { MBEDTLS_SSL_HELLO_REQUEST = 0, MBEDTLS_SSL_SERVER_HELLO = 2, MBEDTLS_SSL_HANDSHAKE_OVER = 16 };

struct mbedtls_x509_crt {
  int root;
};
using mbedtls_vrfy_fn = int (*)(void*, mbedtls_x509_crt*, int, uint32_t*);
struct mbedtls_ssl_session {
  size_t id_len;
  unsigned char id[32];
  unsigned char master[48];
  mbedtls_x509_crt* peer_cert;
  uint32_t verify_result;
  unsigned char* ticket;
  size_t ticket_len;
  uint32_t ticket_lifetime;
  int encrypt_then_mac;
};
union mbedtls_ssl_user_data_t {
  uintptr_t n;
  void* p;
};
struct mbedtls_ssl_config {
  uint8_t authmode;
  mbedtls_x509_crt* ca_chain;
  mbedtls_vrfy_fn f_vrfy;
  void* key_cert;
  mbedtls_ssl_user_data_t user_data;
};
struct mbedtls_ssl_context {
  const mbedtls_ssl_config* conf;
  int state;
  mbedtls_ssl_session* session;
  mbedtls_ssl_session* session_negotiate;
  char* hostname;
  mbedtls_vrfy_fn f_vrfy;
  mbedtls_ssl_user_data_t user_data;
  void* wire;   // the stand-in's own: the other end
};

inline void (*fake_mbedtls_word_set)() = nullptr;   // the stand-in's own: runs when a context's word was written
inline void mbedtls_ssl_set_user_data_n(mbedtls_ssl_context* ssl, uintptr_t n) {
  ssl->user_data.n = n;
  if (fake_mbedtls_word_set) fake_mbedtls_word_set();
}
inline uintptr_t mbedtls_ssl_get_user_data_n(mbedtls_ssl_context* ssl) { return ssl->user_data.n; }
extern "C" int mbedtls_ssl_set_session(mbedtls_ssl_context* ssl, const mbedtls_ssl_session* session);
extern "C" void mbedtls_ssl_session_free(mbedtls_ssl_session* session);
extern "C" size_t mbedtls_ssl_get_bytes_avail(const mbedtls_ssl_context* ssl);
