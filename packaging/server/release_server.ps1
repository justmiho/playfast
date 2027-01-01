<#
.SYNOPSIS
    Playfast Linux Server 自动化 WSL 构建、双架构冒烟验证与统一发布清单（manifest.json）生成脚本。
.DESCRIPTION
    基于独立干净的 Playfast-Alpine WSL2 实例（自动按需初始化在 build\wsl-playfast-alpine）：
      1. 构建静态链接 musl 的 linux-x86_64 与 linux-aarch64 服务器二进制；
      2. 执行 x86_64 原生冒烟自检与 aarch64 QEMU 用户态启动/证书生成自检；
      3. 产出：
         - playfast-server-<Version>-linux-x86_64.tar.gz
         - playfast-server-<Version>-linux-aarch64.tar.gz
         - install-server.sh（一键部署脚本，纯 LF）
         - Dockerfile & docker-compose.yml（多架构容器构建与编排，纯 LF）
      4. 计算各产物字节大小与 64 位 SHA-256，合并写入 build\dist\<Version>\manifest.json。
#>
param(
    [string]$Version = "",
    [string]$OutDir = "",
    [string]$WslDistro = "Playfast-Alpine",
    [switch]$CleanManifest,
    [string]$Repo = "justmiho/playfast"
)

$ErrorActionPreference = "Stop"
$env:WSL_UTF8 = "1"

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
    $OutDir = Join-Path $repoRoot "build\dist\$Version"
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

$manifestPath = Join-Path $OutDir "manifest.json"
if ($CleanManifest -and (Test-Path $manifestPath)) {
    Remove-Item -Force $manifestPath
}

function Convert-ToWslPath([string]$winPath) {
    $full = [System.IO.Path]::GetFullPath($winPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        $drive = $Matches[1].ToLowerInvariant()
        $rest = $Matches[2].Replace('\', '/')
        return "/mnt/$drive/$rest"
    }
    throw "无法转换为 WSL 路径：$winPath"
}

# 1) 确保独立 WSL2 构建环境（默认 Playfast-Alpine）已导入并就绪
$distros = (wsl --list --quiet) | ForEach-Object { $_.Trim([char]0, ' ', "`r", "`n") } | Where-Object { $_ -ne "" }
if ($distros -notcontains $WslDistro) {
    Write-Host "==> Bootstrapping dedicated WSL2 build instance '$WslDistro' ..." -ForegroundColor Cyan
    $dlDir = Join-Path $repoRoot "build\downloads"
    $wslInstallDir = Join-Path $repoRoot "build\wsl-playfast-alpine"
    New-Item -ItemType Directory -Force -Path $dlDir | Out-Null
    New-Item -ItemType Directory -Force -Path $wslInstallDir | Out-Null

    $miniRootfs = Join-Path $dlDir "alpine-minirootfs-3.21.3-x86_64.tar.gz"
    if (-not (Test-Path $miniRootfs) -or (Get-Item $miniRootfs).Length -lt 2000000) {
        $urls = @(
            "https://mirrors.tuna.tsinghua.edu.cn/alpine/v3.21/releases/x86_64/alpine-minirootfs-3.21.3-x86_64.tar.gz",
            "https://mirrors.ustc.edu.cn/alpine/v3.21/releases/x86_64/alpine-minirootfs-3.21.3-x86_64.tar.gz",
            "https://dl-cdn.alpinelinux.org/alpine/v3.21/releases/x86_64/alpine-minirootfs-3.21.3-x86_64.tar.gz"
        )
        $ok = $false
        foreach ($u in $urls) {
            & curl.exe -fL --connect-timeout 8 --max-time 90 -o $miniRootfs $u
            if ($LASTEXITCODE -eq 0 -and (Test-Path $miniRootfs) -and (Get-Item $miniRootfs).Length -gt 2000000) {
                $ok = $true
                break
            }
        }
        if (-not $ok) {
            throw "无法下载 Alpine minirootfs 用于初始化 $WslDistro。"
        }
    }
    & wsl --import $WslDistro $wslInstallDir $miniRootfs --version 2
    if ($LASTEXITCODE -ne 0) {
        throw "wsl --import $WslDistro 失败（exit=$LASTEXITCODE）。"
    }
}

# 2) 在 WSL 内执行静态双架构构建、QEMU 冒烟自检与 tar.gz 归档（通过 tr -d '\r' 彻底杜绝 Windows 管道 CRLF 污染）
$repoWsl = Convert-ToWslPath $repoRoot
$outWsl = Convert-ToWslPath $OutDir
$buildShWsl = Convert-ToWslPath (Join-Path $scriptDir "build_linux_wsl.sh")

Write-Host "==> Building & smoke-testing Linux static server packages in WSL ($WslDistro)..." -ForegroundColor Cyan
& wsl -d $WslDistro -u root -- /bin/sh -c "tr -d '\r' < '$buildShWsl' | /bin/sh -s '$repoWsl' '$outWsl' '$Version'"
if ($LASTEXITCODE -ne 0) {
    throw "WSL Linux Server 双架构构建或冒烟验证失败（exit=$LASTEXITCODE）。"
}

# 3) 校验全部服务器发布产物并增量更新 manifest.json
$expectedArtifacts = @(
    @{ key = "server-linux-x86_64";   file = "playfast-server-$Version-linux-x86_64.tar.gz";  kind = "server-linux";  arch = "x86_64"  },
    @{ key = "server-linux-aarch64";  file = "playfast-server-$Version-linux-aarch64.tar.gz"; kind = "server-linux";  arch = "aarch64" },
    @{ key = "server-install-script"; file = "install-server.sh";                             kind = "server-script"; arch = "any"     },
    @{ key = "server-dockerfile";     file = "Dockerfile";                                    kind = "server-docker"; arch = "multi"   },
    @{ key = "server-docker-compose"; file = "docker-compose.yml";                            kind = "server-docker"; arch = "multi"   }
)

$mergedPackages = [ordered]@{}
if (Test-Path $manifestPath) {
    $existing = Get-Content -Path $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($existing -and $existing.packages) {
        foreach ($prop in $existing.packages.PSObject.Properties) {
            $mergedPackages[$prop.Name] = $prop.Value
        }
    }
}

foreach ($art in $expectedArtifacts) {
    $fullPath = Join-Path $OutDir $art.file
    if (-not (Test-Path $fullPath)) {
        throw "缺少预期的服务器发布产物：$fullPath"
    }
    $fi = Get-Item $fullPath
    if ($fi.Length -le 0) {
        throw "服务器发布产物大小为 0：$fullPath"
    }
    $sha = (Get-FileHash -Path $fullPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $mergedPackages[$art.key] = [ordered]@{
        kind     = $art.kind
        platform = "linux"
        arch     = $art.arch
        version  = $Version
        file     = $art.file
        size     = [int64]$fi.Length
        sha256   = $sha
    }
    Write-Host ("[ServerDist] {0,-22} -> {1} ({2:N2} MB, sha256={3}...)" -f $art.key, $art.file, ($fi.Length / 1MB), $sha.Substring(0, 12)) -ForegroundColor Green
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
Write-Host "==> Server release artifacts & manifest updated: $manifestPath" -ForegroundColor Green
