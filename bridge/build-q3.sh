#!/usr/bin/env bash
# Run inside WSL. Private outputs and key stay local. No device connection.
set -euo pipefail
cd "$(dirname "$0")/.."
umask 077
sdk=${QCGW_SDK_ROOT:-$HOME/qc-zb-gw-build}
out="$PWD/private/q3"
mkdir -p "$out"
[[ $# == 1 && $1 == --provision ]] || { echo "Use bash bridge/build-q3.sh --provision"; exit 2; }
if [[ ! -e "$out/q2.key" ]]; then
    [[ ! -e "$out/SHA256SUMS" ]] || { echo 'Restore your original key first.' >&2; exit 1; }
    (set -C; head -c 64 /dev/urandom > "$out/q2.key")
fi
[[ $(stat -c %s "$out/q2.key") == 64 ]] || exit 1
IFS= read -r -p "Maintenance computer IPv4 (reserve in DHCP): " QCGW_CLIENT_IP
IFS= read -r -p "Management Wi-Fi SSID: " QCGW_WIFI_SSID
IFS= read -r -s -p "WPA2 passphrase: " QCGW_WIFI_PASSWORD
echo
export LC_ALL=C
[[ $QCGW_WIFI_SSID =~ ^[[:print:]]{1,32}$ && $QCGW_WIFI_PASSWORD =~ ^[[:print:]]{8,63}$ ]] || { echo 'Use a printable ASCII SSID and an 8-63 character WPA2 passphrase.'; exit 2; }
export QCGW_WIFI_SSID QCGW_WIFI_PASSWORD QCGW_CLIENT_IP
[[ -d $sdk/rtl_firmware/.git && -d $sdk/gecko_sdk-4.5.1/util/third_party/mbedtls/library ]] || { echo "Check QCGW_SDK_ROOT"; exit 2; }
docker run --rm --network none -u "$(id -u):$(id -g)" -e HOME=/tmp \
    -e QCGW_MANAGED=1 -e QCGW_MBEDTLS=/tls -e QCGW_FLOW=sw \
    -e QCGW_CLIENT_IP -e QCGW_WIFI_SSID -e QCGW_WIFI_PASSWORD \
    -v "$PWD/bridge:/bridge:ro" -v "$out:/out" \
    -v "$sdk/rtl_firmware:/sdk:ro" \
    -v "$sdk/gecko_sdk-4.5.1/util/third_party/mbedtls:/tls:ro" \
    qc-zb-gw-bridge bash /bridge/build.sh /sdk /out
