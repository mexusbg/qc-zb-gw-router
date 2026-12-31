"""Check that an Intel HEX image writes only inside the allowed flash regions.

Usage: check-hex.py <image.hex> <start:end>... [--starts <address>...]
       check-hex.py <image.hex> <start:end>... --bin <base> <out.bin>

--bin also writes the records from <base> upward as one raw image (gaps 0xFF).

Each data record must lie inside one of the start:end regions (end exclusive),
and each --starts address must be the first written address of some region.
On the EFR32MG13 the application owns 0x0-0x77000 (NVM3 follows up to 0x80000)
and the bootloader owns 0x0FE10000-0x0FE14000.
"""

import sys


def segments(path):
    base, found = 0, []
    for number, line in enumerate(open(path, encoding="ascii"), 1):
        line = line.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise ValueError(f"{path}:{number}: not an Intel HEX record")
        record = bytes.fromhex(line[1:])
        if sum(record) & 0xFF:
            raise ValueError(f"{path}:{number}: checksum mismatch")
        length, address, kind = record[0], int.from_bytes(record[1:3], "big"), record[3]
        if kind == 4:
            base = int.from_bytes(record[4:6], "big") << 16
        elif kind == 2:
            base = int.from_bytes(record[4:6], "big") << 4
        elif kind == 0:
            start = base + address
            if found and found[-1][1] == start:
                found[-1][1] = start + length
            else:
                found.append([start, start + length])
    return found


def write_bin(path, base, destination):
    """Write the records from base upward as one raw image, gaps filled with 0xFF."""
    base_seen, data, image = 0, {}, bytearray()
    for line in open(path, encoding="ascii"):
        record = bytes.fromhex(line.strip()[1:]) if line.strip() else b""
        if not record:
            continue
        kind = record[3]
        if kind == 4:
            base_seen = int.from_bytes(record[4:6], "big") << 16
        elif kind == 2:
            base_seen = int.from_bytes(record[4:6], "big") << 4
        elif kind == 0:
            start = base_seen + int.from_bytes(record[1:3], "big")
            if start >= base:
                data[start - base] = record[4:4 + record[0]]
    for offset, chunk in sorted(data.items()):
        if offset > len(image):
            image.extend(b"\xff" * (offset - len(image)))
        image[offset:offset + len(chunk)] = chunk
    open(destination, "wb").write(bytes(image))
    print(f"{destination.rsplit('/', 1)[-1]}: {len(image)} bytes from {base:#010x}")


def main(arguments):
    path, rest = arguments[0], arguments[1:]
    starts = []
    if "--bin" in rest:
        index = rest.index("--bin")
        base, destination = int(rest[index + 1], 0), rest[index + 2]
        rest = rest[:index] + rest[index + 3:]
        main([path] + rest)
        write_bin(path, base, destination)
        return
    if "--starts" in rest:
        index = rest.index("--starts")
        starts, rest = [int(value, 0) for value in rest[index + 1:]], rest[:index]
    regions = [tuple(int(value, 0) for value in region.split(":")) for region in rest]
    found = segments(path)
    for start, end in found:
        if not any(low <= start and end <= high for low, high in regions):
            raise SystemExit(f"{path}: {start:#010x}-{end:#010x} is outside the allowed regions")
    firsts = {min(start for start, _ in found if low <= start < high)
              for low, high in regions if any(low <= start < high for start, _ in found)}
    for address in starts:
        if address not in firsts:
            raise SystemExit(f"{path}: no region starts at {address:#010x}")
    print(f"{path.rsplit('/', 1)[-1]}: " + ", ".join(f"{s:#010x}-{e:#010x}" for s, e in found))


if __name__ == "__main__":
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    main(sys.argv[1:])
