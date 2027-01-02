<#
.SYNOPSIS
    Playfast Android 控制端依赖构建、单元测试、签名审计、APK 打包与统一 manifest 合并脚本。
.DESCRIPTION
    1. 自动探测 JAVA_HOME、ANDROID_HOME、NDK（27.3.13750724）、apksigner 与 VS2022 vcpkg；
    2. 若 out\cache\vcpkg-android\arm64-android\lib\libssl.a 等静态库缺失，自动通过 vcpkg 交叉编译 OpenSSL / ngtcp2 / Opus；
    3. 透传 -PPF_VERSION_NAME / -PPF_VERSION_CODE / -PPF_REQUIRE_RELEASE_SIGNING 到 Gradle，执行单测与打包；
    4. 使用 NDK llvm-readelf --dynamic 审计 libplayfast_jni.so 的 NEEDED 动态库（严格仅允许 NDK 系统库）；
    5. 使用 apksigner 审计 Release APK 证书：-RequireReleaseSigning 或 -Publish 时严格拦截 Debug 签名；
    6. 输出到统一目录 out\dist\<Version>\ 并增量合并写入 schema:1 manifest.json（仅登记 release APK，绝不上传 debug APK）。
#>
param(
    [string]$Version = "",
    [int]$VersionCode = 0,
    [string]$OutDir = "",
    [string]$DefaultServerAddress = "",
    [string]$AndroidHome = "D:\Android\Sdk",
    [string]$NdkVersion = "27.3.13750724",
    [string]$KeystorePath = "",
    [switch]$SkipTests,
    [switch]$SkipDebug,
    [switch]$RequireReleaseSigning,
    [switch]$CleanManifest,
    [switch]$Publish,
    [string]$Repo = "justmiho/playfast",
    [switch]$Draft,
    [switch]$Prerelease,
    [string]$Notes = ""
)

$ErrorActionPreference = "Stop"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = (Resolve-Path (Join-Path $scriptDir "..\..\..")).Path
$androidDir = Join-Path $repoRoot "android"
$depsRoot = Join-Path $repoRoot "out\cache\vcpkg-android"
$depsLibDir = Join-Path $depsRoot "arm64-android\lib"

if ([string]::IsNullOrWhiteSpace($Version)) {
    $rootCmake = Join-Path $repoRoot "CMakeLists.txt"
    if (Test-Path $rootCmake) {
        $verMatch = Select-String -Path $rootCmake -Pattern 'project\s*\(\s*playfast\s+VERSION\s+([^\s\)]+)' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($verMatch) {
            $Version = $verMatch.Matches[0].Groups[1].Value.Trim()
        }
    }
    if ([string]::IsNullOrWhiteSpace($Version)) {
        $Version = Get-Date -Format "yyyyMMdd"
    }
}
$Version = $Version.Trim() -replace '^[vV]', ''

function Get-DerivedVersionCode([string]$ver) {
    $core = ($ver -split '\+')[0]
    $core = ($core -split '-')[0].Trim()
    if ($core -match '^\d{8}$') {
        return [Math]::Max(1, [int]$core)
    }
    $parts = $core -split '\.'
    $major = if ($parts.Count -ge 1 -and $parts[0] -match '^\d+$') { [int]$parts[0] } else { 0 }
    $minor = if ($parts.Count -ge 2 -and $parts[1] -match '^\d+$') { [int]$parts[1] } else { 0 }
    $patch = if ($parts.Count -ge 3 -and $parts[2] -match '^\d+$') { [int]$parts[2] } else { 0 }
    return [Math]::Max(1, $major * 10000 + $minor * 100 + $patch)
}

$effectiveVersionCode = if ($VersionCode -gt 0) { $VersionCode } else { Get-DerivedVersionCode $Version }
$enforceOfficialSigning = ($RequireReleaseSigning.IsPresent -or $Publish.IsPresent)

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $repoRoot "out\dist\$Version"
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

