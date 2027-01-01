<#
.SYNOPSIS
    Playfast Windows 统一打包与 GitHub Releases 发布脚本。
.DESCRIPTION
    功能 1（打包到本地 build\dist\<Version>\）：
      - 携带版主包：playfast-win64-<Version>-portable.zip（纯净主体 + 32KB bridge，首次运行引导权限并持久化）
      - 安装版主包：playfast-win64-<Version>-setup.exe（基于原生 Win32/Direct2D 安装器 playfast-setup，默认注册并启动 PlayfastService）
      - AI Core 包：playfast-ai-core-win64-<Version>.zip（纯数据包：嵌入式 Python + 核心依赖 + upstream，不含离线语音）
      - 离线语音包：playfast-voice-pack-win64-<Version>.zip（纯数据包：sherpa_onnx + 预置离线语音模型）
      - manifest.json：记录各包文件名、字节大小与 SHA-256，供客户端按需下载与校验。

    功能 2（发布到 GitHub Releases）：
      传入 -Publish 通过 gh CLI 创建或更新 Release 并上传所有产物与 manifest.json。
.EXAMPLE
    # 仅打包到本地 build\dist\0.1.0\
    .\packaging\windows\release_windows.ps1 -Version 0.1.0

    # 打包并发布到 GitHub Releases (justmiho/playfast)
    .\packaging\windows\release_windows.ps1 -Version 0.1.0 -Publish
#>
param(
    [string]$Version = "",
    [string]$BuildDir = "",
    [string]$QtBinDir = "",
    [string]$AiPythonDir = "",
    [string]$VoiceModelsDir = "",
    [string]$OutDir = "",
    [switch]$SkipPortable,
    [switch]$SkipInstaller,
    [switch]$SkipAiCore,
    [switch]$SkipVoicePack,
    [switch]$NoAutoPrepare,
    [switch]$AllowVersionMismatch,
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

if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    foreach ($cand in @(
        (Join-Path $repoRoot "build\dev-release"),
        (Join-Path $repoRoot "build\verify-ai"),
        (Join-Path $repoRoot "build\release")
    )) {
        if (Test-Path (Join-Path $cand "bin\playfast.exe")) {
            $BuildDir = $cand
            break
        }
    }
}
if ([string]::IsNullOrWhiteSpace($BuildDir) -or -not (Test-Path (Join-Path $BuildDir "bin\playfast.exe"))) {
    throw "找不到编译产物 bin\playfast.exe，请通过 -BuildDir 指定 CMake 构建目录。"
}
$BuildDir = (Resolve-Path $BuildDir).Path
$binDir = Join-Path $BuildDir "bin"

# 强校验编译产物 playfast.exe 的内置版本号与目标发布 -Version 一致，防止发布后 Windows 端陷入无限更新循环
$builtExe = Join-Path $binDir "playfast.exe"
$compiledVer = ""
try {
    $verOut = (& $builtExe --version 2>&1 | Out-String).Trim()
    if ($verOut -match 'playfast\s+v?([^\s]+)') {
        $compiledVer = $Matches[1].Trim()
    }
} catch { }
if ([string]::IsNullOrWhiteSpace($compiledVer)) {
    $cachePathForVer = Join-Path $BuildDir "CMakeCache.txt"
    if (Test-Path $cachePathForVer) {
        $cmVerLine = Select-String -Path $cachePathForVer -Pattern '^(?:CMAKE_PROJECT_VERSION|playfast_VERSION):STATIC=(.+)$' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cmVerLine) {
            $compiledVer = $cmVerLine.Matches[0].Groups[1].Value.Trim() -replace '^[vV]', ''
        }
    }
}
if (-not [string]::IsNullOrWhiteSpace($compiledVer) -and ($compiledVer -ne $Version)) {
    $mismatchMsg = "版本不一致拦截：目标发版版本为 v$Version，但 $builtExe 编译内置版本为 v$compiledVer（若直接发布会导致 Windows 客户端升级后仍上报 v$compiledVer 并陷入无限更新循环）。请先同步修改 CMakeLists.txt 中的 project(playfast VERSION $Version) 并重新编译 Windows 目标，或仅在本地调试时显式传入 -AllowVersionMismatch。"
    if ($AllowVersionMismatch) {
        Write-Warning "[Dist] $mismatchMsg"
    } else {
        throw $mismatchMsg
    }
} elseif ([string]::IsNullOrWhiteSpace($compiledVer)) {
    Write-Warning "[Dist] 未能读取 $builtExe 的内置版本号，请人工确认其与 v$Version 一致。"
} else {
    Write-Host "[Dist] 已校验 Windows 编译内置版本与发版目标一致：v$compiledVer" -ForegroundColor Green
}

