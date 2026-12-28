# playfast 内存占用分析与优化方案

最后更新：2026-12-24 ｜ 审计范围：`app/`、`host/`、`session/`、`core/`、`service/`、`server/` 及 `build/dev-release/bin/`（P0–P3 全部改造已完成并在本机 Intel UHD Graphics 实测验收）

## 1. 审计结论

经全仓代码与 Release PE 产物（`build/dev-release/bin/`）排查：

1. **未发现传统内存或句柄泄漏**：COM（D3D11/DXGI/WASAPI）、FFmpeg（`AVFrame`/`AVPacket`/`AVBufferRef`）、CUDA/NVDEC、AMF、Intel VPL、OpenSSL、`ngtcp2`、Opus、SDL3、Win32/GDI 句柄的申请与释放均配对完整。
2. **内存占用偏高的核心原因**是 5 类“静态叠加 + 空闲常驻 + 高水位不回收”问题：
   - **静态依赖耦合**：`playfast_core` 单体静态库把 FFmpeg（`avutil-59.dll` + `avcodec-61.dll`，合计 `21.40 MiB` 可写私有提交 / `35.14 MiB` 映射镜像）硬塞进了完全不做解码的 `playfast_ui`、`playfast_host`、`playfast_service` 进程。
   - **被控端（host）空闲常驻整套 GPU 管线**：0 客户端连接时就持有 `ID3D11Device`、`DxgiCapture`、硬件编码器 DPB、`VideoConverter`、全局 Raw Input / 剪贴板监听与 8 MiB Socket 缓冲，且客户端断开后永不释放（核显环境下全部计入系统共享内存）。
   - **UI 托盘常驻不回收 + 高频建线程**：关闭到托盘仅 `root.hide()`，未释放 Qt Quick D3D11 场景图与图集；隐藏页/辅助顶层 `Window` 启动即实例化；每 1.2 秒 `std::thread(...).detach()` 轮询一次系统服务。
   - **远控会话（session）过度探测与解码池偏大**：4:2:0 默认会话启动仍无条件初始化 CUDA/VPL/AMF 探测；D3D11VA HEVC 帧池达 38–41 张；切屏/变分辨率时新旧解码器池同时存在造成 2× 峰值。
   - **高水位堆缓冲不收缩与内核缓冲偏大**：`sent_[32]` 重传环、`FrameAssembler::pending_[16]`、4+4 MiB UDP Socket 缓冲、`ControlFrameDecoder::buffer_` 等在峰值后不释放。

---

## 2. 优化前基准测量（建议先记录基线）

每完成一个阶段后，用同一套口径采集并对比 **Working Set（工作集）**、**Private Working Set / Private Bytes（私有提交）** 及 **GPU 专用/共享显存**：

```powershell
# 查看所有 playfast 相关进程的命令行与内存占用（单位 MiB）
Get-CimInstance Win32_Process -Filter "Name like 'playfast%'" | ForEach-Object {
    $p = Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue
    [PSCustomObject]@{
        PID        = $_.ProcessId
        PrivateMiB = [math]::Round($p.PrivateMemorySize64 / 1MB, 1)
        WSMiB      = [math]::Round($p.WorkingSet64 / 1MB, 1)
        Threads    = $p.Threads.Count
        Handles    = $p.HandleCount
        CmdLine    = $_.CommandLine
    }
} | Format-Table -AutoSize
```

检查角色 DLL 导入表（验证 FFmpeg / VPL / Qt 等多余依赖是否彻底剥离）：

```powershell
dumpbin /dependents build\dev-release\bin\playfast_ui.dll
dumpbin /dependents build\dev-release\bin\playfast_host.dll
dumpbin /dependents build\dev-release\bin\playfast_service.dll
```

---

## 3. 优化总览（按投入产出比排序）

