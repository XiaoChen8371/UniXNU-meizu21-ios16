#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline LUN 0 GPT dual-boot partition planner for Meizu 21 (SM8650).

Reads your own stock gpt_main0.bin / gpt_backup0.bin backups and produces
non-overlapping, 1 MiB-aligned dual-boot GPT binaries splitting 'userdata'
into 'userdata' (Android) + 'unixnu' (iOS 16.5 system + data).
Does NOT touch any device.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import uuid
import zlib
from pathlib import Path

SECTOR = 4096
LINUX_FS_TYPE_GUID = uuid.UUID("0FC63DAF-8483-4772-8E79-3D69D8477DE4").bytes_le


def crc32_hdr(hdr: bytes, hdr_sz: int) -> int:
    b = bytearray(hdr[:hdr_sz])
    b[16:20] = b"\x00\x00\x00\x00"
    return zlib.crc32(b) & 0xFFFFFFFF


def verify_gpt(main_bytes: bytes, bak_bytes: bytes):
    assert len(main_bytes) == 6 * SECTOR, f"Expected 24576-byte gpt_main0.bin, got {len(main_bytes)}"
    assert len(bak_bytes) == 5 * SECTOR, f"Expected 20480-byte gpt_backup0.bin, got {len(bak_bytes)}"
    pri_hdr = main_bytes[SECTOR : 2 * SECTOR]
    pri_ent = main_bytes[2 * SECTOR :]
    bak_ent = bak_bytes[: 4 * SECTOR]
    bak_hdr = bak_bytes[4 * SECTOR :]
    for label, hdr, expect_my in [("primary", pri_hdr, 1), ("backup", bak_hdr, None)]:
        sig, rev, hsz, hcrc, _, my_lba, _, _, _ = struct.unpack_from("<8sIIIIQQQQ", hdr, 0)
        _, cnt, esz, acrc = struct.unpack_from("<QIII", hdr, 72)
        assert sig == b"EFI PART" and rev == 0x10000 and hsz == 92 and esz == 128
        assert crc32_hdr(hdr, hsz) == hcrc, f"{label} header CRC mismatch"
        if expect_my is not None:
            assert my_lba == expect_my
        arr = (pri_ent if label == "primary" else bak_ent)[: cnt * esz]
        assert (zlib.crc32(arr) & 0xFFFFFFFF) == acrc, f"{label} entry CRC mismatch"
    cnt = struct.unpack_from("<I", pri_hdr, 80)[0]
    assert pri_ent[: cnt * 128] == bak_ent[: cnt * 128]
    return pri_hdr, pri_ent, bak_ent, bak_hdr