if ([string]::IsNullOrWhiteSpace($QtBinDir)) {
    # 优先从 BuildDir 的 CMakeCache.txt 读取实际编译所用的 Qt6_DIR，保证 ABI 精确匹配
    $cachePath = Join-Path $BuildDir "CMakeCache.txt"
    if (Test-Path $cachePath) {
        $qtLine = Select-String -Path $cachePath -Pattern "^Qt6_DIR:PATH=(.+)$" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($qtLine) {
            $qtPrefix = Split-Path (Split-Path (Split-Path $qtLine.Matches[0].Groups[1].Value -Parent) -Parent) -Parent
            $candBin = Join-Path $qtPrefix "bin"
            if (Test-Path (Join-Path $candBin "windeployqt.exe")) {
                $QtBinDir = $candBin
            }
        }
    }
    if ([string]::IsNullOrWhiteSpace($QtBinDir)) {
        $qtCandidates = @()
        $qtCandidates += Get-ChildItem (Join-Path $repoRoot "build\qt") -Recurse -Depth 3 -Filter windeployqt.exe -ErrorAction SilentlyContinue
        $qtCandidates += Get-ChildItem "C:\Qt" -Recurse -Depth 3 -Filter windeployqt.exe -ErrorAction SilentlyContinue
        if ($qtCandidates.Count -gt 0) {
            $QtBinDir = ($qtCandidates | Sort-Object {
                if ($_.FullName -match '(\d+\.\d+\.\d+)') { [version]$Matches[1] } else { [version]"0.0.0" }
            } -Descending | Select-Object -First 1).DirectoryName
        }
    }
}
if ([string]::IsNullOrWhiteSpace($QtBinDir) -or -not (Test-Path (Join-Path $QtBinDir "windeployqt.exe"))) {
    throw "找不到 windeployqt.exe，请通过 -QtBinDir 指定 Qt bin 目录。"
}

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $repoRoot "build\dist\$Version"
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$stageRoot = Join-Path $OutDir "_stage"
if (Test-Path $stageRoot) { Remove-Item -Recurse -Force $stageRoot }
New-Item -ItemType Directory -Force -Path $stageRoot | Out-Null

$artifacts = [ordered]@{}
$uploadedFiles = New-Object System.Collections.Generic.List[string]