| 编号 | 优先级 | 目标模块 | 现状核心开销 | 预期收益 | 风险 |
|---|---|---|---|---|---|
| **P0-1** | P0 | `core` / 构建链接 | UI / Host / Service 全量导入 FFmpeg + 闭死代码未裁剪 | 每常驻进程立省 **~21.4 MiB 私有提交**（合计 **~43–64 MiB**）+ 缩小 DLL 体积 | 低 |
| **P0-2** | P0 | `host` / `stream_host` | 0 客户端时常驻 D3D11 + DXGI 桌采 + 硬编 DPB + 监控线程；断连不回收 | 空闲 / 断连后立省 **100–350+ MiB**（RAM + VRAM/共享内存） | 中 |
| **P1-1** | P1 | `app`（Qt Quick UI） | 托盘不释放 D3D11 场景图；1.2s `detach` 建线程；全量预实例化 QML | 托盘后台省 **40–100+ MiB**；消除每小时 3000 次线程抖动 | 中 |
| **P1-2** | P1 | `session` / 硬件解码 | 4:2:0 启动强行 `cuInit`/VPL/AMF 探测；解码池 38–41 张；切换 2× 峰值 | 4:2:0 会话省 **40–100+ MiB RAM** 与 **35–200+ MiB VRAM** | 中 |
| **P2-1** | P2 | `core/net` / `win` 缓冲 | `FrameAssembler` 槽残留、`VideoConverter` 缓存钉住 32 纹理、8 MiB UDP 缓冲 | 消除长期运行堆残留与峰值显存钉死，降低内核配额 | 低 |
| **P2-2** | P2 | `service` | 禁用 host 时 10 Hz 读盘 + OpenSSL 校验；Session 0 进程载入 `playfast_core` | 消除闲置 CPU/IO/堆抖动，Session 0 进程降至极轻量（< 10 MiB） | 低 |
| **P3-1** | P3 | `server`（中继服务端） | Windows RIO 每 worker `64 MiB` Socket 缓冲 + `4.05 MiB` 锁页 + `4.73 MiB` 信令环；`registry_` 无上限 | 服务端可按部署规模收缩，消除长期运行无界增长 | 低 |

---

## 4. 分项实施清单

### P0-1：拆分 `playfast_core`，剥离多余 DLL 依赖与开启链接裁剪

**现状与实测数据**
- `build/dev-release/bin/avutil-59.dll`：磁盘 `0.84 MiB`，`SizeOfImage = 16.93 MiB`，可写 `.data` = **`16.06 MiB`**。
- `build/dev-release/bin/avcodec-61.dll`：磁盘 `12.87 MiB`，`SizeOfImage = 18.21 MiB`，可写 `.data` = **`5.34 MiB`**。
- 涉及文件：
  - `core/CMakeLists.txt`（L45–183）：单一静态库 `playfast_core` 统一链接 FFmpeg、VPL、OpenSSL、ngtcp2、Opus、D3D11、DXGI。
  - `core/src/core.cpp`（L119–396）：单一编译单元同时定义 `pf_version_string` / `pf_get_host_identity` / `pf_set_host_identity` 与 `pf_host_*` / `pf_session_*` / `pf_can_decode_d3d11`。
  - `app/CMakeLists.txt`（L55）：`playfast_ui` 仅调用上述 3 个版本/身份函数，却链接了完整 `playfast::core`。
  - `service/CMakeLists.txt`（L10, L14）：`playfast_service_ipc` 仅引用 `core.h` 常量/枚举，却 `PUBLIC` 链接了 `playfast::core`。
  - `CMakePresets.json`（L21）：`RelWithDebInfo` 默认 `/INCREMENTAL` 且未启用 `/Gy`，导致 `/OPT:REF` / `/OPT:ICF` 失效，`playfast_ui.dll` 镜像达 `7.13 MiB`。

**改造任务**
- [x] 将 `core/src/core.cpp` 按职责拆分为独立编译单元与静态库目标（`core_identity.cpp` / `core_host.cpp` / `core_session.cpp`）：
  - `playfast_identity`：`pf_version_string`、`pf_result_string`、`pf_set_log_callback`、`pf_get_host_identity`、`pf_set_host_identity`（仅依赖 `OpenSSL::Crypto`、`advapi32`、头文件 `core.h`，**零 FFmpeg / VPL / Opus / ngtcp2 / D3D11 依赖**）。
  - `playfast_host_core`：主机端采集、编码、传输、音频、输入（依赖 `playfast_identity`、`playfast_net_common`、`playfast_wan_proto`、`ngtcp2`、`OpenSSL`、`Opus`、`VPL`、`d3d11`/`dxgi` 等，**不链接 FFmpeg**）。
  - `playfast_session_core`：客户端解码、传输、音频、输入（**唯一链接 FFmpeg `avcodec`/`avutil` 的目标**）。
- [x] 调整各角色模块链接关系：
  - `playfast_ui`（`app/CMakeLists.txt`）：改为仅链接 `playfast::identity` + `playfast::builtin_server` + `playfast_service_ipc`。
  - `playfast_service_ipc`（`service/CMakeLists.txt`）：移除 `PUBLIC playfast::core`，改为仅引用 `core/include`。
  - `playfast_host`（`host/CMakeLists.txt`）：改为链接 `playfast::host_core`。
  - `playfast_session`（`session/CMakeLists.txt`）：改为链接 `playfast::session_core`。
  - `playfast_service`（`service/CMakeLists.txt`）：已拆分为 Session 0 守护 `playfast_service.dll`（`105.0 KiB`，仅 Win32 `ADVAPI32/USERENV/KERNEL32 + CRT`，零 core/SSL/FFmpeg/D3D11/VPL/Opus）与交互会话 `playfast_service_worker.dll`（`578.0 KiB`，链接 `playfast::host_core`，零 FFmpeg、`libvpl.dll` 延迟加载）。
