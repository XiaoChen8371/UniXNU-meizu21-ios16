#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Meizu 21 (SM8650) iOS 16.5 CLI Flashing, Verification & Rollback Tool.

Supports safe command-line flashing over fastboot with strict local image
validation (exact 96 MiB partition size, ANDROID! header, AVB footer, optional
deep XNUP inspection, and SHA-256 checksums) and device pre-flight checks
(product=pineapple, unlocked=yes, partition-size verification).

Examples:
    # 1. Verify a 96 MiB boot image offline (auto-reads adjacent .sha256 if present)
    python3 tools/flash-meizu21.py verify D447-Stage4-DualBootUI-Stage12af-v32-boot.img --deep

    # 2. Inspect connected fastboot device (read-only)
    python3 tools/flash-meizu21.py info

    # 3. Update boot_b only (keeps userdata / unixnu data intact)
    python3 tools/flash-meizu21.py boot D447-Stage4-DualBootUI-Stage12af-v32-boot.img --slot b

    # 4. Dry-run a boot flash (no writes, no device required unless --probe-device)
    python3 tools/flash-meizu21.py boot D447-Stage4-DualBootUI-Stage12af-v32-boot.img --slot b --dry-run

    # 5. Full first-time flash (erases target userdata/unixnu partition)
    python3 tools/flash-meizu21.py full --boot boot.img --system system.img --data data.img

    # 6. Roll back to a verified fallback iOS boot (e.g. v16) or stock Flyme boot.img
    python3 tools/flash-meizu21.py rollback D447-Stage4-DualBootUI-Stage12p-v16-boot.img --slot b
    python3 tools/flash-meizu21.py rollback stock/boot.img --stock --slot b
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path
from typing import Optional

BOOT_PARTITION_BYTES = 0x6000000  # 96 MiB (100,663,296 bytes)
MIN_USERDATA_BYTES = 90 * 1024 * 1024 * 1024  # 90 GiB
EXPECTED_PRODUCT = "pineapple"
ANDROID_BOOT_MAGIC = b"ANDROID!"
AVB_FOOTER_MAGIC = b"AVBf"
SPARSE_MAGIC = b"\x3a\xff\x26\xed"  # 0xED26FF3A LE


class FlashError(RuntimeError):
    """Fatal validation or fastboot error."""


def _use_color() -> bool:
    return sys.stdout.isatty() and os.environ.get("NO_COLOR") is None


def ctext(text: str, code: str) -> str:
    if not _use_color():
        return text
    return f"\033[{code}m{text}\033[0m"


def info(msg: str) -> None:
    print(f"{ctext('[INFO]', '36')} {msg}")


def ok(msg: str) -> None:
    print(f"{ctext('[ OK ]', '32')} {msg}")


def warn(msg: str) -> None:
    print(f"{ctext('[WARN]', '33')} {msg}")


