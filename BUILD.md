# Build and verify the firmware

Use Linux x86-64 or Ubuntu 22.04 on WSL2 for the builds. Start in the kit directory. The Windows SWD helper can access the same directory through the Windows filesystem. Keep this folder outside automatic cloud sync. Review [distribution terms](TERMS.md) and the vendor licenses before downloading SDKs.

## WRG1 q3 · required per device

Install Git, Bash, Python 3 and a trusted local Docker engine with Linux container support. The Ameba1 compiler runs as an i386 process inside an amd64 Ubuntu container. For WSL, enable Docker integration for the distribution. Network access is needed during preparation.

~~~bash
bash bridge/prepare.sh
bash bridge/build-q3.sh --provision
~~~

Preparation uses `$HOME/qc-zb-gw-build` by default. To change it, export `QCGW_SDK_ROOT` to an absolute path for both commands. Inputs are the [Realtek SDK fork](https://github.com/parasite85/rtl_firmware) at c71711fba88e800a697501d0ab626d0f6d6881d8 and the Mbed TLS subtree from [Gecko SDK v4.5.1](https://github.com/SiliconLabs/gecko_sdk/tree/v4.5.1). The actual compilation runs in a container without networking.

At the prompts, enter the **maintenance computer's** fixed IPv4 as the hub sees it, then a 2.4 GHz WPA2 AES SSID and passphrase. Use printable ASCII, 1–32 bytes for SSID and 8–63 for the password. Prefer an isolated IoT network. Docker administrators can inspect the environment of running containers. Only use a trusted computer and engine.

| Output in `private/q3/` | Use |
|---|---|
| `QC-ZB-GW-WRG1-q3-wifi-ram_all.bin` | Initial SWD install using the split-image helper |
| `QC-ZB-GW-WRG1-q3-wifi-ota.bin` | Subsequent private bridge OTA |
| `q2.key` | Two random 32-byte keys, named for the management protocol |
| `SHA256SUMS` | File checks for this build |

**Never share these outputs.** Both binaries contain credentials and keys. Back up the key securely. The script reuses it on later builds. Losing it requires wired recovery. Never clone keys to another device or roll back the boot counter with the same keys. Do not write ram_all.bin directly with a generic programmer. It spans factory data that the helper deliberately skips.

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
QCGW_MBEDTLS="${QCGW_SDK_ROOT:-$HOME/qc-zb-gw-build}/gecko_sdk-4.5.1/util/third_party/mbedtls" bash bridge/test-q2.sh
npm install --prefix private/test-deps --ignore-scripts --no-save zigbee-herdsman-converters@26.149.0
NODE_PATH="$PWD/private/test-deps/node_modules" node --test zigbee2mqtt/qc-router.test.cjs
~~~

The native tests use simulated flash, Zigbee and UART calls. They exercise power readback and rollback, authentication, invalid images, both bridge slots and XMODEM retries. The converter test uses a fictional IEEE address. Finally run the two offline validations in the [installation guide](README.md#7-update-either-chip-over-local-wi-fi).

## Acknowledgments

Thanks to [parasite85](https://github.com/parasite85/tuya_tygwzw1_hack), [ardamaks](https://github.com/ardamaks/wrg1-swd-flash), [jnilo1](https://github.com/jnilo1/rtl8196e-gateway), [Rebane](https://github.com/sandeepmistry/rtl8710-openocd) and the [Zephyr TYZS3 board maintainers](https://github.com/zephyrproject-rtos/zephyr/tree/main/boards/tuya/tyzs3) for related gateway and board work.
