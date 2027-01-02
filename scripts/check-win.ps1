param(
    [ValidateSet('release', 'ai', 'plain', 'server')][string]$Variant = 'release',
    [switch]$Quick
)
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $repoRoot
try {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = if (Test-Path $vswhere) {
        (& $vswhere -latest -products * -property installationPath).Trim()
    } else {
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'
    }
    & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    chcp.com 65001 | Out-Null

    $env:VCPKG_DISABLE_METRICS = '1'
    $env:VCPKG_DOWNLOADS = Join-Path $repoRoot 'out\cache\downloads'
    $env:NO_PROXY = 'localhost,127.0.0.1'

    $qtRoot = Join-Path $repoRoot 'out\cache\qt'
    $windeployqt = Get-ChildItem $qtRoot -Recurse -Depth 3 -Filter windeployqt.exe -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1
    if (-not $windeployqt) {
        $windeployqt = Get-ChildItem 'C:\Qt' -Recurse -Depth 3 -Filter windeployqt.exe -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1
    }
    if (-not $windeployqt) {
        throw "未在 out\cache\qt 或 C:\Qt 下找到 Qt6 windeployqt.exe。"
    }
    $qtBin = $windeployqt.DirectoryName
    $qtPrefix = Split-Path -Parent $qtBin
    $env:PATH = "$qtBin;$env:PATH"

    $dirName = if ($Variant -in @('release', 'ai')) { 'win-release' } else { "win-$Variant" }
    $buildDir = Join-Path $repoRoot "out\build\$dirName"
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

    $vcpkgDeps = Join-Path $repoRoot 'out\cache\vcpkg-win64'
    $options = @(
        '-DVCPKG_MANIFEST_INSTALL=OFF',
        "-DVCPKG_INSTALLED_DIR=$vcpkgDeps",
        "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake",
        '-DCMAKE_BUILD_TYPE=RelWithDebInfo'
    )
    if ($Variant -eq 'plain') {
        $options += @('-DPLAYFAST_BUILD_AGENT=OFF', '-DPLAYFAST_BUILD_MICROPHONE=OFF')
    }
    if ($Variant -eq 'server') {
        $options += '-DPLAYFAST_SERVER_ONLY=ON'
    } else {
        $options += "-DCMAKE_PREFIX_PATH=$qtPrefix"
    }

    cmake -S $repoRoot -B $buildDir -G Ninja @options
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    $targets = @()
    if ($Quick) {
        $targets = @('--target', 'quic_control_test', 'agent_tunnel_test', 'client_common_test')
    }
    $compileLog = Join-Path $buildDir 'compile.log'
    cmake --build $buildDir -j 4 @targets *> $compileLog
    if ($LASTEXITCODE -ne 0) {
        Write-Output "build failed: $compileLog"
        Get-Content $compileLog -Tail 40
        exit 1
    }
    Write-Output "$dirName build succeeded"

    if ($Variant -ne 'server') {
        $env:TEMP = (New-Item -ItemType Directory -Force (Join-Path $buildDir 'temp')).FullName
        $env:TMP = $env:TEMP
        $run = if ($Quick) {
            '^(quic_control_test|agent_tunnel_test|client_common_test)$'
        } else {
            '^(agent_tunnel_test|core_smoke|client_common_test|qml_metaobject_test|device_history_test|agent_settings_test|auto_update_test|installer_test|uninstaller_test|media_packet_test|quic_control_test|media_crypto_test|input_channel_test|cursor_and_arbiter_test|wan_protocol_test|server_auth_admin_test|home_page_test)$'
        }
        ctest --test-dir $buildDir -R $run --output-on-failure --no-tests=error
        exit $LASTEXITCODE
    }
} finally {
    Pop-Location
}
