param([switch]$Quick)
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$winArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'check-win.ps1'), '-Variant', 'release')
if ($Quick) {
    $winArgs += '-Quick'
}

Write-Host "==> [check-all] Step 1/2: Windows desktop build & ctest (out/build/win-release)..." -ForegroundColor Cyan
& pwsh @winArgs
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$py = Join-Path $repoRoot 'third_party\miniskydive\.venv\Scripts\python.exe'
if (Test-Path $py) {
    Write-Host "==> [check-all] UI Theme single-source-of-truth check..." -ForegroundColor Cyan
    & $py (Join-Path $PSScriptRoot 'gen_ui_theme.py') --check
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

if (-not $env:JAVA_HOME -or -not (Test-Path (Join-Path $env:JAVA_HOME 'bin\java.exe'))) {
    $jdkCandidates = @()
    $jdkCandidates += Get-ChildItem -Path 'C:\Program Files\Eclipse Adoptium\jdk-17*' -Directory -ErrorAction SilentlyContinue
    $jdkCandidates += Get-ChildItem -Path 'C:\Program Files\Java\jdk-17*' -Directory -ErrorAction SilentlyContinue
    $picked = $jdkCandidates | Sort-Object Name -Descending | Select-Object -First 1
    if (-not $picked) {
        throw "JAVA_HOME 未设置，且未找到 JDK 17 安装目录。"
    }
    $env:JAVA_HOME = $picked.FullName
}

$gradleUserHome = Join-Path $repoRoot 'out\cache\gradle-home'
if (Test-Path $gradleUserHome) {
    $env:GRADLE_USER_HOME = $gradleUserHome
}
$gradleProjectCache = Join-Path $repoRoot 'out\build\android\gradle-project-cache'
$kotlinPersistentDir = Join-Path $repoRoot 'out\build\android\kotlin-persistent'
New-Item -ItemType Directory -Force -Path $gradleProjectCache | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $kotlinPersistentDir 'sessions') | Out-Null

Write-Host "==> [check-all] Step 2/2: Android host-JNI + UiParityContractTest (out/build/android)..." -ForegroundColor Cyan
$androidDir = Join-Path $repoRoot 'android'
Push-Location $androidDir
try {
    & (Join-Path $androidDir 'gradlew.bat') --no-daemon --project-cache-dir $gradleProjectCache "-Pkotlin.project.persistent.dir=$kotlinPersistentDir" ':app:testDebugUnitTest'
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
} finally {
    Pop-Location
}

Write-Host "[check-all] Windows + Android dual-platform checks PASSED" -ForegroundColor Green
