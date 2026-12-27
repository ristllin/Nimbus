# nimbusd - the hosted Nimbus daemon (Virtual Nimbus).
#
# Multi-stage: a build stage with the toolchain + ArduinoJson + solide-drivers
# headers compiles the daemon; the runtime stage carries only the binary, its
# shared libs (libcurl + libstdc++), CA certificates, and a non-root user.
#
# Build context is the NIMBUS REPO ROOT (the daemon needs lib/core, lib/harness,
# include/, and a sibling solide-drivers checkout):
#   docker build -f nimbusd/Dockerfile -t nimbusd:dev .
#
# The image reads secrets from the environment (a mounted Secret in k8s) and
# persists memory under /data (mount a PVC there). See nimbusd/README.md.
FROM debian:12-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
        g++ make git ca-certificates libcurl4-openssl-dev python3 \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
# The engine sources + the daemon.
COPY lib ./lib
COPY include ./include
COPY nimbusd ./nimbusd
# The one firmware header the daemon shares (nimbusd/src/hosted_send.h includes it; header-only, and it
# includes only lib/ headers and ArduinoJson). Only this file, never all of src/: the rest is device code the
# daemon must not compile against, the context has no .dockerignore, so `COPY src` would carry any untracked
# local file under src/ into the build stage, and every firmware edit would rebuild this layer.
# tools/release_gate/test_nimbusd_image_sources.py fails when a daemon include from src/ is not copied here.
COPY src/agent/tools_plain_send.h ./src/agent/tools_plain_send.h
# The daemon's test suite reuses the host suite (test/support/ fakes and the
# generated contract headers under test/test_router_refusal_contract/); without
# them `make test` cannot build in the image and the release build fails.
COPY test ./test
# Header-only deps the Makefile expects: ArduinoJson (pinned v7) as the native
# libdep, and the solide-drivers portable headers as a sibling checkout.
ARG ARDUINOJSON_REF=v7.4.3
# Pin the solide-drivers headers to the SAME tag platformio.ini consumes for the
# device build (currently v0.8.1). A stale pin here compiled the daemon against
# older portable headers than the firmware, so a header the engine now needs was
# missing and the image build failed (or, worse, drifted).
ARG SOLIDE_DRIVERS_REF=v0.8.1
# Unity's header (the version pio test -e native resolves): test/support/tx_battery/pending.h,
# which the hosted tests include through stub_wire.h, names unity.h.
ARG UNITY_REF=v2.6.1
# The Makefile resolves ArduinoJson from .pio/libdeps/native and solide-drivers
# as the sibling $(REPO)/../solide-drivers; REPO is /src, so the sibling is
# exactly /solide-drivers.
RUN git clone --depth 1 --branch ${ARDUINOJSON_REF} https://github.com/bblanchon/ArduinoJson.git \
        /src/.pio/libdeps/native/ArduinoJson \
    && git clone --depth 1 --branch ${SOLIDE_DRIVERS_REF} https://github.com/ristllin/solide-drivers.git \
        /solide-drivers \
    && git clone --depth 1 --branch ${UNITY_REF} https://github.com/ThrowTheSwitch/Unity.git \
        /src/.pio/libdeps/native/Unity
WORKDIR /src/nimbusd
# make clean first: the build context may carry a host (macOS) build/ dir, and a
# stale Mach-O object would fail the Linux link with "file format not recognized".
# MAKE_JOBS: one by default, since each compile can hold over a gigabyte and a parallel
# build ran out of memory in a 7 GB Docker VM.
ARG MAKE_JOBS=1
# The tests run as a normal user: the cases that make a folder refuse writes skip themselves as root.
RUN useradd -r -m builder && chown -R builder /src/nimbusd
USER builder
RUN make clean && make -j${MAKE_JOBS} daemon && make -j${MAKE_JOBS} test

FROM debian:12-slim AS runtime
# curl (not just libcurl4) is required by the HEALTHCHECK below and by the release
# smoke test: libcurl4 is only the shared library, so the `curl` CLI must be present.
RUN apt-get update && apt-get install -y --no-install-recommends \
        curl libcurl4 ca-certificates tzdata \
    && rm -rf /var/lib/apt/lists/* \
    && useradd -r -u 10001 -m -d /home/nimbus nimbus \
    && mkdir -p /data && chown nimbus:nimbus /data
COPY --from=build /src/nimbusd/build/nimbusd /usr/local/bin/nimbusd
# The image tag this build carries, surfaced by /api/state as `image` (CUM-444) so
# the portal can show the engine version (`fw`) primary and the image tag secondary.
# The release workflow passes the pushed tag; unset in a local/dev build (honestly "").
ARG NIMBUSD_IMAGE_TAG=""
USER nimbus
VOLUME ["/data"]
# NIMBUSD_ENGINE=2: a hosted instance runs engine 2. The image sets it, so an instance put back to an older
# image runs that image's own engine again.
ENV NIMBUSD_DATA_DIR=/data \
    NIMBUSD_ENGINE=2 \
    NIMBUSD_CONTROL_ADDR=127.0.0.1 \
    NIMBUSD_CONTROL_PORT=8787 \
    NIMBUSD_IMAGE_TAG=${NIMBUSD_IMAGE_TAG}
EXPOSE 8787
# Liveness: the ungated health endpoint. Readiness (/readyz) is gated and probed
# by the sidecar/relay, not the kubelet, since it needs the web token.
HEALTHCHECK --interval=30s --timeout=3s --start-period=10s --retries=3 \
    CMD curl -fsS http://127.0.0.1:${NIMBUSD_CONTROL_PORT}/healthz || exit 1
ENTRYPOINT ["/usr/local/bin/nimbusd"]
