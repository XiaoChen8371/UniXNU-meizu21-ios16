#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Meizu 21 (SM8650) iOS 16.5 Interactive Guided Dual-Boot Flashing Wizard.

A step-by-step terminal wizard that guides the user through:
  1. Pre-flash risk warnings & stock boot.img backup checklist
  2. Entering Fastboot mode (hardware keys or ADB auto-reboot) & device check
  3. Custom Android (userdata) vs iOS (unixnu) storage allocation in GiB
  4. Partition splitting (UEFI MeizuGptSplitter / offline GPT plan / single-OS)
  5. Image selection, 96 MiB + AVB + SHA-256 verification, and safe flashing
  6. Building & pushing the Android Dual-Boot Return Magisk/KSU/SukiSU module

Usage:
    python3 tools/meizu21-wizard.py              # Normal interactive mode
    python3 tools/meizu21-wizard.py --dry-run    # Real checks, no fastboot writes
    python3 tools/meizu21-wizard.py --demo       # Offline walkthrough demo (no phone needed)
"""
from __future__ import annotations

import argparse
import gzip
import hashlib
import importlib.util
import os
import struct
import subprocess
import sys
import time
import unicodedata
import zipfile
import zlib
from pathlib import Path
from typing import Optional

TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
MODULE_SRC_DIR = REPO_ROOT / "board" / "android" / "meizu21-dualboot-return"
PLAN_GPT_SCRIPT = REPO_ROOT / "board" / "tools" / "plan-dualboot-gpt.py"

# Load shared verification & fastboot primitives from tools/flash-meizu21.py
_spec = importlib.util.spec_from_file_location("flash_meizu21", TOOLS_DIR / "flash-meizu21.py")
assert _spec and _spec.loader
flash = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(flash)

MIN_IOS_GIB = 90          # ~8 GiB system + 64 GiB HFSX data + headroom
HARD_MIN_IOS_GIB = 80     # Lower bound enforced by meizu_gpt_split.h
MAX_IOS_GIB = 350         # Upper bound enforced by meizu_gpt_split.h
MIN_ANDROID_GIB = 64      # Minimum Android userdata enforced by meizu_gpt_split.h
MIN_TOTAL_DUAL_GIB = 180  # Minimum total userdata for dual-boot split


def enable_windows_ansi() -> None:
    if os.name == "nt":
        try:
            import ctypes
            kernel32 = ctypes.windll.kernel32
            h = kernel32.GetStdHandle(-11)
            mode = ctypes.c_uint32()
            if kernel32.GetConsoleMode(h, ctypes.byref(mode)):
                kernel32.SetConsoleMode(h, mode.value | 0x0004)
        except Exception:
            pass


def c(text: str, code: str) -> str:
    if not sys.stdout.isatty() and os.environ.get("MEIZU_FORCE_COLOR") != "1":
        return text
    if os.environ.get("NO_COLOR") is not None:
        return text
    return f"\033[{code}m{text}\033[0m"


def _display_width(s: str) -> int:
    return sum(2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1 for ch in s)


def banner(title: str, subtitle: str = "") -> None:
    lines = [f"  {title}"]
    if subtitle:
        lines.append(f"  {subtitle}")
    w = max(72, max(_display_width(ln) for ln in lines) + 2)
    print()
    print(c("╔" + "═" * w + "╗", "36"))
    for ln in lines:
        pad = " " * max(0, w - _display_width(ln))
        print(c("║", "36") + ln + pad + c("║", "36"))
    print(c("╚" + "═" * w + "╝", "36"))


def section(step_label: str, title: str) -> None:
    print()
    print(c(f"━━━ [{step_label}] {title} " + "━" * max(4, 52 - len(step_label) - len(title) * 2), "1;36"))


def box_warn(lines: list[str], color: str = "33") -> None:
    print(c("┌──────────────────────────────────────────────────────────────────────┐", color))
    for ln in lines:
        print(c("│ ", color) + ln)
    print(c("└──────────────────────────────────────────────────────────────────────┘", color))


def ask(prompt: str, default: str = "") -> str:
    suffix = f" [默认: {default}]" if default else ""
    try:
        val = input(f"\n{c('>', '1;32')} {prompt}{suffix}: ").strip()
    except EOFError:
        return default
    return val if val else default


def pause(msg: str = "按回车键继续...") -> None:
    try:
        input(f"\n{c(msg, '90')}")
    except EOFError:
        pass


def compute_partition_plan(total_gib: int, ios_gib: int) -> dict:
    """Validate and compute Android userdata vs iOS unixnu split in GiB."""
    if total_gib < MIN_TOTAL_DUAL_GIB:
        raise ValueError(
            f"当前 userdata 总容量仅 {total_gib} GiB，低于双系统最低要求 ({MIN_TOTAL_DUAL_GIB} GiB)。"
        )
    max_allowed = min(MAX_IOS_GIB, total_gib - MIN_ANDROID_GIB)
    if ios_gib < HARD_MIN_IOS_GIB or ios_gib > max_allowed:
        raise ValueError(
            f"苹果 iOS 容量必须在 {HARD_MIN_IOS_GIB}..{max_allowed} GiB 之间（推荐 >= {MIN_IOS_GIB} GiB，且安卓至少保留 {MIN_ANDROID_GIB} GiB）。"
        )
    android_gib = total_gib - ios_gib
    if android_gib < MIN_ANDROID_GIB:
        raise ValueError(f"剩余安卓空间不足 {MIN_ANDROID_GIB} GiB。")
    return {
        "total_gib": total_gib,
        "android_gib": android_gib,
        "ios_gib": ios_gib,
        "android_pct": round(android_gib * 100.0 / total_gib, 1),
        "ios_pct": round(ios_gib * 100.0 / total_gib, 1),
        "align_mib": 1,
        "ios_data_gib": 64,
        "ios_system_reserve_gib": 8,
    }


def render_storage_bar(plan: dict, width: int = 44) -> str:
    and_cells = max(1, round(width * plan["android_gib"] / plan["total_gib"]))
    ios_cells = max(1, width - and_cells)
    bar = c("█" * and_cells, "32") + c("▓" * ios_cells, "36")
    return (
        f"  总可用空间: {plan['total_gib']} GiB\n"
        f"  [{bar}]\n"
        f"    {c('█', '32')} 安卓 Flyme (userdata) : {plan['android_gib']:>3d} GiB ({plan['android_pct']:>4.1f}%)\n"
        f"    {c('▓', '36')} 苹果 iOS   (unixnu)   : {plan['ios_gib']:>3d} GiB ({plan['ios_pct']:>4.1f}%)  "
        f"[含 8 GiB 系统 + 64 GiB 数据卷, 1 MiB 对齐]"
    )


def build_android_switch_module_zip(out_zip: Path, module_dir: Path = MODULE_SRC_DIR) -> tuple[Path, str]:
    """Package board/android/meizu21-dualboot-return/ into a Magisk/KernelSU/SukiSU flashable zip with LF newlines."""
    if not module_dir.is_dir():
        raise flash.FlashError(f"找不到安卓切换模块源码目录: {module_dir}")
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    files = sorted(p for p in module_dir.rglob("*") if p.is_file())
    if not files:
        raise flash.FlashError(f"模块源码目录为空: {module_dir}")
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for p in files:
            arcname = p.relative_to(module_dir).as_posix()
            raw = p.read_bytes().replace(b"\r\n", b"\n")
            zi = zipfile.ZipInfo(arcname, date_time=(2026, 12, 27, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = (0o755 if arcname.endswith(".sh") or arcname.endswith("update-binary") else 0o644) << 16
            zf.writestr(zi, raw)
    sha = hashlib.sha256(out_zip.read_bytes()).hexdigest().lower()
    return out_zip, sha


def patch_splitter_ios_gib(raw_efi_or_payload: bytes, ios_gib: int) -> tuple[bytes, bool]:
    """Patch MZSPCFG1 config block in MeizuGptSplitter binary if present."""
    if not (HARD_MIN_IOS_GIB <= ios_gib <= MAX_IOS_GIB):
        raise ValueError(f"ios_gib out of range: {ios_gib}")
    idx = raw_efi_or_payload.find(b"MZSPCFG1")
    if idx < 0 or idx + 16 > len(raw_efi_or_payload):
        return raw_efi_or_payload, False
    buf = bytearray(raw_efi_or_payload)
    struct.pack_into("<II", buf, idx + 8, ios_gib, 0)
    return bytes(buf), True


def patch_splitter_boot_image(src_boot: Path, dst_boot: Path, ios_gib: int) -> tuple[Path, str]:
    """Patch MZSPCFG1 inside a 96 MiB AVB-sealed GptSplitter boot image without external tools."""
    data = src_boot.read_bytes()
    if len(data) != flash.BOOT_PARTITION_BYTES or data[:8] != b"ANDROID!":
        raise flash.FlashError(f"Invalid 96 MiB GptSplitter boot image: {src_boot}")
    footer = data[-64:]
    magic, major, _, _, vb_off, vb_sz = struct.unpack_from(">4sIIQQQ", footer, 0)
    if magic != b"AVBf" or major != 1 or vb_off + vb_sz > len(data) - 64:
        raise flash.FlashError(f"Missing or corrupt AVB footer in {src_boot}")
    vbmeta = data[vb_off : vb_off + vb_sz]

    ksz = struct.unpack_from("<I", data, 8)[0]
    if ksz == 0 or 0x1000 + ksz > vb_off:
        raise flash.FlashError(f"Invalid kernel/payload size {ksz:#x} in {src_boot}")
    dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
    raw = dec.decompress(data[0x1000 : 0x1000 + ksz]) + dec.flush()
    dtb = dec.unused_data

    patched_raw, found = patch_splitter_ios_gib(raw, ios_gib)
    if not found:
        raise flash.FlashError(
            f"{src_boot.name} does not contain an MZSPCFG1 config block (old fixed-100G splitter)."
        )

    gz_dtb = gzip.compress(patched_raw, compresslevel=6, mtime=0) + dtb
    hdr = bytearray(data[:4096])
    struct.pack_into("<I", hdr, 8, len(gz_dtb))
    prefix = bytes(hdr) + gz_dtb + b"\x00" * ((-len(gz_dtb)) % 4096)
    if len(prefix) > vb_off:
        raise flash.FlashError(f"Patched splitter payload ({len(prefix):#x}) overlaps vbmeta ({vb_off:#x})")

    out = bytearray(flash.BOOT_PARTITION_BYTES)
    out[: len(prefix)] = prefix
    out[vb_off : vb_off + vb_sz] = vbmeta
    out[-64:] = footer

    dst_boot.parent.mkdir(parents=True, exist_ok=True)
    dst_boot.write_bytes(bytes(out))
    sha = hashlib.sha256(out).hexdigest().lower()
    dst_boot.with_suffix(".sha256").write_text(f"{sha.upper()}  {dst_boot.name}\n", encoding="utf-8")
    return dst_boot, sha


def detect_bundled_pack() -> dict[str, Optional[Path]]:
    """Auto-detect ready-to-flash assets in unzipped FlashPack or repo directory."""
    roots = [REPO_ROOT, Path.cwd()]
    def first_existing(rels: list[str]) -> Optional[Path]:
        for base in roots:
            for r in rels:
                p = base / r
                if p.is_file():
                    return p
        return None
    return {
        "boot": first_existing(["images/boot.img", "boot.img"]),
        "system": first_existing(["images/system.img", "system.img"]),
        "data": first_existing(["images/data.img", "data.img"]),
        "splitter": first_existing(["images/gpt-splitter-boot.img", "gpt-splitter-boot.img"]),
        "module_zip": first_existing([
            "android-module/meizu21-dualboot-return-magisk-v2.zip",
            "meizu21-dualboot-return-magisk-v2.zip",
        ]),
        "stock": first_existing(["stock/boot.img"]),
    }


def scan_local_images(search_dirs: list[Path]) -> dict[str, list[Path]]:
    found: dict[str, list[Path]] = {"boot": [], "system": [], "data": [], "splitter": [], "stock": []}
    seen: set[Path] = set()
    for d in search_dirs:
        if not d or not d.is_dir():
            continue
        for p in sorted(d.glob("*.img")):
            rp = p.resolve()
            if rp in seen:
                continue
            seen.add(rp)
            low = p.name.lower()
            if "gptsplitter" in low or "splitter" in low:
                found["splitter"].append(p)
            elif "stock" in low:
                found["stock"].append(p)
            elif "system" in low:
                found["system"].append(p)
            elif "data" in low:
                found["data"].append(p)
            elif "boot" in low:
                found["boot"].append(p)
    return found


def pick_image_path(label: str, candidates: list[Path], required: bool = True) -> Optional[Path]:
    if candidates:
        print(f"\n  检测到以下候选 {label}:")
        show = candidates[-8:]
        for idx, p in enumerate(show, 1):
            sz_mb = p.stat().st_size / (1024 * 1024)
            print(f"    [{idx}] {p.name} ({sz_mb:.1f} MiB)  ({p.parent})")
        print("    [M] 手动输入 / 拖入其他路径")
        if not required:
            print("    [S] 跳过此项")
        choice = ask(f"选择 {label} 编号或直接粘贴文件路径", "1" if len(show) == 1 else "")
        if not choice and not required:
            return None
        if choice.lower() == "s" and not required:
            return None
        if choice.isdigit() and 1 <= int(choice) <= len(show):
            return show[int(choice) - 1]
        if choice.lower() != "m" and choice:
            return Path(choice.strip().strip('"').strip("'"))
    path_str = ask(f"请输入或拖入 {label} 完整路径" + ("（直接回车跳过）" if not required else ""))
    if not path_str:
        return None
    return Path(path_str.strip().strip('"').strip("'"))


def step_risk_warning(demo: bool) -> bool:
    section("步骤 1/6", "刷前须知与风险警告")
    box_warn([
        c("⚠ 即将开始安装魅族 21 iOS 16.5 双系统，请先确认以下风险：", "1;31"),
        "1. 机型限制：仅在 魅族 21 (SM8650 / pineapple)、12 GB 内存、",
        "   Flyme 12.6.0.0A、已解锁 Bootloader、b 槽 上实测通过。",
        "2. 数据清空风险：首次双系统分盘（缩短 userdata 新建 unixnu）或全量刷入",
        "   会导致手机原有数据清空！请提前备份照片、聊天记录及重要资料。",
        "3. 必须自行备份原厂 boot.img：Fastboot 无法从手机回读 boot 分区，",
        "   请提前从与当前系统同版本的 Flyme 固件包中提取原厂 boot.img 留底！",
        "4. 开发版系统限制：无通话/基带/相机/指纹/App Store，扬声器音质偏弱，",
        "   仅适合折腾与学习研究，不可作为主力日常系统。",
        "5. 本仓库不含任何苹果 IPSW、SDK 或厂商固件；请使用合法取得的本地镜像。",
    ], "33")
    if demo:
        print(c("  [演示模式] 实际刷机时此处确认输入 Y 即正式开始安装。", "35"))
    ans = ask("确定要开始安装吗？输入 Y 开始安装（其他键取消）", "Y" if demo else "")
    if ans.lower() != "y":
        print(c("\n已取消，未对设备进行任何修改。", "33"))
        return False
    return True


def step_enter_fastboot(dry_run: bool, demo: bool) -> dict:
    section("步骤 2/6", "引导手机进入 Fastboot 模式与设备体检")
    print("  请按以下任一方式让魅族 21 进入 Fastboot 模式：")
    print(f"    {c('方式 A（推荐，按键进入）', '1;36')}：")
    print("      1) 将手机彻底关机；")
    print("      2) 同时按住【音量下键 + 电源键】不放，直到屏幕出现 FASTBOOT 界面；")
    print("      3) 用原装/可靠数据线连接电脑。")
    print(f"    {c('方式 B（安卓自动重启）', '1;36')}：")
    print("      如果手机当前在安卓系统且已开启「开发者选项 -> USB 调试」，")
    print("      插线并在手机上点「允许 USB 调试」后，下面输入 A 可自动重启进 Fastboot。")

    if demo:
        print(c("\n  [演示模式] 模拟已检测到 1 台魅族 21 (pineapple) Fastboot 设备：", "35"))
        dev = {
            "serial": "DEMO-MEIZU21",
            "product": "pineapple",
            "unlocked": "yes",
            "current_slot": "b",
            "boot_b_bytes": flash.BOOT_PARTITION_BYTES,
            "userdata_gib": 455,
            "has_unixnu": False,
            "unixnu_gib": 0,
            "fb": flash.FastbootSession(Path("fastboot"), "DEMO-MEIZU21", dry_run=True),
        }
        print(f"    设备序列号 : {dev['serial']}")
        print(f"    平台代号   : {dev['product']} (骁龙 8 Gen 3 / 魅族 21)  {c('✓', '32')}")
        print(f"    BL 解锁    : {dev['unlocked']}  {c('✓', '32')}")
        print(f"    当前活动槽 : {dev['current_slot']}")
        print(f"    boot_b 大小: 96.0 MiB  {c('✓', '32')}")
        print(f"    userdata   : {dev['userdata_gib']} GiB（尚未拆分 unixnu 分区）")
        return dev

    while True:
        act = ask("准备好后按回车检测 Fastboot（输入 A 用 ADB 自动重启进 Fastboot，输入 Q 返回）", "")
        if act.lower() == "q":
            raise flash.FlashError("用户主动退出。")
        use_adb = act.lower() == "a"
        try:
            fb_exe = flash.find_tool("fastboot")
            fb = flash.FastbootSession(fb_exe, dry_run=dry_run)
            serial = fb.connect(reboot_bootloader=use_adb)
            product = fb.getvar("product")
            unlocked = (fb.getvar("unlocked") or "").lower()
            cur_slot = (fb.getvar("current-slot") or "").lstrip("_").lower()
            boot_b_hex = fb.getvar("partition-size:boot_b")
            ud_hex = fb.getvar("partition-size:userdata")
            ux_hex = fb.getvar("partition-size:unixnu", required=False)

            assert boot_b_hex is not None and ud_hex is not None
            boot_b_bytes = int(boot_b_hex, 16)
            ud_gib = int(int(ud_hex, 16) // (1024**3))
            has_ux = ux_hex is not None
            ux_gib = int(int(ux_hex, 16) // (1024**3)) if ux_hex else 0

            print(c(f"\n  [ OK ] 检测到设备: {serial}", "32"))
            print(f"    平台代号   : {product}  {'✓' if product == flash.EXPECTED_PRODUCT else '✗ 不符'}")
            print(f"    BL 解锁    : {unlocked}  {'✓' if unlocked == 'yes' else '✗ 未解锁'}")
            print(f"    当前活动槽 : {cur_slot}")
            print(f"    boot_b 大小: {boot_b_bytes / (1024*1024):.1f} MiB")
            print(f"    userdata   : {ud_gib} GiB")
            print(f"    unixnu     : {f'{ux_gib} GiB (已存在双系统分区)' if has_ux else '未创建（需分盘或单系统安装）'}")

            if product != flash.EXPECTED_PRODUCT:
                raise flash.FlashError(f"机型平台不符（检测到 {product}，需要 {flash.EXPECTED_PRODUCT}）。")
            if unlocked != "yes":
                raise flash.FlashError("Bootloader 未解锁，无法继续刷机。")
            if boot_b_bytes != flash.BOOT_PARTITION_BYTES:
                raise flash.FlashError("boot_b 分区大小不是 96 MiB，不是受支持的分区布局。")

            return {
                "serial": serial,
                "product": product,
                "unlocked": unlocked,
                "current_slot": cur_slot,
                "boot_b_bytes": boot_b_bytes,
                "userdata_gib": ud_gib,
                "has_unixnu": has_ux,
                "unixnu_gib": ux_gib,
                "fb": fb,
            }
        except flash.FlashError as e:
            print(c(f"\n  [FAIL] {e}", "31"))
            retry = ask("请检查数据线/驱动/模式后按回车重试，或输入 Q 退出", "")
            if retry.lower() == "q":
                raise


def step_partition_allocator(dev: dict, demo: bool) -> dict:
    section("步骤 3/6", "设置苹果 (iOS) 与安卓 (Flyme) 各自空间大小")
    if dev["has_unixnu"]:
        print(c(f"  [INFO] 检测到手机已经存在双系统分区：安卓 userdata = {dev['userdata_gib']} GiB，苹果 unixnu = {dev['unixnu_gib']} GiB。", "32"))
        keep = ask("直接使用现有双系统分区？(Y=直接使用 / N=查看自定义容量规划)", "Y")
        if keep.lower() != "n":
            return {
                "mode": "dualboot_existing",
                "target_partition": "unixnu",
                "plan": {
                    "total_gib": dev["userdata_gib"] + dev["unixnu_gib"],
                    "android_gib": dev["userdata_gib"],
                    "ios_gib": dev["unixnu_gib"],
                },
            }

    total_gib = dev["userdata_gib"]
    if demo:
        print("  [演示模式] 可选择模拟的手机存储版本来体验空间分配：")
        print("    [1] 256 GB 版 (userdata 约 215 GiB)")
        print("    [2] 512 GB 版 (userdata 约 455 GiB，推荐)")
        print("    [3] 1 TB 版   (userdata 约 910 GiB)")
        cap_ch = ask("选择模拟机型容量", "2")
        total_gib = {"1": 215, "2": 455, "3": 910}.get(cap_ch, 455)

    print("\n  安装方式选择：")
    print(f"    [1] {c('双系统共存（推荐）', '1;32')} — 从 userdata 划分一块独立 unixnu 分区给 iOS，保留安卓 Flyme")
    print(f"    [2] {c('单系统独占模式', '33')}     — 不拆分区，整块 userdata 全给 iOS（会清空安卓全部数据）")
    inst_mode = ask("请选择安装方式", "1")
    if inst_mode == "2":
        return {"mode": "single_userdata", "target_partition": "userdata", "plan": None}

    max_ios = min(MAX_IOS_GIB, total_gib - MIN_ANDROID_GIB)
    if total_gib < MIN_TOTAL_DUAL_GIB:
        print(c(f"  [WARN] 当前 userdata ({total_gib} GiB) 小于双系统最低要求 ({MIN_TOTAL_DUAL_GIB} GiB)，请改用单系统模式。", "33"))
        return {"mode": "single_userdata", "target_partition": "userdata", "plan": None}

    print(f"\n  容量规则说明（当前总可用 userdata: {total_gib} GiB）：")
    print(f"    • 苹果 iOS (unixnu) 范围：{HARD_MIN_IOS_GIB} ~ {max_ios} GiB（推荐 >= {MIN_IOS_GIB} GiB，含 8G 系统 + 64G 数据卷）")
    print(f"    • 安卓 Flyme (userdata) 至少保留：{MIN_ANDROID_GIB} GiB")
    print("    • 快捷推荐档位： [A] 100 GiB (默认)   [B] 128 GiB   [C] 160 GiB   或直接输入数字（单位 GiB）")

    plan: Optional[dict] = None
    while True:
        raw_val = ask(f"请输入分给苹果 iOS 的容量（GiB，或 A/B/C）", "100")
        presets = {"a": 100, "b": 128, "c": 160}
        try:
            ios_gib = presets[raw_val.lower()] if raw_val.lower() in presets else int(raw_val)
            plan = compute_partition_plan(total_gib, ios_gib)
        except (ValueError, KeyError) as e:
            print(c(f"  [无效输入] {e}", "31"))
            continue

        print()
        print(render_storage_bar(plan))
        ok_plan = ask("确认使用这个空间分配方案？(Y=确认 / N=重新调整)", "Y")
        if ok_plan.lower() == "y":
            break

    print("\n  分盘执行方式说明：")
    bundled = detect_bundled_pack()
    has_splitter_img = bundled["splitter"] is not None
    if has_splitter_img:
        print(c(f"    • 方式 1（推荐，一键自动分盘）：检测到内置分盘镜像 {bundled['splitter'].name}，", "32"))
        print(f"      向导将自动把你设定的 {plan['ios_gib']} GiB 写入配置并刷入执行；")
        print("      手机屏幕会依次闪 蓝(探测) → 黄(写入校验) → 绿(完成)，随后自动重进 Fastboot！")
    else:
        print("    • 方式 1（UEFI 自动分盘镜像）：刷入一次性 MeizuGptSplitter 镜像，手机自动分盘：")
        print("      蓝屏探测 → 黄屏写入并回读校验 → 绿屏成功自动重进 Fastboot（青屏表示已分好）。")
    print("    • 方式 2（离线 GPT 规划文件）：如果你已备份原厂 gpt_main0.bin / gpt_backup0.bin，")
    print(f"      可立即调用 plan-dualboot-gpt.py --ios-gib {plan['ios_gib']} 生成对应的 GPT 分区表。")
    print("    • 方式 3（我稍后手动分盘 / 仅演练）")
    split_way = ask("选择分盘方式 (1/2/3)", "3" if demo else "1")

    if split_way == "2":
        bak_dir_s = ask("请输入包含原厂 gpt_main0.bin 和 gpt_backup0.bin 的文件夹路径（回车跳过）")
        if bak_dir_s:
            bak_dir = Path(bak_dir_s.strip().strip('"'))
            out_dir = REPO_ROOT / "out" / f"gpt-plan-{plan['ios_gib']}g"
            if demo:
                print(c(f"  [演示模式] 将执行: python3 board/tools/plan-dualboot-gpt.py --backup-dir {bak_dir} --out-dir {out_dir} --ios-gib {plan['ios_gib']}", "35"))
            else:
                subprocess.run(
                    [sys.executable, str(PLAN_GPT_SCRIPT), "--backup-dir", str(bak_dir), "--out-dir", str(out_dir), "--ios-gib", str(plan["ios_gib"])],
                    check=True,
                )
                print(c(f"  [ OK ] GPT 规划已生成到: {out_dir}", "32"))
    elif split_way == "1":
        splitter_src = bundled["splitter"]
        if not splitter_src and not demo:
            cands = scan_local_images([Path.cwd(), REPO_ROOT, REPO_ROOT / "images", REPO_ROOT.parent / "d447-stage4-dualboot"])
            splitter_src = pick_image_path("MeizuGptSplitter 一次性分盘镜像", cands["splitter"], required=False)
        if splitter_src and not demo:
            patched_path = REPO_ROOT / "out" / f"gpt-splitter-{plan['ios_gib']}g-boot.img"
            patched_img, psha = patch_splitter_boot_image(splitter_src, patched_path, plan["ios_gib"])
            print(c(f"  [ OK ] 已生成定制 {plan['ios_gib']} GiB 自动分盘镜像: {patched_img.name} (SHA256={psha[:16]}...)", "32"))
            fb: flash.FastbootSession = dev["fb"]
            fb.exec_write(["flash", "boot_b", str(patched_img)])
            fb.exec_write(["set_active", "b"])
            fb.exec_write(["reboot"])
            if not fb.dry_run:
                print(c("\n  手机正在自动分盘：请关注屏幕颜色 蓝 → 黄 → 绿，完成后将自动重启回 Fastboot...", "36"))
                found_back = False
                for _ in range(45):
                    time.sleep(2)
                    if fb.list_devices():
                        found_back = True
                        break
                if not found_back:
                    pause("若手机已回到 Fastboot 界面，请按回车继续检测 unixnu 分区...")
                ux_hex = fb.getvar("partition-size:unixnu", required=False)
                if not ux_hex:
                    raise flash.FlashError("分盘后仍未检测到 unixnu 分区，请检查刚才屏幕颜色提示（红屏白条为错误码）。")
                ux_gib = int(int(ux_hex, 16) // (1024**3))
                print(c(f"  [ OK ] 分盘成功！已检测到新分区 unixnu = {ux_gib} GiB（首次切回安卓若进恢复模式，点清除数据即可）。", "32"))
        elif demo:
            print(c(f"  [演示模式] 将自动把 {plan['ios_gib']} GiB 写入 gpt-splitter-boot.img 并刷入 boot_b 自动分盘。", "35"))

    return {
        "mode": "dualboot_split",
        "target_partition": "unixnu",
        "plan": plan,
        "split_way": split_way,
    }


def step_android_switch_module(demo: bool, dry_run: bool) -> None:
    section("步骤 6/6", "重要收尾：在安卓端刷入「双系统返回切换模块」")
    box_warn([
        c("★ 为什么安卓里一定要刷这个切换模块？", "1;36"),
        "在双系统图形菜单里选「Flyme OS（安卓）」开机时，菜单会把活动槽切到 A 槽。",
        "如果安卓里不装这个模块，下次重启会一直直接进安卓，回不到双系统选择菜单！",
        "装上模块后：每次安卓开机完成会自动通过 Android 16 AIDL IBootControl",
        "把下次启动槽设回 B 槽（双系统菜单），也可以在管理器里点一下 Action 按钮立即切回。",
    ], "36")

    bundled = detect_bundled_pack()
    if bundled["module_zip"]:
        zip_path = bundled["module_zip"]
        sha = hashlib.sha256(zip_path.read_bytes()).hexdigest().lower()
        print(c("\n  [ OK ] 已定位随包附带的安卓切换模块安装包：", "32"))
    else:
        out_zip = REPO_ROOT / "out" / "meizu21-dualboot-return-magisk-v2.zip"
        zip_path, sha = build_android_switch_module_zip(out_zip)
        print(c("\n  [ OK ] 已从源码现打安卓切换模块安装包：", "32"))
    print(f"    文件路径 : {zip_path}")
    print(f"    大小     : {zip_path.stat().st_size:,} 字节")
    print(f"    SHA-256  : {sha}")

    print("\n  请在手机进入安卓（Flyme）后按以下 4 步刷入模块：")
    print("    1) 在双系统菜单按音量键选 Flyme OS 进入安卓（需已 Root：Magisk / KernelSU / SukiSU / APatch）；")
    print("    2) 把上面的 zip 文件传到手机（连上电脑并打开 USB 调试后，下面输入 P 可一键推送到 /sdcard/Download/）；")
    print("    3) 打开 Magisk / KernelSU / SukiSU / APatch → 进入「模块」→「从本地安装」→ 选中该 zip 刷入；")
    print("    4) 刷完重启手机 → 以后每次重启都会自动回到图形双系统选择界面！")

    if demo:
        print(c("\n  [演示模式] 实际使用时输入 P 可自动执行: adb push ... /sdcard/Download/meizu21-dualboot-return-magisk-v2.zip", "35"))
        return

    push_ans = ask("是否现在通过 ADB 一键推送该模块到安卓手机 /sdcard/Download/？(P=推送 / 回车跳过)", "")
    if push_ans.lower() == "p":
        try:
            adb_exe = flash.find_tool("adb")
            cmd = [str(adb_exe), "push", str(zip_path), "/sdcard/Download/meizu21-dualboot-return-magisk-v2.zip"]
            if dry_run:
                print(c(f"  [DRY-RUN] {' '.join(cmd)}", "35"))
            else:
                rc, out = flash.run_cmd(cmd, stream=True)
                if rc == 0:
                    print(c("  [ OK ] 已推送到手机 /sdcard/Download/meizu21-dualboot-return-magisk-v2.zip，现在去 Root 管理器刷入即可！", "32"))
                else:
                    print(c(f"  [FAIL] ADB 推送失败（请确认手机在安卓桌面且已开启 USB 调试）:\n{out}", "31"))
        except flash.FlashError as e:
            print(c(f"  [FAIL] {e}", "31"))


def flow_full_install(dry_run: bool, demo: bool) -> None:
    if not step_risk_warning(demo):
        return
    dev = step_enter_fastboot(dry_run, demo)
    part_cfg = step_partition_allocator(dev, demo)

    section("步骤 4/6", "选择并校验刷机镜像（boot.img / system.img / data.img）")
    bundled = detect_bundled_pack()
    search_dirs = [Path.cwd(), REPO_ROOT, REPO_ROOT / "images", REPO_ROOT.parent / "d447-stage4-dualboot"]
    cands = scan_local_images(search_dirs)

    if demo:
        print(c("  [演示模式] 实际刷机时此处会自动读取并校验随包镜像 (boot.img / system.img / data.img)。", "35"))
        boot_img = bundled["boot"] or Path("./images/boot.img")
        sys_img = bundled["system"] or Path("./images/system.img")
        data_img = bundled["data"] or Path("./images/data.img")
    else:
        if bundled["boot"] and bundled["system"] and bundled["data"]:
            print(c("  [自动检测] 已发现随包完整镜像（免手动选路径）：", "32"))
            print(f"    boot.img   : {bundled['boot']}")
            print(f"    system.img : {bundled['system']}")
            print(f"    data.img   : {bundled['data']}")
            boot_img, sys_img, data_img = bundled["boot"], bundled["system"], bundled["data"]
        else:
            boot_img = bundled["boot"] or pick_image_path("96 MiB iOS boot.img", cands["boot"], required=True)
            sys_img = bundled["system"] or pick_image_path("iOS system.img (sparse)", cands["system"], required=True)
            data_img = bundled["data"] or pick_image_path("iOS data.img (sparse)", cands["data"], required=True)
        assert boot_img and sys_img and data_img
        bres = flash.verify_boot_image(boot_img, is_stock=False, deep=False)
        sres = flash.verify_sparse_image(sys_img, "system")
        dres = flash.verify_sparse_image(data_img, "data")
        print(c(f"  [ OK ] boot.img   校验通过 (96 MiB + AVBf, SHA256={bres['sha256'][:16]}...)", "32"))
        print(c(f"  [ OK ] system.img 校验通过 ({sres['size'] / (1024**3):.2f} GiB, sparse={sres['is_sparse']})", "32"))
        print(c(f"  [ OK ] data.img   校验通过 ({dres['size'] / (1024**2):.1f} MiB, sparse={dres['is_sparse']})", "32"))

    section("步骤 5/6", "最终确认并执行刷入")
    target_part = part_cfg["target_partition"]
    print(f"  目标设备     : {dev['serial']} ({dev['product']})")
    if part_cfg["plan"]:
        p = part_cfg["plan"]
        print(f"  空间划分     : 安卓 userdata = {p['android_gib']} GiB  |  苹果 unixnu = {p['ios_gib']} GiB")
    else:
        print("  空间划分     : 单系统独占整块 userdata（清空安卓）")
    print(f"  写入数据分区 : {target_part}")
    print("  写入启动分区 : boot_b（并设置 b 槽激活）")
    print(f"  镜像清单     : {boot_img.name} + {sys_img.name} + {data_img.name}")

    fb: flash.FastbootSession = dev["fb"]
    if not dry_run and not demo:
        tok = ask(f"确认清空 '{target_part}' 并写入全部镜像？请输入大写 ERASE-AND-FLASH", "")
        if tok != "ERASE-AND-FLASH":
            print(c("已取消，未写入任何数据。", "33"))
            return
    elif demo:
        print(c("\n  [演示模式] 实际刷机时将依次执行以下 Fastboot 指令：", "35"))

    fb.exec_write(["erase", target_part])
    fb.exec_write(["flash", target_part, str(sys_img)])
    fb.exec_write(["flash", target_part, str(data_img)])
    fb.exec_write(["flash", "boot_b", str(boot_img)])
    fb.exec_write(["set_active", "b"])
    if not dry_run and not demo:
        unboot = fb.getvar("slot-unbootable:b", required=False)
        if unboot and unboot.lower() != "no":
            raise flash.FlashError(f"b 槽仍被标记为不可启动 ({unboot})，已停止且未重启！")
    fb.exec_write(["reboot"])

    if not demo:
        print(c("\n  [ OK ] iOS 16.5 双系统镜像刷写完成！开机将出现图形双系统菜单（音量键选择，电源键确认）。", "32"))

    # Always finish with Step 6: Android Dual-Boot Return Module guidance & zip packaging!
    step_android_switch_module(demo, dry_run)


def flow_update_boot(dry_run: bool, demo: bool) -> None:
    section("仅更新 boot_b", "保留安卓与 iOS 全部数据，只升级 96 MiB 启动镜像")
    box_warn([
        "本模式只刷写 boot_b 分区，不触碰 userdata 或 unixnu，照片/应用/设置全部保留。",
        "要求镜像必须为严格 96 MiB 且带 AVB 尾部，建议同时放好同名 .sha256 文件。",
    ], "36")
    dev = step_enter_fastboot(dry_run, demo)
    cands = scan_local_images([Path.cwd(), REPO_ROOT, REPO_ROOT.parent / "d447-stage4-dualboot"])
    if demo:
        boot_img = Path("./D447-Stage4-DualBootUI-Stage12af-v32-boot.img")
    else:
        boot_img = pick_image_path("96 MiB iOS boot.img", cands["boot"], required=True)
        assert boot_img
        res = flash.verify_boot_image(boot_img, is_stock=False, deep=True)
        print(c(f"  [ OK ] 镜像校验通过: 96 MiB + AVBf + SHA256={res['sha256'][:16]}...", "32"))

    if not dry_run and not demo:
        if ask(f"确认把 {boot_img.name} 刷入 boot_b？输入大写 YES", "") != "YES":
            print(c("已取消。", "33"))
            return
    fb: flash.FastbootSession = dev["fb"]
    fb.exec_write(["flash", "boot_b", str(boot_img)])
    fb.exec_write(["set_active", "b"])
    fb.exec_write(["reboot"])
    print(c("  [ OK ] boot_b 更新流程结束。", "32"))


def flow_rollback(dry_run: bool, demo: bool) -> None:
    section("安全回滚", "恢复到旧版稳定 iOS boot（如 v16）或原厂 Flyme boot.img")
    print("  [1] 回滚到旧版稳定 iOS boot（保留双系统数据）")
    print("  [2] 恢复原厂 Flyme boot.img（自动拦截含 XNUP 的 iOS 镜像，防刷错）")
    mode = ask("选择回滚类型", "1")
    is_stock = mode == "2"
    dev = step_enter_fastboot(dry_run, demo)
    cands = scan_local_images([Path.cwd(), REPO_ROOT, REPO_ROOT.parent / "d447-stage4-dualboot"])
    if demo:
        img = Path("./stock/boot.img" if is_stock else "./D447-Stage4-DualBootUI-Stage12p-v16-boot.img")
    else:
        img = pick_image_path("原厂 boot.img" if is_stock else "旧版 iOS boot.img", cands["stock" if is_stock else "boot"], required=True)
        assert img
        res = flash.verify_boot_image(img, is_stock=is_stock, deep=is_stock)
        print(c(f"  [ OK ] 回滚镜像合法 (SHA256={res['sha256'][:16]}...)", "32"))

    if not dry_run and not demo:
        if ask(f"确认将 {img.name} 刷回 boot_b？输入大写 YES", "") != "YES":
            print(c("已取消。", "33"))
            return
    fb: flash.FastbootSession = dev["fb"]
    fb.exec_write(["flash", "boot_b", str(img)])
    fb.exec_write(["set_active", "b"])
    fb.exec_write(["reboot"])
    print(c("  [ OK ] 回滚流程结束。", "32"))


def main(argv: Optional[list[str]] = None) -> int:
    enable_windows_ansi()
    ap = argparse.ArgumentParser(description="魅族 21 iOS 16.5 交互式命令行双系统刷机向导")
    ap.add_argument("--dry-run", action="store_true", help="只做校验并打印命令，不执行任何写入")
    ap.add_argument("--demo", action="store_true", help="离线演示模式：不连手机即可走完完整 6 步向导界面")
    args = ap.parse_args(argv)

    mode_tag = "演示模式（不连手机/不写入）" if args.demo else ("演练模式（不写入）" if args.dry_run else "标准交互模式")
    while True:
        banner(
            "魅族 21 (SM8650) · iOS 16.5 双系统命令行引导刷机向导",
            f"基于 Yish1/UniXNU-meizu21 (D447) + Stage 4–12af   |   {mode_tag}",
        )
        print("  安装流程一览：")
        print("    1) 阅读风险提示并确认   2) 引导进入 Fastboot   3) 设置苹果 / 安卓各分多少 G")
        print("    4) 校验并刷入系统镜像   5) 在安卓端刷入双系统返回切换模块\n")
        print(f"    {c('>>> 直接按 [回车键] 开始安装双系统 <<<', '1;32')}\n")
        print(c("  其他进阶功能：输入 2=仅更新boot_b | 3=打包安卓切换模块 | 4=安全回滚 | 5=校验/体检 | 0=退出", "90"))

        choice = ask("按回车开始安装（或输入进阶选项编号）", "")
        try:
            if choice in ("", "1"):
                flow_full_install(dry_run=args.dry_run or args.demo, demo=args.demo)
            elif choice == "2":
                flow_update_boot(dry_run=args.dry_run or args.demo, demo=args.demo)
            elif choice == "3":
                step_android_switch_module(demo=args.demo, dry_run=args.dry_run)
            elif choice == "4":
                flow_rollback(dry_run=args.dry_run or args.demo, demo=args.demo)
            elif choice == "5":
                if args.demo:
                    print(c("\n  [演示模式] 离线校验会检查 96 MiB、ANDROID!、AVBf、SHA-256 与 XNUP 载荷列表。", "35"))
                else:
                    sub = ask("输入 V 校验本地镜像，或输入 I 读取 Fastboot 设备信息", "V")
                    if sub.lower() == "i":
                        flash.main(["info"])
                    else:
                        cands = scan_local_images([Path.cwd(), REPO_ROOT, REPO_ROOT.parent / "d447-stage4-dualboot"])
                        img = pick_image_path("boot.img", cands["boot"], required=True)
                        if img:
                            flash.main(["verify", str(img), "--deep"])
            elif choice in ("0", "q", "Q"):
                print("\n已退出向导。")
                return 0
            else:
                print(c("  无效选项，请直接回车开始安装，或输入 2/3/4/5/0。", "31"))
        except flash.FlashError as e:
            print(c(f"\n[FAIL] {e}", "31"))
        except KeyboardInterrupt:
            print("\n已中止。")
            return 130

        if args.demo:
            return 0
        pause()


if __name__ == "__main__":
    raise SystemExit(main())
