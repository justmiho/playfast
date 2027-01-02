# 两个进程的连通与 QUIC 控制面测试。用法：pwsh two_process.ps1 [-BuildDir out\build\win-release] [-LanAddress 192.168.1.12]
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '..\out\build\win-release'),
    [string]$LanAddress
)
$ErrorActionPreference = 'Stop'
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$bin = Join-Path $BuildDir 'bin'
$env:PATH = "$bin;$BuildDir\vcpkg_installed\x64-windows\bin;$env:PATH"
$tmp = $env:TEMP
$dataDir = Join-Path $tmp 'pf_two_process_identity'
$testCode = 'Ab12Cd34'
$wrongCode = 'Wrong999'
$failures = 0

function Assert-Exit([string]$Name, [int]$Actual, [int]$Expected) {
    if ($Actual -ne $Expected) {
        "FAIL [$Name]: expected exit=$Expected, got exit=$Actual"
        $script:failures++
    }
}

function Start-Host([string[]]$HostArgs, [string]$Log) {
    $all = @('host', '--no-inject', '--data-dir', ('"' + $dataDir + '"')) + $HostArgs
    Start-Process -FilePath "$bin\playfast.exe" -ArgumentList $all -RedirectStandardError $Log -PassThru -WindowStyle Hidden
}
function Run-Smoke([string[]]$SmokeArgs, [string]$Log) {
    $p = Start-Process -FilePath "$bin\loopback_smoke.exe" -ArgumentList $SmokeArgs -RedirectStandardOutput $Log -RedirectStandardError "$Log.err" -PassThru -WindowStyle Hidden
    $p.WaitForExit()
    $p.ExitCode
}

$lan = $LanAddress
if (-not $lan) {
    $physical = (Get-NetAdapter -Physical | Where-Object Status -eq 'Up').InterfaceIndex
    $lan = (Get-NetIPAddress -AddressFamily IPv4 | Where-Object {
        $_.InterfaceIndex -in $physical -and $_.AddressState -eq 'Preferred' -and
        -not $_.SkipAsSource -and $_.IPAddress -notlike '169.254.*' -and $_.IPAddress -notlike '127.*'
    } | Select-Object -First 1).IPAddress
    if (-not $lan) { throw 'No active physical LAN adapter with IPv4. Specify -LanAddress explicitly.' }
}
[ipaddress]$address = $null
if (-not [ipaddress]::TryParse($lan, [ref]$address) -or $address.AddressFamily -ne 'InterNetwork') {
    throw 'Expected an IPv4 address for -LanAddress.'
}
"LAN address of this machine: $lan"

"=== A. host on 0.0.0.0, client connects through LAN IP with QUIC + SPAKE2 + auto codec, 6 s"
$h = Start-Host @('--bind', '0.0.0.0', '--allow', $lan, '--port', '36901', '--code', $testCode, '--duration', '12') "$tmp\pf_a_host.log"
Start-Sleep -Seconds 2
$code = Run-Smoke @('--connect', "${lan}:36901", '--code', $testCode, '--seconds', '6') "$tmp\pf_a.log"
"exit=$code"
Assert-Exit 'A' $code 0
Get-Content "$tmp\pf_a.log" | Select-String -Pattern 'control:|frames in|transport|luma|encoded -> received|present -> decoded|FAILED|passed'
$h.WaitForExit()
Get-Content "$tmp\pf_a_host.log" | Select-String -Pattern 'ready on|device ID|access code|authenticated|disconnected|timed out|ignoring|exiting'

"=== B. client starts first, host comes up 2 s later"
$job = Start-Process -FilePath "$bin\loopback_smoke.exe" -ArgumentList @('--connect', '127.0.0.1:36902', '--code', $testCode, '--seconds', '8') -RedirectStandardOutput "$tmp\pf_b.log" -RedirectStandardError "$tmp\pf_b.log.err" -PassThru -WindowStyle Hidden
Start-Sleep -Seconds 2
$h = Start-Host @('--port', '36902', '--code', $testCode, '--duration', '9') "$tmp\pf_b_host.log"
$job.WaitForExit(); "exit=$($job.ExitCode)"
Assert-Exit 'B' $job.ExitCode 0
Get-Content "$tmp\pf_b.log" | Select-String -Pattern 'control:|frames in|transport|luma|FAILED|passed'
$h.WaitForExit()

"=== C. no host at all"
$sw = [Diagnostics.Stopwatch]::StartNew()
$code = Run-Smoke @('--connect', '127.0.0.1:36903', '--code', $testCode, '--seconds', '10') "$tmp\pf_c.log"
"exit=$code after $([int]$sw.Elapsed.TotalSeconds) s"
Assert-Exit 'C' $code 1
Get-Content "$tmp\pf_c.log" | Select-String -Pattern 'FAILED|passed'