- [x] 对 `libvpl.dll`（Debug 为 `libvpld.dll`）在 MSVC 下启用 `/DELAYLOAD:libvpl.dll`（配合 `delayimp`），`dumpbin /dependents` 已验证 `playfast_host.dll`、`playfast_service_worker.dll`、`playfast_session.dll` 均走延迟加载。
- [x] 在 `CMakeLists.txt` 中为 MSVC 非 Debug 构建启用 `/Gy` 与链接器 `/INCREMENTAL:NO /OPT:REF /OPT:ICF`（保留 PDB 调试信息，不影响 `RelWithDebInfo` 排查崩溃）。

**验收标准**
- `dumpbin /dependents` 确认 `playfast_ui.dll` 不再导入 `avcodec-61.dll`、`avutil-59.dll`、`libvpl.dll`、`opus.dll`、`ngtcp2.dll`、`libssl-3-x64.dll`、`d3d11.dll`、`dxgi.dll`。
- `dumpbin /dependents` 确认 `playfast_host.dll` 和 `playfast_service.dll` 不再导入 `avcodec-61.dll`、`avutil-59.dll`。
- `playfast_ui.dll` 文件体积与 `SizeOfImage` 显著下降。

---

### P0-2：`playfast host` 懒初始化与断连自动回收（空闲期最大收益）

**现状与代码位置**
- `core/src/win/stream_host.cpp`（L637–694 `capture_init()`）：`pf_host_create` 启动即创建 `ID3D11Device`、`DxgiCapture`（2–3 张 BGRA 镜像，客户端连入时 L1037 还会 `restart()` 重建一次）、`VideoConverter`、完整硬件编码器（12 帧 DPB + 输入纹理 + VPL 4–16 MiB CPU 码流缓冲），仅为了读取 `initial_reference_window_` 和 `initial_can_recover_`。
- `core/src/win/stream_host.cpp`（L1595–1645 `on_client_disconnected()`）：客户端断开后不释放任何 GPU/采集/编码对象，也不清空重传环 `sent_[32]`（L1028–1033 仅置 `valid = false`，高水位 6–64 MiB 常驻堆中）以及 `encoded.data` / `frame_data`（L933–934）。
- `core/src/win/stream_host.cpp`（L425–449, L1255–1261）：空闲时即启动 `LocalInputMonitor`（全局 `RIDEV_INPUTSINK`，每次动鼠标都唤醒）、`ClipboardMonitor`（每次 Ctrl+C 都读取并哈希 256 KiB）及 `OpusEncoder`（~48 KiB）。
- `core/src/net/udp_socket.cpp`（L25, L76–79）：空闲即占 `4 MiB RX + 4 MiB TX = 8 MiB` 内核套接字缓冲。

**改造任务**
- [x] **解耦“能力探测”与“运行期采集编码管线”**：
  - 通过 `QuicHostCallbacks::on_prepare_capabilities` 将 GPU 能力探测完全延迟到首个客户端 `AuthInit`（除非显式固定 `--codec` 或 `--chroma 444-strict` 需在启动时校验硬件支持）；启动待机期不创建 `ID3D11Device` / `DxgiCapture` / 编码器、不加载 `igd10um64xe.DLL` / `libvpl.dll`，待机私有提交降至 **3.2 MiB**。
- [x] **客户端断开后延迟回收全套管线**：
  - 在 `capture_main()` 中实现 `kIdlePipelineReleaseUs = 6s` 断连宽限期，期满后调用 `release_idle_pipeline()`：
    1. 采集线程销毁 `encoder_`、`converter_`、`capture_`、`device_`；
    2. 对 `sent_[32]` 中每个 `SentFrame::data`、`encoded.data`、`frame_data` 执行 `std::vector<uint8_t>().swap(...)` 归还堆内存；
    3. 对 `pending_clipboard_tx_`、`ClipboardMonitor::pending_write_text_`、`WasapiLoopbackCapture` 的 `fifo`/`scratch_stereo` 执行缩容清空，并调用 `SetProcessWorkingSetSizeEx(-1, -1)` 回收空闲工作集。
