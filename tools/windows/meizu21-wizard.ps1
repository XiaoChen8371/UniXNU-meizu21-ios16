# SPDX-License-Identifier: BSD-2-Clause-Patent
<#
.SYNOPSIS
    魅族 21 (SM8650) iOS 16.5 Windows 原生交互式命令行双系统刷机向导（无需安装 Python）。

.DESCRIPTION
    打开后直接按回车开始，输入 Y 确认，随后全程引导完成：
      1) 刷前风险提示与原厂 boot.img 备份确认
      2) 引导进入 Fastboot 模式（按键或 ADB 自动重启）与设备体检
      3) 自定义设置苹果 (iOS unixnu) 与安卓 (Flyme userdata) 各分多少 G（带可视化容量条）
         若随包自带可配置分盘镜像 images\gpt-splitter-boot.img，可自动原地写入容量并一键分盘！
      4) 自动识别随包 images\boot.img / system.img / data.img，96 MiB + AVB + SHA-256 强校验并刷入
      5) 自动定位/打包「安卓端双系统切换模块」zip（Magisk / KernelSU / SukiSU / APatch）并支持一键 adb push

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

$BootPartitionBytes = [int64]0x6000000
$HardMinIosGiB   = 80
$RecMinIosGiB    = 90
$MaxIosGiB       = 350
$MinAndroidGiB   = 64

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