def err(msg: str) -> None:
    print(f"{ctext('[FAIL]', '31')} {msg}", file=sys.stderr)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(4 * 1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def find_sidecar_sha256(path: Path) -> tuple[Optional[Path], Optional[str]]:
    candidates = [
        path.with_suffix(".sha256"),
        Path(str(path) + ".sha256"),
    ]
    for cand in candidates:
        if cand.is_file():
            text = cand.read_text(encoding="utf-8", errors="replace")
            m = re.search(r"\b([0-9a-fA-F]{64})\b", text)
            if m:
                return cand, m.group(1).lower()
    return None, None


def inspect_xnup_in_boot(path: Path) -> Optional[list[tuple[str, int]]]:
    """Decompress the gzipped boot payload and return XNUP record list if present, else None."""
    data = path.read_bytes()
    if len(data) < 0x1000 or data[:8] != ANDROID_BOOT_MAGIC:
        return None
    ksz = struct.unpack_from("<I", data, 8)[0]
    if ksz == 0 or 0x1000 + ksz > len(data):
        return None
    stream = data[0x1000 : 0x1000 + ksz]
    if stream[:2] != b"\x1f\x8b":
        return None
    try:
        dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
        raw = dec.decompress(stream) + dec.flush()
    except zlib.error:
        return None
    xnup_at = raw.find(b"XNUP")
    if xnup_at < 0 or xnup_at + 8 > len(raw):
        return None
    magic, body_sz = struct.unpack_from("<II", raw, xnup_at)
    if magic != 0x50554E58 or xnup_at + 8 + body_sz > len(raw):
        return None
    pos = xnup_at + 8
    end = xnup_at + 8 + body_sz
    recs: list[tuple[str, int]] = []
    while pos + 24 <= end:
        name_raw = raw[pos : pos + 16]
        sz, rsv = struct.unpack_from("<II", raw, pos + 16)
        if name_raw == b"\x00" * 16 and sz == 0:
            break
        if rsv != 0 or pos + 24 + sz > end:
            break
        name = name_raw.split(b"\x00", 1)[0].decode("ascii", "replace")
        recs.append((name, sz))
        pos += 24 + ((sz + 15) & ~15)
    return recs


def verify_boot_image(
    path: Path,
    expected_sha256: Optional[str] = None,
    *,
    is_stock: bool = False,
    deep: bool = False,
) -> dict:
    if not path.is_file():
        raise FlashError(f"Boot image not found: {path}")

    size = path.stat().st_size
    if is_stock:
        if size < 4096 or size > BOOT_PARTITION_BYTES:
            raise FlashError(f"Stock boot image size invalid: {size} bytes (expected 4096..{BOOT_PARTITION_BYTES})")
    else:
        if size != BOOT_PARTITION_BYTES:
            raise FlashError(
                f"Boot image must be exactly 96 MiB ({BOOT_PARTITION_BYTES} bytes) with AVB footer; "
                f"got {size} bytes ({path.name})"
            )

    with path.open("rb") as f:
        head = f.read(4096)
        if len(head) < 64 or head[:8] != ANDROID_BOOT_MAGIC:
            raise FlashError(f"{path.name}: missing ANDROID! boot header magic")
        footer = b""
        if size >= 64:
            f.seek(size - 64)
            footer = f.read(64)

    has_avb_footer = footer[:4] == AVB_FOOTER_MAGIC
    if not is_stock and not has_avb_footer:
        raise FlashError(
            f"{path.name}: missing AVB footer ('AVBf') at offset {size - 64:#x}. "
            "Flashing an unsealed image can cause ABL to mark the slot unbootable."
        )

    actual_sha = sha256_file(path)
    sha_source = "none"
    target_sha = expected_sha256.strip().lower() if expected_sha256 else None
    if target_sha:
        if not re.fullmatch(r"[0-9a-f]{64}", target_sha):
            raise FlashError(f"Invalid --sha256 value (expected 64 hex chars): {expected_sha256}")
        sha_source = "--sha256"
    else:
        sidecar, sidecar_sha = find_sidecar_sha256(path)
        if sidecar and sidecar_sha:
            target_sha = sidecar_sha
            sha_source = sidecar.name

    if target_sha:
        if actual_sha != target_sha:
            raise FlashError(
                f"SHA-256 mismatch for {path.name} (checked against {sha_source}):\n"
                f"  expected: {target_sha}\n"
                f"  actual:   {actual_sha}"
            )
        sha_verified = True
    else:
        sha_verified = False

    xnup_records: Optional[list[tuple[str, int]]] = None
    if deep or is_stock:
        xnup_records = inspect_xnup_in_boot(path)
        if is_stock and xnup_records is not None:
            raise FlashError(
                f"{path.name} contains an iOS XNUP payload ({len(xnup_records)} records) — "
                "this is NOT a stock Flyme boot.img! Aborting to protect your rollback."
            )

    return {
        "path": str(path),
        "size": size,
        "has_avb_footer": has_avb_footer,
        "sha256": actual_sha,
        "sha_verified": sha_verified,
        "sha_source": sha_source,
        "xnup_records": xnup_records,
    }


def verify_sparse_image(path: Path, label: str, expected_sha256: Optional[str] = None) -> dict:
    if not path.is_file():
        raise FlashError(f"{label} image not found: {path}")
    size = path.stat().st_size
    if size < 28:
        raise FlashError(f"{label} image is too small: {size} bytes")
    with path.open("rb") as f:
        magic = f.read(4)
    is_sparse = magic == SPARSE_MAGIC
    actual_sha = sha256_file(path)

    target_sha = expected_sha256.strip().lower() if expected_sha256 else None
    sha_source = "--sha256" if target_sha else "none"
    if not target_sha:
        sidecar, sidecar_sha = find_sidecar_sha256(path)
        if sidecar and sidecar_sha:
            target_sha = sidecar_sha
            sha_source = sidecar.name

    if target_sha:
        if not re.fullmatch(r"[0-9a-f]{64}", target_sha):
            raise FlashError(f"Invalid SHA-256 for {label}: {target_sha}")
        if actual_sha != target_sha:
            raise FlashError(
                f"SHA-256 mismatch for {path.name} ({sha_source}):\n"
                f"  expected: {target_sha}\n"
                f"  actual:   {actual_sha}"
            )
    return {
        "path": str(path),
        "size": size,
        "is_sparse": is_sparse,
        "sha256": actual_sha,
        "sha_verified": bool(target_sha),
        "sha_source": sha_source,
    }


def find_tool(name: str, explicit: Optional[Path] = None) -> Path:
    if explicit:
        if not explicit.is_file():
            raise FlashError(f"Specified {name} not found: {explicit}")
        return explicit
    exe = f"{name}.exe" if os.name == "nt" else name
    here = Path(__file__).resolve().parent
    candidates = [
        here / "platform-tools" / exe,
        here / "windows" / "platform-tools" / exe,
        here.parent / "platform-tools" / exe,
        here.parent.parent / "tools" / "platform-tools" / exe,
    ]
    for c in candidates:
        if c.is_file():
            return c
    found = shutil.which(exe) or shutil.which(name)
    if found:
        return Path(found)
    raise FlashError(
        f"Cannot find '{name}' in PATH or platform-tools/. "
        f"Install Android Platform-Tools or pass --{name} <path>."
    )


def run_cmd(argv: list[str], *, stream: bool = False) -> tuple[int, str]:
    if stream:
        proc = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        assert proc.stdout is not None
        lines: list[str] = []
        for line in proc.stdout:
            print(line, end="")
            lines.append(line)
        proc.wait()
        return proc.returncode, "".join(lines)
    r = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    return r.returncode, r.stdout


class FastbootSession:
    def __init__(self, fastboot: Path, serial: Optional[str] = None, dry_run: bool = False):
        self.fastboot = fastboot
        self.serial = serial
        self.dry_run = dry_run

    def list_devices(self) -> list[str]:
        rc, out = run_cmd([str(self.fastboot), "devices"])
        if rc != 0:
            raise FlashError(f"fastboot devices failed ({rc}): {out.strip()}")
        serials: list[str] = []
        for line in out.splitlines():
            m = re.match(r"^(\S+)\s+fastboot\b", line.strip())
            if m:
                serials.append(m.group(1))
        return serials

    def connect(self, *, adb: Optional[Path] = None, reboot_bootloader: bool = False) -> str:
        devs = self.list_devices()
        if not devs and reboot_bootloader:
            adb_path = find_tool("adb", adb)
            rc, out = run_cmd([str(adb_path), "devices"])
            if rc == 0:
                if re.search(r"\sunauthorized\b", out):
                    raise FlashError("ADB device unauthorized. Accept USB debugging prompt on phone first.")
                online = [
                    m.group(1)
                    for line in out.splitlines()
                    if (m := re.match(r"^(\S+)\s+device\s*$", line.strip()))
                ]
                if len(online) > 1:
                    raise FlashError(f"Multiple ADB devices connected ({online}); disconnect extras or pass --serial.")
                if len(online) == 1:
                    info(f"Rebooting Android device {online[0]} into fastboot...")
                    run_cmd([str(adb_path), "-s", online[0], "reboot", "bootloader"])
                    for _ in range(40):
                        time.sleep(2)
                        devs = self.list_devices()
                        if devs:
                            break
        if not devs:
            raise FlashError(
                "No fastboot device found. Power off the Meizu 21 and hold Volume-Down + Power "
                "to enter fastboot mode (or pass --reboot-bootloader from Android)."
            )
        if self.serial:
            if self.serial not in devs:
                raise FlashError(f"Requested serial '{self.serial}' not in fastboot devices: {devs}")
        else:
            if len(devs) > 1:
                raise FlashError(f"Multiple fastboot devices found ({devs}); connect only one or pass --serial.")
            self.serial = devs[0]
        return self.serial

    def _base_cmd(self, args: list[str]) -> list[str]:
        base = [str(self.fastboot)]
        if self.serial:
            base += ["-s", self.serial]
        return base + args

    def getvar(self, name: str, *, required: bool = True) -> Optional[str]:
        rc, out = run_cmd(self._base_cmd(["getvar", name]))
        m = re.search(re.escape(name) + r":\s*(\S+)", out)
        if rc != 0 or not m:
            if required:
                raise FlashError(f"Failed to read fastboot variable '{name}': {out.strip()}")
            return None
        return m.group(1)

    def exec_write(self, args: list[str]) -> None:
        cmd = self._base_cmd(args)
        printable = " ".join(cmd)
        if self.dry_run:
            print(f"{ctext('[DRY-RUN]', '35')} {printable}")
            return
        info(f"Running: {printable}")
        rc, _ = run_cmd(cmd, stream=True)
        if rc != 0:
            raise FlashError(
                f"fastboot failed with exit code {rc} on: {printable}\n"
                "Do NOT reboot until the issue is resolved and the partition is reflashed cleanly."
            )


def resolve_slot(requested: str, fb: Optional[FastbootSession]) -> str:
    if requested in ("a", "b"):
        return requested
    if requested == "current":
        if fb is None:
            return "b"  # dry-run offline default display
        cur = (fb.getvar("current-slot") or "").lstrip("_").lower()
        if cur not in ("a", "b"):
            raise FlashError(f"Unrecognized current-slot from device: {cur!r}")
        return cur
    raise FlashError(f"Invalid slot: {requested!r} (expected current, a, or b)")


def preflight_device(fb: FastbootSession, target_slot: str, *, check_userdata: bool = False, target_partition: str = "userdata") -> dict:
    product = fb.getvar("product")
    if product != EXPECTED_PRODUCT:
        raise FlashError(f"Unsupported device product '{product}' (expected '{EXPECTED_PRODUCT}' / SM8650 Meizu 21)")
    unlocked = (fb.getvar("unlocked") or "").lower()
    if unlocked != "yes":
        raise FlashError(f"Bootloader is not unlocked (unlocked={unlocked!r})")
    cur_slot = (fb.getvar("current-slot") or "").lstrip("_").lower()
    boot_part = f"boot_{target_slot}"
    boot_sz_hex = fb.getvar(f"partition-size:{boot_part}")
    assert boot_sz_hex is not None
    boot_sz = int(boot_sz_hex, 16)
    if boot_sz != BOOT_PARTITION_BYTES:
        raise FlashError(f"{boot_part} size is {boot_sz:#x}, expected {BOOT_PARTITION_BYTES:#x} (96 MiB)")

    part_sz = None
    if check_userdata:
        ps_hex = fb.getvar(f"partition-size:{target_partition}")
        assert ps_hex is not None
        part_sz = int(ps_hex, 16)
        if part_sz < MIN_USERDATA_BYTES:
            raise FlashError(
                f"Target partition '{target_partition}' is {part_sz / (1024**3):.1f} GiB (< 90 GiB required)"
            )
    return {
        "serial": fb.serial,
        "product": product,
        "unlocked": unlocked,
        "current_slot": cur_slot,
        "target_slot": target_slot,
        "boot_part": boot_part,
        "boot_size": boot_sz,
        "target_partition_size": part_sz,
    }


def confirm_prompt(prompt: str, required_token: str, auto_yes: bool) -> None:
    if auto_yes:
        warn(f"Confirmation bypassed via --yes (would have required '{required_token}').")
        return
    try:
        ans = input(f"{prompt} [{required_token}]: ").strip()
    except EOFError:
        ans = ""
    if ans != required_token:
        raise FlashError("Cancelled by user. Nothing was written to the device.")


def cmd_verify(args: argparse.Namespace) -> int:
    res = verify_boot_image(args.image, args.sha256, is_stock=args.stock, deep=args.deep)
    ok(f"Boot image valid: {res['path']}")
    print(f"  Size:       {res['size']:,} bytes ({res['size'] / (1024*1024):.2f} MiB)")
    print(f"  AVB footer: {'present (AVBf)' if res['has_avb_footer'] else 'absent'}")
    print(f"  SHA-256:    {res['sha256']}")
    if res["sha_verified"]:
        ok(f"SHA-256 matched ({res['sha_source']})")
    else:
        warn("No .sha256 sidecar or --sha256 provided; checksum computed only.")
    if res["xnup_records"] is not None:
        info(f"XNUP payload ({len(res['xnup_records'])} records):")
        for name, sz in res["xnup_records"]:
            print(f"    - {name:16s} {sz:>10,} bytes")
    elif args.deep and not args.stock:
        warn("No XNUP payload found inside gzipped kernel stream (may be a stock/non-XNUP boot image).")

    if args.system:
        sres = verify_sparse_image(args.system, "system", args.system_sha256)
        ok(f"System image: {sres['path']} ({sres['size']:,} bytes, sparse={sres['is_sparse']}, sha={sres['sha256'][:16]}...)")
    if args.data:
        dres = verify_sparse_image(args.data, "data", args.data_sha256)
        ok(f"Data image:   {dres['path']} ({dres['size']:,} bytes, sparse={dres['is_sparse']}, sha={dres['sha256'][:16]}...)")
    return 0


def cmd_info(args: argparse.Namespace) -> int:
    fb_path = find_tool("fastboot", args.fastboot)
    fb = FastbootSession(fb_path, args.serial, dry_run=True)
    serial = fb.connect(adb=args.adb, reboot_bootloader=args.reboot_bootloader)
    ok(f"Connected fastboot device: {serial}")
    for var in (
        "product",
        "unlocked",
        "current-slot",
        "slot-unbootable:a",
        "slot-unbootable:b",
        "partition-size:boot_a",
        "partition-size:boot_b",
        "partition-size:userdata",
        "partition-size:unixnu",
    ):
        val = fb.getvar(var, required=False)
        if val is None:
            print(f"  {var:24s}: (not present)")
        elif var.startswith("partition-size:") and re.fullmatch(r"0x[0-9a-fA-F]+|[0-9a-fA-F]+", val):
            sz = int(val, 16)
            print(f"  {var:24s}: {val} ({sz / (1024**3):.2f} GiB / {sz / (1024**2):.1f} MiB)")
        else:
            print(f"  {var:24s}: {val}")
    return 0


def cmd_boot(args: argparse.Namespace) -> int:
    res = verify_boot_image(args.image, args.sha256, is_stock=False, deep=args.deep)
    ok(f"Verified 96 MiB AVB-sealed boot image: {args.image.name} (SHA-256: {res['sha256'][:16]}...)")
    if res["sha_verified"]:
        ok(f"Checksum verified against {res['sha_source']}")
    else:
        warn("No .sha256 sidecar or --sha256 supplied (format/size/AVB checks passed).")

    fb: Optional[FastbootSession] = None
    if not args.dry_run or args.probe_device:
        fb_path = find_tool("fastboot", args.fastboot)
        fb = FastbootSession(fb_path, args.serial, dry_run=args.dry_run)
        fb.connect(adb=args.adb, reboot_bootloader=args.reboot_bootloader)
        target_slot = resolve_slot(args.slot, fb)
        dev = preflight_device(fb, target_slot)
        ok(f"Device ready: serial={dev['serial']} product={dev['product']} unlocked={dev['unlocked']} current-slot={dev['current_slot']}")
    else:
        target_slot = resolve_slot(args.slot, None)
        fb = FastbootSession(Path("fastboot"), args.serial or "<serial>", dry_run=True)

    boot_part = f"boot_{target_slot}"
    print("\n--- Flash Plan (boot-only update; userdata/unixnu NOT modified) ---")
    print(f"  Target partition: {boot_part}")
    print(f"  Image:            {args.image}")
    print(f"  SHA-256:          {res['sha256']}")
    print(f"  Set active slot:  {args.set_active}")
    print(f"  Reboot after:     {not args.no_reboot}")
    if target_slot == "a":
        warn("Slot 'a' is normally stock Android / Flyme; only slot 'b' has been verified for iOS 16.5.")

    if not args.dry_run:
        confirm_prompt(f"Flash {boot_part} with {args.image.name}? Type uppercase YES to proceed", "YES", args.yes)

    fb.exec_write(["flash", boot_part, str(args.image)])
    if args.set_active:
        fb.exec_write(["set_active", target_slot])
        if not args.dry_run:
            unbootable = fb.getvar(f"slot-unbootable:{target_slot}", required=False)
            if unbootable and unbootable.lower() != "no":
                raise FlashError(f"Slot {target_slot} is still marked unbootable ({unbootable}); NOT rebooting.")
    if not args.no_reboot:
        fb.exec_write(["reboot"])

    if args.dry_run:
        ok("Dry-run complete. No writes were performed.")
    else:
        ok(f"Successfully flashed {boot_part}.")
    return 0


def cmd_full(args: argparse.Namespace) -> int:
    bres = verify_boot_image(args.boot, args.boot_sha256, is_stock=False, deep=False)
    sres = verify_sparse_image(args.system, "system", args.system_sha256)
    dres = verify_sparse_image(args.data, "data", args.data_sha256)
    ok(f"Boot verified:   {args.boot.name} ({bres['sha256'][:16]}...)")
    ok(f"System verified: {args.system.name} ({sres['size'] / (1024**3):.2f} GiB, sparse={sres['is_sparse']})")
    ok(f"Data verified:   {args.data.name} ({dres['size'] / (1024**2):.1f} MiB, sparse={dres['is_sparse']})")

    fb: Optional[FastbootSession] = None
    if not args.dry_run or args.probe_device:
        fb_path = find_tool("fastboot", args.fastboot)
        fb = FastbootSession(fb_path, args.serial, dry_run=args.dry_run)
        fb.connect(adb=args.adb, reboot_bootloader=args.reboot_bootloader)
        target_slot = resolve_slot(args.slot, fb)
        dev = preflight_device(fb, target_slot, check_userdata=True, target_partition=args.target_partition)
        ok(f"Device ready: serial={dev['serial']} product={dev['product']} slot={dev['current_slot']} {args.target_partition}={dev['target_partition_size'] / (1024**3):.1f} GiB")
    else:
        target_slot = resolve_slot(args.slot, None)
        fb = FastbootSession(Path("fastboot"), args.serial or "<serial>", dry_run=True)

    boot_part = f"boot_{target_slot}"
    print(ctext("\n==================== DESTRUCTIVE FULL FLASH ====================", "31"))
    print(f"  THIS WILL ERASE '{args.target_partition}' AND ALL DATA INSIDE IT!")
    print(f"  Back up your stock boot.img BEFORE flashing (fastboot cannot fetch it).")
    print(f"  Target data partition: {args.target_partition}")
    print(f"  Target boot partition: {boot_part}")
    print(ctext("================================================================\n", "31"))

    if not args.dry_run:
        confirm_prompt(f"Erase '{args.target_partition}' and flash full iOS 16.5? Type ERASE-AND-FLASH", "ERASE-AND-FLASH", args.yes)

    fb.exec_write(["erase", args.target_partition])
    fb.exec_write(["flash", args.target_partition, str(args.system)])
    fb.exec_write(["flash", args.target_partition, str(args.data)])
    fb.exec_write(["flash", boot_part, str(args.boot)])
    fb.exec_write(["set_active", target_slot])
    if not args.dry_run:
        unbootable = fb.getvar(f"slot-unbootable:{target_slot}", required=False)
        if unbootable and unbootable.lower() != "no":
            raise FlashError(f"Slot {target_slot} marked unbootable ({unbootable}); NOT rebooting.")
    if not args.no_reboot:
        fb.exec_write(["reboot"])

    if args.dry_run:
        ok("Dry-run complete. No writes were performed.")
    else:
        ok("Full flash completed successfully.")
    return 0


def cmd_rollback(args: argparse.Namespace) -> int:
    res = verify_boot_image(args.image, args.sha256, is_stock=args.stock, deep=args.stock)
    mode = "STOCK Android/Flyme boot" if args.stock else "verified iOS fallback boot"
    ok(f"Rollback image valid ({mode}): {args.image.name} (SHA-256: {res['sha256'][:16]}...)")

    fb: Optional[FastbootSession] = None
    if not args.dry_run or args.probe_device:
        fb_path = find_tool("fastboot", args.fastboot)
        fb = FastbootSession(fb_path, args.serial, dry_run=args.dry_run)
        fb.connect(adb=args.adb, reboot_bootloader=args.reboot_bootloader)
        target_slot = resolve_slot(args.slot, fb)
        dev = preflight_device(fb, target_slot)
        ok(f"Device ready: serial={dev['serial']} current-slot={dev['current_slot']}")
    else:
        target_slot = resolve_slot(args.slot, None)
        fb = FastbootSession(Path("fastboot"), args.serial or "<serial>", dry_run=True)

    boot_part = f"boot_{target_slot}"
    print(f"\n--- Rollback Plan ({mode}) ---")
    print(f"  Target partition: {boot_part}")
    print(f"  Image:            {args.image}")
    print(f"  SHA-256:          {res['sha256']}")
    print(f"  Erase userdata:   {args.erase_userdata}")

    if not args.dry_run:
        confirm_prompt(f"Restore {boot_part} from {args.image.name}? Type uppercase YES", "YES", args.yes)

    fb.exec_write(["flash", boot_part, str(args.image)])
    fb.exec_write(["set_active", target_slot])
    if args.erase_userdata:
        if not args.dry_run:
            confirm_prompt("ALSO erase userdata (deletes all data)? Type uppercase ERASE", "ERASE", args.yes)
        fb.exec_write(["erase", "userdata"])
    if not args.no_reboot:
        fb.exec_write(["reboot"])

    if args.dry_run:
        ok("Dry-run complete. No writes were performed.")
    else:
        ok(f"Rollback written to {boot_part}.")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="flash-meizu21.py",
        description="Meizu 21 (SM8650) iOS 16.5 CLI flashing, verification, and rollback utility.",
    )
    sub = p.add_subparsers(dest="command", required=True)

    def add_device_args(sp: argparse.ArgumentParser) -> None:
        sp.add_argument("--fastboot", type=Path, help="Explicit path to fastboot binary")
        sp.add_argument("--adb", type=Path, help="Explicit path to adb binary")
        sp.add_argument("--serial", help="Target fastboot device serial (required if >1 device connected)")
        sp.add_argument("--reboot-bootloader", action="store_true", help="Use adb to reboot into fastboot if needed")

    # verify
    sp_v = sub.add_parser("verify", help="Verify boot/system/data image headers, AVB footer, and SHA-256 offline")
    sp_v.add_argument("image", type=Path, help="Path to boot.img")
    sp_v.add_argument("--sha256", help="Expected 64-hex SHA-256 checksum (otherwise auto-reads adjacent .sha256)")
    sp_v.add_argument("--stock", action="store_true", help="Verify as stock Android/Flyme boot.img (rejects XNUP)")
    sp_v.add_argument("--deep", action="store_true", help="Decompress payload and list XNUP records")
    sp_v.add_argument("--system", type=Path, help="Optional system.img to verify")
    sp_v.add_argument("--system-sha256", help="Expected SHA-256 for system.img")
    sp_v.add_argument("--data", type=Path, help="Optional data.img to verify")
    sp_v.add_argument("--data-sha256", help="Expected SHA-256 for data.img")
    sp_v.set_defaults(func=cmd_verify)

    # info
    sp_i = sub.add_parser("info", help="Read-only fastboot device and partition probe")
    add_device_args(sp_i)
    sp_i.set_defaults(func=cmd_info)

    # boot
    sp_b = sub.add_parser("boot", help="Flash/update 96 MiB boot_<slot> only (preserves userdata / unixnu)")
    sp_b.add_argument("image", type=Path, help="Path to 96 MiB AVB-sealed iOS boot.img")
    sp_b.add_argument("--slot", choices=("current", "a", "b"), default="current", help="Target slot (default: current)")
    sp_b.add_argument("--sha256", help="Expected SHA-256 checksum (auto-reads .sha256 sidecar if omitted)")
    sp_b.add_argument("--deep", action="store_true", help="Also inspect XNUP records inside boot image")
    sp_b.add_argument("--set-active", action="store_true", help="Run fastboot set_active <slot> to reset retry counter")
    sp_b.add_argument("--no-reboot", action="store_true", help="Do not reboot after flashing")
    sp_b.add_argument("--dry-run", action="store_true", help="Verify image and print commands without writing")
    sp_b.add_argument("--probe-device", action="store_true", help="With --dry-run, still run read-only fastboot checks")
    sp_b.add_argument("--yes", action="store_true", help="Skip interactive confirmation prompt")
    add_device_args(sp_b)
    sp_b.set_defaults(func=cmd_boot)

    # full
    sp_f = sub.add_parser("full", help="First-time full flash (erases userdata/unixnu, writes system + data + boot)")
    sp_f.add_argument("--boot", type=Path, required=True, help="Path to 96 MiB AVB-sealed boot.img")
    sp_f.add_argument("--system", type=Path, required=True, help="Path to system.img (sparse)")
    sp_f.add_argument("--data", type=Path, required=True, help="Path to data.img (sparse)")
    sp_f.add_argument("--boot-sha256", help="Expected SHA-256 for boot.img")
    sp_f.add_argument("--system-sha256", help="Expected SHA-256 for system.img")
    sp_f.add_argument("--data-sha256", help="Expected SHA-256 for data.img")
    sp_f.add_argument("--slot", choices=("current", "a", "b"), default="current", help="Target boot slot (default: current)")
    sp_f.add_argument("--target-partition", choices=("userdata", "unixnu"), default="userdata",
                      help="Partition to receive system.img + data.img (default: userdata; use unixnu for dual-boot)")
    sp_f.add_argument("--no-reboot", action="store_true", help="Do not reboot after flashing")
    sp_f.add_argument("--dry-run", action="store_true", help="Verify images and print commands without writing")
    sp_f.add_argument("--probe-device", action="store_true", help="With --dry-run, still run read-only fastboot checks")
    sp_f.add_argument("--yes", action="store_true", help="Skip interactive confirmation prompt")
    add_device_args(sp_f)
    sp_f.set_defaults(func=cmd_full)

    # rollback
    sp_r = sub.add_parser("rollback", help="Roll back boot_<slot> to a verified fallback iOS boot or stock Flyme boot")
    sp_r.add_argument("image", type=Path, help="Path to rollback boot.img")
    sp_r.add_argument("--stock", action="store_true", help="Image is stock Flyme boot.img (rejects iOS XNUP images)")
    sp_r.add_argument("--erase-userdata", action="store_true", help="Also erase userdata after restoring stock boot")
    sp_r.add_argument("--slot", choices=("current", "a", "b"), default="current", help="Target boot slot (default: current)")
    sp_r.add_argument("--sha256", help="Expected SHA-256 checksum (auto-reads .sha256 sidecar if omitted)")
    sp_r.add_argument("--no-reboot", action="store_true", help="Do not reboot after rollback")
    sp_r.add_argument("--dry-run", action="store_true", help="Verify image and print commands without writing")
    sp_r.add_argument("--probe-device", action="store_true", help="With --dry-run, still run read-only fastboot checks")
    sp_r.add_argument("--yes", action="store_true", help="Skip interactive confirmation prompt")
    add_device_args(sp_r)
    sp_r.set_defaults(func=cmd_rollback)

    return p


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except FlashError as exc:
        err(str(exc))
        return 1
    except KeyboardInterrupt:
        err("Interrupted.")
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