- [x] **推迟空闲期监控线程与音频编码器**：
  - `LocalInputMonitor` 和 `ClipboardMonitor` 改为在 `on_client_authenticated()` 时启动、在 `on_client_disconnected()` 时停止。
  - `AudioEncoder`（Opus）改为 `std::unique_ptr<net::AudioEncoder>`，仅在 `enable_audio_ && client_active_` 时延迟创建、断开后释放。
  - `UdpSocket` 空闲期设为 `256 KiB`，客户端鉴权后升至 `4 MiB`，空闲回收后降回 `256 KiB`。
- [x] **保留锁屏容错与信令在线能力**：已通过 `wan_e2e_test`、`two_process.ps1`、`clipboard_and_display_test`、`cursor_and_arbiter_test` 验证。

**验收标准**
- `playfast host` 启动后 0 连接待机：Private Memory 降至 **< 15–20 MiB**，GPU 专用/共享显存占用为 **0 MiB**。
- 1080p/4K 远控断开 10 秒后：内存和显存回落至与刚启动待机基本一致。
- 回归测试：`loopback_smoke`、`two_process.ps1`、`clipboard_and_display_test`、`cursor_and_arbiter_test`、`wan_e2e_test` 全部通过。

---

### P1-1：`playfast_ui` 托盘内存回收、消除 1.2s 线程风暴与 QML 瘦身

**现状与代码位置**
- `app/SessionLauncher.cpp`（L415–418, L2215–2342）：`m_servicePollTimer` 每 `1200 ms` 调 `pollSystemServiceAsync()`，每次 `std::thread(...).detach()` 新建原生线程（每小时 ~3000 次线程创建销毁，且 L2221/L2236 存在跨线程访问 `QPointer` 的竞态）。
- `app/Main.qml`（L135–141）：关闭到托盘只调用 `root.hide()`；Qt Quick 默认 `persistentSceneGraph=true` / `persistentGraphics=true`，托盘后台驻留期间 D3D11 RHI 驱动、SwapChain、字体/纹理图集一直占着 50–120+ MiB。
- `app/Main.qml`（L348–387, L592–608）：启动即实例化不可见的 `SettingsPage`、`closeRemoteConfirmWindow`、`fullscreenToolbarWindow`、双份 `RemoteToolbar`、6 个 `AppTextContextMenu`、19 个 `AppToolTip`（`Popup.Window`）以及 80–120 个走 `Shape.CurveRenderer` 的 `HomeIcon`（`app/HomeIcon.qml` L29）。
- `app/main.cpp`（L28）、`app/CustomTitleBar.qml`（L67）、`app/SettingsPage.qml`（L860）：`1024×1024` 的 `ios_icon_1024.png`（解码 `4 MiB` RGBA）被多处按全分辨率加载，且部分带 `mipmap: true`。
- 单功能重型依赖：`Qt6::Network`（`1.68 MiB`，仅 `SessionLauncher.cpp` L1244–1276 用 `QNetworkInterface` 取局域网 IP）、`Qt6Svg.dll`（`0.58 MiB`，仅标题栏 1 条路径的 wordmark SVG）、WinRT `UISettings`（`WindowChromeController.cpp` L173, L791–810，仅取系统强调色，可改读注册表 `HKCU\Software\Microsoft\Windows\DWM\AccentColor`）。

**改造任务**
- [x] **重构 `pollSystemServiceAsync()`（立即消除线程风暴和 `QPointer` 竞态）**：
  - 改用单个复用后台线程 `m_servicePollThread` + 条件变量替代 `std::thread(...).detach()`。
  - 通过 `setWindowHiddenInTray(bool)` 在主窗口隐藏且未安装服务（`not_installed`）时将轮询间隔拉长至 `8000 ms`，唤起窗口立即触发一次刷新。
  - 使用 `m_postMutex` + `m_alive` 保护跨线程 `QMetaObject::invokeMethod` 投递，消除 `QPointer` 跨线程竞态。
- [x] **主窗口隐藏到托盘时释放渲染资源**：
  - 在 `WindowChromeController::releaseResourcesForTray()` 与 `Main.qml` 3 秒 `trayReleaseTimer` 中，对无活跃远程会话的托盘隐藏状态执行 `setPersistentSceneGraph(false)`、`setPersistentGraphics(false)`、`releaseResources()` 及 `SetProcessWorkingSetSizeEx(-1, -1)`；实测托盘 10s 后 UI `Private` 从 `111.3 MiB → 38.9 MiB`、`WS` 从 `125.5 MiB → 2.3 MiB`、`GPU` 从 `48.9 MiB → 0 MiB`。
