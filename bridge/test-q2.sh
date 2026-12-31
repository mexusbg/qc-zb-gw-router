#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
tls=${QCGW_MBEDTLS:-$HOME/qc-zb-gw-build/gecko_sdk-4.5.1/util/third_party/mbedtls}
umask 077
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
touch "$tmp/qcgw-board.h"
QCGW_CLIENT_IP=192.0.2.10 python3 key-header.py ../private/q3/q2.key > "$tmp/q2-private.h"
printf '%s\n' '#define MBEDTLS_CHACHA20_C' '#define MBEDTLS_POLY1305_C' '#define MBEDTLS_CHACHAPOLY_C' > "$tmp/test-config.h"
gcc -std=gnu99 -O1 -fsanitize=undefined -fno-sanitize-recover=all -I"$tmp" -Isrc -I"$tls/include" \
    -DMBEDTLS_CONFIG_FILE='"test-config.h"' test-q2.c \
    "$tls/library/"{chachapoly,chacha20,poly1305,constant_time,platform_util}.c -o "$tmp/test"
python3 -B test-q2.py "$tmp/test"
