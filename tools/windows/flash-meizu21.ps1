# SPDX-License-Identifier: BSD-2-Clause-Patent
<#
.SYNOPSIS
    Meizu 21 (SM8650) iOS 16.5 Windows PowerShell CLI Flashing, Verification & Rollback Tool.

.DESCRIPTION
    Command-line flasher supporting safe boot-only updates (preserving userdata/unixnu),
    full first-time installation, offline image verification (96 MiB + ANDROID! + AVBf + SHA-256),
    read-only fastboot inspection, and stock/fallback boot rollback.

.EXAMPLE
    .\tools\windows\flash-meizu21.ps1 -Action verify -Image .\D447-Stage4-DualBootUI-Stage12af-v32-boot.img
    .\tools\windows\flash-meizu21.ps1 -Action info
    .\tools\windows\flash-meizu21.ps1 -Action boot -Image .\D447-Stage4-DualBootUI-Stage12af-v32-boot.img -Slot b
    .\tools\windows\flash-meizu21.ps1 -Action boot -Image .\D447-Stage4-DualBootUI-Stage12af-v32-boot.img -Slot b -DryRun
    .\tools\windows\flash-meizu21.ps1 -Action full -Image .\boot.img -SystemImage .\system.img -DataImage .\data.img
    .\tools\windows\flash-meizu21.ps1 -Action rollback -Image .\stock\boot.img -Stock -Slot b
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet('verify', 'info', 'boot', 'full', 'rollback')]
    [string]$Action,

    [string]$Image,
    [string]$SystemImage,
    [string]$DataImage,
    [string]$Sha256,
    [string]$SystemSha256,
    [string]$DataSha256,

    [ValidateSet('current', 'a', 'b')]
    [string]$Slot = 'current',

    [ValidateSet('userdata', 'unixnu')]
    [string]$TargetPartition = 'userdata',

    [string]$Fastboot,
    [string]$Adb,
    [string]$Serial,

    [switch]$Stock,
    [switch]$EraseUserdata,
    [switch]$SetActive,
    [switch]$NoReboot,
    [switch]$RebootBootloader,
    [switch]$DryRun,
    [switch]$ProbeDevice,
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch {}

$BootPartitionBytes = [int64]0x6000000  # 96 MiB
$MinUserdataBytes   = [int64]90GB
$ExpectedProduct    = 'pineapple'

function Write-Info([string]$Msg) { Write-Host "[INFO] $Msg" -ForegroundColor Cyan }
function Write-Ok([string]$Msg)   { Write-Host "[ OK ] $Msg" -ForegroundColor Green }
function Write-Warn([string]$Msg) { Write-Host "[WARN] $Msg" -ForegroundColor Yellow }
function Stop-Fail([string]$Msg)  { Write-Host "[FAIL] $Msg" -ForegroundColor Red; exit 1 }

function Resolve-Tool([string]$Name, [string]$Explicit) {
    if ($Explicit) {
        if (-not (Test-Path -LiteralPath $Explicit)) { Stop-Fail "Specified $Name not found: $Explicit" }
        return (Resolve-Path -LiteralPath $Explicit).Path
    }
    $exe = "$Name.exe"
    $candidates = @(
        (Join-Path $PSScriptRoot "platform-tools\$exe"),
        (Join-Path (Split-Path $PSScriptRoot -Parent) "platform-tools\$exe"),
        (Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) "platform-tools\$exe"),
        (Join-Path (Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent) "tools\platform-tools\$exe")
    )
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) { return (Resolve-Path -LiteralPath $c).Path }
    }
    $cmd = Get-Command $exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    Stop-Fail "Cannot find $exe in PATH or platform-tools\. Install Android Platform-Tools or pass -$Name <path>."
}

function Invoke-External([string]$Exe, [string[]]$Arguments) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $lines = @(& $Exe @Arguments 2>&1 | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    $ErrorActionPreference = $old
    return @{ Code = $code; Text = ($lines -join "`n") }
}

