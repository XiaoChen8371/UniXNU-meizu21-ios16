# Meizu 21 一键刷机脚本 (D447)
# 刷到当前活动槽, 不切换槽位。写入: userdata (系统镜像 + 数据镜像) 和当前槽的 boot。
# 不写分区表和 super。本脚本不备份 boot, 刷机前请自行备份好原厂 boot.img。
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch {}
$Here = $PSScriptRoot
$BootSize = 0x6000000

$Files = [ordered]@{
    'boot.img'   = '72e207a84d5937eb866cdd7ea31871cc6ad3f4a9b6331811d458016b95157363'
    'system.img' = 'f1da4ca64beacbd6e72d24e798f75c91d5d3036143b8435837c77a974f1680ee'
    'data.img'   = 'b75c7b0bec7b157382436d3f81657f49c5581943561a6b14f6a53aeb195e195d'
}

function Stop-Flash([string]$Message) {
    Write-Host ''
    Write-Host $Message -ForegroundColor Red
    exit 1
}

# 运行外部程序, 返回 @{Code; Text}
function Invoke-Tool([string]$Exe, [string[]]$Arguments) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $lines = @(& $Exe @Arguments 2>&1 | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    $ErrorActionPreference = $old
    return @{ Code = $code; Text = ($lines -join "`n") }
}

# 1. 工具 (使用本目录自带的)
$Fastboot = Join-Path $Here 'platform-tools\fastboot.exe'
$Adb = Join-Path $Here 'platform-tools\adb.exe'
if (-not (Test-Path -LiteralPath $Fastboot)) { Stop-Flash '缺少 platform-tools\fastboot.exe, 请完整解压刷机包。' }
if (-not (Test-Path -LiteralPath $Adb)) { Stop-Flash '缺少 platform-tools\adb.exe, 请完整解压刷机包。' }

# 2. 文件校验
foreach ($name in $Files.Keys) {
    $path = Join-Path $Here $name
    if (-not (Test-Path -LiteralPath $path)) { Stop-Flash "缺少文件: $name" }
    Write-Host "校验 $name ..."
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLower() -ne $Files[$name]) { Stop-Flash "$name 校验失败, 文件损坏或被修改。没有写入任何内容。" }
}

function Get-FastbootDevices {
    $r = Invoke-Tool $Fastboot @('devices')
    return @($r.Text -split "`n" | Where-Object { $_ -match '^\S+\s+fastboot' })
}

# 3. 安卓正在运行且开了 USB 调试时, 自动重启到 fastboot
if (@(Get-FastbootDevices).Count -eq 0) {
    $r = Invoke-Tool $Adb @('devices')
    $online = @($r.Text -split "`n" | Where-Object { $_ -match '^\S+\s+device\s*$' })
    if ($r.Text -match '\sunauthorized') { Stop-Flash '手机上还没有允许 USB 调试。请在手机上点「允许」后重新运行。' }
    if ($online.Count -gt 1) { Stop-Flash '发现多台设备, 请只连接要刷机的这一台。' }
    if ($online.Count -eq 0) { Stop-Flash '没有发现设备。请让手机进入 fastboot (关机后按住音量下 + 电源)。' }
    Write-Host '重启到 fastboot ...'
    $null = Invoke-Tool $Adb @('-s', (($online[0] -split '\s+')[0]), 'reboot', 'bootloader')
    for ($i = 0; $i -lt 40 -and @(Get-FastbootDevices).Count -eq 0; $i++) { Start-Sleep -Seconds 2 }
}

# 4. 设备检查
$devices = @(Get-FastbootDevices)
if ($devices.Count -eq 0) { Stop-Flash '没有发现 fastboot 设备。请检查驱动和数据线。' }
if ($devices.Count -gt 1) { Stop-Flash '发现多台 fastboot 设备, 请只连接要刷机的这一台。' }
$Serial = ($devices[0] -split '\s+')[0]

function Invoke-Fastboot([string[]]$Arguments) {
    Write-Host ('fastboot ' + ($Arguments -join ' '))
    $r = Invoke-Tool $Fastboot (@('-s', $Serial) + $Arguments)
    Write-Host $r.Text
    if ($r.Code -ne 0) { Stop-Flash "fastboot 执行失败 (代码 $($r.Code)), 已停止。请不要重启手机, 排除问题后重新运行本脚本。" }
    return $r.Text
}
function Get-Var([string]$Name) {
    $text = Invoke-Fastboot @('getvar', $Name)
    $m = [regex]::Match($text, [regex]::Escape($Name) + ':\s*(\S+)')
    if (-not $m.Success) { Stop-Flash "读不到设备变量 $Name 。" }
    return $m.Groups[1].Value
}

