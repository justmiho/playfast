<#
.SYNOPSIS
    Playfast 全平台统一打包与 GitHub Releases 发布总控脚本（Windows + Android + WSL Linux Server）。
.DESCRIPTION
    一键串联：
      1. Windows：portable.zip / setup.exe / ai-core.zip / voice-pack.zip
      2. Android：正式签名 release.apk（含 ELF NEEDED 许可证红线审计 + apksigner 证书审计 + JUnit）
      3. Linux Server（基于独立 WSL2 Playfast-Alpine 自动构建）：
         playfast-server-<Version>-linux-x86_64.tar.gz / linux-aarch64.tar.gz / install-server.sh / Dockerfile / docker-compose.yml
      4. 输出统一 schema:1 manifest.json 到 out\dist\<Version>\；
      5. 追加 -Publish 时强校验 Android 为正式签名且剔除任何 *-debug.apk 后一次性上传至 GitHub Releases。
.EXAMPLE
    .\scripts\packaging\release.ps1 -Version 0.1.0
    .\scripts\packaging\release.ps1 -Version 0.1.0 -IncludeAndroidDebug -CleanManifest
    .\scripts\packaging\release.ps1 -Version 0.1.0 -Publish
#>
param(
    [string]$Version = "",
    [int]$AndroidVersionCode = 0,
    [string]$WindowsBuildDir = "",
    [string]$QtBinDir = "",
    [string]$AiPythonDir = "",
    [string]$VoiceModelsDir = "",
    [string]$AndroidHome = "D:\Android\Sdk",
    [string]$NdkVersion = "27.3.13750724",
    [string]$DefaultServerAddress = "",
    [string]$WslDistro = "Playfast-Alpine",
    [string]$OutDir = "",
    [switch]$SkipWindows,
    [switch]$SkipAndroid,
    [switch]$SkipServer,
    [switch]$SkipPortable,
    [switch]$SkipInstaller,
    [switch]$SkipAiCore,
    [switch]$SkipVoicePack,
    [switch]$NoAutoPrepare,
    [switch]$AllowVersionMismatch,
    [switch]$SkipAndroidTests,
    [switch]$IncludeAndroidDebug,
    [switch]$CleanManifest,
    [switch]$Publish,
    [string]$Repo = "justmiho/playfast",
    [switch]$Draft,
    [switch]$Prerelease,
    [string]$Notes = ""
)

$ErrorActionPreference = "Stop"

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = (Resolve-Path (Join-Path $scriptDir "..\..")).Path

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

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $repoRoot "out\dist\$Version"
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$manifestPath = Join-Path $OutDir "manifest.json"
if ($CleanManifest -and (Test-Path $manifestPath)) {
    Remove-Item -Force $manifestPath
}

Write-Host "==========================================================" -ForegroundColor Cyan
Write-Host " Playfast Unified Release Build: v$Version" -ForegroundColor Cyan
Write-Host " Output Dir: $OutDir" -ForegroundColor Cyan
Write-Host "==========================================================" -ForegroundColor Cyan

# 1) Windows 双形态主包 + AI/语音数据包
if (-not $SkipWindows) {
    $winScript = Join-Path $scriptDir "windows\release_windows.ps1"
    $winParams = @{
        Version = $Version
        OutDir  = $OutDir
        Repo    = $Repo
    }
    if (-not [string]::IsNullOrWhiteSpace($WindowsBuildDir)) { $winParams["BuildDir"] = $WindowsBuildDir }
    if (-not [string]::IsNullOrWhiteSpace($QtBinDir)) { $winParams["QtBinDir"] = $QtBinDir }
    if (-not [string]::IsNullOrWhiteSpace($AiPythonDir)) { $winParams["AiPythonDir"] = $AiPythonDir }
    if (-not [string]::IsNullOrWhiteSpace($VoiceModelsDir)) { $winParams["VoiceModelsDir"] = $VoiceModelsDir }
    if ($SkipPortable) { $winParams["SkipPortable"] = $true }
    if ($SkipInstaller) { $winParams["SkipInstaller"] = $true }
    if ($SkipAiCore) { $winParams["SkipAiCore"] = $true }
    if ($SkipVoicePack) { $winParams["SkipVoicePack"] = $true }
    if ($NoAutoPrepare) { $winParams["NoAutoPrepare"] = $true }
    if ($AllowVersionMismatch) { $winParams["AllowVersionMismatch"] = $true }

    Write-Host "`n==> [1/3] Running Windows packaging..." -ForegroundColor Cyan
    $global:LASTEXITCODE = 0
    & $winScript @winParams
    if ($LASTEXITCODE -ne 0) {
        throw "Windows 打包失败（exit=$LASTEXITCODE）。"
    }
}

