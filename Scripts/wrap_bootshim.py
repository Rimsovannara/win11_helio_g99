#!/usr/bin/env python3
"""
Wrap SILICIUM_UEFI.fd (linked at FD_BASE=0x42000000, FD_SIZE=0x200000) with a
128-byte ARM64 Linux Image BootShim that safely relocates UEFI from ANY LK
load address (0x40000000, 0x40080000, 0x40400000, etc.) to 0x42000000 without
ever overwriting itself, flushes I-cache (dsb sy; ic iallu; dsb sy; isb), and
jumps to 0x42000000.

Packages both Header v4 (Android 12-16 GKI 5.10+ MT6789) and Header v0
(legacy Android 11/12 MT6789) Android boot images.
"""

import gzip
import struct
import sys
from pathlib import Path

FD_BASE = 0x42000000
FD_SIZE = 0x00200000


def build_bootshim() -> bytes:
    """128-byte ARM64 Linux Image Header + position-independent relocator -> 0x42000000."""
    shim = bytearray()
    shim += struct.pack(
        "<IIQQQQQQ4sI",
        0x10000401,          # 0x00: adr x1, #0x80 (_Payload)
        0x1400000F,          # 0x04: b #0x40 (_Start)
        0x0000000000000000,  # 0x08: text_offset = 0 (exact match to MT6789 GKI 5.10+ LK)
        0x0000000000300000,  # 0x10: image_size = 3 MiB
        0x000000000000000A,  # 0x18: flags (LE, 4KB pages, anywhere)
        0, 0, 0,             # 0x20..0x37: reserved
        b"ARM\x64",          # 0x38: ARM64 Linux Image magic
        0,                   # 0x3C: reserved
    )
    assert len(shim) == 0x40

    # MOVZ x5, #0x4200, LSL #16 -> 0xD2800000 | (1 << 21) | (0x4200 << 5) | 5 = 0xD2A84005
    movz_x5_4200 = 0xD2800000 | (1 << 21) | ((FD_BASE >> 16) << 5) | 5
    movz_x6_0020 = 0xD2800000 | (1 << 21) | ((FD_SIZE >> 16) << 5) | 6

    code = [
        0xAA0103E4,   # 0x40: mov x4, x1
        movz_x5_4200, # 0x44: movz x5, #0x4200, lsl #16 (0x42000000)
        0xEB05009F,   # 0x48: cmp x4, x5
        0x540000E0,   # 0x4C: b.eq _Entry (0x68)
        movz_x6_0020, # 0x50: movz x6, #0x0020, lsl #16 (0x00200000)
        0xA8C10C82,   # 0x54: ldp x2, x3, [x4], #16
        0xA8810CA2,   # 0x58: stp x2, x3, [x5], #16
        0xF10040C6,   # 0x5C: subs x6, x6, #16
        0x54FFFFA1,   # 0x60: b.ne _CopyLoop (0x54)
        movz_x5_4200, # 0x64: movz x5, #0x4200, lsl #16 (0x42000000)
        0xD5033F9F,   # 0x68: dsb sy
        0xD508751F,   # 0x6C: ic iallu
        0xD5033F9F,   # 0x70: dsb sy
        0xD5033FDF,   # 0x74: isb
        0xD61F00A0,   # 0x78: br x5
        0x14000000,   # 0x7C: b .
    ]
    for insn in code:
        shim += struct.pack("<I", insn)
    assert len(shim) == 0x80
    return bytes(shim)


def pad(b: bytes, align: int) -> bytes:
    rem = len(b) % align
    return b + (b"\x00" * (align - rem) if rem else b"")


def pack_boot_v4(kernel_gz: bytes, ramdisk: bytes) -> bytes:
    hdr = bytearray(1584)
    struct.pack_into(
        "<8s9I",
        hdr,
        0,
        b"ANDROID!",
        len(kernel_gz),
        len(ramdisk),
        0x18000171,  # Android 12/GKI 5.10 baseline os_version
        1584,
        0, 0, 0, 0,
        4,
    )
    return pad(bytes(hdr), 4096) + pad(kernel_gz, 4096) + pad(ramdisk, 4096)


def pack_boot_v0(kernel_gz: bytes, ramdisk: bytes) -> bytes:
    hdr = bytearray(2048)
    struct.pack_into(
        "<8s10I",
        hdr,
        0,
        b"ANDROID!",
        len(kernel_gz),
        0x40080000,  # kernel_addr
        len(ramdisk),
        0x44000000,  # ramdisk_addr
        0, 0,        # second_size, second_addr
        0x40000100,  # tags_addr
        2048,        # page_size
        0,           # header_version = 0
        0,           # os_version
    )
    return pad(bytes(hdr), 2048) + pad(kernel_gz, 2048) + pad(ramdisk, 2048)


def main() -> int:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <SILICIUM_UEFI.fd> <out_dir> [prefix]")
        return 1

    fd_path = Path(sys.argv[1])
    out_dir = Path(sys.argv[2])
    prefix = sys.argv[3] if len(sys.argv) > 3 else "UEFI-MT6789-Universal"
    out_dir.mkdir(parents=True, exist_ok=True)

    fd_bytes = fd_path.read_bytes()
    assert len(fd_bytes) == FD_SIZE, f"Expected FD_SIZE={hex(FD_SIZE)}, got {hex(len(fd_bytes))}"

    shim = build_bootshim()
    kernel_gz = gzip.compress(shim + fd_bytes, compresslevel=9)
    ramdisk = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03\x03\x00\x00\x00\x00\x00\x00\x00\x00\x00"

    v4_path = out_dir / f"{prefix}-boot-v4.img"
    v0_path = out_dir / f"{prefix}-boot-v0.img"
    v4_path.write_bytes(pack_boot_v4(kernel_gz, ramdisk))
    v0_path.write_bytes(pack_boot_v0(kernel_gz, ramdisk))
    print(f"Wrote {v4_path} ({v4_path.stat().st_size} B) and {v0_path} ({v0_path.stat().st_size} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