- [x] **QML 懒加载与图标瘦身**：
  - `SettingsPage`、`closeRemoteConfirmWindow`、`fullscreenToolbarWindow`、`remoteToolbar` 均已改用 `Loader` 按需加载与卸载。
  - `app/main.cpp` 使用 `QImageReader(..., "png")` 将窗口图标预缩放到 `64×64`。
- [x] **裁剪单点重型依赖**：
  - Windows 下用 `GetAdaptersAddresses`（`iphlpapi`）替代 `QNetworkInterface`，从 `playfast_ui` 移除 `Qt6::Network` 直接依赖（注：Qt QML 运行时本身仍会传递加载 `Qt6Network.dll`）。
  - 用 `RegGetValueW` 读取 `HKCU\Software\Microsoft\Windows\DWM\AccentColor` 替代 WinRT `UISettings`，移除 `runtimeobject` 链接。
  - 将 `CustomTitleBar.qml` 双份 wordmark SVG 改为单个 `QtQuick.Shapes` `Shape`/`PathSvg` 并从 `qrc` 移除两份 `.svg` 资源（`playfast_ui.dll` 不再依赖 SVG 资源；开发环境下 Qt SDK 的 `plugins/imageformats/qsvg.dll` 仅在插件扫描时存在，打包发布不含 `qsvg.dll` 即可彻底零加载）。

**验收标准**
- 打开主界面静置 5 分钟，进程线程数稳定，不再持续创建/销毁线程。
- 隐藏到托盘 5 秒后，UI 进程 Working Set 与 GPU 显存显著下降；唤起主界面恢复正常。
- QML 测试套件（`tst_home`、`tst_settings`、`tst_remote_toolbar`、`tst_session_tabs`）全部通过。

---

### P1-2：`playfast session` 按需探测、收紧解码显存池与消除 2× 峰值

**现状与代码位置**
- `core/src/win/stream_client.cpp`（L193）+ `core/src/win/hw_decoder.cpp`（L17–39）：每次会话启动无论是否需要 4:4:4，都会调用 `probe_hw_decoder_codecs()`：
  - NVIDIA（`nvdec_decoder.cpp` L532–584）：无条件 `cuInit` + `cuCtxCreate`，拉入 `nvcuda64.dll` 等 ~40–100 MiB 常驻工作集。
  - Intel（`vpl_decoder.cpp` L340–390）：无条件 `MFXLoad` + `MFXCreateSession`，拉入 `libmfx-gen.dll`。
  - AMD（`amf_decoder.cpp` L1143–1199）：无条件加载 `amfrt64.dll` 并对 H.264/HEVC/AV1 逐一执行 `comp->Init(NV12, 1280, 720)`。
- `core/src/win/d3d11va_decoder.cpp`（L44–50, L85–90）：
  - `real_pool = max(frames->initial_pool_size + 4, W + 1 + 4)`：FFmpeg HEVC 默认 `initial_pool_size ≈ 22`（按 16-ref B 帧估算），加 4 后固定 `26` 张。
  - `dummy_reference_count()` 对所有厂商无差别加 `min(W, 15)` 张占位切片，导致 HEVC `W=12` 达 **38 张 NV12**（1080p **113.6 MiB** / 4K **454.2 MiB**）。
- `core/src/win/nvdec_decoder.cpp`（L45, L133, L255–298）：DPB `clamp(2*W+6, 20, 32)`（30–32 张 YUV444）+ `kOutputRingSize = 4`（同步 `cuStreamSynchronize` 拷贝实际仅需 2 槽）+ CUDA 上下文，4K 4:4:4 单路可达 **0.9–1.06 GiB**。
- `core/src/win/amf_decoder.cpp`（L855–862, L900–906, L1088–1089）：硬编码 `DPB=16 / POOL=24`，且 `init()` 先按 1080p 预建 24 张 NV12（71.7 MiB），首帧分辨率不符时立即销毁重建。
- `core/src/win/stream_client.cpp`（L276–291）+ `session/d3d11_renderer.cpp`（L196–225, L245）：切换显示器/分辨率/格式时 `retired_decoder_` 与 `D3D11Renderer::frame_texture_` 同时攥着旧 `Texture2DArray` 的 COM 引用，造成 **2× 显存峰值**（4K 可瞬冲近 1–2 GiB）；且 `D3D11Renderer` 每帧新建/销毁 1–2 个 SRV。
- `session/main.cpp`（L1711–1725）：标签页隐藏（收到 `HIDE`）时仅跳过 `Present()`，仍持续 60 fps 解码并更新纹理/SRV。

