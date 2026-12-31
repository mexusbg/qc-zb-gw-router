"""Check the Ameba1 bridge images before they go near a WRG1.

Usage: check-image.py <ram_all.bin> <ota.bin>

ram_all.bin is written from flash offset 0x0: image 1 (the Realtek loader)
padded to 0xB000, then image 2. Image 2 must carry the "81958711" signature at
+8, or the loader will not start it. The flasher must keep 0x9000-0xAFFF (system
data and RF calibration); in this file that range is padding.

ota.bin is image 2 without the signature (the OTA code writes it after the
checksum matches), followed by a 32-bit little-endian byte sum of everything
before it.
"""

import struct
import sys
from pathlib import Path

IMAGE2 = 0xB000
SIGNATURE = b"81958711"
FLASH = 4 * 1024 * 1024


def check(ram_all_path, ota_path):
    ram_all = Path(ram_all_path).read_bytes()
    ota = Path(ota_path).read_bytes()

    if not IMAGE2 < len(ram_all) <= FLASH // 2:
        raise SystemExit(f"{ram_all_path}: unexpected size {len(ram_all)}")
    if ram_all[IMAGE2 + 8:IMAGE2 + 16] != SIGNATURE:
        raise SystemExit(f"{ram_all_path}: no image 2 signature at {IMAGE2 + 8:#x}")
    protected = ram_all[0x9000:IMAGE2]
    if protected.strip(b"\xff"):
        raise SystemExit(f"{ram_all_path}: 0x9000-0xAFFF is not padding; the flasher must not write it")

    body, (checksum,) = ota[:-4], struct.unpack("<I", ota[-4:])
    if sum(body) & 0xFFFFFFFF != checksum:
        raise SystemExit(f"{ota_path}: trailing checksum does not match")
    if body[8:16] == SIGNATURE:
        raise SystemExit(f"{ota_path}: already signed; the OTA code signs it after the checksum check")
    if body[16:] != ram_all[IMAGE2 + 16:IMAGE2 + len(body)]:
        raise SystemExit(f"{ota_path}: image 2 differs from the one in {ram_all_path}")

    print(f"ram_all.bin: {len(ram_all)} bytes, image 2 signed at {IMAGE2:#x}, 0x9000-0xAFFF padding")
    print(f"ota.bin: {len(body)} bytes + checksum {checksum:#010x}, matches image 2")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    check(sys.argv[1], sys.argv[2])
