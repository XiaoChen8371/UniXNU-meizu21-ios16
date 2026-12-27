#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline unit tests for tools/flash-meizu21.py (no physical device required)."""
from __future__ import annotations

import gzip
import hashlib
import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path

TOOL_PATH = Path(__file__).resolve().parents[1] / "flash-meizu21.py"
spec = importlib.util.spec_from_file_location("flash_meizu21", TOOL_PATH)
assert spec and spec.loader
flash = importlib.util.module_from_spec(spec)
spec.loader.exec_module(flash)


def make_synthetic_boot(dst: Path, *, size: int = flash.BOOT_PARTITION_BYTES, with_avb: bool = True, with_xnup: bool = True) -> str:
    buf = bytearray(size)
    buf[0:8] = b"ANDROID!"
    payload = b""
    if with_xnup:
        rec = b"kernel".ljust(16, b"\x00") + struct.pack("<II", 16, 0) + b"\xcf\xfa\xed\xfe" + b"\x00" * 12 + b"\x00" * 24
        xnup = b"XNUP" + struct.pack("<I", len(rec)) + rec
        payload = gzip.compress(b"\x00" * 64 + xnup, mtime=0)
    else:
        payload = gzip.compress(b"Linux stock kernel stub", mtime=0)
    struct.pack_into("<I", buf, 8, len(payload))
    buf[0x1000 : 0x1000 + len(payload)] = payload
    if with_avb and size >= 64:
        buf[size - 64 : size - 60] = b"AVBf"
    dst.write_bytes(bytes(buf))
    return hashlib.sha256(buf).hexdigest().lower()


class TestFlashMeizu21(unittest.TestCase):
    def test_verify_valid_96m_boot_and_sidecar(self):
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "test-boot.img"
            sha = make_synthetic_boot(img)
            img.with_suffix(".sha256").write_text(f"{sha.upper()}  test-boot.img\n", encoding="utf-8")
            res = flash.verify_boot_image(img, deep=True)
            self.assertEqual(res["size"], flash.BOOT_PARTITION_BYTES)
            self.assertTrue(res["has_avb_footer"])
            self.assertTrue(res["sha_verified"])
            self.assertEqual(res["xnup_records"], [("kernel", 16)])

    def test_verify_rejects_bad_sha256(self):
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "test-boot.img"
            make_synthetic_boot(img)
            with self.assertRaises(flash.FlashError):
                flash.verify_boot_image(img, expected_sha256="0" * 64)

    def test_verify_rejects_wrong_size(self):
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "short.img"
            make_synthetic_boot(img, size=1024 * 1024)
            with self.assertRaises(flash.FlashError):
                flash.verify_boot_image(img)

    def test_verify_rejects_missing_avb_footer(self):
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "noavb.img"
            make_synthetic_boot(img, with_avb=False)
            with self.assertRaises(flash.FlashError):
                flash.verify_boot_image(img)

    def test_stock_rollback_rejects_ios_xnup_image(self):
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "ios-boot.img"
            make_synthetic_boot(img, with_xnup=True)
            with self.assertRaises(flash.FlashError):
                flash.verify_boot_image(img, is_stock=True)

    def test_stock_rollback_accepts_non_xnup_android_image(self):
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "stock-boot.img"
            make_synthetic_boot(img, size=1024 * 1024, with_avb=True, with_xnup=False)
            res = flash.verify_boot_image(img, is_stock=True)
            self.assertIsNone(res["xnup_records"])

    def test_cli_boot_dry_run(self):
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "test-boot.img"
            sha = make_synthetic_boot(img)
            rc = flash.main(["boot", str(img), "--slot", "b", "--sha256", sha, "--dry-run"])
            self.assertEqual(rc, 0)

    def test_cli_full_dry_run(self):
        with tempfile.TemporaryDirectory() as td:
            boot = Path(td) / "boot.img"
            sysi = Path(td) / "system.img"
            dati = Path(td) / "data.img"
            make_synthetic_boot(boot)
            sysi.write_bytes(b"\x3a\xff\x26\xed" + b"\x00" * 60)
            dati.write_bytes(b"\x3a\xff\x26\xed" + b"\x00" * 60)
            rc = flash.main([
                "full", "--boot", str(boot), "--system", str(sysi), "--data", str(dati),
                "--target-partition", "unixnu", "--slot", "b", "--dry-run",
            ])
            self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
