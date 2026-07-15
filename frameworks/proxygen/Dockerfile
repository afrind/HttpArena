# HttpArena engine image for proxygen.
#
# Compiles the benchmark server against the prebuilt proxygen base image
# (ghcr.io/facebook/proxygen/base), which already has proxygen + folly/fizz/
# wangle/mvfst installed under /opt/proxygen with CMAKE_PREFIX_PATH preset. This
# keeps per-round builds to seconds -- the expensive dependency build lives in
# the base image and is refreshed only when it is republished.
#
# TARGET selects the server: classic (H1+H2+H3) or coro (H1+H2+H2c+H3). The
# `proxygen-coro` framework reuses this Dockerfile via its build.sh with
# --build-arg TARGET=coro (the sark-h3 -> sark pattern).
#
#   docker build -t httparena-proxygen frameworks/proxygen              # classic
#   docker build -t httparena-proxygen-coro --build-arg TARGET=coro \
#       -f frameworks/proxygen/Dockerfile frameworks/proxygen            # coro
#
# Pin PROXYGEN_BASE to a tag (e.g. ghcr.io/facebook/proxygen/base:v2026.07.13.00)
# for reproducible benchmark rounds.

ARG PROXYGEN_BASE=ghcr.io/facebook/proxygen/base:latest
ARG TARGET=classic

# ---------------------------------------------------------------------------
# Stage 1: compile the benchmark server against the prebuilt base image
# ---------------------------------------------------------------------------
FROM ${PROXYGEN_BASE} AS build
ARG TARGET
COPY CMakeLists.txt /app/CMakeLists.txt
COPY src /app/src
# CMAKE_PREFIX_PATH is inherited from the base image, so find_package(proxygen)
# resolves with no extra flags.
RUN cmake -S /app -B /app/build \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_FLAGS="-march=native -mtune=native" \
      -DSERVER_TARGET="${TARGET}" && \
    cmake --build /app/build -j "$(nproc)"

# ---------------------------------------------------------------------------
# Stage 2: slim runtime
# ---------------------------------------------------------------------------
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
# System leaf libraries used by proxygen/folly when built with
# --allow-system-packages (mirrors moxygen's runtime image).
RUN apt-get update && apt-get install -y --no-install-recommends \
      libssl3 libsodium23 libdouble-conversion3 libevent-2.1-7t64 \
      libgflags2.2 libsnappy1v5 zlib1g libunwind8 ca-certificates \
    && rm -rf /var/lib/apt/lists/*

COPY --from=build /app/build/server /server
# proxygen + dependency shared libraries from the base image's merged prefix.
COPY --from=build /opt/proxygen/lib/ /usr/local/lib/
RUN ldconfig

EXPOSE 8080 8082 8443
CMD ["/server"]
