#pragma once
// Host stand-in: IDF's certificate bundle, as far as src/sys/tls_resume.cpp asks it.
#include <mbedtls/ssl.h>
extern "C" bool esp_crt_bundle_in_use(const mbedtls_x509_crt* ca_chain);
