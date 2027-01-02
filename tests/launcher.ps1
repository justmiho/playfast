# Windows launcher regression: pwsh -File tests/launcher.ps1 [-BuildDir out\build\win-release]
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '..\out\build\win-release'),
    [switch]$Isolated
)
$ErrorActionPreference = 'Stop'
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
$exe = Join-Path $BuildDir 'bin\playfast.exe'
if (-not $Isolated) {
    # Ctrl+C is broadcast to a whole console. Run the checks in a separate one.
    $child = Start-Process (Get-Process -Id $PID).Path -WindowStyle Hidden -PassThru -Wait -ArgumentList @(
        '-NoProfile', '-NonInteractive', '-File', ('"' + $PSCommandPath + '"'),
        '-BuildDir', ('"' + $BuildDir + '"'), '-Isolated'
    )
    if ($child.ExitCode -ne 0) { throw 'Launcher regression failed in isolated console.' }
    'Launcher tests passed: unknown command, quoting, Ctrl+C, forced launcher exit and port release.'
    exit 0
}

Add-Type -Name ConsoleControl -Namespace Test -MemberDefinition @'
    [DllImport("kernel32.dll")] public static extern uint GetConsoleProcessList([Out] uint[] pids, uint count);
    [DllImport("kernel32.dll")] public static extern bool SetConsoleCtrlHandler(IntPtr handler, bool ignore);
    [DllImport("kernel32.dll")] public static extern bool GenerateConsoleCtrlEvent(uint ctrl, uint group);
'@
$pids = [uint32[]]::new(8)
if ([Test.ConsoleControl]::GetConsoleProcessList($pids, 8) -ne 1 -or $pids[0] -ne $PID) {
    throw 'Refusing to send Ctrl+C outside an isolated console.'
}

function Start-Launcher([string]$Arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new($exe, $Arguments)
    $info.UseShellExecute = $false
    $info.RedirectStandardError = $true
    $info.RedirectStandardOutput = $true
    [Diagnostics.Process]::Start($info)
}

function Check-Error([string]$Arguments, [string]$Expected) {
    $p = Start-Launcher $Arguments
    if (-not $p.WaitForExit(5000)) { $p.Kill(); throw "Timeout: $Arguments" }
    if ($p.ExitCode -ne 2 -or -not $p.StandardError.ReadToEnd().Contains($Expected)) {
        throw "Expected $Expected, exit=2 for $Arguments"
    }
}
Check-Error 'frobnicate --help' 'unknown subcommand: frobnicate'
Check-Error 'server "a\\\"b"' 'a\"b'

$data = Join-Path $BuildDir ('launcher test ' + [guid]::NewGuid())
$probe = [Net.Sockets.UdpClient]::new([Net.IPEndPoint]::new([ipaddress]::Loopback, 0))
$ep = $probe.Client.LocalEndPoint
$probe.Dispose()
$arguments = 'server --bind 127.0.0.1 --port {0} --duration 15 --data-dir "{1}\\"' -f $ep.Port, $data
foreach ($mode in 'kill', 'ctrl-c') {
    $p = Start-Launcher $arguments
    try {
        $timeout = [Diagnostics.Stopwatch]::StartNew()
        do {
            if ($p.HasExited -or $timeout.ElapsedMilliseconds -gt 5000) { throw "Server not ready: $mode" }
            Start-Sleep -Milliseconds 50
            try { [Net.Sockets.UdpClient]::new($ep).Dispose() }
            catch [Net.Sockets.SocketException] {
                if ($_.Exception.SocketErrorCode -ne 'AddressAlreadyInUse') { throw }
                break
            }
        } while ($true)
        if (-not (Test-Path -LiteralPath "$data\server.key")) { throw 'Data directory was not forwarded.' }
        if ($mode -eq 'kill') {
            $p.Kill()
        } else {
            if ([Test.ConsoleControl]::GetConsoleProcessList($pids, 8) -ne 3 -or $p.Id -notin $pids -or
                -not [Test.ConsoleControl]::SetConsoleCtrlHandler([IntPtr]::Zero, $true) -or
                -not [Test.ConsoleControl]::GenerateConsoleCtrlEvent(0, 0)) {
                throw 'Server and launcher did not share the test console.'
            }
        }
        if (-not $p.WaitForExit(5000)) { throw "Launcher did not exit: $mode" }
        if ($mode -eq 'ctrl-c' -and ($p.ExitCode -ne 0 -or -not $p.StandardError.ReadToEnd().Contains('stopped cleanly'))) {
            throw 'Server did not shut down cleanly.'
        }
        Start-Sleep -Milliseconds 250
        [Net.Sockets.UdpClient]::new($ep).Dispose()
    } finally {
        if (-not $p.HasExited) { $p.Kill() }
        $p.Dispose()
    }
}
[IO.File]::Delete((Join-Path $data 'server.key'))
[IO.Directory]::Delete($data)
