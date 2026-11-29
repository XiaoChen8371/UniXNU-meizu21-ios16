# 还原 boot: 把你自己备份的原厂 boot.img (放在 stock 文件夹) 写回当前活动槽。
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch {}
$Here = $PSScriptRoot
$Stock = Join-Path $Here 'stock\boot.img'
$OwnBootHash = '72e207a84d5937eb866cdd7ea31871cc6ad3f4a9b6331811d458016b95157363'
$BootSize = 0x6000000
$Fastboot = Join-Path $Here 'platform-tools\fastboot.exe'

function Stop-Restore([string]$Message) {
    Write-Host ''
    Write-Host $Message -ForegroundColor Red
    exit 1
}
function Invoke-Tool([string[]]$Arguments) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $lines = @(& $Fastboot @Arguments 2>&1 | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    $ErrorActionPreference = $old
    return @{ Code = $code; Text = ($lines -join "`n") }
}

if (-not (Test-Path -LiteralPath $Fastboot)) { Stop-Restore '缺少 platform-tools\fastboot.exe, 请完整解压刷机包。' }
$devices = @((Invoke-Tool @('devices')).Text -split "`n" | Where-Object { $_ -match '^\S+\s+fastboot' })
if ($devices.Count -eq 0) { Stop-Restore '没有发现 fastboot 设备。请让手机进入 fastboot (关机后按住音量下 + 电源)。' }
if ($devices.Count -gt 1) { Stop-Restore '发现多台 fastboot 设备, 请只连接要还原的这一台。' }
$Serial = ($devices[0] -split '\s+')[0]
if (-not (Test-Path -LiteralPath $Stock)) { Stop-Restore '没有找到 stock\boot.img。请把与手机系统版本一致的原厂 boot.img 放进本目录的 stock 文件夹。' }

# 镜像检查
$item = Get-Item -LiteralPath $Stock
if ($item.Length -lt 4096 -or $item.Length -gt $BootSize) { Stop-Restore 'stock\boot.img 大小不对, 没有写入任何内容。' }
$stream = [IO.File]::OpenRead($item.FullName)
$magic = New-Object byte[] 8
$null = $stream.Read($magic, 0, 8)
$stream.Close()
if ([Text.Encoding]::ASCII.GetString($magic) -ne 'ANDROID!') { Stop-Restore 'stock\boot.img 不是 boot 镜像, 没有写入任何内容。' }
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $item.FullName).Hash.ToLower() -in @($OwnBootHash, 'ad8177d51e79e767f20e87c2ef58d98a5fba1ac38ed2b7fc7016fa5d9290d98c')) { Stop-Restore '这是本系统的启动镜像, 不是原厂 boot.img, 没有写入任何内容。' }

$cur = Invoke-Tool @('-s', $Serial, 'getvar', 'current-slot')
$slot = ([regex]::Match($cur.Text, 'current-slot:\s*_?([ab])')).Groups[1].Value
if (-not $slot) { Stop-Restore '读不到当前槽位, 没有写入任何内容。' }

Write-Host "设备: $Serial"
Write-Host ''
Write-Host "将把 stock\boot.img 写入 boot_$slot 。请确认它来自与手机系统版本一致的官方固件。" -ForegroundColor Yellow
if ((Read-Host '确认请输入大写 YES') -cne 'YES') { Stop-Restore '已取消, 没有写入任何内容。' }

function Invoke-Fastboot([string[]]$Arguments) {
    Write-Host ('fastboot ' + ($Arguments -join ' '))
    $r = Invoke-Tool (@('-s', $Serial) + $Arguments)
    Write-Host $r.Text
    if ($r.Code -ne 0) { Stop-Restore "fastboot 执行失败 (代码 $($r.Code)), 已停止。" }
}
Invoke-Fastboot @('flash', "boot_$slot", $item.FullName)
Invoke-Fastboot @('set_active', $slot)

Write-Host ''
Write-Host 'boot 已还原。刷本系统时安卓数据已被清除, 安卓需要清空 userdata 后重新初始化才能正常开机。' -ForegroundColor Yellow
Write-Host '清空会删除 userdata 里现有的全部内容 (包括本系统和它的数据)。'
if ((Read-Host '现在清空 userdata 请输入大写 ERASE, 直接回车则跳过') -ceq 'ERASE') { Invoke-Fastboot @('erase', 'userdata') }
Invoke-Fastboot @('reboot')
Write-Host '完成, 手机正在重启。如果安卓停在恢复模式, 请选择清除数据。' -ForegroundColor Green