function Register-Artifact([string]$Key, [string]$Path, [string]$Kind) {
    $fi = Get-Item $Path
    $hash = (Get-FileHash $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    $artifacts[$Key] = [ordered]@{
        kind    = $Kind
        version = $Version
        file    = $fi.Name
        size    = [int64]$fi.Length
        sha256  = $hash
    }
    $uploadedFiles.Add($fi.FullName)
    Write-Host ("[Dist] {0,-12} -> {1} ({2:N1} MB, sha256={3})" -f $Key, $fi.Name, ($fi.Length / 1MB), $hash.Substring(0, 16))
}

# ---------------------------------------------------------------------------
# 1. 组装纯净主程序目录（对齐 docs/roadmap.md：windeployqt 裁剪 + VC143 CRT + 32KB host_bridge.py）
# ---------------------------------------------------------------------------
$clientStage = Join-Path $stageRoot "client"
New-Item -ItemType Directory -Force -Path $clientStage | Out-Null

$requiredBins = @("playfast.exe", "playfast_host.dll", "playfast_service.dll", "playfast_service_worker.dll", "playfast_session.dll", "playfast_ui.dll")
foreach ($f in $requiredBins) {
    $src = Join-Path $binDir $f
    if (-not (Test-Path $src)) { throw "缺少必需构建产物：$src" }
    Copy-Item $src $clientStage -Force
}
$optionalBins = @("playfast-server.exe")
foreach ($f in $optionalBins) {
    $src = Join-Path $binDir $f
    if (Test-Path $src) { Copy-Item $src $clientStage -Force }
}
# 复制所有 vcpkg/运行时 DLL（跳过测试/开发工具/pdb）
Get-ChildItem $binDir -Filter "*.dll" | ForEach-Object {
    if (-not (Test-Path (Join-Path $clientStage $_.Name))) {
        Copy-Item $_.FullName $clientStage -Force
    }
}

# 主包内置轻量 host_bridge.py、os_backend/ 与 plugins/ 外部拓展模块，确保管道协议与 AI 增强能力随主程序同步升级
$bridgeDir = Join-Path $clientStage "bridge"
New-Item -ItemType Directory -Force -Path $bridgeDir | Out-Null
Copy-Item (Join-Path $repoRoot "integrations\miniskydive\host_bridge.py") (Join-Path $bridgeDir "host_bridge.py") -Force
foreach ($subPkg in @("os_backend", "plugins")) {
    $pkgSrcDir = Join-Path $repoRoot "integrations\miniskydive\$subPkg"
    if (Test-Path $pkgSrcDir) {
        $pkgSrcResolved = (Resolve-Path $pkgSrcDir).Path.TrimEnd('\', '/')
        $pkgDstDir = Join-Path $bridgeDir $subPkg
        New-Item -ItemType Directory -Force -Path $pkgDstDir | Out-Null
        Get-ChildItem -LiteralPath $pkgSrcResolved -Recurse -File | Where-Object {
            $rel = $_.FullName.Substring($pkgSrcResolved.Length + 1)
            ($rel -notmatch '(^|[\\/])__pycache__([\\/]|$)') -and ($_.Extension -ne '.pyc')
        } | ForEach-Object {
            $rel = $_.FullName.Substring($pkgSrcResolved.Length + 1)
            $dstFile = Join-Path $pkgDstDir $rel
            $dstParent = Split-Path -Parent $dstFile
            if (-not (Test-Path $dstParent)) {
                New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
            }
            Copy-Item $_.FullName $dstFile -Force
        }
    }
}

Write-Host "[Dist] 运行 windeployqt（--no-system-dxc-compiler / --no-system-d3d-compiler / --no-compiler-runtime）..."
& (Join-Path $QtBinDir "windeployqt.exe") --release --qmldir (Join-Path $repoRoot "app") --no-translations `
    --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw --no-compiler-runtime `
    --dir $clientStage (Join-Path $clientStage "playfast_ui.dll") | Out-Null
if ($LASTEXITCODE -ne 0) {
    throw "windeployqt 失败（exit=$LASTEXITCODE）"
}

# App-local MSVC VC143 CRT（目标机免装 VC++ Redist）
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -property installationPath
    if ($vsPath) {
        $crtDir = Get-ChildItem (Join-Path $vsPath "VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT") -Directory -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1
        if ($crtDir) {
            Copy-Item (Join-Path $crtDir.FullName "*.dll") $clientStage -Force
        }
    }
}

# 1A. 携带版主包（Portable ZIP：无 installed.marker / .playfast_manifest，内置 .playfast_portable_files 供升级清理旧版废弃文件）
if (-not $SkipPortable) {
    Remove-Item (Join-Path $clientStage "installed.marker") -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $clientStage ".playfast_manifest") -Force -ErrorAction SilentlyContinue
    $portableInventoryPath = Join-Path $clientStage ".playfast_portable_files"
    Remove-Item $portableInventoryPath -Force -ErrorAction SilentlyContinue
    $stageRootResolved = (Resolve-Path $clientStage).Path.TrimEnd('\', '/')
    $portableRelFiles = Get-ChildItem -LiteralPath $clientStage -Recurse -File -Force | ForEach-Object {
        $_.FullName.Substring($stageRootResolved.Length + 1).Replace('\', '/')
    } | Sort-Object
    [System.IO.File]::WriteAllLines($portableInventoryPath, $portableRelFiles, (New-Object System.Text.UTF8Encoding($false)))

    $portableZip = Join-Path $OutDir "playfast-win64-$Version-portable.zip"
    Remove-Item $portableZip -Force -ErrorAction SilentlyContinue
    $stageItems = @(Get-ChildItem -LiteralPath $clientStage -Force | Select-Object -ExpandProperty FullName)
    Compress-Archive -LiteralPath $stageItems -DestinationPath $portableZip -CompressionLevel Optimal
    Remove-Item $portableInventoryPath -Force -ErrorAction SilentlyContinue
    Register-Artifact "portable" $portableZip "client-portable"
}

# 1B. 安装版主包（原生 Win32/Direct2D 单文件自解压安装器：调用 CMake 目标 playfast-setup）
function Find-CMake([string]$BuildDirPath) {
    $cachePath = Join-Path $BuildDirPath "CMakeCache.txt"
    if (Test-Path $cachePath) {
        $m = Select-String -Path $cachePath -Pattern "^CMAKE_COMMAND:INTERNAL=(.+)$" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($m) {
            $p = $m.Matches[0].Groups[1].Value.Trim()
            if (Test-Path $p) { return $p }
        }
    }
    $cmd = Get-Command cmake.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -ErrorAction SilentlyContinue
    if ($cmd -and (Test-Path $cmd)) { return $cmd }
    return ""
}

if (-not $SkipInstaller) {
    $cmakeExe = Find-CMake $BuildDir
    $nativeSetup = Join-Path $BuildDir "dist\playfast-setup.exe"
    if (-not [string]::IsNullOrWhiteSpace($cmakeExe)) {
        Write-Host "[Dist] 构建原生单文件安装程序（cmake --build $BuildDir --target playfast-setup）..."
        & $cmakeExe --build $BuildDir --target playfast-setup
        if ($LASTEXITCODE -ne 0) {
            throw "playfast-setup 构建失败（exit=$LASTEXITCODE）"
        }
    }
    if (Test-Path $nativeSetup) {
        $setupExe = Join-Path $OutDir "playfast-win64-$Version-setup.exe"
        Copy-Item $nativeSetup $setupExe -Force
        Register-Artifact "installer" $setupExe "client-installer"
    } else {
        Write-Warning "[Dist] 未找到原生安装程序产物 $nativeSetup（请确认 CMake 开启 PLAYFAST_BUILD_INSTALLER=ON）。"
    }
}

# ---------------------------------------------------------------------------
# 2. 解析（或在全新机器上自动准备）Python 嵌入式运行时目录（供 AI Core 与离线语音包拆分）
# ---------------------------------------------------------------------------
if ([string]::IsNullOrWhiteSpace($AiPythonDir)) {
    foreach ($cand in @(
        (Join-Path $repoRoot "build\ai-runtime\python"),
        (Join-Path $repoRoot "build\Playfast-2PC-1230\components\miniskydive\python"),
        (Join-Path $repoRoot "components\miniskydive\python")
    )) {
        if (Test-Path (Join-Path $cand "python.exe")) {
            $AiPythonDir = $cand
            break
        }
    }
}

if ([string]::IsNullOrWhiteSpace($AiPythonDir) -and -not $NoAutoPrepare -and (-not $SkipAiCore -or -not $SkipVoicePack)) {
    $autoPyDir = Join-Path $repoRoot "build\ai-runtime\python"
    $embedVer = "3.13.3"
    $embedZip = Join-Path $repoRoot "build\ai-runtime\python-$embedVer-embed-amd64.zip"
    New-Item -ItemType Directory -Force -Path $autoPyDir | Out-Null
    Write-Host "[Dist] 自动准备嵌入式 Python $embedVer 运行时 -> $autoPyDir ..."
    Invoke-WebRequest -Uri "https://www.python.org/ftp/python/$embedVer/python-$embedVer-embed-amd64.zip" -OutFile $embedZip -UseBasicParsing
    Expand-Archive -Path $embedZip -DestinationPath $autoPyDir -Force
    Remove-Item $embedZip -Force -ErrorAction SilentlyContinue

    # 启用 embedded Python 的 site-packages 导入
    $pthFile = Get-ChildItem $autoPyDir -Filter "python*._pth" | Select-Object -First 1
    if ($pthFile) {
        $pthText = Get-Content $pthFile.FullName -Raw
        $pthText = $pthText -replace "#\s*import site", "import site"
        Set-Content -Path $pthFile.FullName -Value $pthText -Encoding ASCII
    }

    # 用本机 pip / uv 将 third_party/miniskydive 依赖 + sherpa-onnx 安装到嵌入式 site-packages
    $targetSite = Join-Path $autoPyDir "Lib\site-packages"
    New-Item -ItemType Directory -Force -Path $targetSite | Out-Null
    $hostPy = Get-Command python.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -ErrorAction SilentlyContinue
    if ($hostPy) {
        & $hostPy -m pip install --upgrade --target $targetSite --only-binary=:all: `
            --python-version 3.13 --platform win_amd64 `
            (Join-Path $repoRoot "third_party\miniskydive") sherpa-onnx
        if ($LASTEXITCODE -ne 0) {
            throw "自动安装 AI Core Python 依赖失败（exit=$LASTEXITCODE）"
        }
        $AiPythonDir = $autoPyDir
    }
}

# 2A. AI Core 纯数据包（嵌入式 Python + 核心视觉/执行依赖 + unmodified upstream，剥离 sherpa_onnx）
if (-not $SkipAiCore) {
    if ([string]::IsNullOrWhiteSpace($AiPythonDir) -or -not (Test-Path (Join-Path $AiPythonDir "python.exe"))) {
        Write-Warning "[Dist] 未找到嵌入式 Python 运行时目录（可通过 -AiPythonDir 指定），跳过 ai-core 数据包。"
    } else {
        $aiStage = Join-Path $stageRoot "ai-core"
        $aiPyDst = Join-Path $aiStage "python"
        $aiUpDst = Join-Path $aiStage "upstream"
        New-Item -ItemType Directory -Force -Path $aiPyDst, (Join-Path $aiUpDst "src") | Out-Null

        # 复制嵌入式 Python，但排除 sherpa_onnx（归离线语音包单独管理）和开发/测试残留
        & robocopy.exe $AiPythonDir $aiPyDst /E /R:2 /W:1 /NFL /NDL /NJH /NJS `
            /XD "__pycache__" "sherpa_onnx" "sherpa_onnx-*.dist-info" "tests" "testing" "f2py" "include" "doc" "typing" | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "复制 AI Python 运行时失败（robocopy exit=$LASTEXITCODE）" }
        $global:LASTEXITCODE = 0
        Get-ChildItem (Join-Path $aiPyDst "Lib\site-packages") -Directory -Filter "sherpa_onnx*" -ErrorAction SilentlyContinue |
            Remove-Item -Recurse -Force -ErrorAction SilentlyContinue

        # 1 档无侵入瘦身：移除未使用的 Pillow 编解码扩展、头文件/类型存根与未使用的 sqlite3
        $pilDir = Join-Path $aiPyDst "Lib\site-packages\PIL"
        if (Test-Path $pilDir) {
            Get-ChildItem $pilDir -File -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -match '^(_avif|_imagingft|_webp|_imagingcms|_imagingmorph|_imagingmath|_imagingtk)\..*\.pyd$' } |
                Remove-Item -Force -ErrorAction SilentlyContinue
        }
        foreach ($unusedPyFile in @("sqlite3.dll", "_sqlite3.pyd")) {
            Remove-Item (Join-Path $aiPyDst $unusedPyFile) -Force -ErrorAction SilentlyContinue
        }
        Get-ChildItem (Join-Path $aiPyDst "Lib\site-packages") -Recurse -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Extension -in @(".pyi", ".h", ".hpp", ".c", ".lib", ".a", ".pxd", ".pyx") } |
            Remove-Item -Force -ErrorAction SilentlyContinue

        # 复制 unmodified upstream/src 和 config.toml
        & robocopy.exe (Join-Path $repoRoot "third_party\miniskydive\src") (Join-Path $aiUpDst "src") /E /R:2 /W:1 /NFL /NDL /NJH /NJS /XD "__pycache__" | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "复制 upstream/src 失败（robocopy exit=$LASTEXITCODE）" }
        $global:LASTEXITCODE = 0
        $cfgToml = Join-Path $repoRoot "third_party\miniskydive\config.toml"
        if (Test-Path $cfgToml) { Copy-Item $cfgToml (Join-Path $aiUpDst "config.toml") -Force }

        $coreMeta = [ordered]@{
            id         = "ai-core"
            version    = $Version
            created_at = (Get-Date).ToUniversalTime().ToString("o")
        } | ConvertTo-Json -Depth 4
        Set-Content -Path (Join-Path $aiStage "core.json") -Value $coreMeta -Encoding UTF8

        $aiZip = Join-Path $OutDir "playfast-ai-core-win64-$Version.zip"
        Remove-Item $aiZip -Force -ErrorAction SilentlyContinue
        Compress-Archive -Path "$aiStage\*" -DestinationPath $aiZip -CompressionLevel Optimal
        Register-Artifact "ai-core" $aiZip "data-pack"
    }
}

# 2B. 离线语音纯数据包（sherpa_onnx 推理引擎 + 预置离线语音模型）
if (-not $SkipVoicePack) {
    $siteSrc = if (-not [string]::IsNullOrWhiteSpace($AiPythonDir)) { Join-Path $AiPythonDir "Lib\site-packages" } else { "" }
    $sherpaDirs = @()
    if (-not [string]::IsNullOrWhiteSpace($siteSrc) -and (Test-Path $siteSrc)) {
        $sherpaDirs = @(Get-ChildItem $siteSrc -Directory -Filter "sherpa_onnx*" -ErrorAction SilentlyContinue)
    }

    if ([string]::IsNullOrWhiteSpace($VoiceModelsDir)) {
        foreach ($cand in @(
            (Join-Path $repoRoot "build\ai-runtime\models"),
            (Join-Path $env:LOCALAPPDATA "MiniSkydive\models")
        )) {
            if (-not [string]::IsNullOrWhiteSpace($cand) -and (Test-Path $cand)) {
                $VoiceModelsDir = $cand
                break
            }
        }
        if ([string]::IsNullOrWhiteSpace($VoiceModelsDir)) {
            $VoiceModelsDir = Join-Path $repoRoot "build\ai-runtime\models"
        }
    }

    # 若离线 SenseVoice 主模型或 Silero VAD 缺失，自动调用上游下载逻辑补齐后再打包
    $svModelFile = Join-Path $VoiceModelsDir "sensevoice\model.int8.onnx"
    $svTokensFile = Join-Path $VoiceModelsDir "sensevoice\tokens.txt"
    $vadModelFile = Join-Path $VoiceModelsDir "silero_vad.onnx"
    if (-not $NoAutoPrepare -and (-not (Test-Path $svModelFile) -or -not (Test-Path $svTokensFile))) {
        $fetchPy = ""
        foreach ($candPy in @(
            (Join-Path $repoRoot "third_party\miniskydive\.venv\Scripts\python.exe"),
            $(if (-not [string]::IsNullOrWhiteSpace($AiPythonDir)) { Join-Path $AiPythonDir "python.exe" } else { "" })
        )) {
            if (-not [string]::IsNullOrWhiteSpace($candPy) -and (Test-Path $candPy)) {
                $fetchPy = $candPy
                break
            }
        }
        if (-not [string]::IsNullOrWhiteSpace($fetchPy)) {
            Write-Host "[Dist] 自动补齐离线 SenseVoice 模型 -> $VoiceModelsDir\sensevoice ..."
            New-Item -ItemType Directory -Force -Path (Join-Path $VoiceModelsDir "sensevoice") | Out-Null
            $upSrc = Join-Path $repoRoot "third_party\miniskydive\src"
            & $fetchPy -c "import sys, pathlib; sys.path.insert(0, r'$upSrc'); from skydive_agent.audio.asr import ensure_sensevoice_model; ensure_sensevoice_model(pathlib.Path(r'$VoiceModelsDir') / 'sensevoice')"
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "[Dist] 自动下载 SenseVoice 模型未完成（exit=$LASTEXITCODE），将打包已就绪的语音组件。"
            }
        }
    }
    if (-not $NoAutoPrepare -and -not (Test-Path $vadModelFile) -and -not [string]::IsNullOrWhiteSpace($siteSrc)) {
        $vadSrc = Get-ChildItem (Join-Path $siteSrc "silero_vad") -Recurse -Filter "silero_vad*.onnx" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($vadSrc) {
            New-Item -ItemType Directory -Force -Path $VoiceModelsDir | Out-Null
            Copy-Item $vadSrc.FullName $vadModelFile -Force
        }
    }

    if ($sherpaDirs.Count -eq 0 -and ([string]::IsNullOrWhiteSpace($VoiceModelsDir) -or -not (Test-Path $VoiceModelsDir))) {
        Write-Warning "[Dist] 未找到 sherpa_onnx 或离线模型目录（可通过 -AiPythonDir / -VoiceModelsDir 指定），跳过 voice-pack 数据包。"
    } else {
        $vpStage = Join-Path $stageRoot "voice-pack"
        New-Item -ItemType Directory -Force -Path $vpStage | Out-Null

        if ($sherpaDirs.Count -gt 0) {
            $vpSite = Join-Path $vpStage "site-packages"
            New-Item -ItemType Directory -Force -Path $vpSite | Out-Null
            foreach ($sd in $sherpaDirs) {
                & robocopy.exe $sd.FullName (Join-Path $vpSite $sd.Name) /E /R:2 /W:1 /NFL /NDL /NJH /NJS /XD "__pycache__" | Out-Null
                if ($LASTEXITCODE -ge 8) { throw "复制 sherpa_onnx 失败（robocopy exit=$LASTEXITCODE）" }
                $global:LASTEXITCODE = 0
            }
        }

        $bundledModels = @()
        if (-not [string]::IsNullOrWhiteSpace($VoiceModelsDir) -and (Test-Path $VoiceModelsDir)) {
            $vpModels = Join-Path $vpStage "models"
            New-Item -ItemType Directory -Force -Path $vpModels | Out-Null
            # 只打包完整文件（跳过 *.part 未完成残留）
            & robocopy.exe $VoiceModelsDir $vpModels /E /R:2 /W:1 /NFL /NDL /NJH /NJS /XF "*.part" "*.tmp" | Out-Null
            if ($LASTEXITCODE -ge 8) { throw "复制离线语音模型失败（robocopy exit=$LASTEXITCODE）" }
            $global:LASTEXITCODE = 0
            if (Test-Path (Join-Path $vpModels "sensevoice\model.int8.onnx")) {
                $bundledModels += "sensevoice-small"
            }
            if (Test-Path (Join-Path $vpModels "silero_vad.onnx")) {
                $bundledModels += "silero-vad"
            }
        }

        $voiceMeta = [ordered]@{
            id             = "voice-pack"
            version        = $Version
            has_engine     = ($sherpaDirs.Count -gt 0)
            bundled_models = $bundledModels
            created_at     = (Get-Date).ToUniversalTime().ToString("o")
        } | ConvertTo-Json -Depth 4
        Set-Content -Path (Join-Path $vpStage "voice.json") -Value $voiceMeta -Encoding UTF8

        $vpZip = Join-Path $OutDir "playfast-voice-pack-win64-$Version.zip"
        Remove-Item $vpZip -Force -ErrorAction SilentlyContinue
        Compress-Archive -Path "$vpStage\*" -DestinationPath $vpZip -CompressionLevel Optimal
        Register-Artifact "voice-pack" $vpZip "data-pack"
    }
}

# ---------------------------------------------------------------------------
# 3. 合并写入统一 manifest.json（UTF-8 无 BOM；保留同目录已存在的 Android/Linux 产物条目）
# ---------------------------------------------------------------------------
$manifestPath = Join-Path $OutDir "manifest.json"
$mergedPackages = [ordered]@{}
if (-not $CleanManifest -and (Test-Path $manifestPath)) {
    try {
        $existing = Get-Content -Path $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($existing -and $existing.packages) {
            foreach ($prop in $existing.packages.PSObject.Properties) {
                if (-not $artifacts.Contains($prop.Name)) {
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
foreach ($entry in $artifacts.GetEnumerator()) {
    $mergedPackages[$entry.Key] = $entry.Value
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
$uploadedFiles.Add($manifestPath)
Write-Host "[Dist] 清单已写入：$manifestPath"

# 清理中间 _stage 目录
Remove-Item -Recurse -Force $stageRoot -ErrorAction SilentlyContinue

# ---------------------------------------------------------------------------
# 4. 可选：一键发布到 GitHub Releases（gh CLI）
# ---------------------------------------------------------------------------
if ($Publish) {
    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if (-not $gh) {
        throw "未找到 gh CLI，无法发布到 GitHub Releases。"
    }
    $tag = if ($Version.StartsWith("v")) { $Version } else { "v$Version" }
    $releaseNotes = if (-not [string]::IsNullOrWhiteSpace($Notes)) {
        $Notes
    } else {
        "Playfast $tag Windows release (portable, installer, ai-core data pack, offline voice pack)."
    }

    Write-Host "[Publish] 目标仓库：$Repo，标签：$tag，待上传文件数：$($uploadedFiles.Count)"
    $exists = $false
    & gh release view $tag --repo $Repo 2>$null | Out-Null
    if ($LASTEXITCODE -eq 0) { $exists = $true }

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