# 2) Android 控制端 APK（含 ELF 红线审计 + 正式签名审计）
if (-not $SkipAndroid) {
    $androidScript = Join-Path $scriptDir "android\release_android.ps1"
    $androidParams = @{
        Version     = $Version
        OutDir      = $OutDir
        AndroidHome = $AndroidHome
        NdkVersion  = $NdkVersion
        Repo        = $Repo
    }
    if ($AndroidVersionCode -gt 0) { $androidParams["VersionCode"] = $AndroidVersionCode }
    if (-not [string]::IsNullOrWhiteSpace($DefaultServerAddress)) { $androidParams["DefaultServerAddress"] = $DefaultServerAddress }
    if ($SkipAndroidTests) { $androidParams["SkipTests"] = $true }
    if (-not $IncludeAndroidDebug) { $androidParams["SkipDebug"] = $true }
    if ($Publish) { $androidParams["RequireReleaseSigning"] = $true }

    Write-Host "`n==> [2/3] Running Android packaging & audit..." -ForegroundColor Cyan
    $global:LASTEXITCODE = 0
    & $androidScript @androidParams
    if ($LASTEXITCODE -ne 0) {
        throw "Android 打包失败（exit=$LASTEXITCODE）。"
    }
}

# 3) 基于本机 WSL 自动构建 Linux Server 双架构静态包、Dockerfile 与一键部署脚本
if (-not $SkipServer) {
    $serverScript = Join-Path $scriptDir "server\release_server.ps1"
    Write-Host "`n==> [3/3] Running Linux Server WSL multi-arch packaging..." -ForegroundColor Cyan
    $global:LASTEXITCODE = 0
    & $serverScript -Version $Version -OutDir $OutDir -WslDistro $WslDistro -Repo $Repo
    if ($LASTEXITCODE -ne 0) {
        throw "Linux Server 打包失败（exit=$LASTEXITCODE）。"
    }
} else {
    Write-Host "`n==> [3/3] Skipping Linux server WSL build (-SkipServer); finalizing manifest..." -ForegroundColor Cyan
}

$mergedPackages = [ordered]@{}
if (Test-Path $manifestPath) {
    $existing = Get-Content -Path $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($existing -and $existing.packages) {
        foreach ($prop in $existing.packages.PSObject.Properties) {
            $mergedPackages[$prop.Name] = $prop.Value
        }
    }
}

$serverArchives = @(
    @{ key = "server-linux-x86_64";   file = "playfast-server-$Version-linux-x86_64.tar.gz";  kind = "server-linux";  arch = "x86_64"  },
    @{ key = "server-linux-aarch64";  file = "playfast-server-$Version-linux-aarch64.tar.gz"; kind = "server-linux";  arch = "aarch64" },
    @{ key = "server-install-script"; file = "install-server.sh";                             kind = "server-script"; arch = "any"     },
    @{ key = "server-dockerfile";     file = "Dockerfile";                                    kind = "server-docker"; arch = "multi"   },
    @{ key = "server-docker-compose"; file = "docker-compose.yml";                            kind = "server-docker"; arch = "multi"   }
)
foreach ($sa in $serverArchives) {
    $full = Join-Path $OutDir $sa.file
    if (Test-Path $full) {
        $fi = Get-Item $full
        $hash = (Get-FileHash -Path $full -Algorithm SHA256).Hash.ToLowerInvariant()
        $mergedPackages[$sa.key] = [ordered]@{
            kind     = $sa.kind
            platform = "linux"
            arch     = $sa.arch
            version  = $Version
            file     = $sa.file
            size     = [int64]$fi.Length
            sha256   = $hash
        }
        Write-Host ("[Dist] {0,-22} -> {1} ({2:N2} MB)" -f $sa.key, $sa.file, ($fi.Length / 1MB))
    }
}

