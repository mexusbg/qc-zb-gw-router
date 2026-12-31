#!/usr/bin/env bash
# WRG1 q5 public templates.
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: bash build.sh <rtl_firmware-checkout> <output-dir>" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
sdk=$(realpath -- "$1")
output=$(realpath -m -- "$2")
commit=c71711fba88e800a697501d0ab626d0f6d6881d8   # parasite85/rtl_firmware, "Changes for Main CPU module"
project=project/realtek_ameba1_va0_example
example=component/common/example/socket_tcp_trx
name="QC-ZB-GW-WRG1-q5"
work=$(mktemp -d)
trap '[[ ${QCGW_KEEP:-0} == 1 ]] || rm -rf -- "$work"' EXIT
tree="$work/rtl_firmware"
git clone --quiet --shared --no-checkout "$sdk" "$tree"
git -C "$tree" checkout --quiet --detach "$commit"

touch "$tree/$example/qcgw-board.h"
cp "$here/src/"{settings,onboard,s1}.h "$tree/$example/"
python3 -c 'import json,sys; print("static const char setup_page[]="+json.dumps(open(sys.argv[1]).read())+";")' "$here/src/setup.html" > "$tree/$example/setup-page.h"
# lwIP 1.4.1 ships with send timeouts off; the bridge bounds every send().
lwipopts="$tree/component/common/api/network/include/lwipopts.h"
grep -q '^#define LWIP_TCP_KEEPALIVE[[:space:]]*1' "$lwipopts"
sed -i 's/^#define LWIP_TCP_KEEPALIVE[[:space:]]*1.*/&\n#undef LWIP_SO_SNDTIMEO\n#define LWIP_SO_SNDTIMEO 1/' "$lwipopts"
grep -q '^#define LWIP_SO_SNDTIMEO 1' "$lwipopts"
# The accept loop's 1 s heartbeat needs receive timeouts (on in this SDK).
grep -q '^#define LWIP_SO_RCVTIMEO[[:space:]]*1' "$lwipopts" || {
    echo "LWIP_SO_RCVTIMEO is not 1 in $lwipopts; accept() would block forever" >&2; exit 1; }

# The fork strips application.axf before writing application.nmap, which leaves
# the map empty, and the image packer reads the image 2 bounds from that map.
mk="$tree/$project/GCC-RELEASE/application.mk"
grep -q '^\s*$(STRIP) $(BIN_DIR)/$(TARGET).axf$' "$mk"
sed -i '/^\s*$(STRIP) $(BIN_DIR)\/$(TARGET).axf$/d' "$mk"

# Internal SRAM is full: the UART receive interrupt, the watchdog and GPIO pull
# in HAL code that overflows it. Run the AT command handlers from SDRAM, the
# SDK's own layout when Bluetooth is enabled (none of them is timing-critical).
for file in atcmd_cloud.c atcmd_ethernet.c atcmd_lwip.c atcmd_mp.c atcmd_sys.c atcmd_wifi.c; do
    line="SRC_C += ../../../component/common/api/at_cmd/$file"
    [[ $(grep -cxF "$line" "$mk") == 1 ]] || { echo "Expected one '$line' in $mk" >&2; exit 1; }
    sed -i "s|^SRC_C += \(../../../component/common/api/at_cmd/$file\)$|DRAM_C += \1|" "$mk"
done

install -m 0644 "$here/src/q2.c" "$tree/$example/example_socket_tcp_trx_1.c"
cp "$here/src/q2-image.h" "$tree/$example/"

cp -R "$QCGW_MBEDTLS/include/mbedtls" "$tree/$example/"
printf '%s\n' '#define MBEDTLS_CHACHA20_C' '#define MBEDTLS_POLY1305_C' '#define MBEDTLS_CHACHAPOLY_C' > "$tree/$example/mbedtls/mbedtls_config.h"
cp "$QCGW_MBEDTLS/library/"*.h "$tree/$example/"
for lib in chachapoly chacha20 poly1305 platform_util constant_time; do
    cp "$QCGW_MBEDTLS/library/$lib.c" "$tree/$example/qc_$lib.c"
    sed -i "/^DRAM_C += .*socket_tcp_trx_1.c$/a DRAM_C += ../../../$example/qc_$lib.c" "$mk"