function Get-Sha256Hex([string]$FilePath) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $fs = [IO.File]::OpenRead($FilePath)
    try {
        $bytes = $sha.ComputeHash($fs)
        return ([BitConverter]::ToString($bytes).Replace('-', '').ToLower())
    } finally {
        $fs.Close()
        $sha.Dispose()
    }
}

function Find-SidecarSha256([string]$Path) {
    $cands = @(
        ([IO.Path]::ChangeExtension($Path, '.sha256')),
        ($Path + '.sha256')
    )
    foreach ($c in $cands) {
        if (Test-Path -LiteralPath $c) {
            $content = Get-Content -LiteralPath $c -Raw -ErrorAction SilentlyContinue
            $m = [regex]::Match($content, '\b([0-9a-fA-F]{64})\b')
            if ($m.Success) {
                return @{ File = (Split-Path $c -Leaf); Hash = $m.Groups[1].Value.ToLower() }
            }
        }
    }
    return $null
}

function Test-BootImage([string]$Path, [string]$ExpectedHash, [switch]$IsStock) {
    if (-not $Path) { Stop-Fail "Missing required -Image path." }
    if (-not (Test-Path -LiteralPath $Path)) { Stop-Fail "Boot image not found: $Path" }
    $item = Get-Item -LiteralPath $Path
    if ($IsStock) {
        if ($item.Length -lt 4096 -or $item.Length -gt $BootPartitionBytes) {
            Stop-Fail "Stock boot image size invalid: $($item.Length) bytes (expected 4096..$BootPartitionBytes)."
        }
    } else {
        if ($item.Length -ne $BootPartitionBytes) {
            Stop-Fail "Boot image must be exactly 96 MiB ($BootPartitionBytes bytes) with AVB footer; got $($item.Length) bytes."
        }
    }

    $fs = [IO.File]::OpenRead($item.FullName)
    try {
        $magic = New-Object byte[] 8
        $null = $fs.Read($magic, 0, 8)
        if ([Text.Encoding]::ASCII.GetString($magic) -ne 'ANDROID!') {
            Stop-Fail "$($item.Name): missing ANDROID! boot header magic."
        }
        $hasAvb = $false
        if ($item.Length -ge 64) {
            $null = $fs.Seek($item.Length - 64, [IO.SeekOrigin]::Begin)
            $avb = New-Object byte[] 4
            $null = $fs.Read($avb, 0, 4)
            $hasAvb = ([Text.Encoding]::ASCII.GetString($avb) -eq 'AVBf')
        }
        if (-not $IsStock -and -not $hasAvb) {
            Stop-Fail "$($item.Name): missing AVB footer ('AVBf'). Flashing an unsealed boot image can mark the slot unbootable."
        }
        if ($IsStock) {
            # Guard against accidentally flashing an iOS XNUP boot image as stock boot
            $null = $fs.Seek(8, [IO.SeekOrigin]::Begin)
            $kszBytes = New-Object byte[] 4
            $null = $fs.Read($kszBytes, 0, 4)
            $ksz = [BitConverter]::ToUInt32($kszBytes, 0)
            if ($ksz -gt 0 -and (0x1000 + $ksz) -le $item.Length) {
                $null = $fs.Seek(0x1000, [IO.SeekOrigin]::Begin)
                $gzBuf = New-Object byte[] $ksz
                $null = $fs.Read($gzBuf, 0, $ksz)
                if ($gzBuf.Length -ge 2 -and $gzBuf[0] -eq 0x1f -and $gzBuf[1] -eq 0x8b) {
                    $ms = New-Object IO.MemoryStream(,$gzBuf)
                    $gz = New-Object IO.Compression.GZipStream($ms, [IO.Compression.CompressionMode]::Decompress)
                    $outMs = New-Object IO.MemoryStream
                    try {
                        $gz.CopyTo($outMs)
                        $rawText = [Text.Encoding]::ASCII.GetString($outMs.ToArray())
                        if ($rawText.IndexOf('XNUP') -ge 0) {
                            Stop-Fail "$($item.Name) contains an iOS XNUP payload — this is NOT a stock Flyme boot.img!"
                        }
                    } catch {
                        # Ignore trailing DTB after gzip stream if already decompressed
                    } finally {
                        $outMs.Dispose(); $gz.Dispose(); $ms.Dispose()
                    }
                }
            }
        }
    } finally {
        $fs.Close()
    }

    $actualHash = Get-Sha256Hex $item.FullName
    $shaSource = 'none'
    $targetHash = $null
    if ($ExpectedHash) {
        $targetHash = $ExpectedHash.Trim().ToLower()
        if ($targetHash -notmatch '^[0-9a-f]{64}$') { Stop-Fail "Invalid -Sha256 (expected 64 hex chars)." }
        $shaSource = '-Sha256'
    } else {
        $side = Find-SidecarSha256 $item.FullName
        if ($side) {
            $targetHash = $side.Hash
            $shaSource = $side.File
        }
    }

    if ($targetHash) {
        if ($actualHash -ne $targetHash) {
            Stop-Fail "SHA-256 mismatch for $($item.Name) ($shaSource):`n  expected: $targetHash`n  actual:   $actualHash"
        }
    }

    return @{
        Path        = $item.FullName
        Name        = $item.Name
        Size        = $item.Length
        HasAvb      = $hasAvb
        Sha256      = $actualHash
        ShaVerified = [bool]$targetHash
        ShaSource   = $shaSource
    }
}