if ((Get-Var 'product') -ne 'pineapple') { Stop-Flash '设备平台不符 (需要骁龙 8 Gen 3, 魅族 21)。' }
if ((Get-Var 'unlocked') -ne 'yes') { Stop-Flash 'Bootloader 未解锁。' }
$slot = (Get-Var 'current-slot').TrimStart('_')
if ($slot -cne 'a' -and $slot -cne 'b') { Stop-Flash "当前槽位无法识别: $slot" }
$bootPart = "boot_$slot"
if ([Convert]::ToInt64((Get-Var "partition-size:$bootPart"), 16) -ne $BootSize) { Stop-Flash "$bootPart 分区大小不符, 这不是支持的机型。" }
if ([Convert]::ToInt64((Get-Var 'partition-size:userdata'), 16) -lt 90GB) { Stop-Flash 'userdata 分区小于 90 GB, 放不下系统和数据。' }

# 5. 确认
Write-Host ''
Write-Host '============================ 警 告 ============================' -ForegroundColor Yellow
Write-Host ' 本次刷机会清除手机里原安卓系统的全部数据!' -ForegroundColor Red
Write-Host ' 照片、聊天记录、应用、内部存储里的文件都会永久丢失, 无法恢复。' -ForegroundColor Red
Write-Host ' 如果手机里已经装过本系统, 它的数据同样会被清除。' -ForegroundColor Red
Write-Host ' 本包只在一台刷有 Flyme 12.6.0.0A 固件、b 槽启动的魅族 21 上测试过。' -ForegroundColor Yellow
Write-Host '===============================================================' -ForegroundColor Yellow
Write-Host "设备序列号: $Serial   将写入当前槽: $bootPart (不切换槽位)"
if ($slot -eq 'a') { Write-Host 'a 槽启动本系统没有测试过。' -ForegroundColor Yellow }
Write-Host ''
Write-Host '!!! 刷机前必须备份好原厂 boot.img !!!' -ForegroundColor Red
Write-Host ' 本脚本不会备份, 手机里的 boot 也无法用 fastboot 读出来。' -ForegroundColor Yellow
Write-Host ' 请从与手机当前系统版本一致的官方固件里取出原厂 boot.img, 保存好。' -ForegroundColor Yellow
Write-Host ' 以后还原时, 把它放到本目录的 stock 文件夹, 运行「还原boot.ps1」。' -ForegroundColor Yellow
Write-Host ' 不要用本包根目录的 boot.img 当原厂备份, 它是本系统的启动镜像。' -ForegroundColor Yellow
Write-Host ' 还没备份的话, 请直接回车取消, 备份好再运行。' -ForegroundColor Yellow
Write-Host ''
if ((Read-Host '确认清除全部数据并刷机, 请输入大写 YES') -cne 'YES') { Stop-Flash '已取消, 没有写入任何内容。' }

# 6. 刷写
Write-Host ''
Write-Host '正在清除 userdata ...'
$null = Invoke-Fastboot @('erase', 'userdata')
Write-Host '正在写入系统镜像 (约 5.2 GB, 需要几分钟, 不要拔线) ...'
$null = Invoke-Fastboot @('flash', 'userdata', (Join-Path $Here 'system.img'))
Write-Host '正在写入数据分区镜像 ...'
$null = Invoke-Fastboot @('flash', 'userdata', (Join-Path $Here 'data.img'))
Write-Host "正在写入启动镜像到 $bootPart ..."
$null = Invoke-Fastboot @('flash', $bootPart, (Join-Path $Here 'boot.img'))
# 槽位不变; 这一步只是重置当前槽的启动重试计数
$null = Invoke-Fastboot @('set_active', $slot)
if ((Get-Var "slot-unbootable:$slot") -ne 'no') { Stop-Flash "$slot 槽仍被标记为不可启动, 已停止, 没有重启。" }
$null = Invoke-Fastboot @('reboot')
Write-Host ''
Write-Host '刷机完成。手机正在重启, 开机时会显示滚动日志和 MEIZU 21 画面, 请耐心等待。开不了机时请拍下屏幕最后一屏。' -ForegroundColor Green
