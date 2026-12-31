# Build and verify the firmware

Use Linux x86-64 or Ubuntu 22.04 on WSL2 for the builds. Start in the kit directory. The Windows SWD helper can access the same directory through the Windows filesystem. Keep this folder outside automatic cloud sync. Review [distribution terms](TERMS.md) and the vendor licenses before downloading SDKs.

## WRG1 q5 · optional with the release kit

The [release kit](https://github.com/mexusbg/qc-zb-gw-router/releases/tag/q5-r5) includes prebuilt templates. Run `python tools/provision.py` to prepare an individual hub. See [Q5.md](Q5.md) for existing q3 and q4 devices. No SDK or compiler is needed for either path.

For development use Git, Bash, Python 3.10+ with cryptography and a trusted local Linux Docker engine on x86-64. The SDK compiler uses the i386 runtime in the Ubuntu container. Use a clean folder and network access for the first command. Compilation runs offline.

~~~bash
bash bridge/prepare.sh
bash bridge/build-q5.sh
python3 tools/provision.py
~~~

Preparation uses `$HOME/qc-zb-gw-build` by default. Override with `QCGW_SDK_ROOT`. The bridge uses [rtl_firmware](https://github.com/parasite85/rtl_firmware) at c71711fba88e800a697501d0ab626d0f6d6881d8 and the Mbed TLS subtree from Gecko SDK v4.5.1. Templates and SHA256SUMS go in artifacts/q5. The compact HTTPS server uses BearSSL 7bea48e5e850ab4cafbe68d3765cdaba13a86d6f. Provisioning fills the 140-byte management and 760-byte HTTPS records and updates the OTA checksum. It uses cryptographically random device keys and an AP password for new devices. Personalized output in private/q5 must remain private.

## TYZS3 r5 · optional with the release kit

For a source checkout, install Git LFS, Python 3, GNU Make, Java 21, the [Silicon Labs tools](https://www.silabs.com/developers) SLC CLI 6.0.25, ZAP and Simplicity Commander, and [Arm GNU Toolchain 12.2.Rel1](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads). Put java, slc, zap and commander on PATH. Use a separate full SDK checkout. The bridge's sparse checkout lacks the Zigbee stack. The script uses SLC's trust command on your supplied SDK directory, so verify its provenance first.

~~~bash
git lfs install
sdk="$HOME/qc-zb-gw-build/full-gecko-4.5.1"
GIT_LFS_SKIP_SMUDGE=1 git clone --depth 1 --branch v4.5.1 https://github.com/SiliconLabs/gecko_sdk.git "$sdk"
git -C "$sdk" rev-parse HEAD   # expect 8a2efd2cb191cb250fd4c1e655b16b8a80be1997
git -C "$sdk" lfs pull --include="*.a,*.s37"
gcc="$HOME/arm-gnu-toolchain-12.2.rel1-x86_64-arm-none-eabi"
BUILD_JOBS=4 bash radio/build-router.sh "$sdk" "$gcc" artifacts/router-r5
(cd artifacts/router-r5 && sha256sum -c SHA256SUMS)
~~~

Set `gcc` to the actual compiler root containing bin/. Outputs under `artifacts/router-r5/` are the application binary for SWD, application-only GBL for the UART loader and checksums. No bootloader replacement is required for the tested board. The script checks the component selection, vector table, watchdog handler, telemetry version and flash limits. Use a dedicated output directory as it replaces SHA256SUMS.

## Offline tests

After both firmwares are present, install GCC and Python cryptography on Linux. For the converter test use Node.js 24 and npm. No hub or MQTT connection is used.

~~~bash
bash radio/test-router-power.sh
QCGW_BEARSSL="${QCGW_SDK_ROOT:-$HOME/qc-zb-gw-build}/bearssl" QCGW_MBEDTLS="${QCGW_SDK_ROOT:-$HOME/qc-zb-gw-build}/gecko_sdk-4.5.1/util/third_party/mbedtls" bash bridge/test-q2.sh
npm install --prefix private/test-deps --ignore-scripts --no-save zigbee-herdsman-converters@26.149.0
NODE_PATH="$PWD/private/test-deps/node_modules" node --test zigbee2mqtt/qc-router.test.cjs
~~~

The native tests use simulated flash, Zigbee and UART calls. They exercise power readback and rollback, authentication, invalid images, both bridge slots and XMODEM retries. The converter test uses a fictional IEEE address. Finally run the two offline validations in the [installation guide](README.md#7-update-either-chip-over-local-wi-fi).

## Acknowledgments

Thanks to [parasite85](https://github.com/parasite85/tuya_tygwzw1_hack), [ardamaks](https://github.com/ardamaks/wrg1-swd-flash), [jnilo1](https://github.com/jnilo1/rtl8196e-gateway), [Rebane](https://github.com/sandeepmistry/rtl8710-openocd) and the [Zephyr TYZS3 board maintainers](https://github.com/zephyrproject-rtos/zephyr/tree/main/boards/tuya/tyzs3) for related gateway and board work.