def main() -> int:
    ap = argparse.ArgumentParser(description="Plan an offline dual-boot LUN 0 GPT split (userdata + unixnu).")
    ap.add_argument("--backup-dir", type=Path, required=True, help="Directory containing gpt_main0.bin and gpt_backup0.bin")
    ap.add_argument("--out-dir", type=Path, required=True, help="Output directory for planned GPT binaries and JSON report")
    ap.add_argument("--ios-gib", type=int, default=100, help="Size in GiB to carve out for 'unixnu' (default: 100)")
    args = ap.parse_args()

    if not (80 <= args.ios_gib <= 350):
        raise SystemExit("--ios-gib must be in [80, 350]")

    orig_main = (args.backup_dir / "gpt_main0.bin").read_bytes()
    orig_bak = (args.backup_dir / "gpt_backup0.bin").read_bytes()
    verify_gpt(orig_main, orig_bak)

    main_buf = bytearray(orig_main)
    bak_buf = bytearray(orig_bak)
    pri_hdr = bytearray(main_buf[SECTOR : 2 * SECTOR])
    pri_ent = bytearray(main_buf[2 * SECTOR :])
    bak_ent = bytearray(bak_buf[: 4 * SECTOR])
    bak_hdr = bytearray(bak_buf[4 * SECTOR :])

    first_u, last_u = struct.unpack_from("<QQ", pri_hdr, 40)
    cnt, esz = struct.unpack_from("<II", pri_hdr, 80)

    ud_idx = None
    free_idx = None
    existing = []
    for i in range(cnt):
        ent = pri_ent[i * esz : (i + 1) * esz]
        tguid = ent[:16]
        if tguid == b"\x00" * 16:
            if free_idx is None:
                free_idx = i
            continue
        f_lba, l_lba = struct.unpack_from("<QQ", ent, 32)
        name = ent[56:128].decode("utf-16le").rstrip("\x00")
        if name == "unixnu":
            raise SystemExit("Partition 'unixnu' already exists in the input GPT")
        existing.append((name, f_lba, l_lba))
        if name == "userdata":
            ud_idx = i

    if ud_idx is None or free_idx is None:
        raise SystemExit("Could not locate 'userdata' or a free GPT entry slot")

    ud_ent = bytearray(pri_ent[ud_idx * esz : (ud_idx + 1) * esz])
    ud_first, ud_last = struct.unpack_from("<QQ", ud_ent, 32)
    ios_sectors = (args.ios_gib * 1024 * 1024 * 1024) // SECTOR
    align = (1024 * 1024) // SECTOR  # 1 MiB
    unixnu_last = ((ud_last + 1) // align) * align - 1
    unixnu_first = unixnu_last - ios_sectors + 1
    new_ud_last = unixnu_first - 1

    assert first_u <= ud_first < new_ud_last < unixnu_first < unixnu_last <= last_u
    assert (unixnu_first % align) == 0
    assert (new_ud_last - ud_first + 1) * SECTOR >= 32 * (1024**3), "Remaining Android userdata would be < 32 GiB"

    # Update userdata end LBA and create unixnu entry
    struct.pack_into("<Q", ud_ent, 40, new_ud_last)
    pri_ent[ud_idx * esz : (ud_idx + 1) * esz] = ud_ent

    ux_ent = bytearray(esz)
    ux_ent[0:16] = LINUX_FS_TYPE_GUID
    ux_ent[16:32] = uuid.uuid5(uuid.NAMESPACE_DNS, f"meizu21.unixnu.{unixnu_first}.{unixnu_last}").bytes_le
    struct.pack_into("<QQQ", ux_ent, 32, unixnu_first, unixnu_last, 0)
    nm = "unixnu".encode("utf-16le")
    ux_ent[56 : 56 + len(nm)] = nm
    pri_ent[free_idx * esz : (free_idx + 1) * esz] = ux_ent
    bak_ent[:] = pri_ent[:]

    # Recompute array and header CRCs
    acrc = zlib.crc32(pri_ent[: cnt * esz]) & 0xFFFFFFFF
    struct.pack_into("<I", pri_hdr, 88, acrc)
    struct.pack_into("<I", pri_hdr, 16, crc32_hdr(pri_hdr, 92))
    struct.pack_into("<I", bak_hdr, 88, acrc)
    struct.pack_into("<I", bak_hdr, 16, crc32_hdr(bak_hdr, 92))

    main_buf[SECTOR : 2 * SECTOR] = pri_hdr
    main_buf[2 * SECTOR :] = pri_ent
    bak_buf[: 4 * SECTOR] = bak_ent
    bak_buf[4 * SECTOR :] = bak_hdr
    verify_gpt(bytes(main_buf), bytes(bak_buf))

    args.out_dir.mkdir(parents=True, exist_ok=True)
    out_main = args.out_dir / f"gpt_main0_dualboot_{args.ios_gib}g.bin"
    out_bak = args.out_dir / f"gpt_backup0_dualboot_{args.ios_gib}g.bin"
    out_json = args.out_dir / f"gpt_plan_{args.ios_gib}g.json"
    out_main.write_bytes(main_buf)
    out_bak.write_bytes(bak_buf)

    report = {
        "ios_gib": args.ios_gib,
        "sector_bytes": SECTOR,
        "userdata_lba": [ud_first, new_ud_last],
        "userdata_gib": round((new_ud_last - ud_first + 1) * SECTOR / (1024**3), 2),
        "unixnu_lba": [unixnu_first, unixnu_last],
        "unixnu_gib": round((unixnu_last - unixnu_first + 1) * SECTOR / (1024**3), 2),
        "gpt_main_sha256": hashlib.sha256(main_buf).hexdigest(),
        "gpt_backup_sha256": hashlib.sha256(bak_buf).hexdigest(),
    }
    out_json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