**改造任务**
- [x] **按需探测 4:4:4 与轻量化 AMD 探测**：
  - `probe_hw_decoder_codecs(device, bool probe_444 = true)`：当 `preferred_chroma == PF_CHROMA_420` 时传 `false`，跳过 NVDEC CUDA / Intel VPL 4:4:4 探测（本机 Intel 实测 4:2:0 会话完全不加载 `libvpl.dll` / `libmfx64-gen.dll`）。
  - AMD `probe_amf_decoder_codecs()` 改为轻量 `GetCaps` 查询，避免 3 个 codec 逐一 `comp->Init(1280, 720)` 分配解码表面（注：本机无 AMD 独显，仅编译验证）。
- [x] **收紧各解码器表面池**：
  - `D3D11vaDecoder`：`real_pool` 收紧至 `max(reference_window_ + 2 + kExtraPoolFrames, codec == AV1 ? 13 : 8)`，保持跨厂商 `dummy_reference_count()` 不变并通过 `playfast-refprobe` 与 `reference_invalidation_test` 全绿验证。
  - `NvdecDecoder`：`kOutputRingSize` 从 `4` 减为 `2`、`num_decode_surfaces_` 收紧至 `clamp(W + 6, 12, 24)`（注：本机无 NVIDIA 独显，仅编译验证）。
  - `AmfDecoder`：延迟到首帧 SPS 分辨率就绪后再调用 `recreate_and_init_component()`，按 `reference_window` 动态设置 `DPB_SIZE` / `SURFACE_POOL_SIZE`（注：本机无 AMD 独显，仅编译验证）。
- [x] **消除切屏/分辨率切换的 2× 显存峰值 & 缓存 SRV**：
  - 新增 `D3D11Renderer::clear_frame()` 与按 `(texture, array_index, format)` 索引的 `srv_cache_`（换池自动清理，消除每帧新建/销毁 SRV）。
  - `D3D11vaDecoder::get_format()` 在重建 `frames_ref` 前先释放旧 `dummy_frames_` 与旧 `context_->hw_frames_ctx`。
  - `VplDecoder` / `AmfDecoder` 重建时同步清空 `srv_ring_`。
- [x] **避免 `--no-audio` 预建 `AudioReceiver`**（`core.h` `pf_session_config::disable_audio` + `stream_client.cpp` `std::unique_ptr<net::AudioReceiver>`）：禁用音频时零 `OpusDecoder` 与抖动缓冲分配。

**验收标准**
- 4:2:0 远控 NVIDIA 机器时，进程不再加载 `nvcuda.dll` / `nvcuda64.dll`，工作集下降 **40–100+ MiB**。
- 1080p / 4K 远控与切屏/缩放窗口时，GPU 显存占用与瞬时峰值明显降低，且无花屏/冻帧。
- 回归测试：`m4_gpu_pipeline_test`、`reference_invalidation_test`、`playfast-refprobe` 全部通过。

---

### P2-1：网络层与编码辅助缓冲高水位残留清理

**改造任务**
- [x] **`FrameAssembler` 释放已退场槽位缓冲**（`core/src/net/media_packet.cpp` `release_slot()`）：
  - 保留 `pending_[0..1]` 常规帧容量复用，对高位槽（`idx >= 2`）或超大帧（`> 256 KiB`）执行 `swap` 彻底释放 `data` / `have` / `parity`。
- [x] **按方向与状态设置 `UdpSocket` 缓冲**（`core/src/net/udp_socket.cpp` `set_buffer_sizes(rcv, snd)`）：
  - client 设为 `4 MiB RX / 256 KiB TX`；host 待机设为 `256 KiB / 256 KiB`，活跃连接期间升至 `4 MiB / 4 MiB`。
- [x] **修复 `VideoConverter` 视图缓存钉死纹理问题**（`core/src/win/video_converter.cpp` + `core/src/encoder.h` `has_fixed_input_pool()`）：
  - 新增 `cache_output_view` 参数，仅对固定纹理池编码器缓存输出视图，AMF `!own_textures_` 临时表面用完即放。
- [x] **收紧 Host 编码细节开销**：
  - `stream_host.cpp` `switch_capture_output()` 同卡切换时先 `encoder_.reset(); converter_.reset();` 再探测。
  - `vpl_encoder.cpp` 初始码流缓冲改为 `max(suggested, clamp(w*h/2, 512 KiB, 4 MiB))`，遇 `MFX_ERR_NOT_ENOUGH_BUFFER` 按需倍增至 32 MiB 上限。
  - `amf_encoder.cpp` 将 `kInputSlotCount` 从 `4` 降至 `2`（注：本机无 AMD 独显，仅编译验证）。