function Test-SparseImage([string]$Path, [string]$Label, [string]$ExpectedHash) {
    if (-not $Path) { Stop-Fail "Missing required -$Label image path." }
    if (-not (Test-Path -LiteralPath $Path)) { Stop-Fail "$Label image not found: $Path" }
    $item = Get-Item -LiteralPath $Path
    $fs = [IO.File]::OpenRead($item.FullName)
    $magic = New-Object byte[] 4
    $null = $fs.Read($magic, 0, 4)
    $fs.Close()
    $isSparse = ($magic[0] -eq 0x3a -and $magic[1] -eq 0xff -and $magic[2] -eq 0x26 -and $magic[3] -eq 0xed)
    $actualHash = Get-Sha256Hex $item.FullName
    $targetHash = if ($ExpectedHash) { $ExpectedHash.Trim().ToLower() } else {
        $s = Find-SidecarSha256 $item.FullName; if ($s) { $s.Hash } else { $null }
    }
    if ($targetHash -and $actualHash -ne $targetHash) {
        Stop-Fail "SHA-256 mismatch for $($item.Name): expected $targetHash, got $actualHash"
    }
    return @{ Path = $item.FullName; Name = $item.Name; Size = $item.Length; IsSparse = $isSparse; Sha256 = $actualHash }
}

function Connect-Fastboot([string]$FbExe) {
    $getDevs = {
        $r = Invoke-External $FbExe @('devices')
        return @($r.Text -split "`n" | Where-Object { $_ -match '^\S+\s+fastboot\b' } | ForEach-Object { ($_ -split '\s+')[0] })
    }
    $devs = @(& $getDevs)
    if ($devs.Count -eq 0 -and $RebootBootloader) {
        $adbExe = Resolve-Tool 'adb' $Adb
        $r = Invoke-External $adbExe @('devices')
        if ($r.Text -match '\sunauthorized\b') { Stop-Fail 'ADB device unauthorized. Allow USB debugging on the phone first.' }
        $online = @($r.Text -split "`n" | Where-Object { $_ -match '^\S+\s+device\s*$' } | ForEach-Object { ($_ -split '\s+')[0] })
        if ($online.Count -gt 1) { Stop-Fail 'Multiple ADB devices connected; connect only one.' }
        if ($online.Count -eq 1) {
            Write-Info "Rebooting Android device $($online[0]) to fastboot..."
            $null = Invoke-External $adbExe @('-s', $online[0], 'reboot', 'bootloader')
            for ($i = 0; $i -lt 40 -and $devs.Count -eq 0; $i++) { Start-Sleep -Seconds 2; $devs = @(& $getDevs) }
        }
    }
    if ($devs.Count -eq 0) { Stop-Fail 'No fastboot device found. Hold Volume-Down + Power while powered off (or use -RebootBootloader).' }
    if ($Serial) {
        if ($devs -notcontains $Serial) { Stop-Fail "Requested serial '$Serial' not found in fastboot devices." }
        return $Serial
    }
    if ($devs.Count -gt 1) { Stop-Fail "Multiple fastboot devices found ($($devs -join ', ')); connect only one or pass -Serial." }
    return $devs[0]
}

