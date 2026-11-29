"""Compute and write the Windows PE OptionalHeader CheckSum for .sys/.exe binaries."""
import struct
import sys
from pathlib import Path


def compute_pe_checksum(data: bytearray, checksum_offset: int) -> int:
    total = 0
    length = len(data)
    i = 0
    while i + 1 < length:
        if i == checksum_offset or i == checksum_offset + 2:
            word = 0
        else:
            word = data[i] | (data[i + 1] << 8)
        total += word
        total = (total & 0xFFFF) + (total >> 16)
        i += 2

    if i < length:
        total += data[i]
        total = (total & 0xFFFF) + (total >> 16)

    total = (total & 0xFFFF) + (total >> 16)
    return (total + length) & 0xFFFFFFFF


def main() -> int:
    if len(sys.argv) != 2:
        print("Usage: set_pe_checksum.py <pe-file>", file=sys.stderr)
        return 1

    path = Path(sys.argv[1])
    raw = bytearray(path.read_bytes())
    if len(raw) < 0x40 or raw[0:2] != b"MZ":
        print(f"Not a valid PE file: {path}", file=sys.stderr)
        return 1

    e_lfanew = struct.unpack_from("<I", raw, 0x3C)[0]
    if e_lfanew + 0x60 > len(raw) or raw[e_lfanew:e_lfanew + 4] != b"PE\x00\x00":
        print(f"Invalid PE header: {path}", file=sys.stderr)
        return 1

    checksum_offset = e_lfanew + 0x18 + 0x40
    checksum = compute_pe_checksum(raw, checksum_offset)
    struct.pack_into("<I", raw, checksum_offset, checksum)
    path.write_bytes(raw)
    print(f"Updated PE CheckSum for {path}: 0x{checksum:08X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
