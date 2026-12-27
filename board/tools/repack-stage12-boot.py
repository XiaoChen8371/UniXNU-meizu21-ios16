#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline XNUP + AVB boot.img repacker for Meizu 21 Stage 12 builds.

Replaces the kernel and/or packed bootstrap.apfs ramdisk inside an existing
96 MiB AVB-sealed Meizu 21 DualBootUI boot image, rebuilds the ARM64 bootshim
for the new XNUP payload size, and re-seals the 96 MiB partition with the stock
boot AVB footer via board/boot_avb.py.

Does NOT touch any device and requires your own local base/stock boot images.
"""
from __future__ import annotations

import argparse
import gzip
import hashlib
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

BOARD_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = BOARD_DIR.parent
sys.path.insert(0, str(BOARD_DIR))
import boot_avb  # noqa: E402

PARTITION_BYTES = 0x6000000
MAX_XNUP_BYTES = 0x3400000


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().upper()


def parse_xnup(raw_xnup: bytes) -> list[tuple[str, bytes]]:
    magic, body_sz = struct.unpack_from("<II", raw_xnup, 0)
    assert magic == 0x50554E58, f"Bad XNUP magic {magic:#x}"
    pos = 8
    recs: list[tuple[str, bytes]] = []
    while pos + 24 <= 8 + body_sz:
        name_raw = raw_xnup[pos : pos + 16]
        sz, rsv = struct.unpack_from("<II", raw_xnup, pos + 16)
        if name_raw == b"\x00" * 16 and sz == 0:
            break
        assert rsv == 0, f"Unexpected non-zero XNUP reserved field {rsv}"
        name = name_raw.split(b"\x00", 1)[0].decode("ascii")
        data = raw_xnup[pos + 24 : pos + 24 + sz]
        assert len(data) == sz
        recs.append((name, data))
        pos += 24 + ((sz + 15) & ~15)
    return recs


def build_xnup(recs: list[tuple[str, bytes]]) -> bytes:
    body = bytearray()
    for name, data in recs:
        body += name.encode("ascii").ljust(16, b"\x00")[:16]
        body += struct.pack("<II", len(data), 0)
        body += data
        body += b"\x00" * ((-len(data)) % 16)
    body += b"\x00" * 24
    if (8 + len(body)) % 16 != 0:
        body += b"\x00" * ((16 - ((8 + len(body)) % 16)) % 16)
    payload = b"XNUP" + struct.pack("<I", len(body)) + bytes(body)
    assert len(payload) % 16 == 0 and len(payload) < MAX_XNUP_BYTES, (
        f"XNUP payload size {len(payload):#x} exceeds limit {MAX_XNUP_BYTES:#x}"
    )
    return payload


def pack_dbrdisk(data: bytes) -> bytes:
    spans: list[tuple[int, int]] = []
    for pos in range(0, len(data), 4096):
        if not any(data[pos : pos + 4096]):
            continue
        if spans and (spans[-1][0] + spans[-1][1]) == pos:
            b0, l0 = spans[-1]
            spans[-1] = (b0, l0 + 4096)
        else:
            spans.append((pos, 4096))
    return (
        b"DBRDISK1"
        + struct.pack("<IIQQ", 1, 4096, len(data), len(spans))
        + b"".join(struct.pack("<QQ", *sp) for sp in spans)
        + b"".join(data[p0 : p0 + ln] for p0, ln in spans)
    )


def unpack_dbrdisk(data: bytes) -> bytes:
    v, page, size, count = struct.unpack_from("<IIQQ", data, 8)
    assert data[:8] == b"DBRDISK1" and v == 1 and page == 4096
    out = bytearray(size)
    cur = 32 + 16 * count
    for i in range(count):
        p0, ln = struct.unpack_from("<QQ", data, 32 + 16 * i)
        out[p0 : p0 + ln] = data[cur : cur + ln]
        cur += ln
    assert cur == len(data)
    return bytes(out)


def build_shim(shim_s: Path, payload_size: int, clang: str, objcopy: str, optical_log: bool) -> bytes:
    with tempfile.TemporaryDirectory() as td:
        obj = Path(td) / "shim.o"
        raw = Path(td) / "shim.bin"
        cmd = [
            clang, "--target=aarch64-none-elf", "-c",
            "-DFD_BASE=0xa7100000", "-DFD_SIZE=0x300000",
            f"-DPAYLOAD_SIZE={payload_size}",
        ]
        if optical_log:
            cmd.append("-DMEIZU21_OPTICAL_LOG=1")
        cmd += [str(shim_s), "-o", str(obj)]
        subprocess.run(cmd, check=True)
        subprocess.run([objcopy, "-O", "binary", str(obj), str(raw)], check=True)
        return raw.read_bytes()


def main() -> int:
    ap = argparse.ArgumentParser(description="Repack kernel/ramdisk into a 96 MiB AVB-sealed Meizu 21 boot.img.")
    ap.add_argument("--base-boot", type=Path, required=True, help="Existing DualBootUI 96 MiB boot image")
    ap.add_argument("--stock-boot", type=Path, required=True, help="Stock Flyme boot.img (for AVB footer/vbmeta)")
    ap.add_argument("--kernel", type=Path, help="Optional replacement kernel.development.sweet Mach-O")
    ap.add_argument("--ramdisk-apfs", type=Path, help="Optional replacement uncompressed bootstrap.apfs (64 MiB)")
    ap.add_argument("--shim-src", type=Path, default=REPO_ROOT / "scripts/meizu21-xnu-shim.S")
    ap.add_argument("--clang", default="clang-18")
    ap.add_argument("--objcopy", default="llvm-objcopy-18")
    ap.add_argument("--no-optical-log", action="store_true")
    ap.add_argument("--out", type=Path, required=True, help="Output 96 MiB boot.img path")
    args = ap.parse_args()

    base_bytes = args.base_boot.read_bytes()
    stock_bytes = args.stock_boot.read_bytes()
    assert len(base_bytes) == PARTITION_BYTES, f"Base boot image must be {PARTITION_BYTES} bytes"
    assert base_bytes[:8] == b"ANDROID!", "Base boot image missing ANDROID! magic"

    ksz = struct.unpack_from("<I", base_bytes, 8)[0]
    dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
    raw_base = dec.decompress(base_bytes[0x1000 : 0x1000 + ksz]) + dec.flush()
    dtb = dec.unused_data
    xnup_at = raw_base.find(b"XNUP", 0x300000)
    assert xnup_at >= 0x300000, "Could not locate XNUP payload in base boot image"
    orig_shim = raw_base[: xnup_at - 0x300000]
    fd = raw_base[xnup_at - 0x300000 : xnup_at]
    recs = parse_xnup(raw_base[xnup_at:])

    new_kernel = None
    if args.kernel:
        new_kernel = args.kernel.read_bytes()
        assert new_kernel[:4] == b"\xcf\xfa\xed\xfe", "Kernel must be a 64-bit Mach-O"

    new_ramdisk = None
    if args.ramdisk_apfs:
        disk = args.ramdisk_apfs.read_bytes()
        new_ramdisk = pack_dbrdisk(disk)
        assert unpack_dbrdisk(new_ramdisk) == disk, "DBRDISK1 round-trip verification failed"

    out_recs = []
    for name, data in recs:
        if name == "kernel" and new_kernel is not None:
            out_recs.append((name, new_kernel))
        elif name == "ramdisk" and new_ramdisk is not None:
            out_recs.append((name, new_ramdisk))
        else:
            out_recs.append((name, data))

    payload = build_xnup(out_recs)
    bootshim = build_shim(args.shim_src, len(payload), args.clang, args.objcopy, not args.no_optical_log)
    assert len(bootshim) == len(orig_shim), f"Bootshim size changed ({len(bootshim)} vs {len(orig_shim)})"

    combined = bootshim + fd + payload
    gz_dtb = gzip.compress(combined, mtime=0) + dtb
    hdr = bytearray(base_bytes[:4096])
    struct.pack_into("<I", hdr, 8, len(gz_dtb))
    img_prefix = bytes(hdr) + gz_dtb + b"\x00" * ((-len(gz_dtb)) % 4096)

    sealed, _ = boot_avb.seal_partition(img_prefix, stock_bytes)
    assert len(sealed) == PARTITION_BYTES
    assert boot_avb.inspect_metadata(sealed)["embedded_metadata_signature_verified"] is True

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(sealed)
    sha = sha256_hex(sealed)
    sha_path = args.out.with_suffix(".sha256")
    sha_path.write_text(f"{sha}  {args.out.name}\n", encoding="utf-8")
    print(f"SUCCESS: {args.out} ({len(sealed)} bytes, XNUP={len(payload):#x}) SHA256={sha}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
