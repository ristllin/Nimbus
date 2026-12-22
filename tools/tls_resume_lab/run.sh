#!/bin/bash
# Runs the rules of src/sys/tls_resume.cpp against mbedTLS's own sources and IDF's own certificate bundle (lane E2-TLS1).
#   tools/tls_resume_lab/run.sh [build folder]
# The sources are IDF's copy, which PlatformIO keeps in packages/framework-espidf (MBEDTLS_COMPONENT names another place);
# their version must be the one of the headers the device image is built with. Exit 77: no sources here.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
PACKAGES=${PLATFORMIO_PACKAGES_DIR:-$HOME/.platformio/packages}
COMPONENT=${MBEDTLS_COMPONENT:-$PACKAGES/framework-espidf/components/mbedtls}
OUT=${1:-$ROOT/.pio/tls_resume_lab}
M=$COMPONENT/mbedtls
if [ ! -f "$M/library/ssl_tls.c" ]; then echo "tls_resume_lab: no mbedTLS sources at $M"; exit 77; fi
version() { sed -n 's/^#define MBEDTLS_VERSION_STRING  *"\(.*\)".*/\1/p' "$1/mbedtls/build_info.h"; }
SHIPPED=$PACKAGES/framework-arduinoespressif32-libs/esp32s3/include/mbedtls/mbedtls/include
if [ -d "$SHIPPED" ] && [ "$(version "$SHIPPED")" != "$(version "$M/include")" ]; then
  echo "tls_resume_lab: the sources are $(version "$M/include"), the core ships $(version "$SHIPPED")"; exit 1
fi

mkdir -p "$OUT/obj" "$OUT/fake"
OUT=$(cd "$OUT" && pwd)
# The library's default configuration without TLS 1.3, which the core does not have either (sdkconfig).
cat > "$OUT/lab_config.h" <<'CONFIG'
#include "mbedtls/mbedtls_config.h"
#undef MBEDTLS_SSL_PROTO_TLS1_3
#undef MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#undef MBEDTLS_PSA_CRYPTO_C
#undef MBEDTLS_PSA_CRYPTO_STORAGE_C
#undef MBEDTLS_PSA_ITS_FILE_C
#undef MBEDTLS_LMS_C
#define MBEDTLS_PLATFORM_MEMORY
CONFIG
printf '#pragma once\ntypedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_ERR_INVALID_ARG 0x102\n' > "$OUT/fake/esp_err.h"
printf '#pragma once\n#include "esp_err.h"\n#define likely(x) (x)\n#define unlikely(x) (x)\n' > "$OUT/fake/esp_check.h"
printf '#pragma once\n#define ESP_LOGE(t, ...) ((void)(t))\n#define ESP_LOGI(t, ...) ((void)(t))\n#define ESP_LOGD(t, ...) ((void)(t))\n' > "$OUT/fake/esp_log.h"
printf '#pragma once\n#include <stdint.h>\n#ifdef __cplusplus\nextern "C"\n#endif\nint64_t esp_timer_get_time(void);\n' > "$OUT/fake/esp_timer.h"

CONFIG=(-I"$OUT" '-DMBEDTLS_CONFIG_FILE="lab_config.h"' -I"$M/include")
if [ ! -f "$OUT/libmbed.a" ]; then
  (cd "$OUT/obj" && printf '%s\n' "$M"/library/*.c | xargs -P "${JOBS:-4}" -n 8 cc -w -O1 "${CONFIG[@]}" -I"$M/library" -c)
  ar rcs "$OUT/libmbed.a.part" "$OUT"/obj/*.o 2> /dev/null
  mv "$OUT/libmbed.a.part" "$OUT/libmbed.a"
fi
cc -w -O1 "${CONFIG[@]}" -I"$OUT/fake" -I"$COMPONENT/esp_crt_bundle/include" -DCONFIG_MBEDTLS_CERTIFICATE_BUNDLE_MAX_CERTS=200 \
  -c "$COMPONENT/esp_crt_bundle/esp_crt_bundle.c" -o "$OUT/bundle.o"
cc -w -O1 "${CONFIG[@]}" -I"$M/library" -c "$ROOT/tools/tls_resume_lab/server_step.c" -o "$OUT/server_step.o"
# The library's own calls under their real names, as the linker's --wrap gives them on the device.
cat > "$OUT/real.c" <<'REAL'
#include "mbedtls/ssl.h"
int __real_mbedtls_ssl_handshake(mbedtls_ssl_context* s) { return mbedtls_ssl_handshake(s); }
int __real_mbedtls_ssl_read(mbedtls_ssl_context* s, unsigned char* b, size_t n) { return mbedtls_ssl_read(s, b, n); }
void __real_mbedtls_ssl_free(mbedtls_ssl_context* s) { mbedtls_ssl_free(s); }
REAL
cc -w -O1 "${CONFIG[@]}" -c "$OUT/real.c" -o "$OUT/real.o"
c++ -std=gnu++17 -Wall -Wextra -O1 -g ${LAB_FLAGS:-} "${CONFIG[@]}" -I"$OUT/fake" -I"$COMPONENT/esp_crt_bundle/include" \
  -I"$ROOT/src" -I"$ROOT/test" -I"$ROOT/lib/core/include" -I"$ROOT/test/support/device_fakes" -DNIMBUS_TLS_RESUME_HOST \
  "${LAB_SOURCE:-$ROOT/src/sys/tls_resume.cpp}" "$ROOT/tools/tls_resume_lab/handshakes.cpp" \
  "$OUT/bundle.o" "$OUT/server_step.o" "$OUT/real.o" "$OUT/libmbed.a" -o "$OUT/handshakes"
"$OUT/handshakes"
