#!/usr/bin/env bash
# Build the coro variant by reusing the proxygen Dockerfile + build context with
# --build-arg TARGET=coro (same pattern as frameworks/sark-h3 -> frameworks/sark).
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -P)"
docker build -t httparena-proxygen-coro \
    --build-arg TARGET=coro \
    -f "$SCRIPT_DIR/../proxygen/Dockerfile" \
    "$SCRIPT_DIR/../proxygen"
