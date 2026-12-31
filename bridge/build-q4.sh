#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
sdk=${QCGW_SDK_ROOT:-$HOME/qc-zb-gw-build}
out="$PWD/artifacts/q4"
mkdir -p "$out"
docker run --rm --network none -u "$(id -u):$(id -g)" -e HOME=/tmp -e QCGW_MBEDTLS=/tls \
    -v "$PWD/bridge:/bridge:ro" -v "$out:/out" -v "$sdk/rtl_firmware:/sdk:ro" \
    -v "$sdk/gecko_sdk-4.5.1/util/third_party/mbedtls:/tls:ro" \
    qc-zb-gw-bridge bash /bridge/build.sh /sdk /out