if ([string]::IsNullOrWhiteSpace($env:JAVA_HOME) -or -not (Test-Path (Join-Path $env:JAVA_HOME "bin\java.exe"))) {
    $jdkCandidates = Get-ChildItem "C:\Program Files\Eclipse Adoptium" -Directory -Filter "jdk-17*" -ErrorAction SilentlyContinue
    if ($jdkCandidates.Count -gt 0) {
        $env:JAVA_HOME = $jdkCandidates[0].FullName
    } else {
        throw "未找到 JDK 17，请设置 JAVA_HOME。"
    }
}

if (-not (Test-Path $AndroidHome)) {
    throw "未找到 Android SDK：$AndroidHome"
}
$env:ANDROID_HOME = $AndroidHome
$env:ANDROID_SDK_ROOT = $AndroidHome

$ndkDir = Join-Path $AndroidHome "ndk\$NdkVersion"
if (-not (Test-Path $ndkDir)) {
    $latestNdk = Get-ChildItem (Join-Path $AndroidHome "ndk") -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
    if ($latestNdk) {
        $ndkDir = $latestNdk.FullName
    } else {
        throw "未找到 Android NDK，请通过 sdkmanager 安装 ndk;$NdkVersion。"
    }
}
$env:ANDROID_NDK_HOME = $ndkDir

# 1) 按需交叉编译 arm64-android 三方静态库（OpenSSL / ngtcp2 / Opus）
if (-not (Test-Path (Join-Path $depsLibDir "libssl.a")) -or
    -not (Test-Path (Join-Path $depsLibDir "libngtcp2.a")) -or
    -not (Test-Path (Join-Path $depsLibDir "libngtcp2_crypto_ossl.a")) -or
    -not (Test-Path (Join-Path $depsLibDir "libopus.a"))) {
    Write-Host "==> Building vcpkg arm64-android static dependencies..." -ForegroundColor Cyan
    $vsDevShell = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\Launch-VsDevShell.ps1"
    if (-not (Test-Path $vsDevShell)) {
        throw "未找到 VS2022 BuildTools Launch-VsDevShell.ps1。"
    }
    & $vsDevShell -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    $env:VCPKG_DISABLE_METRICS = "1"
    $env:VCPKG_DOWNLOADS = Join-Path $repoRoot "out\cache\downloads"
    $env:NO_PROXY = "localhost,127.0.0.1"
    New-Item -ItemType Directory -Force $depsRoot | Out-Null
    vcpkg install --triplet arm64-android --x-manifest-root=$androidDir --x-install-root=$depsRoot
    if ($LASTEXITCODE -ne 0) {
        throw "vcpkg arm64-android 依赖构建失败（exit=$LASTEXITCODE）。"
    }
} else {
    Write-Host "==> Using existing arm64-android static deps in $depsLibDir" -ForegroundColor Green
}

# 2) 确保 android/local.properties 存在
$localProps = Join-Path $androidDir "local.properties"
if (-not (Test-Path $localProps)) {
    $escapedSdk = $AndroidHome.Replace("\", "\\").Replace(":", "\:")
    Set-Content -Path $localProps -Value "sdk.dir=$escapedSdk" -Encoding ASCII
}

# 3) 配置本地 HTTP 代理给 Gradle（若 127.0.0.1:7890 在监听）
$proxyOpen = $false
try {
    $tcp = New-Object System.Net.Sockets.TcpClient
    $ar = $tcp.BeginConnect("127.0.0.1", 7890, $null, $null)
    if ($ar.AsyncWaitHandle.WaitOne(200, $false) -and $tcp.Connected) {
        $proxyOpen = $true
    }
    $tcp.Close()
} catch { }
if ($proxyOpen) {
    $env:GRADLE_OPTS = "$($env:GRADLE_OPTS) -Dhttp.proxyHost=127.0.0.1 -Dhttp.proxyPort=7890 -Dhttps.proxyHost=127.0.0.1 -Dhttps.proxyPort=7890"
}

# 4) 执行 Gradle 单元测试与 APK 构建
$gradlew = Join-Path $androidDir "gradlew.bat"
if (-not (Test-Path $gradlew)) {
    throw "未找到 $gradlew，请先在 android/ 下初始化 Gradle Wrapper。"
}

$gradleUserHome = Join-Path $repoRoot "out\cache\gradle-home"
if (Test-Path $gradleUserHome) {
    $env:GRADLE_USER_HOME = $gradleUserHome
}
$gradleProjectCache = Join-Path $repoRoot "out\build\android\gradle-project-cache"
$kotlinPersistentDir = Join-Path $repoRoot "out\build\android\kotlin-persistent"
New-Item -ItemType Directory -Force -Path $gradleProjectCache | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $kotlinPersistentDir "sessions") | Out-Null