function Get-FbVar([string]$FbExe, [string]$DevSerial, [string]$Name, [switch]$Optional) {
    $r = Invoke-External $FbExe @('-s', $DevSerial, 'getvar', $Name)
    $m = [regex]::Match($r.Text, [regex]::Escape($Name) + ':\s*(\S+)')
    if ($r.Code -ne 0 -or -not $m.Success) {
        if ($Optional) { return $null }
        Stop-Fail "Failed to read fastboot variable '$Name': $($r.Text.Trim())"
    }
    return $m.Groups[1].Value
}

function Invoke-FbWrite([string]$FbExe, [string]$DevSerial, [string[]]$Arguments) {
    $cmdLine = "$FbExe -s $DevSerial " + ($Arguments -join ' ')
    if ($DryRun) {
        Write-Host "[DRY-RUN] $cmdLine" -ForegroundColor Magenta
        return
    }
    Write-Info "Running: fastboot $($Arguments -join ' ')"
    $r = Invoke-External $FbExe (@('-s', $DevSerial) + $Arguments)
    if ($r.Text) { Write-Host $r.Text }
    if ($r.Code -ne 0) { Stop-Fail "fastboot failed (exit $($r.Code)). Do NOT reboot until fixed." }
}

function Confirm-Action([string]$Prompt, [string]$Token) {
    if ($Yes) { Write-Warn "Confirmation skipped via -Yes."; return }
    if ((Read-Host "$Prompt [$Token]") -cne $Token) { Stop-Fail 'Cancelled by user. Nothing was written.' }
}

