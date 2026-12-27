# SPDX-License-Identifier: BSD-2-Clause-Patent
<#
.SYNOPSIS
    魅族 21 (SM8650) iOS 16.5 Windows 原生交互式命令行双系统刷机向导（无需安装 Python）。

.DESCRIPTION
    打开后分步提示操作流程与风险：
      1) 刷前风险提示与原厂 boot.img 备份确认
      2) 引导进入 Fastboot 模式（按键或 ADB 自动重启）与设备体检
      3) 自定义设置苹果 (iOS unixnu) 与安卓 (Flyme userdata) 各分多少 G（带可视化进度条）
      4) 选择并强校验 96 MiB AVB 镜像与刷写执行
      5) 自动打包「安卓端双系统切换模块」zip（Magisk / KernelSU / SukiSU / APatch）并支持一键 adb push

.EXAMPLE
    .\tools\windows\meizu21-wizard.ps1
    .\tools\windows\meizu21-wizard.ps1 -DryRun
    .\tools\windows\meizu21-wizard.ps1 -Demo
#>
[CmdletBinding()]
param(
    [switch]$DryRun,
    [switch]$Demo
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch {}

$ToolsWinDir = $PSScriptRoot
$RepoRoot    = Split-Path (Split-Path $ToolsWinDir -Parent) -Parent
$FlashPs1    = Join-Path $ToolsWinDir 'flash-meizu21.ps1'
$ModuleSrc   = Join-Path $RepoRoot 'board\android\meizu21-dualboot-return'
$OutDir      = Join-Path $RepoRoot 'out'

$HardMinIosGiB   = 80
$RecMinIosGiB    = 90
$MaxIosGiB       = 350
$MinAndroidGiB   = 64
$MinTotalDualGiB = 180

function Write-Banner([string]$Title, [string]$Sub) {
    Write-Host ''
    Write-Host '========================================================================' -ForegroundColor Cyan
    Write-Host "  $Title" -ForegroundColor Cyan
    if ($Sub) { Write-Host "  $Sub" -ForegroundColor DarkCyan }
    Write-Host '========================================================================' -ForegroundColor Cyan
}

function Write-Step([string]$Tag, [string]$Title) {
    Write-Host ''
    Write-Host "--- [$Tag] $Title ---" -ForegroundColor Cyan
}

function Ask-Input([string]$Prompt, [string]$Default = '') {
    $sfx = if ($Default) { " [默认: $Default]" } else { '' }
    $v = Read-Host "> $Prompt$sfx"
    if ([string]::IsNullOrWhiteSpace($v)) { return $Default }
    return $v.Trim()
}

function Get-Sha256Hex([string]$FilePath) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $fs = [IO.File]::OpenRead($FilePath)
    try { return ([BitConverter]::ToString($sha.ComputeHash($fs)).Replace('-', '').ToLower()) }
    finally { $fs.Close(); $sha.Dispose() }
}

