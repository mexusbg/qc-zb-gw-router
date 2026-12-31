#!/usr/bin/env bash
# Fetch build inputs only. No credentials or hardware are needed.
set -euo pipefail
cd "$(dirname "$0")/.."
sdk=${QCGW_SDK_ROOT:-$HOME/qc-zb-gw-build}
mkdir -p "$sdk"
rtl=$sdk/rtl_firmware
gsdk=$sdk/gecko_sdk-4.5.1
if [[ ! -e $rtl ]]; then
    git clone --no-checkout https://github.com/parasite85/rtl_firmware.git "$rtl"
fi
git -C "$rtl" cat-file -e 'c71711fba88e800a697501d0ab626d0f6d6881d8^{commit}'
if [[ ! -e $gsdk ]]; then
    GIT_LFS_SKIP_SMUDGE=1 git clone --filter=blob:none --sparse --depth 1 --branch v4.5.1 \
        https://github.com/SiliconLabs/gecko_sdk.git "$gsdk"
    GIT_LFS_SKIP_SMUDGE=1 git -C "$gsdk" sparse-checkout set util/third_party/mbedtls
fi
[[ $(git -C "$gsdk" rev-parse HEAD) == 8a2efd2cb191cb250fd4c1e655b16b8a80be1997 ]] || { echo "Expected Gecko SDK v4.5.1"; exit 1; }
test -f "$gsdk/util/third_party/mbedtls/library/chachapoly.c"
if [[ ! -e $sdk/bearssl ]]; then
    git clone https://www.bearssl.org/git/BearSSL "$sdk/bearssl"
    git -C "$sdk/bearssl" checkout --detach 7bea48e5e850ab4cafbe68d3765cdaba13a86d6f
fi
docker build -t qc-zb-gw-bridge bridge
