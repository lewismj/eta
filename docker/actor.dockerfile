# syntax=docker/dockerfile:1
#
# actor.dockerfile - An Eta actor node: the same image runs as a worker or
# as the coordinator (see entrypoint.sh and README.md).
#
# Build (the build context is this docker/ folder):
#   docker build -f docker/actor.dockerfile -t eta-actor:dev docker
#
# Needs a Linux x86_64 Eta release bundle at docker/dist/eta-linux-x86_64.tar.gz
# (or pass --build-arg ETA_BUNDLE=dist/<name>.tar.gz). The bundle is built on
# Ubuntu 24.04, so this image uses the same base for a matching glibc.

FROM ubuntu:24.04

ARG ETA_BUNDLE=dist/eta-linux-x86_64.tar.gz
# 1 runs `eta-node selftest` at the end of the build (loads every sidecar).
ARG ETA_SELFTEST=1

# System libraries the binaries and sidecars link against: OpenMP (LightGBM,
# torch), OpenSSL and zlib (libcurl in eta-http), libuuid, CA roots for HTTPS
# (eta-http, DuckDB). libtorch itself ships in the bundle's lib/.
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      ca-certificates libgomp1 libssl3t64 libuuid1 zlib1g \
 && rm -rf /var/lib/apt/lists/*

# Eta runtime: bin/ (eta, etai, etac, ...), lib/ (libtorch), stdlib/
# (precompiled .etac), packages/ (stdlib sidecars and LightGBM, DuckDB, HTTP).
COPY ${ETA_BUNDLE} /tmp/eta.tar.gz
RUN mkdir -p /opt/eta \
 && tar -xzf /tmp/eta.tar.gz -C /opt/eta --strip-components=1 \
 && rm /tmp/eta.tar.gz

ENV PATH=/opt/eta/bin:$PATH \
    LD_LIBRARY_PATH=/opt/eta/lib \
    ETA_MODULE_PATH=/opt/eta/stdlib:/opt/eta/packages

# Fail the build unless the bundle has every sidecar and every binary and
# shared library resolves its dependencies (a missing system library shows
# up here, not when a worker first calls torch).
RUN set -e; cd /opt/eta; missing=""; \
    for f in \
      packages/stdlib/native/log/native/linux-x64/libeta_log.so \
      packages/stdlib/native/nng/native/linux-x64/libeta_nng.so \
      packages/stdlib/native/stats/native/linux-x64/libeta_stats.so \
      packages/stdlib/native/torch/native/linux-x64/libeta_torch.so \
      packages/stdlib/native/ui/native/linux-x64/libeta_ui.so \
      packages/ml/native/lightgbm/libs/amd64/libeta_lightgbm.so \
      packages/db/native/duckdb/libs/amd64/libeta_duckdb.so \
      packages/net/native/http/libs/amd64/libeta_http.so; \
    do [ -f "$f" ] || missing="$missing\n  $f"; done; \
    if [ -n "$missing" ]; then \
      printf "bundle is missing sidecars:$missing\nbuild it with ETA_INCLUDE_HTTP=1 ./scripts/build-release.sh\n" >&2; exit 1; \
    fi; \
    [ -f packages/net/native/http/eta.toml ] || { echo "bundle lacks packages/net/native/http/eta.toml" >&2; exit 1; }; \
    unresolved="$(find bin lib packages -type f \( -path 'bin/*' -o -name '*.so' -o -name '*.so.*' \) \
      | while read -r f; do ldd "$f" 2>/dev/null | grep 'not found' | sed "s|^|$f: |"; done)"; \
    if [ -n "$unresolved" ]; then printf 'unresolved shared libraries:\n%s\n' "$unresolved" >&2; exit 1; fi; \
    eta --version

# The actor code: an Eta workspace, placed at /opt/eta/docker/cluster so it
# sits where it does in the repo relative to packages/. Its relative path
# dependency on eta-http then resolves to the bundle's /opt/eta/packages.
ENV ETA_APP=/opt/eta/docker/cluster

RUN useradd --system --create-home --home-dir /home/eta --shell /usr/sbin/nologin eta \
 && mkdir -p "$ETA_APP" && chown eta:eta /opt/eta/docker "$ETA_APP"

# `eta build` compiles every member with -O --no-debug into
# .eta/target/release/<member>/, which `eta run` puts ahead of src/ on the
# module path, so the cluster package runs as .etac.
WORKDIR $ETA_APP
COPY --chown=eta:eta cluster/ ./
USER eta
RUN eta build --workspace

# Fingerprint of the code in this image. Nodes pass it in the handshake, so
# a worker from another build of the image is refused instead of failing on
# a missing entry point or a changed message format.
RUN find packages .eta/target/release -type f \( -name '*.eta' -o -name '*.etac' \) -print0 \
      | sort -z | xargs -0 sha256sum | sha256sum | cut -c1-16 > FINGERPRINT \
 && echo "code fingerprint: $(cat FINGERPRINT)"

COPY --chmod=0755 entrypoint.sh /usr/local/bin/eta-node
# A Windows checkout may have given the script CRLF line endings.
USER root
RUN sed -i 's/\r$//' /usr/local/bin/eta-node
USER eta

# Load every sidecar, on the main thread and in an actor.
RUN if [ "$ETA_SELFTEST" = "1" ]; then /usr/local/bin/eta-node selftest; fi

# The coordinator listens here; workers only dial out.
EXPOSE 9100

ENTRYPOINT ["/usr/local/bin/eta-node"]
CMD ["worker"]