switch ($Action) {
    'verify' {
        $res = Test-BootImage $Image $Sha256 -IsStock:$Stock
        Write-Ok "Boot image valid: $($res.Path)"
        Write-Host ("  Size:       {0:N0} bytes ({1:N2} MiB)" -f $res.Size, ($res.Size / 1MB))
        Write-Host ("  AVB footer: {0}" -f ($(if ($res.HasAvb) { 'present (AVBf)' } else { 'absent' })))
        Write-Host "  SHA-256:    $($res.Sha256)"
        if ($res.ShaVerified) { Write-Ok "SHA-256 matched ($($res.ShaSource))" } else { Write-Warn 'No .sha256 sidecar or -Sha256 provided.' }
        if ($SystemImage) { $s = Test-SparseImage $SystemImage 'SystemImage' $SystemSha256; Write-Ok "System image valid: $($s.Name) (sparse=$($s.IsSparse))" }
        if ($DataImage)   { $d = Test-SparseImage $DataImage   'DataImage'   $DataSha256;   Write-Ok "Data image valid:   $($d.Name) (sparse=$($d.IsSparse))" }
        exit 0
    }
    'info' {
        $fbExe = Resolve-Tool 'fastboot' $Fastboot
        $ser = Connect-Fastboot $fbExe
        Write-Ok "Connected fastboot device: $ser"
        foreach ($v in @('product','unlocked','current-slot','slot-unbootable:a','slot-unbootable:b','partition-size:boot_a','partition-size:boot_b','partition-size:userdata','partition-size:unixnu')) {
            $val = Get-FbVar $fbExe $ser $v -Optional
            if ($null -eq $val) { Write-Host ("  {0,-24}: (not present)" -f $v) }
            else { Write-Host ("  {0,-24}: {1}" -f $v, $val) }
        }
        exit 0
    }
    'boot' {
        $res = Test-BootImage $Image $Sha256
        Write-Ok "Verified 96 MiB AVB-sealed boot image: $($res.Name) ($($res.Sha256.Substring(0,16))...)"
        $fbExe = 'fastboot'; $ser = if ($Serial) { $Serial } else { '<serial>' }; $targetSlot = if ($Slot -eq 'current') { 'b' } else { $Slot }
        if (-not $DryRun -or $ProbeDevice) {
            $fbExe = Resolve-Tool 'fastboot' $Fastboot
            $ser = Connect-Fastboot $fbExe
            if ((Get-FbVar $fbExe $ser 'product') -ne $ExpectedProduct) { Stop-Fail "Unsupported product (need $ExpectedProduct / Meizu 21)." }
            if ((Get-FbVar $fbExe $ser 'unlocked').ToLower() -ne 'yes') { Stop-Fail 'Bootloader is not unlocked.' }
            $cur = (Get-FbVar $fbExe $ser 'current-slot').TrimStart('_').ToLower()
            $targetSlot = if ($Slot -eq 'current') { $cur } else { $Slot }
            $bSz = [Convert]::ToInt64((Get-FbVar $fbExe $ser "partition-size:boot_$targetSlot"), 16)
            if ($bSz -ne $BootPartitionBytes) { Stop-Fail "boot_$targetSlot partition size mismatch." }
            Write-Ok "Device ready: serial=$ser current-slot=$cur"
        }
        $bootPart = "boot_$targetSlot"
        Write-Host "`n--- Flash Plan (boot-only; userdata/unixnu untouched) ---"
        Write-Host "  Partition: $bootPart"
        Write-Host "  Image:     $($res.Path)"
        Write-Host "  SHA-256:   $($res.Sha256)"
        if ($targetSlot -eq 'a') { Write-Warn "Slot 'a' is normally stock Android; only slot 'b' is tested for iOS 16.5." }
        if (-not $DryRun) { Confirm-Action "Flash $bootPart with $($res.Name)? Type uppercase YES" 'YES' }
        Invoke-FbWrite $fbExe $ser @('flash', $bootPart, $res.Path)
        if ($SetActive) {
            Invoke-FbWrite $fbExe $ser @('set_active', $targetSlot)
            if (-not $DryRun -and (Get-FbVar $fbExe $ser "slot-unbootable:$targetSlot" -Optional) -ne 'no') {
                Stop-Fail "Slot $targetSlot still marked unbootable; NOT rebooting."
            }
        }
        if (-not $NoReboot) { Invoke-FbWrite $fbExe $ser @('reboot') }
        Write-Ok ($(if ($DryRun) { 'Dry-run complete. No writes performed.' } else { "Flashed $bootPart successfully." }))
        exit 0
    }
    'full' {
        $b = Test-BootImage $Image $Sha256
        $s = Test-SparseImage $SystemImage 'SystemImage' $SystemSha256
        $d = Test-SparseImage $DataImage   'DataImage'   $DataSha256
        Write-Ok "Verified boot/system/data images."
        $fbExe = 'fastboot'; $ser = if ($Serial) { $Serial } else { '<serial>' }; $targetSlot = if ($Slot -eq 'current') { 'b' } else { $Slot }
        if (-not $DryRun -or $ProbeDevice) {
            $fbExe = Resolve-Tool 'fastboot' $Fastboot
            $ser = Connect-Fastboot $fbExe
            if ((Get-FbVar $fbExe $ser 'product') -ne $ExpectedProduct) { Stop-Fail "Unsupported product (need $ExpectedProduct)." }
            if ((Get-FbVar $fbExe $ser 'unlocked').ToLower() -ne 'yes') { Stop-Fail 'Bootloader is not unlocked.' }
            $cur = (Get-FbVar $fbExe $ser 'current-slot').TrimStart('_').ToLower()
            $targetSlot = if ($Slot -eq 'current') { $cur } else { $Slot }
            $bSz = [Convert]::ToInt64((Get-FbVar $fbExe $ser "partition-size:boot_$targetSlot"), 16)
            if ($bSz -ne $BootPartitionBytes) { Stop-Fail "boot_$targetSlot size mismatch." }
            $pSz = [Convert]::ToInt64((Get-FbVar $fbExe $ser "partition-size:$TargetPartition"), 16)
            if ($pSz -lt $MinUserdataBytes) { Stop-Fail "$TargetPartition is smaller than 90 GiB." }
        }
        $bootPart = "boot_$targetSlot"
        Write-Host "`n==================== DESTRUCTIVE FULL FLASH ====================" -ForegroundColor Red
        Write-Host "  THIS WILL ERASE '$TargetPartition' AND ALL DATA INSIDE IT!" -ForegroundColor Red
        Write-Host "  Back up your stock boot.img BEFORE flashing." -ForegroundColor Yellow
        Write-Host "  Target: $TargetPartition + $bootPart"
        Write-Host "================================================================`n" -ForegroundColor Red
        if (-not $DryRun) { Confirm-Action "Erase '$TargetPartition' and flash full iOS 16.5? Type ERASE-AND-FLASH" 'ERASE-AND-FLASH' }
        Invoke-FbWrite $fbExe $ser @('erase', $TargetPartition)
        Invoke-FbWrite $fbExe $ser @('flash', $TargetPartition, $s.Path)
        Invoke-FbWrite $fbExe $ser @('flash', $TargetPartition, $d.Path)
        Invoke-FbWrite $fbExe $ser @('flash', $bootPart, $b.Path)
        Invoke-FbWrite $fbExe $ser @('set_active', $targetSlot)
        if (-not $DryRun -and (Get-FbVar $fbExe $ser "slot-unbootable:$targetSlot" -Optional) -ne 'no') {
            Stop-Fail "Slot $targetSlot still marked unbootable; NOT rebooting."
        }
        if (-not $NoReboot) { Invoke-FbWrite $fbExe $ser @('reboot') }
        Write-Ok ($(if ($DryRun) { 'Dry-run complete. No writes performed.' } else { 'Full flash complete.' }))
        exit 0
    }
    'rollback' {
        $res = Test-BootImage $Image $Sha256 -IsStock:$Stock
        Write-Ok "Rollback image valid: $($res.Name) ($($res.Sha256.Substring(0,16))...)"
        $fbExe = 'fastboot'; $ser = if ($Serial) { $Serial } else { '<serial>' }; $targetSlot = if ($Slot -eq 'current') { 'b' } else { $Slot }
        if (-not $DryRun -or $ProbeDevice) {
            $fbExe = Resolve-Tool 'fastboot' $Fastboot
            $ser = Connect-Fastboot $fbExe
            if ((Get-FbVar $fbExe $ser 'product') -ne $ExpectedProduct) { Stop-Fail "Unsupported product." }
            if ((Get-FbVar $fbExe $ser 'unlocked').ToLower() -ne 'yes') { Stop-Fail 'Bootloader is not unlocked.' }
            $cur = (Get-FbVar $fbExe $ser 'current-slot').TrimStart('_').ToLower()
            $targetSlot = if ($Slot -eq 'current') { $cur } else { $Slot }
        }
        $bootPart = "boot_$targetSlot"
        if (-not $DryRun) { Confirm-Action "Restore $bootPart from $($res.Name)? Type uppercase YES" 'YES' }
        Invoke-FbWrite $fbExe $ser @('flash', $bootPart, $res.Path)
        Invoke-FbWrite $fbExe $ser @('set_active', $targetSlot)
        if ($EraseUserdata) {
            if (-not $DryRun) { Confirm-Action 'ALSO erase userdata? Type uppercase ERASE' 'ERASE' }
            Invoke-FbWrite $fbExe $ser @('erase', 'userdata')
        }
        if (-not $NoReboot) { Invoke-FbWrite $fbExe $ser @('reboot') }
        Write-Ok ($(if ($DryRun) { 'Dry-run complete. No writes performed.' } else { "Rollback written to $bootPart." }))
        exit 0
    }
}