done
sed -i "/^CFLAGS =$/a CFLAGS += -I../../../$example" "$mk"
cp -R /bear/{inc,src} "$tree/$example/"
cp "$here/src/"{web,mdns}.h "$tree/$example/"
python3 -c 'import json,sys; print("static const char mobile_page[]="+json.dumps(open(sys.argv[1]).read())+";")' "$here/src/mobile.html" > "$tree/$example/mobile-page.h"
sed -i "/^CFLAGS =$/a CFLAGS += -DINCLUDE_uxTaskGetStackHighWaterMark=1 -I../../../$example/inc -I../../../$example/src -fstack-usage" "$mk"
for f in /bear/src/*/*.c; do
    base=br_${f##*/}
    cp "$f" "$tree/$example/$base"
    echo "DRAM_C += ../../../$example/$base"
done > "$work/bear.mk"
sed -i "/^DRAM_C += .*socket_tcp_trx_1.c$/r $work/bear.mk" "$mk"
make -C "$tree/$project/GCC-RELEASE" setup GDB_SERVER=openocd > "$work/setup.log" 2>&1 || { tail -n 30 "$work/setup.log" >&2; exit 1; }
make -C "$tree/$project/GCC-RELEASE" > "$work/build.log" 2>&1 || { grep -iE 'error:|undefined reference|multiple definition|failed|No rule|overflows' "$work/build.log" | head -n 40 >&2 || true; grep -vE "^(\.\./|cp |chmod |make\[)" "$work/build.log" | tail -n 20 | cut -c1-220; tail -n 6 "$work/build.log" | cut -c1-135 >&2; exit 1; }

bin="$tree/$project/GCC-RELEASE/application/Debug/bin"
nmap="$bin/application.nmap"
symbols=(health_task service_task mbedtls_chachapoly_auth_decrypt mbedtls_chachapoly_encrypt_and_tag)
if grep -Eq ' [Tt] (accept_task|session_task|status_task)$' "$nmap"; then exit 1; fi
stat -c %s "$bin/ram_all.bin"
find "$tree/$example" -name "*.su" -exec cat {} + | grep -E "ssl_|ecdsa_|i31_|service_task|example_socket_tcp_trx_1" | sort -k2nr | head -12 || true
[[ $(stat -c %s "$bin/ram_all.bin") -le $((0x7f000)) ]] || { echo "Image reaches Wi-Fi profile" >&2; exit 1; }
grep -E " (image|__sdram_bss_start__|__sdram_bss_end__)$" "$nmap"
grep -Eq '^30[0-9a-f]{6} [bB] image$' "$nmap" || { echo "staging buffer outside SDRAM"; exit 1; }
symbols+=(wifi_task)
for symbol in "${symbols[@]}"; do
    grep -Eq " [Tt] $symbol\$" "$nmap" || { echo "Missing $symbol in the bridge build" >&2; exit 1; }
done
if grep -Eq ' [Tt] (tx_thread|rx_thread|uart_send_data)$' "$nmap"; then
    echo 'The old two-thread bridge is still linked' >&2
    exit 1
fi
python3 "$here/check-image.py" "$bin/ram_all.bin" "$bin/ota.bin"

mkdir -p -- "$output"
install -m 0600 "$bin/ram_all.bin" "$output/$name-ram_all.bin"
install -m 0600 "$bin/ota.bin" "$output/$name-ota.bin"
(cd "$output" && sha256sum -- QC-ZB-GW-WRG1-q*.bin > SHA256SUMS && cat SHA256SUMS)
