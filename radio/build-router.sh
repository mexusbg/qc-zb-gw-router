#!/usr/bin/env bash
# Build the Zigbee router image for the QC-ZB-GW's TYZS3 (EFR32MG13P732F512GM48):
# Application only. Leave the existing Gecko loader intact.
set -euo pipefail

if [[ $# != 3 ]]; then
    echo "Usage: bash build-router.sh <gecko_sdk-4.5.1> <arm-gcc-12.2-dir> <output-dir>" >&2
    exit 2
fi

sdk=$(realpath -- "$1")
compiler=$(realpath -- "$2")
output=$(realpath -m -- "$3")
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
part=EFR32MG13P732F512GM48
project=tyzs3-router
sample=protocol/zigbee/app/framework/scenarios/z3/ZigbeeMinimal
fail() {
    echo "build-router.sh: $*" >&2
    exit 1
}

for tool in slc commander; do
    command -v "$tool" > /dev/null || { echo "$tool is not on PATH" >&2; exit 2; }
done
[[ $("$compiler/bin/arm-none-eabi-gcc" -dumpfullversion) == 12.2.1 ]] || {
    echo "Gecko SDK 4.5.1 is built with Arm GCC 12.2.Rel1" >&2; exit 2; }
grep -q '^sdk_version: "4.5.1"' "$sdk/gecko_sdk.slcs" || { echo "Expected Gecko SDK 4.5.1 in $sdk" >&2; exit 2; }
ember=$(awk '/#define EMBER_(MAJOR|MINOR|PATCH)_VERSION/ {v = v (v ? "." : "") $3} END {print v}' \
    "$sdk/protocol/zigbee/stack/config/config.h")
[[ $ember == 7.5.2 ]] || { echo "Expected EmberZNet 7.5.2, found $ember" >&2; exit 2; }

mkdir -p "$output"
work=$(mktemp -d "${TMPDIR:-/tmp}/qc-zb-gw-router.XXXXXXXX")
trap '[[ ${QCGW_KEEP:-0} == 1 ]] || rm -rf -- "$work"' EXIT
slc signature trust --sdk "$sdk" > /dev/null

echo "Building the EmberZNet $ember router"
# The kit's project (component list, ZCL endpoint, application code) plus the
# SDK sample's unchanged main.c.
mkdir "$work/project"
cp -- "$here/router/$project.slcp" "$here/router/app.c" "$here/router/zcl_config.zap" "$work/project/"
cp -- "$sdk/$sample/main.c" "$work/project/"
router="$work/router"
slc generate --sdk "$sdk" --with "$part" --project-file "$work/project/$project.slcp" \
    --new-project --copy-proj-sources --toolchain toolchain_gcc --output-type makefile \
    --destination "$router" > "$router.generate.log" 2>&1 || {
        tail -n 40 "$router.generate.log" >&2
        exit 1
    }
! grep -q 'Application is failing' "$router.generate.log" ||
    fail "the ZCL configuration fails its device type or cluster checks (QCGW_KEEP=1 keeps $router.generate.log)"
python3 "$here/configure-board.py" "$router" router

# What was generated must be a Zigbee 3.0 router with the expected endpoint,
# not a coordinator and not an end device.
config="$router/config"
autogen="$router/autogen"
setting() {  # setting <header> <name>: the value of a one-line #define
    awk -v name="$2" '$1 == "#define" && $2 == name {print $3}' "$1"
}
[[ $(setting "$config/zigbee_device_config.h" SLI_ZIGBEE_PRIMARY_NETWORK_DEVICE_TYPE) == SLI_ZIGBEE_NETWORK_DEVICE_TYPE_ROUTER ]] ||
    fail "the primary network device type is not router"
[[ $(setting "$config/zigbee_device_config.h" SLI_ZIGBEE_PRIMARY_NETWORK_SECURITY_TYPE) == SLI_ZIGBEE_NETWORK_SECURITY_TYPE_3_0 ]] ||
    fail "the security type is not Zigbee 3.0"
[[ $(setting "$config/zigbee_device_config.h" SLI_ZIGBEE_SECONDARY_NETWORK_ENABLED) == "(0)" ]] ||
    fail "a second network is enabled"
[[ $(setting "$config/sl_iostream_usart_vcom_config.h" SL_IOSTREAM_USART_VCOM_FLOW_CONTROL_TYPE) == usartHwFlowControlNone ]] ||
    fail "the command line UART uses flow control pins"
[[ $(setting "$config/nvm3_default_config.h" NVM3_DEFAULT_NVM_SIZE) == 36864 ]] || fail "NVM3 is not 36 KiB"
[[ $(setting "$config/sl_legacy_hal_wdog_config.h" SL_LEGACY_HAL_DISABLE_WATCHDOG) == 0 ]] || fail "the watchdog is off"
catalog="$autogen/sl_component_catalog.h"
for present in ZIGBEE_PRO_STACK ZIGBEE_NETWORK_STEERING ZIGBEE_UPDATE_TC_LINK_KEY ZIGBEE_IDENTIFY; do
    grep -Eq "^#define SL_CATALOG_${present}_PRESENT\$" "$catalog" || fail "component $present is missing"
done
! grep -Eq 'SL_CATALOG_(ZIGBEE_PRO_LEAF_STACK|ZIGBEE_NETWORK_CREATOR|ZIGBEE_NETWORK_CREATOR_SECURITY|ZIGBEE_END_DEVICE_SUPPORT|SIMPLE_LED|SIMPLE_BUTTON)_PRESENT' "$catalog" ||
    fail "a coordinator, end device, LED or button component is present"
# One endpoint: Home Automation profile (0x0104 = 260), range extender (0x0008).
zap_list() {  # zap_list <name>: the one-line array that follows the #define
    grep -A1 "^#define $1 " "$autogen/zap-config.h" | tail -n 1 | tr -d ' \\'
}
[[ $(zap_list FIXED_ENDPOINT_ARRAY) == 1 && $(zap_list FIXED_PROFILE_IDS) == 260 && $(zap_list FIXED_DEVICE_IDS) == 8 ]] ||
    fail "the ZCL endpoint is not endpoint 1, profile 0x0104, device 0x0008"
for cluster in BASIC IDENTIFY; do
    grep -q "^#define ZCL_USING_${cluster}_CLUSTER_SERVER\$" "$autogen/zap-config.h" || fail "no $cluster server cluster"
done

# Keep __FILE__ diagnostics reproducible without disclosing local SDK paths.
mkdir -p "$work/toolchain/bin"
for tool in "$compiler"/bin/arm-none-eabi-*; do
    [[ $tool == */arm-none-eabi-gcc ]] || ln -s "$tool" "$work/toolchain/bin/"
done
export QCGW_REAL_GCC="$compiler/bin/arm-none-eabi-gcc" QCGW_SOURCE_ROOT="$sdk"
cat > "$work/toolchain/bin/arm-none-eabi-gcc" <<'GCC'
#!/usr/bin/env bash
exec "$QCGW_REAL_GCC" "-ffile-prefix-map=$QCGW_SOURCE_ROOT=/opt/qc-router/toolchains/gecko_sdk-v4.5.1" "$@"
GCC
chmod +x "$work/toolchain/bin/arm-none-eabi-gcc"
make -C "$router" -f "$project.Makefile" -j"${BUILD_JOBS:-4}" release ARM_GCC_DIR="$work/toolchain" > "$router.build.log" 2>&1 || {
    tail -n 40 "$router.build.log" >&2
    exit 1
}
app="$router/build/release/$project.s37"

# Series 1: the application starts at 0x0, the bootloader has its own region at
# 0x0FE10000, and NVM3 takes the last 36 KiB of the 512 KiB flash.
"$compiler/bin/arm-none-eabi-nm" "$router/build/release/$project.out" > "$router.symbols"
grep -Eq '^00000000 [[:alpha:]] __Vectors$' "$router.symbols" || fail "the application does not start at 0x0"
grep -Eq ' T WDOG0_IRQHandler$' "$router.symbols" || fail "WDOG0 uses a weak default handler"
grep -Eq ' t heartbeat_handler$' "$router.symbols" || fail "watchdog wake timer is missing"
grep -Eq ' T emberAfPluginIdentifyStartFeedbackCallback$' "$router.symbols" || fail "Identify feedback missing"
grep -Eq '^00077000 [[:alpha:]] __nvm3Base$' "$router.symbols" || fail "NVM3 does not start at 0x77000"
grep -Eq '^00080000 [[:alpha:]] linker_nvm_end$' "$router.symbols" || fail "NVM3 does not end at 0x80000"
# Automatic joining, the Trust Center link key update and the bootloader command are linked.
for symbol in join_event_handler emberAfPluginNetworkSteeringStart emberAfPluginUpdateTcLinkKeyStart \
        emberAfIdentifyClusterServerCommandParse bootloader_reboot_command; do
    grep -Eq "^[[:xdigit:]]{8} [Tt] $symbol\$" "$router.symbols" || fail "$symbol is not linked"
done
! grep -Eq ' emberAfPluginNetworkCreator' "$router.symbols" || fail "the network creator is linked"

name="QC-ZB-GW-TYZS3-router-$ember"
commander gbl create "$output/$name.gbl" --app "$app" --device "$part" > /dev/null
# Raw application image for tools/qcgw-swd.ps1, which writes it from 0x0.
commander convert "$app" --outfile "$work/$name-app.hex" > /dev/null
python3 "$here/check-hex.py" "$work/$name-app.hex" 0x0:0x77000 --bin 0x0 "$output/$name-app.bin"
# The names the coordinator reads from the Basic cluster (length-prefixed strings).
LC_ALL=C grep -qaP '\x08QC-ZB-GW\x00' "$output/$name-app.bin" || fail "manufacturer name QC-ZB-GW is not in the image"
LC_ALL=C grep -qaP '\x0cTYZS3-router\x00' "$output/$name-app.bin" || fail "model TYZS3-router is not in the image"
used=$(stat -c %s "$output/$name-app.bin")
grep -aFq '7.5.2-r5' "$output/$name-app.bin" || fail "wrong router revision"
if grep -aFq "$sdk" "$output/$name-app.bin"; then fail "local SDK path embedded in application"; fi
grep -aFq 'rev=4 led=%u wifi=%d fw=r5' "$output/$name-app.bin" || fail "incompatible q3 telemetry"
for s in emberAfPreCommandReceivedCallback bridge_signal_command; do
    grep -Eq " T $s\$" "$router.symbols" || fail "missing r5 callback $s"
done
grep -aFq 'QCR3 joined=' "$output/$name-app.bin" || fail "missing UART telemetry"
echo "Application: $used of $((0x77000)) bytes below NVM3 ($((0x77000 - used)) free)"
"$compiler/bin/arm-none-eabi-size" "$router/build/release/$project.out"

(
    cd "$output"
    sha256sum -- "$name.gbl" "$name-app.bin" > SHA256SUMS.new
    mv -- SHA256SUMS.new SHA256SUMS
    grep ' QC-ZB-GW-TYZS3-router-' SHA256SUMS
)