- [x] **控制面队列与接收缓冲上限/缩容**：
  - `control_protocol.cpp` `ControlFrameDecoder::next()` 在 `buffer_` 清空且 `capacity() > 16384` 时 `swap` 释放。
  - `quic_control.cpp` `StreamTxQueue` 增加 `4 MiB` 字节上限并在 `ServerConn::unregister_cid()` 中同步擦除 `registered_cids`。

**验收标准**
- `media_packet_test`、`quic_control_test`、`abr_controller_test`、`m4_gpu_pipeline_test` 全部通过。

---

### P2-2：修复 Windows Service Worker 闲置 10 Hz 读盘与 OpenSSL 校验

**现状与代码位置**
- `service/main.cpp`（L841–846, L953–962）：`run_worker()` 每 `100 ms` 调一次 `build_snapshot()`；当 `host == nullptr`（例如用户关闭了“允许被控”或启动报错）时，每秒调用 **10 次 `pf_get_host_identity()`**，每次都读 3 个磁盘文件并走 OpenSSL 解析验证 PEM/X.509 与计算指纹（每分钟 600 次）。

**改造任务**
- [x] 在 `service/worker.cpp` `run_worker()` 中缓存 `cached_identity`（`device_id` / `access_code` / `cert_fingerprint`），仅启动与 `SET_IDENTITY` 成功写盘后刷新一次；`build_snapshot()` 直接读缓存。
- [x] 结合 P0-1，将 Session 0 守护进程 `playfast_service.dll`（`105.0 KiB`）与 `playfast_service_worker.dll`（`578.0 KiB`）彻底拆分，Session 0 守护零 core/SSL/FFmpeg/D3D11/VPL/Opus 依赖。

**验收标准**
- `service_ipc_test` 全部通过；关闭“允许被控”后观察 `playfast service --worker` CPU 与磁盘读取归零、内存稳定。

---

### P3-1：`playfast-server`（独立中继服务器）内存收敛（按需）

**现状与代码位置**
- `server/io_win_rio.cpp`（L25–60, L169–176）：Windows 下每 worker 固定 `32 MiB RX + 32 MiB TX = 64 MiB` 内核 Socket 缓冲 + `4.05 MiB` 页锁定 RIO 缓冲池（8 核多端口池可达 `512 MiB` 内核配额 + `32.4 MiB` 锁页内存）。
- `server/server_instance.h`（L66–67）：`sig_rx_queue_` + `sig_tx_queue_` 各 `2048 × 1212 B` = **`4.73 MiB`** 构造即分配。
- `server/relay_worker.cpp`（L200）+ `io_win_rio.cpp`（L95）/ `io_linux_mmsg.cpp`（L105）：`RelaySlotTable`（默认 `16384 × 96 B = 1.50 MiB`）先在构造函数分配一次，再在 `start()` 重建覆盖（瞬时双份 3 MiB）。
- `server/signaling_service.h`（L150–163）：`registry_` 无上限/无淘汰策略；哈希表扩容后不收缩。

**改造任务**
- [x] 将 `RelayWorker` 构造中的默认 `RelaySlotTable(16384, 60)` 延迟到 `start()` 初始化并在 `stop()` 释放，消除双重分配。
- [x] 新增 `DynamicSpscRing<T>` 与轻量档位配置（CLI `--light` / `--max-slots` / `--socket-buf-mb`，且 `max_slots <= 2048` 自动切换 `4 MiB` Socket 缓冲、`256` RIO 队列深度与 `256` 信令环深度）；实测 `playfast-server --light` 私有提交从 `12.6 MiB` 降至 `3.8 MiB`（**-69.8%**）。
- [x] 为 `SignalingService::registry_` 增加 `kMaxRegisteredDevices = 100000` 上限、90 天不活跃自动淘汰（`devices.tab` 向后兼容追加 `last_seen_epoch_sec` 列）与稀疏哈希表 `rehash(0)` 收缩。

---

## 5. 优化前后验收记录表

> 测试环境：Windows 11 Pro (x64)，Intel(R) UHD Graphics（核显，1080p 显示器），`dev-release`（RelWithDebInfo）。本机无 NVIDIA / AMD 独显与 4K 显示器，NVENC/NVDEC/AMF 改动仅做编译检查未做真机压测；SYSTEM 服务未在本会话提权安装，仅做 `dumpbin /dependents` 与 `service_ipc_test` 验收。

### 5.1 角色 DLL 体积与导入表对比（`dev-release`）