$gradleArgs = @(
    "--no-daemon",
    "--project-cache-dir",
    $gradleProjectCache,
    "-Pkotlin.project.persistent.dir=$kotlinPersistentDir",
    "-PPF_VERSION_NAME=$Version",
    "-PPF_VERSION_CODE=$effectiveVersionCode"
)
if (-not [string]::IsNullOrWhiteSpace($DefaultServerAddress)) {
    $gradleArgs += "-PPF_DEFAULT_SERVER_ADDRESS=$DefaultServerAddress"
}
if (-not [string]::IsNullOrWhiteSpace($KeystorePath)) {
    $gradleArgs += "-PPF_ANDROID_KEYSTORE_PATH=$KeystorePath"
}
if ($enforceOfficialSigning) {
    $gradleArgs += "-PPF_REQUIRE_RELEASE_SIGNING=true"
}
if (-not $SkipTests) {
    $gradleArgs += "testDebugUnitTest"
}
if (-not $SkipDebug) {
    $gradleArgs += "assembleDebug"
}
$gradleArgs += "assembleRelease"

Write-Host "==> Running Gradle (version=$Version, versionCode=$effectiveVersionCode, requireReleaseSigning=$enforceOfficialSigning)..." -ForegroundColor Cyan
Push-Location $androidDir
try {
    & $gradlew @gradleArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Gradle 构建或单元测试失败（exit=$LASTEXITCODE）。"
    }
} finally {
    Pop-Location
}

$debugApk = Join-Path $repoRoot "out\build\android\app\outputs\apk\debug\app-debug.apk"
$releaseApk = Join-Path $repoRoot "out\build\android\app\outputs\apk\release\app-release.apk"
if (-not (Test-Path $releaseApk)) {
    $legacyReleaseApk = Join-Path $androidDir "app\build\outputs\apk\release\app-release.apk"
    if (Test-Path $legacyReleaseApk) { $releaseApk = $legacyReleaseApk }
}
if (-not (Test-Path $releaseApk)) {
    throw "未找到 Release APK：$releaseApk"
}

# 5A) 许可证与动态库依赖红线审计（llvm-readelf --dynamic）
$readelf = Join-Path $ndkDir "toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-readelf.exe"
if (-not (Test-Path $readelf)) {
    throw "未找到 NDK llvm-readelf.exe：$readelf"
}

$tempAuditDir = Join-Path $repoRoot "out\build\android-audit-tmp"
if (Test-Path $tempAuditDir) { Remove-Item -Recurse -Force $tempAuditDir }
New-Item -ItemType Directory -Force $tempAuditDir | Out-Null

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::OpenRead($releaseApk)
try {
    $soEntry = $zip.GetEntry("lib/arm64-v8a/libplayfast_jni.so")
    if ($null -eq $soEntry) {
        throw "红线检查失败：Release APK 中缺少 lib/arm64-v8a/libplayfast_jni.so"
    }
    $soPath = Join-Path $tempAuditDir "libplayfast_jni.so"
    [System.IO.Compression.ZipFileExtensions]::ExtractToFile($soEntry, $soPath, $true)

    $allSos = $zip.Entries | Where-Object { $_.FullName -like "lib/*.so" } | ForEach-Object { $_.FullName }
    Write-Host "==> APK native libs: $($allSos -join ', ')" -ForegroundColor Cyan
} finally {
    $zip.Dispose()
}