"=== D. host is restarted in the middle of a session (auto QUIC + SPAKE2 reconnect)"
$h = Start-Host @('--port', '36904', '--code', $testCode, '--duration', '4') "$tmp\pf_d_host1.log"
Start-Sleep -Seconds 1
$job = Start-Process -FilePath "$bin\loopback_smoke.exe" -ArgumentList @('--connect', '127.0.0.1:36904', '--code', $testCode, '--seconds', '12') -RedirectStandardOutput "$tmp\pf_d.log" -RedirectStandardError "$tmp\pf_d.log.err" -PassThru -WindowStyle Hidden
$h.WaitForExit()
Start-Sleep -Seconds 1
$h = Start-Host @('--port', '36904', '--code', $testCode, '--duration', '9') "$tmp\pf_d_host2.log"
$job.WaitForExit(); "exit=$($job.ExitCode)"
Assert-Exit 'D' $job.ExitCode 0
Get-Content "$tmp\pf_d.log" | Select-String -Pattern 'control:|frames in|transport|luma|FAILED|passed'
Get-Content "$tmp\pf_d.log.err" | Select-String -Pattern 'authenticated|re-authenticated|connection lost|stopped|decode failed'
$h.WaitForExit()
Get-Content "$tmp\pf_d_host2.log" | Select-String -Pattern 'authenticated|exiting'

"=== E. second client rejected immediately while busy; after graceful exit, third client connects immediately"
$h = Start-Host @('--port', '36905', '--code', $testCode, '--duration', '18') "$tmp\pf_e_host.log"
Start-Sleep -Seconds 1
$first = Start-Process -FilePath "$bin\loopback_smoke.exe" -ArgumentList @('--connect', '127.0.0.1:36905', '--code', $testCode, '--seconds', '6') -RedirectStandardOutput "$tmp\pf_e1.log" -RedirectStandardError "$tmp\pf_e1.log.err" -PassThru -WindowStyle Hidden
Start-Sleep -Seconds 2
$swBusy = [Diagnostics.Stopwatch]::StartNew()
$code2 = Run-Smoke @('--connect', '127.0.0.1:36905', '--code', $testCode, '--seconds', '7') "$tmp\pf_e2.log"
$busyMs = [int]$swBusy.ElapsedMilliseconds
$first.WaitForExit()
"first exit=$($first.ExitCode)  second (busy) exit=$code2 in ${busyMs} ms"
Assert-Exit 'E-first' $first.ExitCode 0
Assert-Exit 'E-busy' $code2 1
Get-Content "$tmp\pf_e1.log" | Select-String -Pattern 'frames in|FAILED|passed'
Get-Content "$tmp\pf_e2.log" | Select-String -Pattern 'FAILED|passed'
Start-Sleep -Milliseconds 500   # 优雅退出后立即释放，不必苦等 3 s 超时
$code3 = Run-Smoke @('--connect', '127.0.0.1:36905', '--code', $testCode, '--seconds', '4') "$tmp\pf_e3.log"
"third exit=$code3"
Assert-Exit 'E-third' $code3 0
Get-Content "$tmp\pf_e3.log" | Select-String -Pattern 'control:|frames in|luma|FAILED|passed'
$h.WaitForExit()
Get-Content "$tmp\pf_e_host.log" | Select-String -Pattern 'authenticated|disconnected|timed out|exiting'

"=== F. address filter: host only allows 10.255.255.1, client comes from 127.0.0.1"
$h = Start-Host @('--port', '36906', '--code', $testCode, '--allow', '10.255.255.1', '--duration', '8') "$tmp\pf_f_host.log"
Start-Sleep -Seconds 1
$code = Run-Smoke @('--connect', '127.0.0.1:36906', '--code', $testCode, '--seconds', '7') "$tmp\pf_f.log"
"exit=$code (should fail)"
Assert-Exit 'F' $code 1
Get-Content "$tmp\pf_f.log" | Select-String -Pattern 'FAILED|passed'
$h.WaitForExit()
Get-Content "$tmp\pf_f_host.log" | Select-String -Pattern 'ignoring|exiting'

"=== G. wrong access code: rejected immediately with PF_ERR_AUTH and 0 frames encoded"
$h = Start-Host @('--port', '36907', '--code', $testCode, '--duration', '6') "$tmp\pf_g_host.log"
Start-Sleep -Seconds 1
$swAuth = [Diagnostics.Stopwatch]::StartNew()
$code = Run-Smoke @('--connect', '127.0.0.1:36907', '--code', $wrongCode, '--seconds', '6') "$tmp\pf_g.log"
$authMs = [int]$swAuth.ElapsedMilliseconds
"exit=$code (should fail immediately) in ${authMs} ms"
Assert-Exit 'G' $code 1
Get-Content "$tmp\pf_g.log" | Select-String -Pattern 'FAILED|passed'
$h.WaitForExit()
Get-Content "$tmp\pf_g_host.log" | Select-String -Pattern 'authenticated|exiting'

"=== H. incompatible hardware codec (host forces H.264, client forces HEVC): rejected with PF_ERR_UNSUPPORTED"
$h = Start-Host @('--port', '36908', '--code', $testCode, '--codec', 'h264', '--duration', '6') "$tmp\pf_h_host.log"
Start-Sleep -Seconds 1
$swCodec = [Diagnostics.Stopwatch]::StartNew()
$code = Run-Smoke @('--connect', '127.0.0.1:36908', '--code', $testCode, '--codec', 'hevc', '--seconds', '6') "$tmp\pf_h.log"
$codecMs = [int]$swCodec.ElapsedMilliseconds
"exit=$code (should fail with unsupported) in ${codecMs} ms"
Assert-Exit 'H' $code 1
Get-Content "$tmp\pf_h.log" | Select-String -Pattern 'FAILED|passed'
$h.WaitForExit()
Get-Content "$tmp\pf_h_host.log" | Select-String -Pattern 'authenticated|exiting'

if ($failures -ne 0) {
    "TOTAL FAILURES: $failures"
    exit 1
}
"ALL TWO-PROCESS SCENARIOS PASSED"
exit 0