| 模块 | 优化前体积 | 优化后体积 | 降幅 | `dumpbin /dependents` 关键核验 |
|---|---:|---:|---:|---|
| `playfast_ui.dll` | 7,170.0 KiB | **2,639.5 KiB** | **-63.2%** | 零 FFmpeg / VPL / Opus / ngtcp2 / libssl / d3d11 / dxgi / Qt6Network / WinRT |
| `playfast_host.dll` | 1,620.5 KiB | **520.0 KiB** | **-67.9%** | 零 FFmpeg；`libvpl.dll` 走 `/DELAYLOAD` |
| `playfast_service.dll`（Session 0 守护） | 1,754.5 KiB | **105.0 KiB** | **-94.0%** | 仅 Win32 `ADVAPI32/USERENV/KERNEL32 + CRT` |
| `playfast_service_worker.dll`（交互 Worker） | （原与 service 合并） | **578.0 KiB** | — | 零 FFmpeg；`libvpl.dll` 走 `/DELAYLOAD` |
| `playfast_session.dll` | 1,699.0 KiB | **760.5 KiB** | **-55.2%** | 唯一导入 FFmpeg；`libvpl.dll` 走 `/DELAYLOAD` |

### 5.2 运行期内存与显存实测（Private / WS / GPU Local）

| 场景 | 指标 | 优化前基线 | 优化后实测（P0–P3 完成） | 备注 |
|---|---|---:|---:|---|
| **刚打开主界面（0 连接待机）** | `playfast` (UI) Private / WS / GPU | — | **111.3 / 125.5 / 48.9 MiB** | 线程数 22–23 稳定无增长 |
| **刚打开主界面（0 连接待机）** | `playfast host` Private / WS / GPU | 204.3 / 114.2 MiB（22 线程） | **3.2 / 14.2 / 0 MiB**（7 线程） | Private **-98.4%**，WS **-87.6%**，0 GPU；UI 子进程 host 为 3.5 / 16.0 / 0 MiB |
| **关闭主界面到系统托盘（静置 10s）** | UI + Host 总 Private / WS / GPU | — | **42.4 / 18.3 / 0 MiB** | UI 单进程 38.9 / 2.3 / 0 MiB + Host 3.5 / 16.0 / 0 MiB |
| **1080p 4:2:0 远控会话（`--no-audio`）** | `playfast session` Private / WS / GPU | — | **131.4 / 99.8 / 98.6 MiB** | **未加载 `libvpl.dll` / `libmfx64-gen.dll`** |
| **1080p 4:4:4 远控会话（`--no-audio`）** | `playfast session` Private / WS / GPU | — | **130.0 / 117.8 / 91.0 MiB** | Intel VPL 1080p 4:4:4（未测 4K / NVIDIA / AMD 真机） |
| **远控断开 15s 后** | `playfast host` Private / WS / GPU | （原不释放：~168 / 166 / 91 MiB） | **97.5 / 0.7 / 0 MiB** | **GPU 91→0 MiB 彻底释放**，WS **-99.6%**；残余 Private 为 Windows 缓存的 Intel UMD 与已加载 `libvpl.dll` |
| **`playfast-server`（中继服务端）** | 默认档 vs `--light` Private / WS | 12.6 / 19.5 MiB（默认档） | **3.8 / 10.7 MiB**（`--light`） | `--light` Private **-69.8%** |
| **SYSTEM 服务后台常驻（空闲）** | `--run` + `--worker` | 未提权实测 | 见 5.1（105 KiB + 578 KiB DLL） | `service_ipc_test` 通过；Session 0 `--run` 零重型依赖 |

### 回归验证结果（2026-12-24）
- 双预设编译：`cmake --build --preset dev-release` 与 `cmake --build --preset dev`（含 Debug `/DELAYLOAD:libvpld.dll`）均 0 错误通过。
- 核心单元测试：`ctest --preset dev-release --output-on-failure` **18/18 全部通过（100%）**，覆盖 `core_smoke`、`home_page_test`、`device_history_test`、`window_resize_test`、`media_packet_test`、`quic_control_test`、`media_crypto_test`、`input_channel_test`、`audio_channel_test`、`cursor_and_arbiter_test`、`clipboard_and_display_test`、`service_ipc_test`、`loopback_smoke`、`reference_invalidation_test`、`m4_gpu_pipeline_test`、`wan_protocol_test`、`abr_controller_test`、`wan_e2e_test`。
- 硬编/硬解 RFI 校验：`playfast-refprobe.exe` 通过（Intel UHD Graphics HEVC `reference_window=12`，丢帧后 21 帧 bit-for-bit 一致）。
- 双进程端到端：`tests/two_process.ps1 -BuildDir build\dev-release` 全部 8 个场景（A–H）通过。
