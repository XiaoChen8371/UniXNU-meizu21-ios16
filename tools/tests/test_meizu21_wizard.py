#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline unit and scripted walkthrough tests for tools/meizu21-wizard.py."""
from __future__ import annotations

import importlib.util
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

WIZARD_PATH = Path(__file__).resolve().parents[1] / "meizu21-wizard.py"
spec = importlib.util.spec_from_file_location("meizu21_wizard", WIZARD_PATH)
assert spec and spec.loader
wiz = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wiz)


class TestMeizu21Wizard(unittest.TestCase):
    def test_partition_plan_valid_and_bounds(self):
        p = wiz.compute_partition_plan(455, 128)
        self.assertEqual(p["android_gib"], 327)
        self.assertEqual(p["ios_gib"], 128)
        self.assertIn("327 GiB", wiz.render_storage_bar(p))
        self.assertIn("128 GiB", wiz.render_storage_bar(p))

        # Reject too small iOS, too large iOS, too little Android headroom, small disk
        with self.assertRaises(ValueError):
            wiz.compute_partition_plan(455, 50)
        with self.assertRaises(ValueError):
            wiz.compute_partition_plan(455, 400)
        with self.assertRaises(ValueError):
            wiz.compute_partition_plan(200, 150)  # leaves only 50 GiB Android (< 64)
        with self.assertRaises(ValueError):
            wiz.compute_partition_plan(120, 90)   # total < 180 GiB

    def test_patch_splitter_config_block(self):
        blob = b"\x00" * 16 + b"MZSPCFG1" + struct.pack("<II", 100, 0) + b"\xff" * 16
        patched, ok = wiz.patch_splitter_ios_gib(blob, 160)
        self.assertTrue(ok)
        self.assertEqual(struct.unpack_from("<II", patched, 24), (160, 0))
        untouched, ok2 = wiz.patch_splitter_ios_gib(b"no-config-here", 128)
        self.assertFalse(ok2)
        self.assertEqual(untouched, b"no-config-here")

    def test_patch_splitter_boot_image_roundtrip(self):
        import gzip, zlib
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "splitter-src.img"
            dst = Path(td) / "splitter-160g.img"
            # Build synthetic 96 MiB AVB-sealed boot image with MZSPCFG1 + trailing DTB
            buf = bytearray(wiz.flash.BOOT_PARTITION_BYTES)
            buf[0:8] = b"ANDROID!"
            raw_payload = b"\x00" * 64 + b"MZSPCFG1" + struct.pack("<II", 100, 0) + b"\xaa" * 64
            dtb = b"\xd0\x0d\xfe\xed" + b"\x00" * 60
            gz_dtb = gzip.compress(raw_payload, mtime=0) + dtb
            struct.pack_into("<I", buf, 8, len(gz_dtb))
            buf[0x1000 : 0x1000 + len(gz_dtb)] = gz_dtb
            vb_off, vb_sz = 0x2000000, 256
            buf[vb_off : vb_off + 4] = b"AVB0"
            buf[-64:-36] = struct.pack(">4sIIQQQ", b"AVBf", 1, 0, vb_off, vb_off, vb_sz)[:28]
            struct.pack_into(">4sIIQQQ", buf, len(buf) - 64, b"AVBf", 1, 0, vb_off, vb_off, vb_sz)
            src.write_bytes(bytes(buf))

            out_path, sha = wiz.patch_splitter_boot_image(src, dst, 160)
            self.assertEqual(out_path, dst)
            self.assertEqual(dst.stat().st_size, wiz.flash.BOOT_PARTITION_BYTES)
            out_data = dst.read_bytes()
            self.assertEqual(out_data[-64:], bytes(buf[-64:]))
            self.assertEqual(out_data[vb_off : vb_off + vb_sz], bytes(buf[vb_off : vb_off + vb_sz]))
            ksz2 = struct.unpack_from("<I", out_data, 8)[0]
            dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
            raw2 = dec.decompress(out_data[0x1000 : 0x1000 + ksz2]) + dec.flush()
            self.assertEqual(dec.unused_data, dtb)
            idx = raw2.find(b"MZSPCFG1")
            self.assertEqual(struct.unpack_from("<II", raw2, idx + 8), (160, 0))
            self.assertTrue(dst.with_suffix(".sha256").is_file())
            self.assertIn(sha.upper(), dst.with_suffix(".sha256").read_text(encoding="utf-8"))

    def test_build_android_switch_module_zip_lf_only(self):
        with tempfile.TemporaryDirectory() as td:
            out_zip = Path(td) / "meizu21-dualboot-return-magisk-v2.zip"
            zpath, sha = wiz.build_android_switch_module_zip(out_zip)
            self.assertTrue(zpath.is_file())
            self.assertEqual(len(sha), 64)
            with zipfile.ZipFile(zpath, "r") as zf:
                names = set(zf.namelist())
                expected = {
                    "META-INF/com/google/android/update-binary",
                    "META-INF/com/google/android/updater-script",
                    "module.prop",
                    "set_slot_b.sh",
                    "customize.sh",
                    "service.sh",
                    "action.sh",
                    "switch_to_menu.sh",
                }
                self.assertEqual(names, expected)
                for n in expected:
                    data = zf.read(n)
                    self.assertNotIn(b"\r\n", data, f"CRLF found in {n} inside Android module zip")

    def test_demo_walkthrough_full_6_steps(self):
        # Choices: [Enter] Start -> Y confirm -> [2] 512GB -> [1] DualBoot -> 128 GiB -> Y -> [3] demo
        inputs = "\nY\n2\n1\n128\nY\n3\n"
        r = subprocess.run(
            [sys.executable, str(WIZARD_PATH), "--demo"],
            input=inputs,
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=True,
        )
        out = r.stdout
        for needle in (
            "直接按 [回车键] 开始安装双系统",
            "确定要开始安装吗",
            "步骤 1/6",
            "步骤 2/6",
            "步骤 3/6",
            "327 GiB",
            "128 GiB",
            "步骤 4/6",
            "步骤 5/6",
            "步骤 6/6",
            "meizu21-dualboot-return-magisk-v2.zip",
            "IBootControl",
        ):
            self.assertIn(needle, out, f"Missing expected wizard text: {needle}")

    def test_demo_cancel_when_not_y(self):
        # Pressing Enter then N should cancel cleanly without entering Step 2
        r = subprocess.run(
            [sys.executable, str(WIZARD_PATH), "--demo"],
            input="\nN\n",
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=True,
        )
        self.assertIn("已取消", r.stdout)
        self.assertNotIn("步骤 2/6", r.stdout)


if __name__ == "__main__":
    unittest.main()