$allowedNeeded = @(
    "libaaudio.so",
    "libmediandk.so",
    "libandroid.so",
    "liblog.so",
    "libc.so",
    "libm.so",
    "libdl.so"
)

$dynOutput = & $readelf --dynamic $soPath
$neededLibs = @()
foreach ($line in $dynOutput) {
    if ($line -match '\(NEEDED\).*Shared library:\s*\[([^\]]+)\]') {
        $neededLibs += $Matches[1]
    }
}
Write-Host "==> libplayfast_jni.so NEEDED: $($neededLibs -join ', ')" -ForegroundColor Cyan

foreach ($lib in $neededLibs) {
    if ($allowedNeeded -notcontains $lib) {
        throw "红线审计失败：libplayfast_jni.so 引入了不允许的动态依赖 '$lib'！（仅允许 Android NDK 系统库：$($allowedNeeded -join ', ')）"
    }
}
Remove-Item -Recurse -Force $tempAuditDir

# 5B) APK 正式签名证书审计（apksigner）
$apksigner = Get-ChildItem (Join-Path $AndroidHome "build-tools") -Recurse -Filter "apksigner.bat" -ErrorAction SilentlyContinue |
    Sort-Object { if ($_.FullName -match 'build-tools[\\/](\d+\.\d+\.\d+)') { [version]$Matches[1] } else { [version]"0.0.0" } } -Descending |
    Select-Object -First 1 -ExpandProperty FullName
if ([string]::IsNullOrWhiteSpace($apksigner) -or -not (Test-Path $apksigner)) {
    throw "未找到 Android build-tools apksigner.bat，无法审计 APK 签名。"
}

$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
$certLines = & $apksigner verify --verbose --print-certs $releaseApk 2>&1
$verifyExit = $LASTEXITCODE
$ErrorActionPreference = $prevEap
$certText = ($certLines | Out-String)
if ($verifyExit -ne 0) {
    throw "apksigner 验签失败（exit=$verifyExit）：`n$certText"
}

$isDebugSigned = ($certText -match 'CN=Android Debug')
$isOfficialSigned = (-not $isDebugSigned)
$certSha256 = if ($certText -match 'certificate SHA-256 digest:\s*([0-9a-fA-F]+)') { $Matches[1].ToLowerInvariant() } else { "" }
Write-Host "==> APK signature verified: official=$isOfficialSigned, cert_sha256=$certSha256" -ForegroundColor Cyan

if ($enforceOfficialSigning -and (-not $isOfficialSigned)) {
    throw "安全拦截：当前 Release APK 仍使用 Android Debug 签名证书，禁止用于正式发布！请确认 .signing/keystore.properties 已就绪。"
}

# 6) 复制产物到统一目录 out\dist\<Version>\ 并增量合并 manifest.json
$outReleaseName = "playfast-android-arm64-$Version-release.apk"
$outReleasePath = Join-Path $OutDir $outReleaseName
Copy-Item -Force $releaseApk $outReleasePath

if (-not $SkipDebug -and (Test-Path $debugApk)) {
    $outDebugName = "playfast-android-arm64-$Version-debug.apk"
    Copy-Item -Force $debugApk (Join-Path $OutDir $outDebugName)
    Write-Host "[Dist] android-dbg  -> $outDebugName (仅本地调试，不写入 manifest / 不随 Release 上传)"
}

# 清理旧的独立 out\dist\android 目录，保持产物结构统一
$legacyDistDir = Join-Path $repoRoot "out\dist\android"
if ((Test-Path $legacyDistDir) -and ((Resolve-Path $legacyDistDir).Path -ne (Resolve-Path $OutDir).Path)) {
    Remove-Item -Recurse -Force $legacyDistDir -ErrorAction SilentlyContinue
}

