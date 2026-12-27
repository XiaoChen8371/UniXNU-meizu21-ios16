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
