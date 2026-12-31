# QC-GW-01 Zigbee router conversion

Turn a spare Tuya **QC-ZB-GW / QC-GW-01** into a mains-powered Zigbee 3.0 router. It joins an existing mesh and relays Zigbee traffic. The Wi-Fi module handles local diagnostics, the case LEDs and firmware updates for both chips. Zigbee traffic stays on the mesh. No Tuya account is needed after conversion. Manage the bridge directly from a phone on trusted Wi-Fi using [the built-in HTTPS dashboard](Q5.md#phone-dashboard).

[Download q5 + r5](https://github.com/mexusbg/qc-zb-gw-router/releases/tag/q5-r5) · [Firmware build and test guide](BUILD.md) · [Distribution terms](TERMS.md)

| Check before soldering | Supported hardware | Firmware |
|---|---|---|
| Main board | SIG-TO-WFI-WG01, dated 2020-10-23, USB-C | Both modules must match |
| Blue left module | WRG1, RTL8711AM, 4 MiB SPI flash | q5 universal image with first-boot Wi-Fi setup and HTTPS dashboard |
| Black right module | TYZS3, EFR32MG13P732F512GM48, 512 KiB | EmberZNet 7.5.2-r5, wired app and Wi-Fi update |

**Do not use these images on the G01Pro, WBRG1, ZS3L, ZTU or lookalike gateways.** See the [separate G01Pro coordinator project](https://github.com/mexusbg/g01pro-zigbee-conversion). Keep your existing coordinator running. Converting a gateway replaces its Tuya firmware and erases its old Zigbee network. Migrate any devices that depend on it first.

## 1. Prepare everything before opening the case

1. Download the conversion kit ZIP from [Releases](https://github.com/mexusbg/qc-zb-gw-router/releases/tag/q5-r5). Verify its SHA-256 against the release checksum and read [TERMS.md](TERMS.md). Extract the ZIP to a private, local folder. The kit includes the TYZS3 application under `artifacts/router-r5/`. The q5 templates are under `artifacts/q5/`. GitHub's automatic source archives require [building both chips](BUILD.md) separately.
2. **No compilation needed.** Install Python 3.10+, run `python -m pip install cryptography` and then `python tools/provision.py` from the extracted kit. This personalizes the prebuilt firmware locally with random keys and a unique setup password. Keep `private/q5/recovery.json` offline and protected. Never upload the private directory or any personalized image. Use an empty working directory per device. If you already run q3 or q4, skip the wired steps and use the [migration guide](Q5.md).
3. Have a 3.3 V logic SWD programmer (tested with a USB ST-LINK/V2 dongle), fine insulated wires, a multimeter and reliable USB-C power. Use Windows PowerShell 7 with [OpenOCD 0.12](https://github.com/xpack-dev-tools/openocd-xpack/releases) on PATH or set `$env:QCGW_OPENOCD` to the full path of openocd.exe. Keep its bundled scripts directory. Run all commands from the kit root.
4. Install Python 3 and `python -m pip install cryptography` on your management computer. Give this computer a fixed IPv4 address or DHCP reservation. Restrict the hub's TCP 9443 to that source and block inbound Internet access. The hub needs no Internet access. The updater uses a keyed binary protocol. The [phone dashboard](Q5.md) runs on the WRG1 over HTTPS on TCP 443. Restrict it to trusted networks. Keep both ports off the Internet.

## 2. Wire one module at a time

**Disconnect hub USB-C and programmer USB before soldering, moving wires or checking continuity.** Look straight down at the component side, with the hub USB-C socket at the **bottom**. The blue WRG1 antenna points left. The black TYZS3 antenna points right. Use the lower edge of each module, nearest USB-C. Count the solder joints from the left on each module.

~~~text
                     case LEDs

   ┌───────────────────────────┐      ┌────────────────────────┐
   │ ANT         blue WRG1     │      │ black TYZS3        ANT │
   └───────────────────────────┘      └────────────────────────┘
     G  D  ·  C  ·  ·  ·  ·  ·         G  ·  D  C  ·  ·  ·  ·
     1  2  3  4  5  6  7  8  9         9 10 11 12 13 14 15 16
           WRG1 lower row                 TYZS3 lower row

                     hub USB-C
~~~

| ST-LINK signal | WRG1 bottom edge, count from left | TYZS3 bottom edge, count from left |
|---|---|---|
| G — GND | 1st, pad 1 | 1st, pad 9 |
| D — SWDIO | 2nd, pad 2 | 3rd, pad 11 |
| C — SWCLK | 4th, pad 4 | 4th, pad 12 |

Use the module edge pads. The small test holes on the main board use a different layout. Check the programmer's printed signal names and pin 1 marker. Leave SWIM, 5 V and 3.3 V **outputs** disconnected. A probe that requires VTref needs a separately verified target reference per its manual. Check GND continuity and adjacent pads for bridges with both cables out. Power the hub through its own USB-C first, then connect the programmer. Never connect both modules to the same SWD lines at once.

## 3. Back up both before any write

Start with **TYZS3**. Each backup command makes two reads, compares SHA-256 hashes and writes a manifest. Stop if anything differs, debug is locked, or the chip/size is wrong. Never unlock or mass erase to get a backup.

~~~powershell
.\tools\qcgw-swd.ps1 tyzs3-info
.\tools\qcgw-swd.ps1 tyzs3-backup -Out .\backups
~~~

Expect PART `0x202802dc`, MSIZE `0x00400200`, debug unlocked. Save the printed backup **prefix**. Check for main, bootloader, userdata, lockbits and devinfo files. This port assumes the original working Gecko UART loader. Leave it installed.

Disconnect both cables, move to **WRG1**, reconnect power and programmer.

~~~powershell
.\tools\qcgw-swd.ps1 wrg1-id
.\tools\qcgw-swd.ps1 wrg1-backup -Out .\backups
~~~

Expect 4 MiB. Keep an offline copy of both backups and their manifests. They can contain credentials and pairing keys. Do not send them in bug reports. The following variables use **your own** timestamped names. Supply the WRG1 file including .bin and the TYZS3 prefix without a region or extension.

~~~powershell
$w = Read-Host 'WRG1 backup file, e.g. .\backups\wrg1-YYYYMMDD-HHMMSS.bin'
$z = Read-Host 'TYZS3 prefix, e.g. .\backups\tyzs3-YYYYMMDD-HHMMSS'
~~~

## 4. Install by SWD

Keep the programmer on **WRG1**. The script compares the chip MAC against the backup, checks the 0x177000 slot layout, retires an active stock secondary image, preserves system and RF data at 0x9000–0xAFFF and clears the previous fast-connect Wi-Fi profile.

~~~powershell
.\tools\qcgw-swd.ps1 wrg1-flash -Backup $w -ForgetWifi -Image .\private\q5\QC-ZB-GW-WRG1-q5-ram_all.bin
~~~

Require successful verification. Disconnect both USB cables. Connect only hub USB-C. From your phone join the WPA2 network named in `private/q5/recovery.json` using its setup_password. Keep using that network when the phone reports no Internet. Open **http://192.168.4.1/** and enter the home Wi-Fi name, password and maintenance computer IPv4 on the home network. Save. The setup page closes on restart. If joining fails, try setup again after two minutes. Setup times out after 15 minutes. A power cycle reopens it while unconfigured.

Look up the new DHCP lease. Enter the **hub** IP below. Run the client from the allowed maintenance computer. Before installing r5, only the q5 status needs to work.

~~~powershell
$hub = Read-Host 'Hub IPv4'
python tools/qcgw.py --host $hub status
python tools/qcgw.py --host $hub lamps
~~~

Expect `build=q5` and a nonzero boot count. If absent, check the DHCP lease, WPA2 credentials, source IPv4 as seen by the hub, local firewall and key. For later changes see [Wi-Fi and recovery](Q5.md). Never erase the boot counter at 0x176000 with the same keys.

Disconnect both cables, move to **TYZS3**, reconnect. This step verifies the chip against its DEVINFO backup, erases the entire 512 KiB main flash including network settings and writes the router application at address zero. The separate bootloader stays intact.

~~~powershell
.\tools\qcgw-swd.ps1 tyzs3-flash -Backup $z -App .\artifacts\router-r5\QC-ZB-GW-TYZS3-router-7.5.2-app.bin
~~~

Do not interrupt a flash. Wait for verification, disconnect both cables and power up from hub USB-C only. Insulate any remaining test leads.

## 5. Join and check routing

In Zigbee2MQTT on the existing coordinator, open **Permit join** near the router for about 90 seconds. An unpaired router scans automatically. No button press is required. Allow the interview and trust center setup to finish before closing joining. Close immediately if an unexpected device joins. Verify the router remains present after the window ends.

~~~powershell
python tools/qcgw.py --host $hub status
~~~

Check for `fresh=1`, `joined=1`, your mesh channel, `fw=r5` and `warnings=0`. The `rev=4` field identifies the UART protocol. `loader=1` is required for radio OTA. If no join occurs, check the scan and beacon counters, move close to the coordinator and repeat the window. An unexpected network may have accepted the router if another nearby coordinator had joining enabled.

After a power cycle the router should rejoin without opening the network. Test Wi-Fi status and a Zigbee read again before removing the wires. Place it between the coordinator and the weak area with reliable USB power. A neighbor or child count alone cannot show whether a particular sensor uses this route. Sleepy end devices may keep their previous parent.

## 6. Zigbee2MQTT diagnostics

Routing works without the converter. For the controls, follow [external converter setup](https://www.zigbee2mqtt.io/advanced/more/external_converters.html). First restrict MQTT writes to the converter and extension management topics (`zigbee2mqtt/bridge/request/converter/#` and `zigbee2mqtt/bridge/request/extension/#`, adjusting the base topic). External JavaScript runs with Zigbee2MQTT privileges. Keep untrusted clients off administrative topics and review any existing scripts before enabling it.

Copy **only** [qc-router.cjs](zigbee2mqtt/qc-router.cjs) into `external_converters/` alongside the Zigbee2MQTT configuration. Merge `enable_external_js: true` into the existing `advanced:` section where required. Restart Zigbee2MQTT and allow a minute for polling. Check for model **QC-GW-01**. The match uses Router + QC-ZB-GW + TYZS3-router, so multiple converted hubs can coexist.

- **Transmit power** accepts 0–19 dBm in integer steps. Default 10 dBm. This changes only this router. Use the lowest reliable level and obey local limits including antenna gain. Readback reflects the stack setting. Actual radiated power has not been measured.
- **Status LEDs** controls normal indicators. Identify, startup and update flashes remain available. These settings survive reboots.
- **Diagnostics** show channel, radio firmware and uptime, neighbors, direct children, watchdog warnings and Wi-Fi RSSI. Missing RSSI can indicate expired bridge telemetry. Wi-Fi RSSI and Zigbee link quality describe different links.

## 7. Update either chip over local Wi-Fi

For an already managed q5/r5 pair, keep stable power and update one chip at a time. Use a trusted release and verify its checksum first. The client checks each file against the SHA256SUMS in its directory. The following commands validate the files **offline**.

~~~powershell
$radio = '.\artifacts\router-r5\QC-ZB-GW-TYZS3-router-7.5.2.gbl'
$bridge = '.\private\q5\QC-ZB-GW-WRG1-q5-ota.bin'
python tools/qcgw.py --host $hub radio $radio
python tools/qcgw.py --host $hub bridge $bridge
~~~

Substitute the new version's filenames. Append `--apply` to **one** command to install. Check `status` after reboot before proceeding. The bridge sends the application-only GBL to the original Gecko loader via UART/XMODEM. Expect fresh telemetry, the new radio build and retained network membership. For WRG1, personalize the template with the original recovery.json or use the dashboard, then verify the slot changed, boot count increased and management returned. Keep the programmer available. A lost connection mid-write can require wired recovery.

## 8. Recovery

If a chip stops responding, first check power and wiring. Use its SWD installation step to reinstall a known good build. Wired radio installation erases pairing. To return to stock, use **only that same unit's original, verified backups**. Wire each module separately as in step 2. Run only the matching command while that module is connected.

~~~powershell
# Connected to TYZS3 only
.\tools\qcgw-swd.ps1 tyzs3-restore -Backup $z

# Disconnect both cables and rewire to WRG1 before this command
.\tools\qcgw-swd.ps1 wrg1-restore -Backup $w
~~~

The radio restore checks the original loader and writes it only if different. It leaves lock bits, user data and DEVINFO alone. WRG1 restore checks the factory pages and leaves them alone. A full WRG1 stock restore rolls back the management counter, so generate **new keys** in a clean kit before converting again.

**Test coverage.** The wired conversion was originally done in stages. A q3 hub migrated to q4, then q5 over Wi-Fi. The WRG1 subsequently installed a q5 release template over its built-in HTTPS interface and retained its certificate, password and Wi-Fi. Its r5 radio retained pairing and uptime. Hardware tests covered certificate verification, authenticated status, negative authentication tests, LED command readback and both image checks. The mobile layout was tested at 360 px in a desktop browser. The management subnet could reach HTTPS by IP. The .local name did not resolve across subnets. The setup HTTP handler, failed Wi-Fi rollback, OTA and S1 logic were tested in simulation. An actual phone, physical LED feedback, phone-to-AP setup, HTTPS installation of a TYZS3 update, S1 wiring, stock-to-q5 installation, persistent power control via the optional MQTT dashboard link and full stock recovery still need independent hardware testing. Treat this as a preview.
