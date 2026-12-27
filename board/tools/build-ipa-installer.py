#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile and ad-hoc sign meizu-ipa-installer (Stage 12aa) for iOS 16.5 arm64.

Usage:
    python3 board/tools/build-ipa-installer.py \\
        --cc /path/to/xnu-clang \\
        --sdk /path/to/iPhoneOS16.5.sdk \\
        --ldid /path/to/ldid \\
        --out build/meizu-ipa-installer
"""
from __future__ import annotations

import argparse
import hashlib
import os
import subprocess
from pathlib import Path


def main() -> int:
    root = Path(os.environ.get("MEIZU21_ROOT", "@MEIZU21_ROOT@"))
    board_dir = Path(__file__).resolve().parents[1]
    ap = argparse.ArgumentParser(description="Build and sign meizu-ipa-installer.")
    ap.add_argument("--src", type=Path, default=board_dir / "components/MeizuIpaInstaller.m")
    ap.add_argument("--entitlements", type=Path, default=board_dir / "components/meizu-installer-entitlements.plist")
    ap.add_argument("--cc", type=Path, default=root / "sources/hakios-reference/xnu-deps/host/bin/xnu-clang")
    ap.add_argument("--sdk", type=Path, default=root / "toolchains/theos/sdks/iPhoneOS16.5.sdk")
    ap.add_argument("--ldid", type=Path, default=root / "toolchains/theos/toolchain/linux/iphone/bin/ldid")
    ap.add_argument("--out", type=Path, required=True, help="Output binary path")
    args = ap.parse_args()

    args.out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            str(args.cc),
            "-arch", "arm64",
            "-isysroot", str(args.sdk),
            "-O2", "-Wall", "-fobjc-arc",
            "-framework", "Foundation",
            "-framework", "CoreFoundation",
            "-lz",
            "-o", str(args.out),
            str(args.src),
        ],
        check=True,
    )
    subprocess.run([str(args.ldid), f"-S{args.entitlements}", str(args.out)], check=True)

    data = args.out.read_bytes()
    assert data[:4] == b"\xcf\xfa\xed\xfe", "Expected 64-bit Mach-O binary"
    for marker in (b"/api/diag/oslog", b"/api/file-to-photos", b"/api/wifi", b"/api/ring", b"/api/mback"):
        assert marker in data, f"Missing expected marker {marker!r}"
    sha = hashlib.sha256(data).hexdigest().upper()
    print(f"Built {args.out} ({len(data)} bytes, SHA256={sha[:16]})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
