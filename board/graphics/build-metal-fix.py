#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile libMeizuMetalFix.dylib (v32) and optionally inject LC_LOAD_DYLIB into NativeAdrenoMetal.

Usage:
    python3 board/graphics/build-metal-fix.py \\
        --cc /path/to/xnu-clang \\
        --sdk /path/to/iPhoneOS16.5.sdk \\
        --ldid /path/to/ldid \\
        --out build/libMeizuMetalFix.dylib \\
        [--inject-into NativeAdrenoMetal --patched-out NativeAdrenoMetal.patched]
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import subprocess
from pathlib import Path

DYLIB_INSTALL_NAME = "@loader_path/libMeizuMetalFix.dylib"


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().upper()


def build_metal_fix_dylib(cc: Path, sdk: Path, ldid: Path, src: Path, dst: Path) -> bytes:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    cmd = [
        str(cc),
        "-arch", "arm64",
        "-miphoneos-version-min=16.0",
        "-isysroot", str(sdk),
        "-O2", "-Wall", "-Wextra",
        "-x", "objective-c", "-dynamiclib",
        "-install_name", DYLIB_INSTALL_NAME,
        "-framework", "Foundation",
        "-framework", "Metal",
        "-framework", "IOSurface",
        "-framework", "CoreGraphics",
        "-framework", "ImageIO",
        "-framework", "CoreVideo",
        "-lz", "-lobjc",
        "-o", str(dst),
        str(src),
    ]
    subprocess.run(cmd, check=True)
    subprocess.run([str(ldid), "-S", str(dst)], check=True)
    raw = dst.read_bytes()
    assert raw[:4] == b"\xcf\xfa\xed\xfe", "Expected 64-bit Mach-O output"
    assert b"MEIZU METAL FIX v32:" in raw, "Missing v32 marker in compiled dylib"
    assert b"loadLayerStack MZPB->BGRA" in raw, "Missing MZPB->BGRA marker in compiled dylib"
    print(f"Built {dst} ({len(raw)} bytes, SHA256={sha256_bytes(raw)[:16]})")
    return raw


def inject_lc_load_dylib(src: Path, dst: Path, ldid: Path, dylib_path: str = DYLIB_INSTALL_NAME) -> bytes:
    """Append an LC_LOAD_DYLIB command into NativeAdrenoMetal's zeroed Mach-O header padding and re-sign."""
    data = bytearray(src.read_bytes())
    magic, _, _, filetype, ncmds, sizeofcmds, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
    assert magic == 0xFEEDFACF, f"Unexpected Mach-O magic {magic:#x}"
    assert filetype == 8, f"Expected MH_BUNDLE (8), got {filetype}"

    off = 32
    min_sect_off = 1 << 60
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            soff = off + 72
            for _ in range(nsects):
                s_off = struct.unpack_from("<I", data, soff + 48)[0]
                if 0 < s_off < min_sect_off:
                    min_sect_off = s_off
                soff += 80
        elif cmd == 0xC:  # LC_LOAD_DYLIB
            nm_off = struct.unpack_from("<I", data, off + 8)[0]
            nm = data[off + nm_off : off + cmdsize].split(b"\x00", 1)[0].decode("ascii", "replace")
            if nm == dylib_path:
                raise SystemExit(f"{dylib_path} is already present in {src}")
        off += cmdsize

    name_bytes = dylib_path.encode("ascii") + b"\x00"
    cmdsize = (24 + len(name_bytes) + 7) & ~7
    pad_len = cmdsize - 24 - len(name_bytes)
    lc = struct.pack("<IIIIII", 0xC, cmdsize, 24, 2, 0x00010000, 0x00010000) + name_bytes + (b"\x00" * pad_len)
    insert_at = 32 + sizeofcmds
    assert insert_at + cmdsize <= min_sect_off, f"Insufficient header padding ({insert_at}+{cmdsize} > {min_sect_off})"
    assert all(b == 0 for b in data[insert_at : insert_at + cmdsize]), "Header padding is not zeroed"

    data[insert_at : insert_at + cmdsize] = lc
    struct.pack_into("<II", data, 16, ncmds + 1, sizeofcmds + cmdsize)

    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(bytes(data))
    subprocess.run([str(ldid), "-S", str(dst)], check=True)

    patched = dst.read_bytes()
    m2, _, _, ft2, nc2, sc2, _, _ = struct.unpack_from("<IIIIIIII", patched, 0)
    assert m2 == 0xFEEDFACF and ft2 == 8 and nc2 == ncmds + 1 and sc2 == sizeofcmds + cmdsize
    found_dylib = False
    found_cs = False
    off = 32
    for _ in range(nc2):
        cmd, csz = struct.unpack_from("<II", patched, off)
        assert csz > 0 and (csz % 8) == 0
        if cmd == 0xC:
            nm_off = struct.unpack_from("<I", patched, off + 8)[0]
            nm = patched[off + nm_off : off + csz].split(b"\x00", 1)[0].decode("ascii", "replace")
            if nm == dylib_path:
                found_dylib = True
        elif cmd == 0x1D:  # LC_CODE_SIGNATURE
            cs_off, cs_sz = struct.unpack_from("<II", patched, off + 8)
            assert cs_off > 0 and cs_sz > 0 and cs_off + cs_sz <= len(patched)
            assert patched[cs_off : cs_off + 4] == b"\xfa\xde\x0c\xc0"
            found_cs = True
        off += csz
    assert off == 32 + sc2 and found_dylib and found_cs
    print(f"Patched & signed {dst} ({len(patched)} bytes, ncmds={nc2}, SHA256={sha256_bytes(patched)[:16]})")
    return patched


def main() -> int:
    root = Path(os.environ.get("MEIZU21_ROOT", "@MEIZU21_ROOT@"))
    here = Path(__file__).resolve().parent
    ap = argparse.ArgumentParser(description="Build libMeizuMetalFix.dylib and optionally link it into NativeAdrenoMetal.")
    ap.add_argument("--src", type=Path, default=here / "MeizuMetalFix.m")
    ap.add_argument("--cc", type=Path, default=root / "sources/hakios-reference/xnu-deps/host/bin/xnu-clang")
    ap.add_argument("--sdk", type=Path, default=root / "toolchains/theos/sdks/iPhoneOS16.5.sdk")
    ap.add_argument("--ldid", type=Path, default=root / "toolchains/theos/toolchain/linux/iphone/bin/ldid")
    ap.add_argument("--out", type=Path, required=True, help="Output path for libMeizuMetalFix.dylib")
    ap.add_argument("--inject-into", type=Path, help="Optional stock NativeAdrenoMetal bundle binary to patch")
    ap.add_argument("--patched-out", type=Path, help="Output path for patched NativeAdrenoMetal")
    args = ap.parse_args()

    build_metal_fix_dylib(args.cc, args.sdk, args.ldid, args.src, args.out)
    if args.inject_into:
        if not args.patched_out:
            ap.error("--patched-out is required when --inject-into is set")
        inject_lc_load_dylib(args.inject_into, args.patched_out, args.ldid)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