function New-AndroidSwitchModuleZip([string]$OutZip) {
    if (-not (Test-Path -LiteralPath $ModuleSrc)) {
        throw "找不到安卓切换模块源码目录: $ModuleSrc"
    }
    New-Item -ItemType Directory -Force (Split-Path $OutZip -Parent) | Out-Null
    if (Test-Path -LiteralPath $OutZip) { Remove-Item -LiteralPath $OutZip -Force }
    Add-Type -AssemblyName System.IO.Compression
    $fs = [IO.File]::Create($OutZip)
    $zip = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        $baseLen = $ModuleSrc.TrimEnd('\','/').Length + 1
        foreach ($f in (Get-ChildItem -LiteralPath $ModuleSrc -Recurse -File | Sort-Object FullName)) {
            $rel = $f.FullName.Substring($baseLen).Replace('\', '/')
            # Normalize CRLF -> LF so Android /system/bin/sh executes cleanly
            $text = [IO.File]::ReadAllText($f.FullName).Replace("`r`n", "`n")
            $bytes = [Text.Encoding]::UTF8.GetBytes($text)
            $entry = $zip.CreateEntry($rel, [System.IO.Compression.CompressionLevel]::Optimal)
            $es = $entry.Open()
            try { $es.Write($bytes, 0, $bytes.Length) } finally { $es.Dispose() }
        }
    } finally {
        $zip.Dispose()
        $fs.Dispose()
    }
    return @{ Path = $OutZip; Size = (Get-Item -LiteralPath $OutZip).Length; Sha256 = (Get-Sha256Hex $OutZip) }
}

function Show-StorageBar([int]$TotalGiB, [int]$IosGiB) {
    $andGiB = $TotalGiB - $IosGiB
    $andPct = [Math]::Round($andGiB * 100.0 / $TotalGiB, 1)
    $iosPct = [Math]::Round($IosGiB * 100.0 / $TotalGiB, 1)
    $w = 40
    $aCells = [Math]::Max(1, [int][Math]::Round($w * $andGiB / $TotalGiB))
    $iCells = [Math]::Max(1, $w - $aCells)
    Write-Host "  总可用空间: $TotalGiB GiB"
    Write-Host -NoNewline '  ['
    Write-Host -NoNewline ('#' * $aCells) -ForegroundColor Green
    Write-Host -NoNewline ('=' * $iCells) -ForegroundColor Cyan
    Write-Host ']'
    Write-Host ("    [#] 安卓 Flyme (userdata) : {0,3} GiB ({1,4:N1}%)" -f $andGiB, $andPct) -ForegroundColor Green
    Write-Host ("    [=] 苹果 iOS   (unixnu)   : {0,3} GiB ({1,4:N1}%)  [含 8G 系统 + 64G 数据卷, 1 MiB 对齐]" -f $IosGiB, $iosPct) -ForegroundColor Cyan
}

function Show-AndroidSwitchModuleStep {
    Write-Step '步骤 6/6' '重要收尾：在安卓端刷入「双系统返回切换模块」'
    Write-Host '  ★ 为什么安卓里一定要装这个切换模块？' -ForegroundColor Cyan
    Write-Host '    在双系统菜单选择进入安卓（Flyme）时，活动槽会被切到 A 槽。'
    Write-Host '    不装此模块的话，下次重启会一直直接进安卓，回不到双系统选择菜单！'
    Write-Host '    装上后每次安卓开机都会通过 AIDL IBootControl 自动把下次启动槽切回 B 槽。'
    $zipPath = Join-Path $OutDir 'meizu21-dualboot-return-magisk-v2.zip'
    $info = New-AndroidSwitchModuleZip $zipPath
    Write-Host ''
    Write-Host "[ OK ] 已自动打包安卓切换模块: $($info.Path) ($($info.Size) 字节)" -ForegroundColor Green
    Write-Host "       SHA-256: $($info.Sha256)"
    Write-Host ''
    Write-Host '  安卓端安装 4 步指引：'
    Write-Host '    1) 重启后在双系统菜单选 Flyme OS 进入安卓（需已 Root：Magisk / KernelSU / SukiSU / APatch）；'
    Write-Host '    2) 将上面的 zip 传到手机 /sdcard/Download/（手机开 USB 调试连线后下面输入 P 可一键推送）；'
    Write-Host '    3) 打开 Magisk / KernelSU / SukiSU / APatch -> 模块 -> 从本地安装 -> 选择该 zip 刷入；'
    Write-Host '    4) 重启验证：每次重启都会自动回到图形双系统选择界面。'
    if ($Demo) {
        Write-Host '  [演示模式] 实际使用时输入 P 可自动执行 adb push 到 /sdcard/Download/。' -ForegroundColor Magenta
        return
    }
    if ((Ask-Input '是否立即通过 ADB 推送到手机 /sdcard/Download/？(P=推送 / 回车跳过)').ToLower() -eq 'p') {
        $adb = Get-Command adb.exe -ErrorAction SilentlyContinue
        $adbExe = if ($adb) { $adb.Source } else {
            $cand = Join-Path (Split-Path $RepoRoot -Parent) 'tools\platform-tools\adb.exe'
            if (Test-Path -LiteralPath $cand) { $cand } else { $null }
        }
        if (-not $adbExe) { Write-Host '[FAIL] 未找到 adb.exe，请手动拷贝 zip 到手机。' -ForegroundColor Red; return }
        if ($DryRun) {
            Write-Host "[DRY-RUN] $adbExe push $zipPath /sdcard/Download/meizu21-dualboot-return-magisk-v2.zip" -ForegroundColor Magenta
        } else {
            & $adbExe push $zipPath '/sdcard/Download/meizu21-dualboot-return-magisk-v2.zip'
        }
    }
}

function Invoke-FullDualBootWizard {
    Write-Step '步骤 1/6' '刷前须知与风险警告'
    Write-Host '  [!] 1. 仅在 魅族 21 (SM8650/pineapple)、12GB、Flyme 12.6.0.0A、已解 BL、b 槽验证过。' -ForegroundColor Yellow
    Write-Host '  [!] 2. 首次双系统分盘或全量刷入会清空手机原有数据，请提前备份照片、聊天记录与文件！' -ForegroundColor Red
    Write-Host '  [!] 3. Fastboot 无法回读 boot，刷机前务必从官方同版本固件提取并备份原厂 boot.img！' -ForegroundColor Red
    Write-Host '  [!] 4. 本系统为开发阶段项目（无基带通话/相机/指纹/App Store），不可作为日常主力机。' -ForegroundColor Yellow
    $ack = Ask-Input '确定要开始安装吗？输入 Y 开始安装（其他键取消）' $(if ($Demo) { 'Y' } else { '' })
    if ($ack.ToLower() -ne 'y') { Write-Host '已取消，未做任何修改。' -ForegroundColor Yellow; return }

    Write-Step '步骤 2/6' '引导手机进入 Fastboot 模式'
    Write-Host '  方式 A（按键）：手机彻底关机 -> 按住【音量下 + 电源键】直到出现 FASTBOOT 界面 -> 插线连电脑。'
    Write-Host '  方式 B（ADB） ：安卓系统打开 USB 调试连线后，可执行 adb reboot bootloader 自动进入。'
    $totalGiB = 455
    if ($Demo) {
        Write-Host '  [演示模式] 模拟设备: DEMO-MEIZU21 (product=pineapple, unlocked=yes, slot=b, userdata=455 GiB)' -ForegroundColor Magenta
    } else {
        $null = Ask-Input '手机进入 Fastboot 并连好线后按回车进行只读设备体检'
        & $FlashPs1 -Action info
        if ($LASTEXITCODE -ne 0) { Write-Host '设备检测未通过，请排查后重试。' -ForegroundColor Red; return }
    }

    Write-Step '步骤 3/6' '设置苹果 (iOS) 与安卓 (Flyme) 空间大小（多少 G）'
    if ($Demo) {
        Write-Host '  [演示模式] 选模拟容量: [1] 256GB (~215 GiB)  [2] 512GB (~455 GiB)  [3] 1TB (~910 GiB)'
        $c = Ask-Input '选择模拟容量' '2'
        $totalGiB = switch ($c) { '1' { 215 } '3' { 910 } default { 455 } }
    } else {
        $udInput = Ask-Input '请对照上面体检输出的 userdata 大小，输入当前总可用 GiB（如 512G 机填 455，256G 机填 215）' '455'
        [void][int]::TryParse($udInput, [ref]$totalGiB)
    }

    $maxIos = [Math]::Min($MaxIosGiB, $totalGiB - $MinAndroidGiB)
    $iosGiB = 100
    while ($true) {
        Write-Host "  苹果 iOS (unixnu) 允许范围: $HardMinIosGiB ~ $maxIos GiB（推荐 >= $RecMinIosGiB GiB；安卓至少保留 $MinAndroidGiB GiB）"
        Write-Host '  快捷档位: [A] 100 GiB  [B] 128 GiB  [C] 160 GiB  或直接输入数字'
        $v = Ask-Input '请输入分给苹果 iOS 的容量 (GiB)' '100'
        $parsed = switch ($v.ToLower()) { 'a' { 100 } 'b' { 128 } 'c' { 160 } default { $tmp = 0; if ([int]::TryParse($v, [ref]$tmp)) { $tmp } else { -1 } } }
        if ($parsed -lt $HardMinIosGiB -or $parsed -gt $maxIos) {
            Write-Host "  [无效] 请输入 $HardMinIosGiB ~ $maxIos 之间的整数。" -ForegroundColor Red
            continue
        }
        $iosGiB = $parsed
        Show-StorageBar $totalGiB $iosGiB
        if ((Ask-Input '确认此分配方案？(Y=确认 / N=重调)' 'Y').ToLower() -eq 'y') { break }
    }

    Write-Step '步骤 4/6 & 5/6' '选择镜像、强校验并刷入'
    if ($Demo) {
        Write-Host "  [演示模式] 将把 system.img + data.img 写入 unixnu ($iosGiB GiB)，把 96 MiB boot.img 写入 boot_b，不写入真实设备。" -ForegroundColor Magenta
    } else {
        $bootImg = (Ask-Input '输入或拖入 96 MiB boot.img 路径').Trim('"')
        $sysImg  = (Ask-Input '输入或拖入 system.img 路径').Trim('"')
        $datImg  = (Ask-Input '输入或拖入 data.img 路径').Trim('"')
        $tp      = Ask-Input '目标数据分区 (unixnu=双系统 / userdata=单系统)' 'unixnu'
        $pArgs = @('-Action', 'full', '-Image', $bootImg, '-SystemImage', $sysImg, '-DataImage', $datImg, '-TargetPartition', $tp, '-Slot', 'b')
        if ($DryRun) { $pArgs += '-DryRun' }
        & $FlashPs1 @pArgs
        if ($LASTEXITCODE -ne 0) { return }
    }

    Show-AndroidSwitchModuleStep
}

$modeStr = if ($Demo) { '演示模式（不连手机/不写入）' } elseif ($DryRun) { '演练模式（不写入）' } else { '标准交互模式' }
while ($true) {
    Write-Banner '魅族 21 (SM8650) · iOS 16.5 双系统交互式刷机向导 (PowerShell)' "基于 Yish1/UniXNU-meizu21 (D447) + Stage 4-12af  |  $modeStr"
    Write-Host '  安装流程一览：'
    Write-Host '    1) 阅读风险提示并确认   2) 引导进入 Fastboot   3) 设置苹果 / 安卓各分多少 G'
    Write-Host '    4) 校验并刷入系统镜像   5) 在安卓端刷入双系统返回切换模块'
    Write-Host ''
    Write-Host '    >>> 直接按 [回车键] 开始安装双系统 <<<' -ForegroundColor Green
    Write-Host ''
    Write-Host '  其他进阶功能：输入 2=仅更新boot_b | 3=打包安卓切换模块 | 4=安全回滚 | 5=校验/体检 | 0=退出' -ForegroundColor DarkGray
    $ch = Ask-Input '按回车开始安装（或输入进阶选项编号）' ''
    switch ($ch) {
        ''  { Invoke-FullDualBootWizard }
        '1' { Invoke-FullDualBootWizard }
        '2' {
            if ($Demo) { Write-Host '  [演示模式] 仅刷写 boot_b，保留数据。' -ForegroundColor Magenta }
            else {
                $img = (Ask-Input '输入或拖入 96 MiB boot.img 路径').Trim('"')
                $a = @('-Action', 'boot', '-Image', $img, '-Slot', 'b', '-SetActive')
                if ($DryRun) { $a += '-DryRun' }
                & $FlashPs1 @a
            }
        }
        '3' { Show-AndroidSwitchModuleStep }
        '4' {
            if ($Demo) { Write-Host '  [演示模式] 安全回滚，-Stock 自动拦截 iOS XNUP 镜像。' -ForegroundColor Magenta }
            else {
                $isStk = (Ask-Input '恢复原厂 Flyme boot 请输入 S，回滚旧版 iOS boot 请直接回车').ToLower() -eq 's'
                $img = (Ask-Input '输入或拖入回滚 boot.img 路径').Trim('"')
                $a = @('-Action', 'rollback', '-Image', $img, '-Slot', 'b')
                if ($isStk) { $a += '-Stock' }
                if ($DryRun) { $a += '-DryRun' }
                & $FlashPs1 @a
            }
        }
        '5' {
            $sub = Ask-Input '输入 V 校验本地镜像，输入 I 查看 Fastboot 设备信息' 'V'
            if ($sub.ToLower() -eq 'i') { & $FlashPs1 -Action info }
            else { $img = (Ask-Input '输入或拖入 boot.img 路径').Trim('"'); & $FlashPs1 -Action verify -Image $img }
        }
        '0' { exit 0 }
        'q' { exit 0 }
        'Q' { exit 0 }
        default { Write-Host '无效选项，请直接回车开始安装，或输入 2/3/4/5/0。' -ForegroundColor Red }
    }
    if ($Demo) { exit 0 }
    $null = Read-Host "`n按回车键返回主菜单..."
}