function Resolve-BundledTool([string]$Name) {
    $exe = "$Name.exe"
    foreach ($c in @(
        (Join-Path $RepoRoot "platform-tools\$exe"),
        (Join-Path $ToolsWinDir "platform-tools\$exe"),
        (Join-Path (Split-Path $RepoRoot -Parent) "tools\platform-tools\$exe")
    )) {
        if (Test-Path -LiteralPath $c) { return (Resolve-Path -LiteralPath $c).Path }
    }
    $cmd = Get-Command $exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Find-BundledPack {
    function First-File([string[]]$Rels) {
        foreach ($base in @($RepoRoot, (Get-Location).Path)) {
            foreach ($r in $Rels) {
                $p = Join-Path $base $r
                if (Test-Path -LiteralPath $p -PathType Leaf) { return (Resolve-Path -LiteralPath $p).Path }
            }
        }
        return $null
    }
    return @{
        Boot      = First-File @('images\boot.img', 'boot.img')
        System    = First-File @('images\system.img', 'system.img')
        Data      = First-File @('images\data.img', 'data.img')
        Splitter  = First-File @('images\gpt-splitter-boot.img', 'gpt-splitter-boot.img')
        ModuleZip = First-File @('android-module\meizu21-dualboot-return-magisk-v2.zip', 'meizu21-dualboot-return-magisk-v2.zip')
        Stock     = First-File @('stock\boot.img')
    }
}

function Invoke-External([string]$Exe, [string[]]$Arguments) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $lines = @(& $Exe @Arguments 2>&1 | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    $ErrorActionPreference = $old
    return @{ Code = $code; Text = ($lines -join "`n") }
}

function Read-BeUInt64([byte[]]$Buf, [int]$Off) {
    [uint64]$v = 0
    for ($i = 0; $i -lt 8; $i++) { $v = ($v -shl 8) -bor [uint64]$Buf[$Off + $i] }
    return $v
}

function Find-Bytes([byte[]]$Haystack, [byte[]]$Needle, [int]$Start = 0) {
    $limit = $Haystack.Length - $Needle.Length
    for ($i = $Start; $i -le $limit; $i++) {
        if ($Haystack[$i] -ne $Needle[0]) { continue }
        $ok = $true
        for ($j = 1; $j -lt $Needle.Length; $j++) {
            if ($Haystack[$i + $j] -ne $Needle[$j]) { $ok = $false; break }
        }
        if ($ok) { return $i }
    }
    return -1
}

function New-CustomGptSplitterImage([string]$SrcBoot, [string]$DstBoot, [int]$IosGiB) {
    if ($IosGiB -lt $HardMinIosGiB -or $IosGiB -gt $MaxIosGiB) {
        throw "iOS 容量超出允许范围 ($HardMinIosGiB..$MaxIosGiB GiB): $IosGiB"
    }
    $data = [IO.File]::ReadAllBytes($SrcBoot)
    if ($data.Length -ne $BootPartitionBytes -or [Text.Encoding]::ASCII.GetString($data, 0, 8) -ne 'ANDROID!') {
        throw "分盘镜像格式无效（非 96 MiB ANDROID! boot 镜像）: $SrcBoot"
    }
    $fOff = $data.Length - 64
    if ([Text.Encoding]::ASCII.GetString($data, $fOff, 4) -ne 'AVBf') {
        throw "分盘镜像缺少 AVB 尾部 (AVBf): $SrcBoot"
    }
    $vbOff = [int](Read-BeUInt64 $data ($fOff + 20))
    $vbSz  = [int](Read-BeUInt64 $data ($fOff + 28))
    if ($vbOff -le 0x1000 -or ($vbOff + $vbSz) -gt $fOff) {
        throw "分盘镜像 AVB vbmeta 范围异常。"
    }
    $ksz = [BitConverter]::ToInt32($data, 8)
    if ($ksz -le 0 -or (0x1000 + $ksz) -gt $vbOff) {
        throw "分盘镜像内核载荷长度异常。"
    }

    # Decompress gzip payload
    $gzSlice = New-Object byte[] $ksz
    [Buffer]::BlockCopy($data, 0x1000, $gzSlice, 0, $ksz)
    $inMs = New-Object IO.MemoryStream(,$gzSlice)
    $gz   = New-Object IO.Compression.GZipStream($inMs, [IO.Compression.CompressionMode]::Decompress)
    $rawMs = New-Object IO.MemoryStream
    try { $gz.CopyTo($rawMs) } finally { $gz.Dispose(); $inMs.Dispose() }
    $raw = $rawMs.ToArray()
    $rawMs.Dispose()

    # Locate trailing FDT/DTB magic (D0 0D FE ED) preceded by gzip ISIZE == raw.Length
    $isizeBytes = [BitConverter]::GetBytes([uint32]($raw.Length -band 0xffffffff))
    $dtbOff = -1
    for ($i = $ksz - 8; $i -ge 16; $i--) {
        if ($gzSlice[$i] -eq 0xd0 -and $gzSlice[$i+1] -eq 0x0d -and $gzSlice[$i+2] -eq 0xfe -and $gzSlice[$i+3] -eq 0xed) {
            if ($gzSlice[$i-4] -eq $isizeBytes[0] -and $gzSlice[$i-3] -eq $isizeBytes[1] -and
                $gzSlice[$i-2] -eq $isizeBytes[2] -and $gzSlice[$i-1] -eq $isizeBytes[3]) {
                $dtbOff = $i
                break
            }
        }
    }
    if ($dtbOff -lt 0) { throw '无法在分盘镜像中定位尾部 DTB。' }
    $dtbLen = $ksz - $dtbOff
    $dtb = New-Object byte[] $dtbLen
    [Buffer]::BlockCopy($gzSlice, $dtbOff, $dtb, 0, $dtbLen)

    # Patch MZSPCFG1 config block (8-byte magic + uint32 ios_gib + uint32 reserved)
    $needle = [Text.Encoding]::ASCII.GetBytes('MZSPCFG1')
    $cfgAt = Find-Bytes $raw $needle 0x300000
    if ($cfgAt -lt 0) { $cfgAt = Find-Bytes $raw $needle 0 }
    if ($cfgAt -lt 0) { throw '当前分盘镜像不含 MZSPCFG1 可配置块（仅支持旧版固定 100G）。' }
    $gibBytes = [BitConverter]::GetBytes([uint32]$IosGiB)
    [Buffer]::BlockCopy($gibBytes, 0, $raw, $cfgAt + 8, 4)
    $raw[$cfgAt + 12] = 0; $raw[$cfgAt + 13] = 0; $raw[$cfgAt + 14] = 0; $raw[$cfgAt + 15] = 0

    # Re-compress gzip + append exact original DTB
    $outGzMs = New-Object IO.MemoryStream
    $gzOut = New-Object IO.Compression.GZipStream($outGzMs, [IO.Compression.CompressionLevel]::Optimal, $true)
    try { $gzOut.Write($raw, 0, $raw.Length) } finally { $gzOut.Dispose() }
    $outGzMs.Write($dtb, 0, $dtb.Length)
    $gzDtb = $outGzMs.ToArray()
    $outGzMs.Dispose()

    $pad = (4096 - ($gzDtb.Length % 4096)) % 4096
    $prefixLen = 4096 + $gzDtb.Length + $pad
    if ($prefixLen -gt $vbOff) { throw "重打包分盘镜像超出 vbmeta 偏移 ($prefixLen > $vbOff)。" }

    $out = New-Object byte[] $BootPartitionBytes
    [Buffer]::BlockCopy($data, 0, $out, 0, 4096)
    $newKsz = [BitConverter]::GetBytes([uint32]$gzDtb.Length)
    [Buffer]::BlockCopy($newKsz, 0, $out, 8, 4)
    [Buffer]::BlockCopy($gzDtb, 0, $out, 4096, $gzDtb.Length)
    [Buffer]::BlockCopy($data, $vbOff, $out, $vbOff, $vbSz)
    [Buffer]::BlockCopy($data, $fOff, $out, $fOff, 64)

    New-Item -ItemType Directory -Force (Split-Path $DstBoot -Parent) | Out-Null
    [IO.File]::WriteAllBytes($DstBoot, $out)
    $sha = Get-Sha256Hex $DstBoot
    [IO.File]::WriteAllText([IO.Path]::ChangeExtension($DstBoot, '.sha256'), "$($sha.ToUpper())  $(Split-Path $DstBoot -Leaf)`n")
    return @{ Path = $DstBoot; Sha256 = $sha }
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

    $pack = Find-BundledPack
    if ($pack.ModuleZip) {
        $zipPath = $pack.ModuleZip
        $info = @{ Path = $zipPath; Size = (Get-Item -LiteralPath $zipPath).Length; Sha256 = (Get-Sha256Hex $zipPath) }
        Write-Host "`n[ OK ] 已定位随包附带的安卓切换模块: $($info.Path) ($($info.Size) 字节)" -ForegroundColor Green
    } else {
        $zipPath = Join-Path $OutDir 'meizu21-dualboot-return-magisk-v2.zip'
        $info = New-AndroidSwitchModuleZip $zipPath
        Write-Host "`n[ OK ] 已从源码自动打包安卓切换模块: $($info.Path) ($($info.Size) 字节)" -ForegroundColor Green
    }
    Write-Host "       SHA-256: $($info.Sha256)"
    Write-Host ''
    Write-Host '  安卓端安装 4 步指引：'
    Write-Host '    1) 重启后在双系统菜单选 Flyme OS 进入安卓（首次分盘后如停在恢复模式，选清除数据即可进系统；需 Root）；'
    Write-Host '    2) 将上面的 zip 传到手机 /sdcard/Download/（开 USB 调试连线后下面输入 P 可一键推送）；'
    Write-Host '    3) 打开 Magisk / KernelSU / SukiSU / APatch -> 模块 -> 从本地安装 -> 选中该 zip 刷入；'
    Write-Host '    4) 刷完重启手机 -> 以后每次重启都会自动回到图形双系统选择界面！'
    if ($Demo) {
        Write-Host '  [演示模式] 实际使用时输入 P 可自动执行 adb push 到 /sdcard/Download/。' -ForegroundColor Magenta
        return
    }
    if ((Ask-Input '是否立即通过 ADB 推送到手机 /sdcard/Download/？(P=推送 / 回车跳过)').ToLower() -eq 'p') {
        $adbExe = Resolve-BundledTool 'adb'
        if (-not $adbExe) { Write-Host '[FAIL] 未找到 adb.exe，请手动拷贝 zip 到手机。' -ForegroundColor Red; return }
        if ($DryRun) {
            Write-Host "[DRY-RUN] $adbExe push $zipPath /sdcard/Download/meizu21-dualboot-return-magisk-v2.zip" -ForegroundColor Magenta
        } else {
            & $adbExe push $zipPath '/sdcard/Download/meizu21-dualboot-return-magisk-v2.zip'
        }
    }
}

function Invoke-FullDualBootWizard {
    $pack = Find-BundledPack

    Write-Step '步骤 1/6' '刷前须知与风险警告'
    Write-Host '  [!] 1. 仅在 魅族 21 (SM8650/pineapple)、12GB、Flyme 12.6.0.0A、已解 BL、b 槽验证过。' -ForegroundColor Yellow
    Write-Host '  [!] 2. 首次双系统分盘或全量刷入会清空手机原有数据，请提前备份照片、聊天记录与文件！' -ForegroundColor Red
    Write-Host '  [!] 3. Fastboot 无法回读 boot，刷机前务必从官方同版本固件提取并备份原厂 boot.img！' -ForegroundColor Red
    Write-Host '  [!] 4. 本系统为开发阶段项目（无基带通话/相机/指纹/App Store），不可作为日常主力机。' -ForegroundColor Yellow
    $ack = Ask-Input '确定要开始安装吗？输入 Y 开始安装（其他键取消）' $(if ($Demo) { 'Y' } else { '' })
    if ($ack.ToLower() -ne 'y') { Write-Host '已取消，未做任何修改。' -ForegroundColor Yellow; return }

    Write-Step '步骤 2/6' '引导手机进入 Fastboot 模式与体检'
    Write-Host '  方式 A（按键）：手机彻底关机 -> 按住【音量下 + 电源键】直到出现 FASTBOOT 界面 -> 插线连电脑。'
    Write-Host '  方式 B（ADB） ：安卓系统打开 USB 调试连线后，下面输入 A 可自动重启进 Fastboot。'
    $totalGiB = 455
    $hasUnixnu = $false
    $unixnuGiB = 0
    $fbExe = Resolve-BundledTool 'fastboot'
    $serial = 'DEMO-MEIZU21'

    if ($Demo) {
        Write-Host '  [演示模式] 模拟设备: DEMO-MEIZU21 (product=pineapple, unlocked=yes, slot=b, userdata=455 GiB)' -ForegroundColor Magenta
    } else {
        $act = Ask-Input '手机进入 Fastboot 并连好线后按回车检测（在安卓开 USB 调试可输 A 自动重启进 Fastboot）'
        $infoArgs = @('-Action', 'info')
        if ($act.ToLower() -eq 'a') { $infoArgs += '-RebootBootloader' }
        & $FlashPs1 @infoArgs
        if ($LASTEXITCODE -ne 0) { Write-Host '设备检测未通过，请排查后重试。' -ForegroundColor Red; return }
        if ($fbExe) {
            $d = Invoke-External $fbExe @('devices')
            $mSer = [regex]::Match($d.Text, '(?m)^(\S+)\s+fastboot\b')
            if ($mSer.Success) {
                $serial = $mSer.Groups[1].Value
                $uOut = (Invoke-External $fbExe @('-s', $serial, 'getvar', 'partition-size:userdata')).Text
                $mUd = [regex]::Match($uOut, 'partition-size:userdata:\s*(?:0x)?([0-9a-fA-F]+)')
                if ($mUd.Success) { $totalGiB = [int]([Convert]::ToInt64($mUd.Groups[1].Value, 16) / 1GB) }
                $xOut = (Invoke-External $fbExe @('-s', $serial, 'getvar', 'partition-size:unixnu')).Text
                $mUx = [regex]::Match($xOut, 'partition-size:unixnu:\s*(?:0x)?([0-9a-fA-F]+)')
                if ($mUx.Success) {
                    $hasUnixnu = $true
                    $unixnuGiB = [int]([Convert]::ToInt64($mUx.Groups[1].Value, 16) / 1GB)
                }
            }
        }
    }

    Write-Step '步骤 3/6' '设置苹果 (iOS) 与安卓 (Flyme) 空间大小（多少 G）'
    $targetPart = 'unixnu'
    if ($hasUnixnu) {
        Write-Host "[ OK ] 检测到手机已存在双系统分区: 安卓 userdata=$totalGiB GiB, 苹果 unixnu=$unixnuGiB GiB，将直接写入 unixnu！" -ForegroundColor Green
    } else {
        if ($Demo) {
            Write-Host '  [演示模式] 选模拟容量: [1] 256GB (~215 GiB)  [2] 512GB (~455 GiB)  [3] 1TB (~910 GiB)'
            $c = Ask-Input '选择模拟容量' '2'
            $totalGiB = switch ($c) { '1' { 215 } '3' { 910 } default { 455 } }
        } else {
            Write-Host "  已读取当前手机 userdata 总可用空间: $totalGiB GiB" -ForegroundColor Cyan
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

        if ($pack.Splitter) {
            Write-Host "`n  检测到随包自动分盘镜像 ($($pack.Splitter))！" -ForegroundColor Green
            Write-Host "  向导将自动把你设置的 $iosGiB GiB 写入分盘镜像并执行全自动分盘："
            Write-Host '  手机屏幕会依次显示 蓝(探测) -> 黄(写入校验) -> 绿(成功)，约 3 秒后自动重进 Fastboot。'
            if ($Demo) {
                Write-Host "  [演示模式] 将自动生成 gpt-splitter-${iosGiB}g-boot.img 并刷入 boot_b 自动分盘。" -ForegroundColor Magenta
            } else {
                $patchedPath = Join-Path $OutDir "gpt-splitter-${iosGiB}g-boot.img"
                $pRes = New-CustomGptSplitterImage $pack.Splitter $patchedPath $iosGiB
                Write-Host "[ OK ] 已生成 $iosGiB GiB 自动分盘镜像: $($pRes.Path)" -ForegroundColor Green
                $bArgs = @('-Action', 'boot', '-Image', $pRes.Path, '-Slot', 'b', '-SetActive', '-Yes')
                if ($DryRun) { $bArgs += '-DryRun' }
                & $FlashPs1 @bArgs
                if ($LASTEXITCODE -ne 0) { return }
                if (-not $DryRun) {
                    Write-Host "`n  手机正在自动分盘（蓝 -> 黄 -> 绿），等待自动回到 Fastboot..." -ForegroundColor Cyan
                    $back = $false
                    for ($w = 0; $w -lt 45; $w++) {
                        Start-Sleep -Seconds 2
                        if ($fbExe -and (Invoke-External $fbExe @('devices')).Text -match '(?m)^\S+\s+fastboot\b') { $back = $true; break }
                    }
                    if (-not $back) { $null = Read-Host '若手机已回到 Fastboot 界面，请按回车继续检测 unixnu 分区...' }
                    $xOut = (Invoke-External $fbExe @('-s', $serial, 'getvar', 'partition-size:unixnu')).Text
                    $mUx = [regex]::Match($xOut, 'partition-size:unixnu:\s*(?:0x)?([0-9a-fA-F]+)')
                    if (-not $mUx.Success) {
                        Write-Host '[FAIL] 分盘后仍未检测到 unixnu 分区，请检查手机屏幕提示并排查！' -ForegroundColor Red
                        return
                    }
                    $newUxGiB = [int]([Convert]::ToInt64($mUx.Groups[1].Value, 16) / 1GB)
                    Write-Host "[ OK ] 分盘验证成功！新分区 unixnu = $newUxGiB GiB 已就绪！" -ForegroundColor Green
                }
            }
        } else {
            Write-Host '  [提示] 未发现 images\gpt-splitter-boot.img；若未手动分盘，可刷入单系统 userdata。' -ForegroundColor Yellow
            $targetPart = Ask-Input '目标数据分区 (unixnu=双系统 / userdata=单系统)' 'unixnu'
        }
    }

    Write-Step '步骤 4/6 & 5/6' '校验随包镜像并执行刷入'
    if ($Demo) {
        Write-Host "  [演示模式] 将把 system.img + data.img 写入 $targetPart，把 96 MiB boot.img 写入 boot_b，不写入真实设备。" -ForegroundColor Magenta
    } else {
        $bootImg = if ($pack.Boot)   { $pack.Boot }   else { (Ask-Input '输入或拖入 96 MiB boot.img 路径').Trim('"') }
        $sysImg  = if ($pack.System) { $pack.System } else { (Ask-Input '输入或拖入 system.img 路径').Trim('"') }
        $datImg  = if ($pack.Data)   { $pack.Data }   else { (Ask-Input '输入或拖入 data.img 路径').Trim('"') }
        Write-Host "  boot.img   : $bootImg"
        Write-Host "  system.img : $sysImg"
        Write-Host "  data.img   : $datImg"
        $pArgs = @('-Action', 'full', '-Image', $bootImg, '-SystemImage', $sysImg, '-DataImage', $datImg, '-TargetPartition', $targetPart, '-Slot', 'b')
        if ($DryRun) { $pArgs += '-DryRun' }
        & $FlashPs1 @pArgs
        if ($LASTEXITCODE -ne 0) { return }
    }

    Show-AndroidSwitchModuleStep
}

$modeStr = if ($Demo) { '演示模式（不连手机/不写入）' } elseif ($DryRun) { '演练模式（不写入）' } else { '标准交互模式' }
while ($true) {
    $packInfo = Find-BundledPack
    $readyTag = if ($packInfo.Boot -and $packInfo.System -and $packInfo.Data) { '[已检测到随包完整刷机镜像]' } else { '[请按提示提供本地镜像]' }
    Write-Banner '魅族 21 (SM8650) · iOS 16.5 双系统交互式刷机向导 (PowerShell)' "基于 Yish1/UniXNU-meizu21 (D447) + Stage 4-12af  |  $modeStr"
    Write-Host "  当前状态：$readyTag" -ForegroundColor Cyan
    Write-Host '  安装流程一览：'
    Write-Host '    1) 阅读风险提示并确认   2) 引导进入 Fastboot   3) 设置苹果 / 安卓各分多少 G（自动分盘）'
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
                $img = if ($packInfo.Boot) { $packInfo.Boot } else { (Ask-Input '输入或拖入 96 MiB boot.img 路径').Trim('"') }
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
                $defImg = if ($isStk -and $packInfo.Stock) { $packInfo.Stock } else { '' }
                $img = if ($defImg) { $defImg } else { (Ask-Input '输入或拖入回滚 boot.img 路径').Trim('"') }
                $a = @('-Action', 'rollback', '-Image', $img, '-Slot', 'b')
                if ($isStk) { $a += '-Stock' }
                if ($DryRun) { $a += '-DryRun' }
                & $FlashPs1 @a
            }
        }
        '5' {
            $sub = Ask-Input '输入 V 校验本地镜像，输入 I 查看 Fastboot 设备信息' 'V'
            if ($sub.ToLower() -eq 'i') { & $FlashPs1 -Action info }
            else {
                $img = if ($packInfo.Boot) { $packInfo.Boot } else { (Ask-Input '输入或拖入 boot.img 路径').Trim('"') }
                & $FlashPs1 -Action verify -Image $img
            }
        }
        '0' { exit 0 }
        'q' { exit 0 }
        'Q' { exit 0 }
        default { Write-Host '无效选项，请直接回车开始安装，或输入 2/3/4/5/0。' -ForegroundColor Red }
    }
    if ($Demo) { exit 0 }
    $null = Read-Host "`n按回车键返回主菜单..."
}
