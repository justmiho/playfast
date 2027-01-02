# 在模拟的坏网络下跑回环，看传输的表现。
# 冗余包（FEC）默认按量到的丢包率自动加；要定死比例（0 = 关掉）用 -Fec，或者先设 $env:PF_FEC。
# 参考帧窗口默认由编码器定（12）；-RefWindow 1 = 不留旧帧，丢了帧只能发关键帧（对比用）。
#
# 用法：pwsh net_sim.ps1 [-Seconds 10] [-Pattern stress] [-Sims 'loss=0.1','loss=1'] [-RefWindow 1] [-Fec 0]
#                        [-Codec h264] [-Full] [-BuildDir out\build\win-release]
#   -Full  把 loopback_smoke 的输出全部打出来（默认只挑要看的几行）。
param(
    [int]$Seconds = 10,
    [string]$Pattern = 'stress',
    [string[]]$Sims = @('', 'loss=0.1', 'loss=1', 'loss=5', 'jitter=5', 'dup=5', 'delay=20,jitter=10,loss=1',
                        'delay=15,outage=60,period=2000'),
    [int]$RefWindow = 0,
    [int]$Fec = -1,
    [string]$Codec = '',
    [switch]$Full,
    [string]$BuildDir = (Join-Path $PSScriptRoot '..\out\build\win-release')
)
$ErrorActionPreference = 'Stop'
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$bin = Join-Path $BuildDir 'bin'
$env:PATH = "$bin;$BuildDir\vcpkg_installed\x64-windows\bin;$env:PATH"
$savedSim = $env:PF_NET_SIM
$failures = 0
$savedWindow = $env:PF_REF_WINDOW
$savedFec = $env:PF_FEC
if ($RefWindow -gt 0) { $env:PF_REF_WINDOW = "$RefWindow" }
if ($Fec -ge 0) { $env:PF_FEC = "$Fec" }
$arguments = @('--seconds', $Seconds, '--pattern', $Pattern)
if ($Codec -ne '') { $arguments += @('--codec', $Codec) }
foreach ($sim in $Sims) {
    $env:PF_NET_SIM = $sim
    $out = "$env:TEMP\pf_sim.log"
    $p = Start-Process -FilePath "$bin\loopback_smoke.exe" -ArgumentList $arguments -RedirectStandardOutput $out -RedirectStandardError "$out.err" -PassThru -WindowStyle Hidden
    $p.WaitForExit()
    if ($p.ExitCode -ne 0) { $failures++ }
    "=== PF_NET_SIM='$sim' PF_REF_WINDOW='$env:PF_REF_WINDOW' PF_FEC='$env:PF_FEC' pattern=$Pattern exit=$($p.ExitCode)"
    if ($Full) {
        Get-Content "$out.err"
        Get-Content $out
    } else {
        Get-Content $out | Select-String -Pattern 'frames in|^transport|recovered by FEC|frame size|encoded -> received|received -> decoded|present -> decoded|FAILED'
        Get-Content "$out.err" | Select-String -Pattern 'PF_NET_SIM saw|host: sent|of those keyframes|reference window|reference pictures|error|warning' |
            Where-Object { $_ -notmatch 'PF_NET_SIM is set|PF_REF_WINDOW is set|PF_FEC is set' }
    }
}
$env:PF_NET_SIM = $savedSim
$env:PF_REF_WINDOW = $savedWindow
$env:PF_FEC = $savedFec
if ($failures -ne 0) { exit 1 }