$relItem = Get-Item $outReleasePath
$relHash = (Get-FileHash -Path $outReleasePath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ("[Dist] {0,-12} -> {1} ({2:N1} MB, sha256={3})" -f "android", $outReleaseName, ($relItem.Length / 1MB), $relHash.Substring(0, 16))

$androidPkg = [ordered]@{
    kind           = "client-android"
    platform       = "android"
    abi            = "arm64-v8a"
    min_sdk        = 30
    version        = $Version
    version_code   = $effectiveVersionCode
    file           = $outReleaseName
    size           = [int64]$relItem.Length
    sha256         = $relHash
    signed_release = [bool]$isOfficialSigned
}

$manifestPath = Join-Path $OutDir "manifest.json"
$mergedPackages = [ordered]@{}
$uploadedFiles = New-Object System.Collections.Generic.List[string]
$uploadedFiles.Add($outReleasePath)

if (-not $CleanManifest -and (Test-Path $manifestPath)) {
    try {
        $existing = Get-Content -Path $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($existing -and $existing.packages) {
            foreach ($prop in $existing.packages.PSObject.Properties) {
                if ($prop.Name -ne "android-arm64") {
                    $existingFile = [string]$prop.Value.file
                    if (-not [string]::IsNullOrWhiteSpace($existingFile)) {
                        $existingFull = Join-Path $OutDir $existingFile
                        if (Test-Path $existingFull) {
                            $mergedPackages[$prop.Name] = $prop.Value
                            if ($Publish -and ($existingFile -notmatch '-debug\.apk$') -and (-not $uploadedFiles.Contains($existingFull))) {
                                $uploadedFiles.Add($existingFull)
                            }
                        }
                    }
                }
            }
        }
    } catch {
        Write-Warning "[Dist] 读取现有 manifest.json 失败，将重新生成：$($_.Exception.Message)"
    }
}
$mergedPackages["android-arm64"] = $androidPkg

$manifest = [ordered]@{
    schema     = 1
    version    = $Version
    repo       = $Repo
    created_at = (Get-Date).ToUniversalTime().ToString("o")
    packages   = $mergedPackages
}
$manifestJson = $manifest | ConvertTo-Json -Depth 6
[System.IO.File]::WriteAllText($manifestPath, $manifestJson, (New-Object System.Text.UTF8Encoding($false)))
$uploadedFiles.Add($manifestPath)
Write-Host "[Dist] 清单已更新：$manifestPath"

# 7) 可选：单独发布 Android（及同目录已登记产物）到 GitHub Releases
if ($Publish) {
    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if (-not $gh) {
        throw "未找到 gh CLI，无法发布到 GitHub Releases。"
    }
    $tag = if ($Version.StartsWith("v")) { $Version } else { "v$Version" }
    $releaseNotes = if (-not [string]::IsNullOrWhiteSpace($Notes)) {
        $Notes
    } else {
        "Playfast $tag Android arm64-v8a release."
    }

    Write-Host "[Publish] 目标仓库：$Repo，标签：$tag，待上传文件数：$($uploadedFiles.Count)"
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & gh release view $tag --repo $Repo 2>$null | Out-Null
    $exists = ($LASTEXITCODE -eq 0)
    $ErrorActionPreference = $prevEap

    if ($exists) {
        Write-Host "[Publish] Release $tag 已存在，覆盖上传资产..."
        & gh release upload $tag @uploadedFiles --repo $Repo --clobber
        if ($LASTEXITCODE -ne 0) { throw "gh release upload 失败（exit=$LASTEXITCODE）" }
    } else {
        $ghArgs = @("release", "create", $tag) + $uploadedFiles + @("--repo", $Repo, "--title", "Playfast $tag", "--notes", $releaseNotes)
        if ($Draft) { $ghArgs += "--draft" }
        if ($Prerelease) { $ghArgs += "--prerelease" }
        & gh @ghArgs
        if ($LASTEXITCODE -ne 0) { throw "gh release create 失败（exit=$LASTEXITCODE）" }
    }
    Write-Host "[Publish] GitHub Release $tag 发布完成！"
}

Write-Host "==> Android build & audit succeeded! Artifacts in $OutDir" -ForegroundColor Green