$manifest = [ordered]@{
    schema     = 1
    version    = $Version
    repo       = $Repo
    created_at = (Get-Date).ToUniversalTime().ToString("o")
    packages   = $mergedPackages
}
$manifestJson = $manifest | ConvertTo-Json -Depth 6
[System.IO.File]::WriteAllText($manifestPath, $manifestJson, (New-Object System.Text.UTF8Encoding($false)))

# 打印统一汇总表
Write-Host "`n==> Unified Release Artifacts ($OutDir):" -ForegroundColor Green
$summaryRows = foreach ($entry in $mergedPackages.GetEnumerator()) {
    $val = $entry.Value
    $shaShort = if ($val.sha256 -and ([string]$val.sha256).Length -ge 12) { ([string]$val.sha256).Substring(0, 12) } else { "" }
    [pscustomobject]@{
        Package  = $entry.Key
        Kind     = [string]$val.kind
        File     = [string]$val.file
        SizeMB   = [Math]::Round(([double]$val.size) / 1MB, 2)
        Sha256   = $shaShort
        Signed   = if ($entry.Key -eq "android-arm64") { [string]$val.signed_release } else { "-" }
    }
}
$summaryRows | Format-Table -AutoSize

# 4) 可选：统一发布到 GitHub Releases（仅上传正式产物与 manifest.json，严格拦截 debug APK）
if ($Publish) {
    if ($mergedPackages.Contains("android-arm64") -and ($mergedPackages["android-arm64"].signed_release -ne $true)) {
        throw "安全拦截：manifest.json 中 android-arm64 的 signed_release 不为 true，拒绝发布！"
    }

    $uploadList = New-Object System.Collections.Generic.List[string]
    foreach ($entry in $mergedPackages.GetEnumerator()) {
        $fname = [string]$entry.Value.file
        if ($fname -match '-debug\.apk$') {
            throw "安全拦截：检测到 debug APK ($fname) 混入 manifest.json，拒绝发布！"
        }
        $fpath = Join-Path $OutDir $fname
        if (-not (Test-Path $fpath)) {
            throw "缺少待上传产物：$fpath"
        }
        $uploadList.Add($fpath)
    }
    $uploadList.Add($manifestPath)

    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if (-not $gh) {
        throw "未找到 gh CLI，无法发布到 GitHub Releases。"
    }
    $tag = if ($Version.StartsWith("v")) { $Version } else { "v$Version" }
    $releaseNotes = if (-not [string]::IsNullOrWhiteSpace($Notes)) {
        $Notes
    } else {
        "Playfast $tag unified multi-platform release (Windows portable/setup/AI packs + Android arm64-v8a release APK + Linux x86_64/aarch64 static server & Docker/install script)."
    }

    Write-Host "[Publish] 目标仓库：$Repo，标签：$tag，待上传资产数：$($uploadList.Count)"
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & gh release view $tag --repo $Repo 2>$null | Out-Null
    $exists = ($LASTEXITCODE -eq 0)
    $ErrorActionPreference = $prevEap

    if ($exists) {
        & gh release upload $tag @uploadList --repo $Repo --clobber
        if ($LASTEXITCODE -ne 0) { throw "gh release upload 失败（exit=$LASTEXITCODE）" }
    } else {
        $ghArgs = @("release", "create", $tag) + $uploadList + @("--repo", $Repo, "--title", "Playfast $tag", "--notes", $releaseNotes)
        if ($Draft) { $ghArgs += "--draft" }
        if ($Prerelease) { $ghArgs += "--prerelease" }
        & gh @ghArgs
        if ($LASTEXITCODE -ne 0) { throw "gh release create 失败（exit=$LASTEXITCODE）" }
    }
    Write-Host "[Publish] GitHub Release $tag 发布完成！" -ForegroundColor Green
}
