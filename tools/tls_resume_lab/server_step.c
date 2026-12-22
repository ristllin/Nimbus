/* What only the library's internal header can reach (it does not compile as C++). */
#include "ssl_misc.h"

/* A server that gives a new ticket although it went on from the old one. */
void lab_give_new_ticket(mbedtls_ssl_context *ssl) { ssl->handshake->new_session_ticket = 1; }
