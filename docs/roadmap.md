# playfast 进度和待办

最后更新：2026-12-25 ｜ 技术方案和理由见 [design.md](design.md)

## 1. 现在到哪了

**M1（Windows 本机回环）、M2（传输）、M3（被控端与实用化）、M4（跨厂商硬件编解码 + 全显存 4:4:4）与 M5（信令、打洞、中继与 ABR）已完成**。在 [2026-12-25 审计](audit-report-2026-12-25.md) 的单屏 Intel UHD 环境中，`dev`（Debug）与 `dev-release`（RelWithDebInfo）均 `ctest` 18/18 通过，包含 `loopback_smoke`。无可用桌面或硬件编解码器时，相关测试仍可能按环境跳过。

- **M5（2026-12-07 完成，已在混合双显卡开发机上完成真 GPU 零 IDR ABR、单端口 Windows-RIO 全链路 E2E 与 200/500 并发会话压测）**：
  - **单端口独立信令 + 高并发 4 字节裸 UDP 中继服务器（`server/`、`playfast-server`，亦支持 `playfast server ...` 启动）**：默认复用单个 UDP 端口 `36881`（编译期 `-DPF_DEFAULT_SERVER_PORT` 与运行期 `-p`/`--port` 均可修改），零 Qt/SDL/FFmpeg/D3D11/ngtcp2 依赖（`dumpbin` 仅依赖 `libcrypto-3-x64.dll` 与系统 DLL），支持 `-DPLAYFAST_SERVER_ONLY=ON` 极简编译 Linux VPS 版。
  - **防扫描黑洞服务器密钥（`server.key` + `--reset-key`）**：首次启动 CSPRNG 生成 192-bit `pfk_...` 密钥并显著打印一次明文（受限文件权限写盘），后续启动静默加载绝不再打印明文（仅输出公开 `key_id`），传 `--reset-key` 重新生成覆盖并再次显著打印；所有 `0x0E` 信令包末尾强制附带 `8B 盐 + 16B HMAC` 尾签，未持密钥探测包 0 字节静默丢弃；`0x08/0x09` 裸中继包零加密零尾签，对转发延迟零影响。
  - **极致低延迟零拷贝转发核**：Linux 实现 `SO_REUSEPORT` + 免特权 `SO_ATTACH_REUSEPORT_CBPF` + `epoll` + `recvmmsg/sendmmsg`；Windows 实现原生 Winsock Registered I/O（`Windows-RIO`）统一锁页零拷贝缓冲池 + `RIO_MSG_DEFER`/`RIO_MSG_COMMIT_ONLY` 批量收发 + 无锁 `SpscRing` 信令剥离。Release 压测（1204B 线长包，含双程 Windows 回环协议栈）：单核单端口 200 并发会话 @ 400 Mbps 达 **100.00% 交付、p50 = 33.3 us / p95 = 55.1 us / p99 = 116.1 us**；4 核多端口 500 并发会话 @ 1.00 Gbps 达 **100.00% 交付、p50 = 71.7 us / p95 = 271.3 us**；极限冲刷峰值 **138,180 转发 PPS（1.33 Gbps 转发 / 2.66 Gbps 本机回环总吞吐）**。
  - **NAT 穿透、4B 中继兜底与运行期热升级（`core/src/net/nat_traversal.*`）**：自建 `playfast-server` 在已鉴权的信令交换中提供观测到的公网端点，不再解析或访问第三方 STUN。按设备 ID 拨号时并发尝试 P2P 打洞（200 ms 优先窗口）与 4B 中继绑定；中继起播后前 2.5 s 继续后台试探直连，成功后不断流、不重鉴权切换到 P2P。
  - **视频起播保护**：中继或 RTT `>= 25 ms` 关闭视频 NACK，缩短乱序等待。起播前 1.5 s 和所有关键帧默认至少使用 10% FEC，关闭 NACK 时后续帧也保留冗余；首帧交付前按 RTT 缩放关键帧重试间隔。
  - **零 IDR 码率自适应（`core/src/net/abr_controller.*` + 三厂商编码器动态调码率）**：NVENC / AMF / Intel VPL 全部实装无 IDR 运行时 `set_bitrate_kbps()`（真机 AMD AMF + NVIDIA NVENC 4 套硬编 H.264/HEVC 各 5 档切码率共 160 帧实测 **0 次意外 IDR**）；接收端首包单向排队延迟 + 40 B 扩展 `ClientReport` 配合防静态桌面塌缩与中继限速封顶策略。CLI（`host`/`session`/`server`）、Windows 服务配置与 Qt 主界面（服务器地址/密钥隐藏输入框、信令在线徽标、强制中继开关、统一 6 位 ID/局域网 IP 连接入口）全链路打通。
- **M4（2026-12-06 完成，已在 NVIDIA GeForce RTX 3080 Laptop GPU 与 AMD Radeon(TM) Graphics 核显输出混合双显卡平台上完成真硅片硬编硬解、4:4:4 亚像素文字画质、跨厂商互操作与参考帧失效实测）**：
  - **NVIDIA NVENC 零拷贝硬件编码器（`core/src/win/nvenc_encoder.*`）**：运行时从 `System32` 动态加载 `nvEncodeAPI64.dll`（向后兼容 12.1 结构宏，无链接期 DLL 依赖），支持 H.264、HEVC、AV1（Ada+），D3D11 `NV12`（4:2:0）与 `AYUV`（4:4:4）纹理零拷贝直读，`ULTRA_LOW_LATENCY` VBR 无 B 帧无 lookahead，并通过 `nvEncInvalidateRefFrames` 实现参考帧失效（RTX 3080 实测 H.264 4:2:0、HEVC 4:2:0 与 HEVC 4:4:4 丢帧恢复均 100% 逐字节吻合）。
  - **AMD AMF 硬件编解码与混合双显卡协同（`core/src/win/amf_encoder.*`、`amf_decoder.*`）**：运行时从 `System32` 动态加载 `amfrt64.dll`（析构先释放全部 AMF COM 接口再 `FreeLibrary`，按 `VendorId == 0x1002` 严格隔离非 AMD 设备）。编码端覆盖 H.264、HEVC、AV1（RDNA3+）硬件 4:2:0、4 槽 D3D11 `NV12` 零拷贝输入、`ULTRA_LOW_LATENCY` 及 LTR 环形参考帧失效（解决 VCN 2.x HEVC 1-based LTR 槽位、AMF 1.4.26 回读槽位索引与 `MaxPicOrderCntLsb = 16` 窗口上限 `W = 7`，H.264 `W = 12`，恢复打标避让锚点槽位）；解码端新增原生 `AmfDecoder`（`AMFVideoDecoderUVD_H264_AVC` 直出零拷贝 `SHADER_RESOURCE` NV12，720p 平均 **0.44 ms/帧**，根治 AMD D3D11VA H.264 在 RFI `frame_num` 跳变时的画面冻结），AMD HEVC/AV1 则走 `D3D11vaDecoder`（720p 平均 **0.38 ms/帧**，绕开 AMF 1.4.26 HEVC LTR 第 17 帧固件 bug）。同步新增 `pf_can_decode_d3d11`、AMD 核显输出笔记本按需切换独显硬解渲染（CASO `FLIP_DISCARD`）、跨显卡显示器热切换自动重协商以及远端 `preferred_chroma` 传递修复。AMD Radeon Graphics 实测 1080p / 2560×1600 硬编均值 **5.6 / 8.0 ms/帧**，跨 AMD↔NVIDIA 双向硬编硬解与 RFI 100% 逐字节一致。
  - **Intel VPL 扩充（`core/src/win/vpl_encoder.cpp`、`vpl_decoder.*`）**：编码新增 AV1 4:2:0 与 HEVC RExt 4:4:4（`MFX_FOURCC_AYUV`），解码新增 oneVPL HEVC RExt 4:4:4 硬解直出 `DXGI_FORMAT_AYUV` 显存纹理。
  - **全显存端到端硬件 4:4:4 管线与协议协商**：控制协议升至 v2，联合协商 4:2:0 与 4:4:4 硬件能力位（`PF_CHROMA_420` 默认、`PF_CHROMA_444` 软偏好无感回退硬件 4:2:0、`PF_CHROMA_444_STRICT` 强求硬件 4:4:4，绝不软编软解）；主机端用预编译 HLSL `bgra_to_ayuv.hlsl` 直接在 GPU 上把 BGRA 转为 BT.709 `AYUV`（绕开 NVIDIA D3D11 VideoProcessor 不输出 `AYUV` 的硬件限制，往返 PSNR 52.20 dB）；客户端新增 NVIDIA `NvdecDecoder`（`nvcuda.dll` + `nvcuvid.dll` HEVC 4:4:4 硬解 + CUDA–D3D11 3 切片 `R8_UNORM` 纹理数组互操作，按实际编码尺寸分配 DPB 省下 >12 GB 显存）及 `D3D11Renderer` 多格式像素着色器（`ps_main` / `ps_yuv444` / `ps_ayuv`）；CLI（`--chroma` / `--444`）、Windows 服务配置、Qt 主界面（“4:4:4 锐利文字模式”复选框与状态展示）和跨厂商 `playfast-refprobe` 全部打通。RTX 3080 720p@25Mbps 实测 1 像素彩色小字笔画 RGB PSNR 从 4:2:0 的 **10.11 dB** 跃升至 HEVC 4:4:4 的 **44.22 dB（+34.12 dB）**，1080p HEVC 4:4:4 硬编均值 **6.23 ms/帧**。
  - **DXGI 锁屏容错优化**：`DxgiCapture::create()` 在启动期遇到锁屏/UAC `E_ACCESSDENIED` 时初始化桌面几何尺寸并延迟到解锁后自动建采集流，保证后台服务或锁屏状态启动 `pf_host` 时控制面、音频与输入仲裁立即可用。
- **M3 第 1 步（2026-12-03 完成，已通过真实双机局域网键鼠操作实测）**：
  - **跨平台统一单可执行文件架构**：将原先的 `playfast.exe`、`playfast-host.exe`、`playfast-session.exe` 收敛为唯一用户入口 `playfast`（Windows `playfast.exe` / Linux `playfast` / macOS `Playfast.app`）+ 动态按需加载的角色模块（`playfast_ui`、`playfast_host`、`playfast_session`，后续新增 `playfast_service`），启动即同时具备被控（自动托管本地 `playfast host` 或自动接管本机 SYSTEM 服务）与控制远端能力，且角色间零多余依赖（host/service 不加载 Qt/SDL、session 不加载 Qt），跨平台 `stdin` 管道防孤儿。
  - **Windows `SendInput` 操作系统级键鼠输入注入**（`core/src/win/input_injector.*`）：接入 M2 加密输入通道，支持多显示器含负坐标与 DPI 缩放比例映射、USB HID Usage Page 0x07 → Windows PS/2 Set 1 硬件扫描码映射、小数平滑滚轮累加，以及控制端断连/超时/主机退出时自动释放未松开按键防粘键。
- **M3 第 2 步（2026-12-04 完成，用户简单测试正常、未做压力测试）**：
  - **端到端低延迟系统音频（WASAPI Loopback + Opus 1.5.2 + SDL3 AudioStream）**：48 kHz 立体声 10 ms 帧（`OPUS_APPLICATION_RESTRICTED_LOWDELAY`，默认 128 kbps），经加密 UDP 媒体面传输并自带 1-frame 冗余捎带（零等待无损恢复单包丢包）、20 ms 抖动缓冲与 Opus PLC 淡入淡出防爆音；支持热插拔与设备失效自动恢复、静音尾帧节能、本机回环防啸叫默认静音、会话窗 `Ctrl+Alt+M` 静音热键，以及主界面“共享系统音频”实时开关。
- **M3 第 3 步（2026-12-04 完成，用户实测本地抢占正常）**：
  - **光标形状分离传输与本地硬件绘制**：被控端经 DXGI 采集全部三种指针格式（`COLOR` / `MONOCHROME` / `MASKED_COLOR`，支持静态桌面 `cursor_only` 即时下发），归一化为 RGBA32（XOR 反色光标加 1 px 白色描边）+ RLE 压缩 + 16 项双端对称 LRU 缓存，经 20-bit 扩展帧 QUIC 控制流可靠同步；控制端经 `pf_session_poll_cursor` 渲染为 SDL3 彩色硬件光标，移入画面视口零延迟跟随、移入黑边/离窗/失焦自动还原系统默认光标。
  - **被控端本地键鼠 5 秒防争抢优化**：被控端通过独立后台 Windows Raw Input 线程（`HWND_MESSAGE` + `RIDEV_INPUTSINK`）结合双重反自激过滤（`hDevice == nullptr` + `SendInput` 注入标签 `kInjectedInputTag`）识别真实物理键鼠活动；一旦检测到本地输入立即释放所有远端已按下键并在 5 秒内屏蔽远端键鼠注入（持续本地操作自动续满 5 秒，鼠标移动带 4 px / 300 ms 防误触死区，屏蔽期照常回发 `input_ack` 杜绝 5 秒后积压事件重放），并经 QUIC `InputStateMsg` 和主界面实时显示倒计时。
- **M3 第 4 步（2026-12-05 完成，已通过 `clipboard_and_display_test` 单元测试与双进程回归）**：
  - **双向文本剪贴板同步 + 多显示器热切换 + 安全桌面跟随底层**：经 QUIC 控制流新增 `clipboard_text (9)`、`display_list (10)`、`select_display (11)` 消息与 256 KiB UTF-8 上限；`WinClipboardMonitor`（`AddClipboardFormatListener` + SHA-256 哈希防回环）与 `playfast_session`（`SDL_EVENT_CLIPBOARD_UPDATE`）实现实时双向文本同步；被控端支持运行时热切换 DXGI 显示器并同步刷新编码器/映射坐标/光标且不断流，控制端支持 `Ctrl+Alt+N` 与 `Ctrl+Alt+1..9` 快捷键切屏；`desktop_util` 实现 `OpenInputDesktop` / `SetThreadDesktop` 安全桌面跟随（采集、注入、剪贴板三线程联动）。
- **M3 第 5 步（2026-12-05 完成，已通过 `service_ipc_test` 含真实 Worker 进程 E2E 验证，管理员安装/安全桌面真机实测待测）**：
  - **Windows SYSTEM 服务（`playfast service`）+ Named Pipe IPC**：新增 `playfast_service.dll`（零 Qt/SDL）与 `playfast_service_ipc` 静态库。Session 0 守护（`--run`）监听活动控制台会话并通过复制 SYSTEM Token + `TokenSessionId` + `CreateProcessAsUserW(..., L"winsta0\\default")` 在当前交互会话拉起 `NT AUTHORITY\SYSTEM` Worker（`--worker`），单主线程托管 `pf_host`（启用 `follow_input_desktop` 跟随 Winlogon/UAC 并突破 UIPI），对外暴露仅限本地的 Named Pipe `\\.\pipe\playfast_service_v1`（`PIPE_REJECT_REMOTE_CLIENTS`，DACL 仅放行 SYSTEM / BA / IU）；配置、独立身份与 2 MiB 轮转日志持久化于 `%ProgramData%\playfast`。
- **M3 第 6 步（2026-12-05 完成，已通过 Debug & Release 全量编译、`dumpbin` 依赖审计与 11/11 `ctest` 回归）**：
  - **纯 Win32 系统托盘常驻 + Qt 主界面无缝联动（零 `Qt6::Widgets`）**：`TrayController` 基于原生 Win32 `Shell_NotifyIconW` + 隐藏顶层窗口（监听 `TaskbarCreated` 在 `explorer.exe` 重启后自动恢复图标）+ 32-bit BGRA DIB 动态绘制状态圆标与 SYSTEM 徽点 + 原生右键菜单，点击窗口关闭自动最小化到托盘并弹出首次气泡提示；`SessionLauncher` 异步探测 SCM 与 Named Pipe，SYSTEM 服务在线时自动接管并停止用户态 `playfast host` 避免争抢 UDP 36880，停服时平滑切回用户态被控；支持普通权限经 UAC（`ShellExecuteExW "runas"`）一键安装并启动/启动/停止/卸载服务。

下一步进入 **M6（macOS / Linux 跨平台采集/硬编硬解客户端后端）**，并在真实 Linux VPS 与跨运营商 NAT 环境下实测 `playfast-server`（Linux `SO_REUSEPORT`+`CBPF`+`recvmmsg`）与公网 P2P/中继；同时待在 AMD RDNA3+ / NVIDIA Ada (RTX 40+) 上实测 AV1 硬编、在 Intel Tiger Lake+ 上实测 VPL HEVC 4:4:4 硬解，以及在真实管理员权限 Windows 机器上实测 `PlayfastService` 安装与锁屏/UAC 安全桌面抓取控制。

M1 的主链路：DXGI 采集 → GPU 上 BGRA→NV12 → Intel VPL 硬编 → D3D11VA 硬解 → D3D11 上屏，延迟也量出来了。编码器输入的那次显存拷贝已经去掉，编码耗时的构成也查清了（见下面"编码耗时"）。

### 已完成（都在开发机上实测过）

- **开发环境**：MSVC（VS 2022 Build Tools）、Qt 6.12.1、CMake + Ninja、vcpkg manifest 模式。
- **依赖**：`ngtcp2[openssl]` 1.17.0 和 `openssl` 3.6.0（QUIC 控制面、TLS 1.3、SPAKE2、密钥导出与媒体 AEAD）、`ffmpeg[avcodec]` 7.1.2（LGPL 配置，动态链接）、`libvpl` 2.17.0（MIT，仓库 overlay port）、`ffnvcodec` 12.2.72.0（MIT 仅头文件，动态加载 NVIDIA NVENC/NVDEC 驱动 DLL）、`amd-amf` 1.4.36（MIT 仅头文件，动态加载 `amfrt64.dll`）、`opus` 1.5.2（BSD-3-Clause，低延迟音频编解码与 PLC）。
- **`playfast-probe`**（`tools/probe`）：枚举适配器和输出，探测 D3D11 VideoProcessor 格式支持、D3D11VA 硬解、Intel VPL 硬编、NVIDIA NVENC 硬编（含 4:4:4 与 RFI 能力）、NVIDIA NVDEC 硬解（含 CUDA–D3D11 纹理互操作）以及 AMD AMF 硬编与 UVD/VCN 硬解（含 1080p 零拷贝 D3D11 NV12 实编实解回环验证）。结果见 §6。
- **`playfast-refprobe`**（`tools/refprobe`）：跨厂商探查本机硬件编码器（NVENC / AMF / VPL，支持 `--encoder` 与 `--adapter <n>` 在混合双显卡机器上精准选卡，支持 `--chroma 420|444`）参考帧失效能力、显存占用、单帧耗时与恢复帧体积，同时保留 `--encoder vpl-raw` 底层 `mfxExtAVCRefListCtrl` 实验模式。
- **core 的回环与远程管线**（`core/src/win/`）：
  - `dxgi_capture`：Desktop Duplication，处理了 `ACCESS_LOST` 自动重建以及启动期锁屏/UAC `E_ACCESSDENIED` 瞬态等待。
  - `video_converter`：4:2:0 用 D3D11 Video Processor 做 BGRA→NV12（BT.709 limited）；4:4:4 用预编译 HLSL 像素着色器（`bgra_to_ayuv.hlsl`）直接做 BGRA→AYUV（BT.709 limited，零拷贝直写编码器输入纹理）。
  - `hw_encoder` / `nvenc_encoder` / `amf_encoder` / `vpl_encoder`：统一实现 `core/src/encoder.h`，按显卡 `VendorId` 分发 NVIDIA NVENC（H.264/HEVC/AV1 + 4:4:4 + `nvEncInvalidateRefFrames` RFI）、AMD AMF（H.264/HEVC/AV1 + 1-based/0-based LTR 环形 RFI 验真）与 Intel VPL（H.264/HEVC/AV1 + HEVC RExt 4:4:4 + `mfxExtAVCRefListCtrl`/`mfxExtAVCEncodedFrameInfo` RFI 验真）；无匹配硬件编码器立即报 `PF_ERR_UNSUPPORTED`，绝不软编。
  - `hw_decoder` / `d3d11va_decoder` / `amf_decoder` / `nvdec_decoder` / `vpl_decoder`：统一实现 `core/src/decoder.h`；4:2:0 在 Intel / NVIDIA 及 AMD HEVC/AV1 上走 `libavcodec` + D3D11VA（含 HEVC RFI `get_buffer2` 干净占位表面隔离），在 AMD H.264 上走原生 `AmfDecoder`（`AMFVideoDecoderUVD` 零拷贝直出 D3D11 NV12，避开 AMD D3D11VA H.264 RFI 冻结问题）；4:4:4 在 NVIDIA 上走 `NvdecDecoder`（HEVC 4:4:4 硬解 + CUDA–D3D11 3 切片 `R8_UNORM` 纹理数组互操作）、在 Intel 上走 `VplDecoder`（oneVPL HEVC RExt 4:4:4 直出 `DXGI_FORMAT_AYUV`），绝不软解。
  - `input_injector`（Windows 被控端输入注入，`core/src/win/input_injector.*`）：按当前采集画面的分辨率与 `DXGI_OUTPUT_DESC::DesktopCoordinates` 归一化投影到 Windows 虚拟桌面（`MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK`），兼容多显示器负坐标与 DPI 缩放；将跨平台 USB HID Usage Page 0x07 扫描码完整映射为 Windows Set 1 硬件扫描码（`KEYEVENTF_SCANCODE` + `KEYEVENTF_EXTENDEDKEY`，Pause 键回退 `VK_PAUSE`）；累积小数滚轮余数支持平滑滚动；追踪已按下键与鼠标键，在控制端断连、超时、重新认证或被控端退出时自动调用 `release_all()` 防粘键。由 `pf_host_config.inject_input` 控制（默认 0 保护自动化测试；`playfast host` 默认开启、`--no-inject` 可切仅观看模式）。
  - `wasapi_capture`（Windows 系统音频采集，`core/src/win/wasapi_capture.*`）：捕获默认渲染终端（`eRender` / `eConsole`）的 WASAPI Loopback 音频；优先启用 `AUTOCONVERTPCM | SRC_DEFAULT_QUALITY` 直接输出 48 kHz 立体声 Float32，驱动不支持时回退原生 mix format + 内置 Float32/PCM16/24/32 解包、环绕声降混与线性重采样；支持音频设备热切换与 `AUDCLNT_E_DEVICE_INVALIDATED` 自动恢复，无可用输出设备时 2 s 周期重试不影响视频。
  - `stream_host`（被控端）：控制线程独占 `QuicControlHost`、`MediaDecryptor`、`InputReceiver` 与 `WinInputInjector`，与媒体面在单 UDP socket 上按 RFC 9443 首字节分流；认证通过前绝不采集、绝不编码、忽略一切媒体包；认证通过后装载双向 AES-256-GCM 会话密钥并按每次协商出的 codec 和码率动态建/换编码管线；`enable_audio != 0` 时拉起独立音频采集线程（WASAPI → Opus 10 ms → 1-frame 冗余捎带 → 经 `send_encrypted_media` 加密发出，静音连续 20 帧/200 ms 后暂停发包、复响首包带 `discontinuous`）；全部媒体/控制回复/输入确认包均经 AEAD 加密发出，收包先防重放预检再验签，合法输入事件按序去重后按 `inject_input` 执行 `SendInput` 注入并触发 `on_input` 回调、立即回发加密 `input_ack`；控制端优雅关闭或 3 s 超时后立刻释放未松开按键、停采停编（含音频）、释放槽位并用 `OPENSSL_cleanse` 擦除媒体密钥；采编遇致命设备错误通过控制流通知客户端。只在有已认证控制端活跃时持有 1 ms 系统定时器精度（`HighResolutionTimer`）。
  - `stream_client`（控制端）：接收线程驱动 `QuicControlClient` 与 `MediaDecryptor`，认证通过后装载双向 AES-256-GCM 密钥并开启输入通道，发送加密 `client_report` / `nack` / `input` 和消费解密后的视频帧、音频包（`PacketType::audio` 经独立 `audio_mutex_` 喂入 `AudioReceiver`）与 `input_ack`；外部声卡回调线程通过 `pf_session_read_audio` 无阻塞拉取解码/PLC 后的 48 kHz 立体声 Float32 PCM；调用方线程通过细粒度锁直发加密输入包（不与发送加密器嵌套加锁），接收线程负责 `input_ack` 回收、积压接力与停手尾包补发；被控端显式拒绝（错码、忙碌、无共同硬件 codec、ID/指纹不匹配）立刻返回对应错误码；已认证会话遇主机重启（优雅关闭或强杀 1.5 s 静默）在 5 s 窗口内自动重建 QUIC + SPAKE2 连接并切换新会话密钥（同步复位音频接收缓冲）；退出时主动发 `CONNECTION_CLOSE` 并擦除密钥。本机回环（`pf_session_config.loopback`）在进程内起纯内存临时身份的被控端并自动传入临时校验码与证书指纹，完整走通真实 QUIC + TLS 1.3 + SPAKE2 + AES-256-GCM 媒体与输入链路且不落盘（默认不启回环音频以防啸叫，设 `enable_audio = 1` 可测）。
- **传输与控制面**（`core/src/net/`，M2 第 1–7 步 + M3 音频通道全部完成）：
  - 控制面：`identity`（持久设备 ID + 8 位校验码 + ECDSA P-256 证书，原子写盘与私钥 DACL 保护）、`spake2`（RFC 9382 P-256 + TLS 通道绑定）、`control_protocol`（长度前缀控制消息与 `AV1 > HEVC > H.264` 硬件能力协商）、`quic_control`（`ngtcp2 1.17.0` + `OpenSSL 3.6.0` 单端口多路复用、失败限速、优雅关闭、导出双向 32 字节媒体密钥）。
  - 媒体面：`media_crypto`（OpenSSL 3.6.0 `EVP_aes_256_gcm()`、外层 `0xA0` + 8B 单调包号 AAD + 16B Tag、`HMAC-SHA256` 派生密钥与 IV、2048 包滑动窗口防重放、`OPENSSL_cleanse` 擦除）、`media_packet`（协议版本 3：分包 / 重组、按参考距离交付、帧信息、report 包、nack、丢包率统计、`kAeadOverhead = 25`、`PacketType::audio = 7`）、`input_channel`（`PacketType::input = 5` / `input_ack = 6`、16B 定长事件记录、每包捎带最多 32 条未确认事件、高频移动保护离散按键、超 32 条 ACK 接力与停手尾包重传、接收端 32 位回绕安全保序去重）、`audio_channel`（`PacketType::audio = 7` / `0x87`、Opus 1.5.2 `RESTRICTED_LOWDELAY` 48 kHz 立体声 10 ms、18B 头 + 1-frame 冗余捎带零等待单包无损恢复、32 槽环形抖动缓冲、20 ms 预缓冲、60 ms 防漂移裁剪、5 帧 PLC 淡出与 32 样本淡入）、`fec`（GF(2^8) Cauchy Reed-Solomon）、`udp_socket`、`clock_sync`（对时）、`net_sim`（开发用坏网络模拟，支持丢包、重复、抖动、双向延迟和周期性断流）。
- **`core.h` 接口**：帧是 GPU 纹理句柄（`ID3D11Texture2D*` + 数组切片），带每个环节的时间戳；提供 `PF_ERR_AUTH`、持久身份读取/修改 API（`pf_get_host_identity` / `pf_set_host_identity`）、配置凭证字段（`device_id` / `access_code` / `cert_fingerprint` / `data_dir`）、协商状态查询字段（`negotiated_codec` / `peer_device_id` / `peer_cert_fingerprint`）、完整键鼠输入 C API（`pf_session_send_pointer_motion` / `pf_session_send_pointer_button` / `pf_session_send_pointer_wheel` / `pf_session_send_key`、被控端 `pf_host_config.on_input` 回调及双向输入统计计数），以及纯 C 音频接口（`PF_AUDIO_*` 常量、`pf_session_read_audio`、`pf_host_config.{enable_audio, audio_bitrate_kbps}`、`pf_session_config.enable_audio` 与双向音频统计计数）。
- **跨平台统一单可执行文件与动态角色模块**（2026-12-03 完成，2026-12-04 接入音频/光标/防争抢，2026-12-05 接入剪贴板/多屏/SYSTEM 服务/纯 Win32 托盘）：
  - **`playfast` 统一启动器**（`launcher/`）：唯一用户面向的可执行文件（Windows `playfast.exe`，`SUBSYSTEM:WINDOWS` 无黑框，启用 Per-Monitor V2 DPI 感知），零 Qt/SDL 静态依赖，按子命令动态加载对应角色模块（`playfast_ui` / `playfast_host` / `playfast_session` / `playfast_service`，Windows `LoadLibraryW` / macOS & Linux `dlopen`），CLI 角色未重定向 stdio 时自动附加父控制台。
  - **被控端角色模块 `playfast_host`**（`host/`，通过 `playfast host ...` 运行）：纯 `core` 实现，零 Qt/SDL 加载。默认开启操作系统键鼠注入、系统音频采集与双向剪贴板共享（`--no-inject` 切换仅观看、`--no-audio` 关闭音频、`--no-clipboard` 关闭剪贴板、`--audio-bitrate <24..320>` 设 Opus 码率），支持多显示器热切换、`--codec auto|h264|hevc|av1`、`--id`、`--code`、`--data-dir`、`--parent-stdin`（跨平台 stdin 管道防孤儿退出）与 `--ipc-status`（stdout 结构化状态上报含 `audio=1/0`、`clipboard=1/0`、`disp=cur/total`）。
  - **控制会话角色模块 `playfast_session`**（`session/`，通过 `playfast session ...` 运行）：SDL3 + D3D11 + `core`，零 Qt 加载；已将鼠标移动、5 键点击、滚轮（含翻转方向）、键盘物理按键（USB HID 扫描码，本地热键不转发，窗口失焦自动补发松开）全部接入加密输入通道；通过 `SDL_AudioStream` 拉取播放远端 48 kHz 立体声音频（远端非本机默认开声、本机 `127.x`/`localhost` 默认静音防啸叫、`--audio`/`--no-audio` 可覆盖、`Ctrl+Alt+M` 随时静音并在标题显示 `[MUTED]`）；支持本地彩色硬件光标、双向文本剪贴板同步（`SDL_EVENT_CLIPBOARD_UPDATE`，回环默认停用防自循环）与多显示器热切换（`Ctrl+Alt+N` 循环切屏、`Ctrl+Alt+1..9` 直切指定屏，多屏时标题显示 `[Display X/N]`）；支持 `--host <地址> --code <8位校验码>` 连远端与 `--loopback` 回环。
  - **Windows SYSTEM 服务模块 `playfast_service`**（`service/`，通过 `playfast service ...` 运行）：纯 Win32 + `core`（零 Qt/SDL），支持 `install [--start]`（3 级崩溃自动重启策略）、`uninstall`、`start`、`stop`、`status`、`--run`（Session 0 SCM 守护监听活动控制台会话并派生交互会话 SYSTEM Worker）与 `--worker`（托管开启 `follow_input_desktop` 的 `pf_host` 与本地 Named Pipe `\\.\pipe\playfast_service_v1`）；配置与独立身份持久化在 `%ProgramData%\playfast`。
  - **主界面角色模块 `playfast_ui`**（`app/`，直接启动 `playfast` 运行）：Qt Quick 主界面（`Qt6::Network` / `Quick` / `QuickControls2`，全 LGPL 动态链接，经 `dumpbin` 确认**零 `Qt6::Widgets`**）。内置基于纯 Win32 `Shell_NotifyIconW` 的 `TrayController`（动态 32-bit BGRA 状态图标与 SYSTEM 徽点、关闭窗口缩进托盘、右键快捷菜单、`TaskbarCreated` 重建）；启动后异步探测 `PlayfastService`，在线时经本地 Named Pipe 自动接管并停掉用户态 `playfast host` 避免抢占 UDP 36880，停服时平滑切回用户态被控；支持经 UAC `runas` 一键安装并启动/启动/停止/卸载 SYSTEM 服务、一键复制地址/ID/校验码、实时开关“允许远程连接 / 允许键鼠操作 / 共享系统音频 / 共享剪贴板”、随时断开当前远端控制、修改身份并实时同步，同时可发起多个独立的 `playfast session` 远端控制会话。
- **测试**：`dev`（Debug）与 `dev-release`（RelWithDebInfo）均全量 MSVC `/W4` 0 警告编译通过，`ctest` **12/12 无失败**（含 `reference_invalidation_test` 自动覆盖本机全部异构硬件 GPU 厂商逐字节校验，以及 `m4_gpu_pipeline_test` `[1/6]..[6/6]` 在真 GPU 上验证 `pf_can_decode_d3d11`、跨厂商后端隔离、`BGRA->AYUV->RGB` 着色器往返、主副显卡 H.264/HEVC 4:2:0 与 HEVC 4:4:4 全显存加密分包 FEC + RFI 链路、动态改分辨率裁剪、`AMD AMF <-> NVIDIA NVENC/D3D11VA` 双向跨厂商互操作与 RFI 逐字节吻合，以及 `quic_control_test` 的 4:2:0/4:4:4/444-strict 控制面联合协商测试）；经 `dumpbin /dependents` 验证角色模块零越界依赖且无 NVIDIA/AMD 专有驱动 DLL 编译期硬链接。

### 实测延迟（开发机，1920x1080@60，HEVC，屏幕上只有一个小窗口在动）

| 环节 | 中位数 | 平均 |
|---|---|---|
| 桌面合成 → 采集到 | 0.14 ms | ~1 ms |
| 颜色转换（提交命令） | 0.56 ms | 0.64 ms |
| 编码 | 7.2 ms | 7.5 ms |
| 排队 + 解码 | 0.47 ms | ~1 ms |
| Present 调用 | — | ~0.6 ms |
| **桌面合成 → Present 返回** | — | **13–15 ms**（会话窗口里量的） |

注意这些数的含义：

- 解码和 present 的时间戳是"调用返回"的时刻。GPU 上的工作是异步的，实际完成会更晚一点；也不包含合成器和显示器的延迟。真正的"光到光"延迟要用拍照的办法量（`playfast-ticker` 就是干这个的），还没做。
- 偶尔有几十到两百多毫秒的尖峰（多在刚启动时），原因没查。
- 上表是 2026-11-26 量的，当时编码器输入还多一次拷贝。之后的数字见下一节。

### 编码耗时（2026-11-27 实测）

条件：开发机，1920x1080@60，目标 20 Mbps，`loopback_smoke`。"编码"指 `converted -> encoded` 的中位数，也就是 `SyncOperation` 的等待（`EncodeFrameAsync` 本身只有 0.1 ms）。

**先说怎么读这些数**：同一个配置的绝对值会随机器状态漂移。同样的旧代码，会话刚开始时量到 7.5 ms，一个多小时后是 10.2 ms；在会话窗口里以 ~140 fps 跑时又是 6.8 ms。原因没查（猜测是核显的频率调节，没有验证）。所以下面每张表都是**几个配置轮流跑、多轮取中位数**，只能在同一张表里互相比，不能跨表比，也不能和 11-26 的 7.2 ms 比。

画面两种：`ticker`（一个 420x140 的小窗口在动）；`stress`（`--pattern stress`：1600x900 的窗口不停滚动，每 2 秒整张换一次）。

表 1：`ticker`，HEVC，5 轮 x 4 秒

| 配置 | 转换（提交） | 编码 |
|---|---|---|
| VPL 分配输入 + 拷贝（旧） | 0.56 ms | 10.27 ms |
| 自己建输入纹理（现在） | 0.50 ms | 9.47 ms |
| 旧 + 关 LowDelayBRC | 0.57 ms | 7.74 ms |
| 现在 + 关 LowDelayBRC | 0.49 ms | 6.96 ms |

表 2：`stress`，HEVC，4 轮 x 6 秒（帧大小不含关键帧；20 Mbps / 60 fps 的平均帧是 41.7 KB）

| 配置 | 编码 p50 | 编码 p95 | 实际码率 | 帧 p50 | 帧 p99 | 最大帧 |
|---|---|---|---|---|---|---|
| VPL 分配输入 + 拷贝（旧） | 10.15 ms | 13.36 ms | 15.1 Mbps | 26 KB | 106 KB | 117 KB |
| 自己建输入纹理（现在） | 9.55 ms | 12.70 ms | 17.5 Mbps | 31 KB | 94 KB | 115 KB |
| + 关 LowDelayBRC | 7.32 ms | 8.17 ms | 20.4 Mbps | 25 KB | 162 KB | 275 KB |
| + TU 7 | 7.93 ms | 8.90 ms | 19.1 Mbps | 39 KB | 61 KB | 104 KB |
| + TU 7 + 关 LowDelayBRC | 5.85 ms | 6.82 ms | 19.6 Mbps | 31 KB | 129 KB | 200 KB |
| CQP 26（不做码率控制） | 7.02 ms | 7.89 ms | 7.0 Mbps | 8 KB | 36 KB | 215 KB |

表 3：`ticker`，HEVC，3 轮 x 5 秒

| 配置 | 编码 | 实际码率 |
|---|---|---|
| TU 4 + LowDelayBRC（现在） | 9.42 ms | 1.8 Mbps |
| TU 4，关 LowDelayBRC | 6.78 ms | 3.1 Mbps |
| TU 7 + LowDelayBRC | 7.20 ms | 11.8 Mbps |
| TU 7，关 LowDelayBRC | 4.93 ms | 11.7 Mbps |
| CQP 26，TU 4 | 6.55 ms | 0.7 Mbps |
| CQP 26，TU 7 | 4.63 ms | 1.0 Mbps |

结论：

- **去掉拷贝**：HEVC 每帧省约 0.8 ms（表 1、表 2）。H.264 上没量出差别（`stress` 2 轮：9.86 ms 对 9.88 ms）。
- **LowDelayBRC 每帧要花约 2.5 ms**，和画面内容无关。换来的是大帧少：`stress` 下最大帧 115 KB，关掉后 200–275 KB（p99 从 94 KB 涨到 162 KB）。帧越大在网络上发得越久（20 Mbps 的链路发 275 KB 要 110 ms），所以**现在保留**，等 M2 有了真实网络再权衡。
- **TU 7 让 HEVC 每帧快约 2 ms**，但有代价，所以**现在没改**：
  - 同样的 QP 下码流更大：`stress` CQP 32 时 3.1 Mbps 对 2.1 Mbps（+50%）；CQP 26 时总码率差不多，但帧的中位数大了约 40%。
  - VBR 下画面很轻时码率涨得厉害：`ticker` 从 1.8 Mbps 到 11.8 Mbps（表 3）。原因没查清；设 `MinQPI` / `MinQPP`（18、22）没有效果。画质没量（没有做 PSNR 之类的对比），所以不知道多出来的码率换到了什么。
  - 对 H.264 没有提速（`stress` 2 轮：9.66 ms 对 9.88 ms）。
- **这块核显纯编码的下限**大约是 CQP 下的 6.5–7 ms（TU 4）、4.6–5.6 ms（TU 7）。
- **颜色转换不是瓶颈**：等 GPU 把转换真正做完再提交编码，转换这一段从 0.44 ms 变成 0.79 ms，说明转换本身约 0.35 ms（单次测量）。转换后立刻 `Flush`、把定时器精度调到 1 ms（`timeBeginPeriod(1)`）、去掉 `ScenarioInfo` 都没有可见的效果（后两项是单次测量）。等待时间的分布是连续的（5–8 ms），不是被某个轮询周期卡住。

### 去掉拷贝时试过的三条路（2026-11-27）

1. **`mfxMemoryInterface::ImportFrameSurface`（shared）：走不通。** 运行时声称 D3D11 的 encode 组件支持 shared 和 copy 两种 import（`MFX_IMPLCAPS_SURFACE_TYPES` 报 `0x330`）。实际试了 26 种 `BindFlags` / `MiscFlags` 组合：
   - 只有官方示例 `hello-sharing-dx11` 用的那一种成功：`DECODER | VIDEO_ENCODER | SHADER_RESOURCE`（`0x608`）+ `MISC_SHARED`，而且高度要按 16 对齐（1088 可以，1080 不行）。
   - 凡是带 `RENDER_TARGET` 的都返回 `MFX_ERR_MEMORY_ALLOC`（-4）。而 `0x608` 的纹理 Video Processor 不肯当输出，所以这条路去不掉拷贝。
   - copy 方式的 import 接受带 `RENDER_TARGET` 的纹理，但它本身就是一次拷贝（每次调用约 0.4 ms）。
2. **VPL 的 VPP 做颜色转换：没试。** 第 3 条路已经解决了问题。
3. **外部分配器（`MFXVideoCORE_SetFrameAllocator`）：采用。** 输入 surface 的 `Data.MemId` 放我们自己的纹理，`GetHDL` 回调把它交给编码器。实测：
   - 带 `RENDER_TARGET` 的 NV12 纹理编码器直接接受，Video Processor 也能直接写。
   - 运行时没有调用过 `Alloc`（它内部用的帧自己分配）。
   - 每帧调一次 `GetHDL`，不会对纹理 `Release`（几百帧后引用计数仍是 1），所以回调里不 `AddRef`。
   - 一张纹理反复用就够：每帧都等编完才进下一帧，没见过 `Data.Locked` 还没清零的情况。代码里留了最多 4 张的余量。
   - 如果哪个运行时不接受（`SetFrameAllocator` 或 `Init` 失败），会打一条警告并退回原来"VPL 分配输入 + 拷贝"的路径。这个回退分支用临时改代码的办法测过一次，能工作。

### 用户手测过的（2026-11-27 / 2026-12-03 / 2026-12-04）

- **真实两台 Windows 机器统一单 exe + 远程键鼠控制（2026-12-03 / 2026-12-04）**：用户在两台真实局域网 Windows 机器上实测统一单入口 `playfast.exe` 与 Windows `SendInput` 远程鼠标、键盘控制，确认控制无问题。
- **真实两台 Windows 机器局域网加密串流（2026-12-03）**：使用 `dev-release` 便携包在两台真实局域网 Windows 机器（`192.168.1.10` ↔ `192.168.1.20`）完成首次 QUIC+SPAKE2+AES-256-GCM 端到端硬件编解码串流，画面清晰度和端到端延迟均表现良好；同时踩实了“被控端若处在公用网络配置，`New-NetFirewallRule -Profile Private` 无法放行 UDP 36880”的实际坑，已修正双机指南中的防火墙配置。
- **拍照量端到端延迟**：ticker 和会话窗口同框拍了 9 张，两边毫秒数的差是 0、13、0、0、0、0、0、0、0。ticker 每 16.7 ms（60 Hz）才换一次数字，所以这个办法的分辨率只有一帧：结论是"绝大多数时候两边显示的是同一帧"，量不出更细的数。要更细得换量法（比如高速摄像，或者让 ticker 画一条能读出亚帧位置的刻度）。
- Ctrl+Alt+Enter 切全屏再切回来：正常。
- Ctrl+Alt+G 切键盘抓取：之前未接注入时无可见变化，现接入 `SendInput` 后需在双机实测中复测（Alt+Tab、Win 键等系统热键透传）。
- 拖边框缩放：结束后画面正常；**拖动过程中画面被拉伸变形**。已改（拖动期间继续取帧重画，画面保持比例、两边留黑），改完后用户复测通过。
- 放真实视频：码率和延迟正常，没有花屏，肉眼看不出延迟（没有记具体数字）。
- 锁屏再解锁、弹出 UAC 再取消、改分辨率再改回来：会话都还在，画面都能恢复。

### 没验证过的

- **管理员权限真实安装并运行 `PlayfastService`（Windows SYSTEM 服务）与安全桌面实测**：本机自动化测试受普通用户权限限制，已通过 `service_ipc_test` 验证配置文件原子读写、Named Pipe 并发通信、只读 SCM 状态查询及真实拉起 `playfast.exe service --worker` 验证全套 IPC 命令和命名事件停服；但需管理员权限的 `service install --start`、Session 0 SCM 跨会话 `CreateProcessAsUserW` 派生、Winlogon 锁屏画面抓取/输入、UAC 提权弹窗远程操作与突破 UIPI 操作管理员窗口均须用户在具备管理员权限的真机上实测。
- **双向文本剪贴板、多显示器热键交互与 Win32 系统托盘 GUI 真机体验**：开发机已接入真实双显示器并完成多显示器采集、跨屏窗口自动避让、4 轮往返热切换（含新屏关键帧/光标同步）、负坐标 + 混合 DPI（125%/100%）鼠标投影精度与副屏双进程串流实测；仍待人工交互体验确认的包括：双机互拷中文/长文本剪贴板、会话窗口实按 `Ctrl+Alt+N` / `Ctrl+Alt+1..9` 切屏手感与视觉切换、点击主窗口关闭缩进托盘、右键托盘菜单与 `explorer.exe` 重启后托盘图标自动恢复。
- **双机局域网音频压力与长时间稳定性测试**：用户已简单测试音频播放正常；高负载/长时间音画同步与扬声器耳机热插拔压测尚未进行。
- `SessionLauncher` 里会话进程异常崩溃（`CrashExit`）的分支。
- AMD AMF AV1 硬编（RDNA3+）、Intel VPL AV1 硬编与 HEVC RExt 4:4:4 硬解（`VplDecoder`）、NVIDIA Ada (RTX 40+) AV1 硬编：已在代码与 SDK 头文件层面完成实现和编译校验（AMD Radeon Graphics Vega 8 已实测 AMF H.264/HEVC 硬编与 `AmfDecoder`/`D3D11vaDecoder` 硬解及 RFI；NVIDIA RTX 3080 Ampere 已实测 NVENC H.264/HEVC 4:2:0 & 4:4:4 与 NVDEC HEVC 4:4:4），待在 RDNA3+ / Intel Gen12+ / RTX 40+ 真机上实测。
- 真实广域网/高丢包/弱网环境下的码率与重传/FEC/参考帧失效表现。
- macOS 和 Linux 上的构建：`session` 与 `core` 的平台后端尚未实现（会在非 Windows 上返回 `PF_ERR_UNSUPPORTED`），`launcher/` 的 `dlopen` 路径尚未在 macOS / Linux 上实际编译验证。

## 2. 怎么接着干

### 构建和测试

`cl` 不在 PATH 上，要先进 MSVC 环境。在 PowerShell 里：

```powershell
$vs = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
Import-Module (Join-Path $vs "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64"
Set-Location C:\workspace\playfast
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

`dev` preset 在 `CMakeUserPresets.json` 里，写的是这台开发机的路径，不入库。换机器时照着它另写一份，或者设好 `VCPKG_ROOT` 后用 `CMakePresets.json` 里的 `debug` / `release`。

第一次 configure 时 vcpkg 要编 ffmpeg，大约 13 分钟；之后有二进制缓存。

### 打包发布

全平台统一打包与发布总控脚本为 `scripts/packaging/release.ps1`（产物统一收敛到 `out\dist\<版本>\` 并合并写入**同一份** `schema: 1` 的 `manifest.json`，也可分别单独调用子脚本 `scripts/packaging/windows/release_windows.ps1`、`scripts/packaging/android/release_android.ps1` 与 `scripts/packaging/server/release_server.ps1`）：

```powershell
# 一键打包 Windows（portable + setup + ai-core + voice-pack）+ Android 正式签名 APK + Linux Server 到 out\dist\0.1.0\
.\scripts\packaging\release.ps1 -Version 0.1.0 -WindowsBuildDir out\build\win-release

# 追加 -Publish 一次性发布全平台正式产物与统一 manifest.json 到 GitHub Releases
# （强校验 Android APK 为正式签名并排除 *-debug.apk；若 OutDir 内含 Linux server .tar.gz 也会自动纳入清单）
.\scripts\packaging\release.ps1 -Version 0.1.0 -Publish
```

#### Android 正式签名与红线门禁（`scripts/packaging/android/release_android.ps1`）

- **私有签名库**：Android 正式签名 Keystore（`RSA 4096-bit` PKCS12，`alias=playfast`）保存在独立私有仓库 `<your-account>/playfast-signing`，本地克隆至仓库根 `.signing/`（已加入主库 `.gitignore`，严禁入主库）。新机器克隆私有签名库到 `.signing` 后，Gradle 自动加载 `../.signing/keystore.properties`；CI 亦支持 `PF_ANDROID_KEYSTORE_PATH / PASSWORD / KEY_ALIAS / KEY_PASSWORD` 环境变量。
- **版本号自动同步**：`-Version` 与可选 `-VersionCode` 会透传至 Gradle（`versionName` / `versionCode`）及 C++ `PF_VERSION_STRING`。
- **双门禁审计**：每次打包强制运行 NDK `llvm-readelf --dynamic`（确认 `libplayfast_jni.so` 仅依赖 Android NDK 系统库，零 FFmpeg / SDL3 / Qt 依赖）以及 `apksigner verify --verbose --print-certs`；`-RequireReleaseSigning` 或 `-Publish` 模式下若仍为 Debug 签名将直接拦截。
- **单文件清单与端内更新**：Android 正式产物在统一 `manifest.json` 中登记为 `packages["android-arm64"]`（`kind: "client-android"`、`signed_release: true`），供客户端「设置 → 关于」选源（GitHub / `ghfast` / `gh-proxy` / 自定义源）手动检查更新、SHA-256 校验下载并调起系统安装器。

#### Windows 双形态主包 + 独立 AI/语音数据包（`scripts/packaging/windows/release_windows.ps1`）

一条命令支持两个核心能力：
1. **打包到本地 `out\dist\<版本>\`**：从编译产物自动执行 `windeployqt`（保留 `--no-system-dxc-compiler` / `--no-system-d3d-compiler` / `--no-compiler-runtime` 裁剪）与 app-local VC143 CRT 组装，一次产出：
   - **携带版主包**：`playfast-win64-<版本>-portable.zip`（纯净主体 + 32 KB `bridge\host_bridge.py`，无 `.playfast_manifest`，首次运行弹出权限引导并持久化记忆）
   - **安装版主包**：`playfast-win64-<版本>-setup.exe`（基于原生 Win32/Direct2D 安装器 `desktop/installer/` 的 `playfast-setup` 目标，安装默认注册并启动 `PlayfastService`、写入 `.playfast_manifest` 并预建可写的 `%ProgramData%\playfast\packages`）
   - **AI Core 数据包**：`playfast-ai-core-win64-<版本>.zip`（纯数据包：嵌入式 Python + 核心视觉/执行依赖 + `upstream/src`，剥离离线语音引擎）
   - **离线语音数据包**：`playfast-voice-pack-win64-<版本>.zip`（纯数据包：`sherpa_onnx` 引擎 + 预置离线语音模型）
   - **`manifest.json`**：记录各包文件名、字节大小与 SHA-256，供客户端「设置 → AI 助手」选源（GitHub 官方 / 国内镜像 / 自定义源）按需下载与校验。
2. **发布到 GitHub Releases**：追加 `-Publish` 自动调用 `gh release create/upload` 将全套产物与 `manifest.json` 发布到 `justmiho/playfast`。

```powershell
# 仅打包到本地 out\dist\0.1.0\
.\scripts\packaging\windows\release_windows.ps1 -Version 0.1.0 -BuildDir out\build\win-release

# 打包并发布到 GitHub Releases（支持 -Draft / -Prerelease）
.\scripts\packaging\windows\release_windows.ps1 -Version 0.1.0 -BuildDir out\build\win-release -Publish
```

要点：

- `windeployqt` 必须带 `--no-system-dxc-compiler`。不带的话会从 Windows SDK 拷进 `dxcompiler.dll` / `dxil.dll`（约 20 MB），它们只在 Qt 走 D3D12 后端时才用；Qt Quick 在 Windows 上默认走 D3D11，`session` / `core` 的着色器都在构建期用 fxc 预编译。2026-12-08 实测运行中的 UI 进程和 host 进程都没有加载这两个 DLL。
- `--no-system-d3d-compiler`：D3D11 运行时编着色器用的 `d3dcompiler_47.dll` 是 Windows 10+ 自带的，不用打包。
- `--no-compiler-runtime` + app-local VC143 CRT：直接拷 VC143 CRT 的 DLL，而不是塞一个 `vc_redist.x64.exe`。
- 主程序升级时，已按需下载的 `ai-core` / `voice-pack` 保存在共享数据包目录（安装版 `%ProgramData%\playfast\packages\`，携带版 `<exe_dir>\packages\`），原地复用免重下。

#### Linux 服务器（`playfast-server-linux-x86_64|aarch64.tar.gz`）

在 WSL 的 Alpine 发行版（3.25，x86_64，root）里编，全静态 musl，目标机器不需要装任何依赖。x86_64 用 Alpine 自带的 gcc 原生编；aarch64 用 clang + lld 交叉编，编完用 `qemu-aarch64` 冒烟。

一次性准备（已在开发机上装好，换机器时照做）：

```sh
# 宿主工具
apk add cmake ninja gcc g++ musl-dev linux-headers openssl-dev openssl-libs-static \
        clang lld binutils-aarch64 qemu-aarch64 file

# aarch64 sysroot：用 apk 直接装 aarch64 的包（--no-scripts，不执行安装脚本）
SYSROOT=/opt/sysroot-aarch64
mkdir -p $SYSROOT/etc/apk/keys
cp /etc/apk/repositories $SYSROOT/etc/apk/
cp /usr/share/apk/keys/aarch64/* /etc/apk/keys/* $SYSROOT/etc/apk/keys/ 2>/dev/null
apk add --root $SYSROOT --arch aarch64 --initdb --no-scripts --update-cache \
    musl-dev g++ libstdc++-dev libgcc openssl-dev openssl-libs-static linux-headers
```

交叉工具链文件 `/opt/aarch64-musl-clang.cmake`：

```cmake
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(PF_TRIPLE aarch64-alpine-linux-musl)
set(CMAKE_SYSROOT /opt/sysroot-aarch64)
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET ${PF_TRIPLE})
set(CMAKE_CXX_COMPILER_TARGET ${PF_TRIPLE})
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
```

编译打包脚本（存成 `build-server.sh`，在 PowerShell 里 `wsl -d Alpine -- sh build-server.sh x86_64`，aarch64 同理）：

```sh
#!/bin/sh
set -e
ARCH=${1:-x86_64}
SRC=/mnt/c/workspace/playfast
BUILD=/tmp/pf-server-$ARCH
NAME=playfast-server-linux-$ARCH
DIST=$SRC/build/dist

case $ARCH in
  x86_64)  TOOLCHAIN=""; STRIP=strip; OUT=$SRC/build/linux-server-release ;;
  aarch64) TOOLCHAIN="-DCMAKE_TOOLCHAIN_FILE=/opt/aarch64-musl-clang.cmake"
           STRIP=aarch64-alpine-linux-musl-strip; OUT=$SRC/build/linux-server-release-aarch64 ;;
  *) echo "unknown arch: $ARCH"; exit 1 ;;
esac

rm -rf $BUILD
cmake -S $SRC -B $BUILD -G Ninja $TOOLCHAIN \
  -DCMAKE_BUILD_TYPE=Release \
  -DPLAYFAST_SERVER_ONLY=ON \
  -DOPENSSL_USE_STATIC_LIBS=ON \
  -DCMAKE_EXE_LINKER_FLAGS="-static -no-pie -Wl,--gc-sections -Wl,-z,stack-size=2097152"
cmake --build $BUILD --target playfast-server

mkdir -p $OUT/bin
cp $BUILD/bin/playfast-server $OUT/bin/
$STRIP $OUT/bin/playfast-server
file $OUT/bin/playfast-server

# 冒烟：aarch64 走 qemu-user
if [ "$ARCH" = aarch64 ]; then RUN="qemu-aarch64"; else RUN=""; fi
$RUN $OUT/bin/playfast-server --help | head -1

# 在 /tmp 里摆好目录再打 tar（/mnt/c 上的权限全是 777）
STAGE=/tmp/pf-pkg-$ARCH
rm -rf $STAGE && mkdir -p $STAGE/$NAME && chmod 755 $STAGE/$NAME
install -m 755 $OUT/bin/playfast-server $STAGE/$NAME/
rm -rf $DIST/$NAME $DIST/$NAME.tar.gz
(cd $STAGE && tar czf $DIST/$NAME.tar.gz $NAME && cp -r $NAME $DIST/)
rm -rf $STAGE $BUILD
sha256sum $DIST/$NAME.tar.gz
```

要点：

- `-z stack-size=2097152`：musl 默认线程栈只有 128 KiB，静态链接时用这个把默认线程栈调到 2 MiB。
- clang 交叉链接时会提示 `-no-pie` 未使用，无害（x86_64 的 gcc 需要它）。
- 2026-12-08 版：x86_64 约 4.7 MB，aarch64 约 4.4 MB（strip 后）；aarch64 在 qemu 下实测能生成 `server.key`、监听 UDP 并正常退出。

### 运行

```powershell
# 看这台机器能编能解什么
.\build\dev\bin\playfast-probe.exe

# 主界面（统一单入口：启动后本机立即可被控，同时可发起远程控制会话）
# 开发构建目录运行需把 Qt DLL 加入 PATH；便携 Release 包可直接双击运行。
$env:PATH = "C:\Qt\6.12.1\msvc2022_64\bin;$env:PATH"
.\build\dev\bin\playfast.exe

# 回环：采集第 0 块屏，完整走一遍 QUIC 控制面（临时内部凭证）和 UDP 媒体面，画到会话窗口里。
.\build\dev\bin\playfast.exe session --loopback
# 可选：--output <n>  --codec auto|h264|hevc|av1  --chroma 420|444|444-strict|--444  --bitrate <kbps>
#       --duration <秒>  --dump <文件.bmp>  --audio | --no-audio
# 注意：--codec 默认 auto，按两端硬件能力交集自动协商（AV1 > HEVC > H.264）；加 --444 优先启用硬件 4:4:4 零色度抽样。

# 两个 CLI 进程（同一台机器）：先起被控端（启动后会打印本机 ID 码、8 位校验码、证书指纹），再带 --code 连它。
# 注意：playfast host 默认开启操作系统级键鼠注入与系统音频采集；本机联调仅观看可加 --no-inject，关音频加 --no-audio。
.\build\dev\bin\playfast.exe host --no-inject
.\build\dev\bin\playfast.exe session --host 127.0.0.1 --code <8位校验码>
# playfast host 可选：--bind <本机地址>  --port <端口>  --allow <控制端地址>  --no-inject  --local-hold <毫秒>  --no-audio  --no-clipboard  --audio-bitrate <24..320>
#                     --output <n>  --codec auto|h264|hevc|av1  --chroma 420|444|444-strict|--444  --bitrate <kbps>
#                     --id <6..32位数字>  --code <8位数字/英文>  --data-dir <目录>  --duration <秒>
#                     --parent-stdin  --ipc-status
# playfast session 可选：--id <期望设备ID>  --fingerprint <64位SHA-256证书指纹>  --chroma 420|444|444-strict|--444  --audio | --no-audio
# 默认端口 UDP 36880（QUIC 控制面与自研 UDP 媒体面按 RFC 9443 共用）；
# 会话窗口快捷键：Ctrl+Alt+Enter 全屏、Ctrl+Alt+G 键盘抓取、Ctrl+Alt+M 静音切换、Ctrl+Alt+N / Ctrl+Alt+1..9 切换远端显示器。

# Windows 无人值守 SYSTEM 服务（安装/启停/卸载需管理员权限，或直接在 playfast.exe 主界面一键点击触发 UAC）：
.\build\dev\bin\playfast.exe service status
.\build\dev\bin\playfast.exe service install --start
.\build\dev\bin\playfast.exe service stop
.\build\dev\bin\playfast.exe service uninstall

# 屏幕静止时不出帧。要稳定的 60 fps 就开着这个不停重画的小窗口：
.\build\dev\bin\playfast-ticker.exe --output 0

# 回环测试，带各环节耗时和帧大小的分位数
.\build\dev\bin\loopback_smoke.exe --seconds 10
# 可选：--output <n>  --codec auto|h264|hevc|av1  --bitrate <kbps>  --pattern ticker|stress|none
#       --connect <主机[:端口]>  --code <8位校验码>  --id <设备ID>  --fingerprint <证书指纹>
# stress：1600x900 的窗口不停滚动、每 2 秒整张换一次，用来看画面大幅变化时的码率和耗时。
# none：不开窗口，测屏幕静止时连上去拿不拿得到画面。
# --connect：不在进程里起被控端，连一个已经在跑的 playfast host（须配 --code）。
# playfast-ticker 也认 --pattern stress。

# 模拟坏网络：环境变量 PF_NET_SIM，被控端启动时读。
#   loss / dup 是百分比（只作用于视频包和冗余包，含重传）；
#   delay 是单程毫秒（双向生效，所以 RTT ≈ 2*delay）；jitter 是视频包的额外抖动毫秒；
#   outage / period 是周期性双向断流毫秒（每个 period 的最后 outage ms 全丢）；seed 是随机种子。说明在 core/src/net/net_sim.h。
#   另有 PF_FEC=<百分比>（定死冗余比例，0 = 关掉 FEC）和 PF_REF_WINDOW=<1..15>（1 = 关掉参考帧失效，只发关键帧）。
$env:PF_NET_SIM = 'delay=15,outage=60,period=2000'; .\build\dev\bin\loopback_smoke.exe --seconds 12 --pattern stress; $env:PF_NET_SIM = $null
# 一组条件挨个跑一遍，只打出要看的几行：
.\tests\net_sim.ps1 -Seconds 12            # 可选 -Sims 'loss=5','delay=15,outage=60,period=2000' -RefWindow 1 -Fec 0 -Codec h264

# 参考帧失效硬编硬解逐字节验证（默认自动遍历本机所有异构硬件 GPU 同时跑 H.264 和 HEVC）
.\build\dev\bin\reference_invalidation_test.exe
# 可选：--codec hevc|h264|both  --adapter <n>  --window <2..15>  --seed <n>  --size <WxH>  --random <帧数>

# 探查本机硬件编码器（NVENC / AMF / Intel VPL）参考帧控制能力（支持 --encoder、--adapter <n>、--chroma 420|444）
.\build\dev\bin\playfast-refprobe.exe
.\build\dev\bin\playfast-refprobe.exe --encoder amf --size 2560x1600
.\build\dev\bin\playfast-refprobe.exe --chroma 444 --size 1920x1080

# 全显存 GPU 硬件 4:2:0 / 4:4:4 端到端管线与亚像素文字画质测试（不依赖桌面解锁）
.\build\dev\bin\m4_gpu_pipeline_test.exe

# M5 独立信令 + 4 字节裸 UDP 中继服务器（单端口复用，默认 36881，-p 可自定义，首次启动打印防探测密钥）
.\build\dev-release\bin\playfast-server.exe -p 36881 --data-dir .\srv_data
# 重置并再次打印密钥：.\build\dev-release\bin\playfast-server.exe -p 36881 --reset-key --data-dir .\srv_data
# 也可通过统一启动器拉起：.\build\dev-release\bin\playfast.exe server --help

# M5 广域网模式：被控端注册上线 + 控制端凭 6 位设备 ID 拨号（支持 --force-relay 强制 4B 中继）
.\build\dev-release\bin\playfast.exe host --server 127.0.0.1:36881 --server-key <pfk_密钥>
.\build\dev-release\bin\playfast.exe session --id <9至32位设备ID> --code <8位校验码> --server 127.0.0.1:36881 --server-key <pfk_密钥>
# 两个命令也支持 --server-key-stdin，从标准输入读取一行服务器密钥，避免出现在进程命令行。

# M5 裸 UDP 中继高并发 PPS / 延迟压测工具
.\build\dev-release\bin\playfast-relay-bench.exe --sessions 200 --seconds 5 --workers 1 --target-mbps 400
.\build\dev-release\bin\playfast-relay-bench.exe --sessions 500 --seconds 5 --workers 4 --relay-port 37700 --target-mbps 1000

# 两个进程的几个连通场景（先后启动、被控端重启、第二个控制端、地址过滤、对面没人）
pwsh .\tests\two_process.ps1     # 自动选物理网卡，也可用 -LanAddress 指定本机 IPv4

# Windows 启动器：参数转义、Ctrl+C、强杀启动器后端口释放
pwsh .\tests\launcher.ps1        # 三个脚本均支持 -BuildDir build\dev-release，默认 build\dev
```

被控端在本机时，会话窗口不让截图工具截到（它把自己排除在采集之外）。要看它画了什么，用 `--dump`。

### 两台机器连通（已于 2026-12-03 局域网实测通过）

控制面（TLS 1.3 + 通道绑定 SPAKE2 双向认证）、UDP 媒体面（全量 AES-256-GCM 认证加密 + 2048 包防重放）及 Windows `SendInput` 键鼠注入均已就绪。现在两台机器只需要同一个 `playfast.exe`：

1. 将便携 Release 包（`build\dist\playfast-win64-*.zip`）分别解压到两台 Windows 机器（支持 NVIDIA / Intel / AMD 显卡硬件编解码）。
2. **两台机器直接双击 `playfast.exe`**：
   - 打开后本机即自动进入可被控状态（顶部绿标“可被控”，界面直接显示本机局域网 IP、6 位设备 ID、8 位校验码，可按需开关“允许远程连接”、“允许键鼠操作”与“共享系统音频”）。
   - 如果只需要纯命令行无界面被控，也可以跑 `.\playfast.exe host --bind 0.0.0.0`（加 `--no-inject` 可切仅观看模式，加 `--no-audio` 可关闭音频共享）。
3. **Windows 防火墙**：首次启动弹窗勾选专用和公用网络允许；若系统未弹窗，在被控端管理员 PowerShell 中放行 UDP 36880（注意不限仅 `Private`，避免 Wi-Fi/以太网被 Windows 归类为“公用网络”时被拦）：
   ```powershell
   New-NetFirewallRule -DisplayName "playfast UDP 36880" -Direction Inbound -Protocol UDP -LocalPort 36880 -Action Allow -Profile Any
   # 测完不需要可删：Remove-NetFirewallRule -DisplayName "playfast UDP 36880"
   ```
4. 在任一台机器的 `playfast.exe` 右侧/下方“控制远端”卡片里填入伙伴的局域网 IP 和 8 位校验码，点“连接”即可弹出控制窗口并同步收听伙伴的系统声音、操作伙伴的键鼠（`Ctrl+Alt+Enter` 切全屏，`Ctrl+Alt+G` 切键盘独占抓取，`Ctrl+Alt+M` 静音/取消静音）。
5. 想要数字的话，在控制端跑 `.\loopback_smoke.exe --connect <被控端 IP> --code <8位校验码> --seconds 10 --pattern none`（被控端可同时开着 `playfast-ticker.exe`）。

### 容易踩的坑

- **控制台代码页**：configure 和 build 要在同一个代码页下做，**用 UTF-8（65001），不要再切到 936**。
  - 2026-11-26 实测：在 936 下做全新的 configure 会失败，报 `loading 'CMakeFiles\rules.ninja': The system cannot find the file specified`（最小工程也能复现）；在 65001 下正常，编译输出也没有"注意: 包含文件"刷屏。
  - 之前文档里写的"统一用 936"不要再照做。为什么昨天 936 能用，没查清。
- **不要和 Qt Creator 共用 `build/dev`**。Qt Creator 会用它自带的 CMake（3.30.5）并把编译器路径强行写进缓存，命令行的 CMake（3.30.0）下次就会重新检测编译器。2026-11-26 就是这样触发了上面那个错误；当时删掉了 `build/dev/CMakeCache.txt` 和 `CMakeFiles` 重新 configure。在 Qt Creator 里请另选一个构建目录。
- **深色模式**：Qt Quick Controls 默认的 Windows 原生样式在深色模式下按钮是白底白字，所以 `app/main.cpp` 里显式设成了 Fusion。
- **`Could NOT find Qt6TaskTree`**：configure 时的这条警告无害，是安装 Qt 时没勾 Qt Task Tree。
- **`Enter-VsDevShell` 打印的乱码**（"vswhere.exe 不是内部或外部命令"）：无害。
- **着色器**：`session/shaders/nv12.hlsl` 在构建时用 Windows SDK 的 `fxc` 编成头文件，路径取自 MSVC 环境里的 `WindowsSdkVerBinPath`。

### 已知问题

- **`playfast-session.exe` 丢过一次**。2026-11-26 发现 `build\dev\bin\playfast-session.exe` 不见了，同名的 `.pdb` 还在，重新构建后恢复。原因没有查清：
  - 会话记录里没有任何命令删过它。
  - Windows Defender 没有检出记录，但它在这台机器上不是生效的杀毒软件。生效的是"联想杀毒（火绒引擎）"，它的隔离记录没有查。
  - 如果再丢，先去杀毒软件的隔离区找，并考虑把 `C:\workspace\playfast\build` 加进信任目录。远程桌面软件要抓屏、注入键鼠，以后被杀毒软件误报的可能性会更大。
- **单屏连接本机的帧率**：旧版回环实测 133–143 fps，2026-12-09 经 `--id` 连本机时也出现 147.6 fps。现在会话认证后根据对端证书指纹匹配本机 host 标识，命中时把会话窗口排除在屏幕采集之外；被控端按编码器的 60 fps 节拍采集，静止桌面无需补足 60 帧。比较延迟时仍应核对实际帧率。
- **性能数字会随机器状态漂移**（见 §1"编码耗时"）。比较两种做法时要轮流跑、多轮取中位数。
- **Windows `SendInput` 受 UIPI（用户界面特权隔离）约束**：普通用户模式下无法向以管理员权限运行的窗口或 UAC 安全桌面注入键鼠；安装并启动 `playfast service`（`NT AUTHORITY\SYSTEM` 服务，开启安全桌面跟随）即可解除该限制（代码已收尾，待管理员权限真机实测）。
- **这台开发机的 DNS 什么名字都能解析出地址**（`nosuchhost.invalid` 解析成 `198.18.4.30`，看起来是代理软件的 fake-IP）。所以在这里测不出"主机名解析失败"的分支；输错名字的表现是 5 秒后报连不上。

## 3. 里程碑

顺序的理由：先在一台机器上把"采集 → 编码 → 解码 → 上屏"跑通并量出延迟，再加网络，这样出问题时知道是哪一层的。

### M1　Windows 本机回环（2026-11-27 完成）

同一台机器上：DXGI 采集 → Intel VPL 编码 → D3D11VA 解码 → D3D11 上屏。画面全程不离开显存，并量出从屏幕变化到显示出来的延迟。细化步骤见 §4。

### M2　传输（2026-12-03 全部完成并实测双机局域网连通）

- [x] 自研 UDP 媒体协议：分包、限时重传、FEC、参考帧失效（2026-12-02 完成）。
- [x] ngtcp2 控制面：握手、认证、能力协商（2026-12-03 完成）。
- [x] 两者按 RFC 9443 共用一个 UDP 端口（2026-12-03 完成）。
- [x] 媒体加密（AES-256-GCM AEAD + 2048 防重放窗口），密钥从 TLS + SPAKE2 导出（2026-12-03 完成）。
- [x] 输入通道：经加密 UDP 传输，每包捎带最多 32 条未确认事件 + 高频移动保护离散键 + 尾部停手补发防粘键（2026-12-03 完成）。
- [x] 固定码率起步（支持服务端与客户端配置并经控制面协商生效）。
- [x] 两台机器在局域网里连通（2026-12-03 用户使用便携 Release 包在两台真实局域网 Windows 机器间实测通过，画质与延迟均表现良好）。

TLS 后端已定：OpenSSL 3.6.0（2026-11-27，design.md §6.5）。

**M2 的做法：分步走，每一步都能单独跑、单独验证。**（2026-11-27 定的顺序，是 Claude 的安排，用户没有逐条确认过）

1. [x] **媒体包的分包和重组**（2026-11-27，`core/src/net/media_packet.*`，纯逻辑）。16 字节包头，首字节 `0x80`，每个数据报最多 1184 字节（给以后的 AEAD 标签留了 16 字节，合计不超过 1200）。单元测试 `media_packet_test`：边界大小、乱序、重复、丢包后等关键帧、帧序号回绕、坏包和随机字节。
2. [x] **本机回环改成真的走 UDP**（2026-11-27，`core/src/net/udp_socket.*`，当时改的是 `loopback_session.cpp`，第 3 步里它被拆成了 `stream_host.cpp` 和 `stream_client.cpp`）。编码端分包后发到 127.0.0.1，多了一个接收线程收包、拼帧、入队。还没有 FEC、重传、加密。
   - 实测（`loopback_smoke`，各跑一次）：`ticker` 10 秒 607 帧、`stress` 20 Mbps 10 秒 605 帧、`stress` 目标 60 Mbps（实际 36.6 Mbps，最大帧 273 KB）8 秒 488 帧，都是 0 丢帧、0 坏包、0 次队列溢出。
   - 代价："编码完 → 解码完"的中位数，`stress` 20 Mbps 下从 0.45 ms 变成 1.19 ms，36 Mbps 下从 0.48 ms 变成 2.15 ms（改之前、改之后各一次，同一时段跑的）。`ticker` 下看不出差别（0.37 对 0.52 ms）。
   - socket 的收发缓冲区调到了 4 MB。没试过默认大小会不会丢包。
   - 还借着"同一个进程"偷的懒：每帧的时间戳走进程内的一张表，要关键帧是直接置原子变量。第 3 步已经换成包里带时间戳和反馈包。
3. [x] **拆成两个角色**（2026-11-27）：被控端 `pf_host` / `playfast-host`，控制端 `pf_session` / `playfast-session --host`。明文，手工指定地址和端口。**代码做完了，两个进程实测过；两台机器之间还没测**（见下面最后一条）。
   - **怎么连上的**：控制端每 100 ms 给被控端发一个 `client_report`（24 字节），被控端回一个 `host_report`（28 字节）。被控端不知道控制端在哪，是从第一个 `client_report` 的源地址知道往哪发的。这一来一回同时用来保活（被控端 3 秒、控制端 5 秒收不到就算断）、对时、要关键帧。包格式写在 `core/src/net/media_packet.h` 的注释里。
   - **要关键帧**：`client_report` 里带一个"要过几次关键帧"的计数，被控端看到它变了就发一个。计数的好处是 report 丢了、重复了都不要紧。没等到的话每 500 ms 再要一次。
   - **每帧的时间戳**：每帧码流前面有 24 字节的帧信息（codec、编码完成的时刻、前面三段各花了多久），和码流一起分包。控制端用对时的结果把被控端的时刻换算到本机时钟。
   - **对时**（`clock_sync.h`）：和 NTP 一样的算法，取最近 50 个样本（5 秒）里往返时间最短的那个。误差最多是往返时间的一半，所以"编码完 → 收到"这一段有这么大的不确定，跨机器时可能略小于 0。
   - **codec 由被控端决定**：每帧的帧信息里带着 codec，控制端收到第一帧才建解码器。还没有能力协商（第 5 步）。
   - **流编号**：`host_report` 里带一个流编号，被控端每接受一次控制端（包括它自己重启之后）就换一个、帧序号从 0 重新数。控制端看到编号变了就把手里拼到一半的东西清掉。加它是因为实测发现：被控端重启后帧序号从 0 开始，控制端会把它们当成"迟到的旧包"全部扔掉。
   - **同一时间只服务一个控制端**。别的控制端发来的 report 被忽略（不回包）。
   - **安全**：没有认证也没有加密。所以 `playfast-host` 默认只听 127.0.0.1；听别的地址时会打一条警告。`--allow` 按源地址过滤，只能挡住无意的连接（源地址可以伪造）。
   - **修了一个从 M1 就有的 bug：连上之后的第一个关键帧是一张黑图。** DXGI 的 duplication 刚建好时马上去取，先拿到的是一个 `LastPresentTime = 0`、`AccumulatedFrames = 0` 的帧，图像是空的；真正的桌面在紧跟着的下一帧里（实测，每次都是这样）。以前的代码把那个空帧当成"第一帧一定是完整桌面"收下了。有 ticker 在动时下一帧马上盖掉它，所以一直没发现；屏幕静止时对面会一直看着黑图。现在跳过空帧，`loopback_smoke` 也加了"第一帧不能是一张纯色"的检查（改之前这个检查 3 次里失败 3 次，第一帧的亮度范围是 16..16）。
   - **屏幕静止时也能拿到画面**：新的控制端连上来、或者对面要关键帧而屏幕没动时，被控端会重建 duplication 来拿一张当前的完整画面（`DxgiCapture::restart`）。
   - 实测（开发机，`tests/two_process.ps1`，被控端是单独的 `playfast-host` 进程，各跑一次）：
     - 被控端听 `0.0.0.0`、控制端经本机的局域网地址（192.168.1.10）连：8 秒 465 帧，0 丢帧，往返 0.2 ms，"编码完 → 收到"中位数 0.18 ms。这仍然是同一台机器，包没有真的上网线。
     - 控制端先起、被控端 2 秒后才起：能连上。
     - 对面没人：5 秒后报 `cannot reach the remote host`，退出码 1。
     - 会话中途被控端退出、1 秒后重新起来：控制端打印 `the host started a new stream; resynchronizing`，画面恢复，测试通过。
     - 第一个控制端连着时第二个来连：被拒（5 秒后报连不上），第一个不受影响；第一个走了、被控端判它超时之后，第三个能连上并拿到完整的第一帧。
     - 被控端 `--allow 10.255.255.1`、控制端从 127.0.0.1 来：被拒，被控端一帧没发。
     - 屏幕上不开 ticker，两个控制端先后连同一个被控端：各自的第一帧都是完整的画面（亮度范围 9..247、0..254）。当时屏幕并不是完全静止的（有别的东西以 ~16 fps 在更新），所以"完全静止的屏幕"只在回环里靠第一帧的检查间接验证过。
     - `playfast-session --host 127.0.0.1` 连 `playfast-host`：4 秒 64 帧，存下来的画面不是空的（亮度 11..254）。
   - 回环的数字（`loopback_smoke`，各一次）：`ticker` 8 秒 487 帧、`stress` 6 秒 355 帧（18.4 Mbps），都是 0 丢帧；"编码完 → 收到"中位数 0.16 ms / 1.18 ms，"收到 → 解码完" 0.42 ms / 0.53 ms。
   - 见过但没查的：经局域网地址那次，有 1 次队列溢出并因此要了 1 次关键帧（`1 queue overflows, 1 keyframe requests`）；同一次里第 424 帧的编码花了 75 ms。被控端重启那次也有 1 次。队列溢出是"解码端积压超过 4 帧"，推测是编码卡了一下之后几帧挤在一起到，没有验证。
   - [x] **两台机器在局域网里连通**（2026-12-03 实测通过）。
4. [x] **丢包恢复**（2026-11-27 做完前四项；2026-12-02 做完参考帧失效、双向网络模拟与 Windows 定时器粒度修复）。
   - [x] **关键帧请求走反馈包**（第 3 步里已经做了）。
   - [x] **坏网络模拟**（`core/src/net/net_sim.*`，环境变量 `PF_NET_SIM`，用法见 §2"运行"）。2026-12-02 补齐了双向延迟（`delay` 同时拖住发包和收包，控制端量到的往返时间约等于 `2 × delay`）和双向周期断流（`outage` / `period`，每个周期最后 `outage` ms 双向全丢）。`loss` / `dup` / `jitter` 仍只作用于被控端发出的视频包和冗余包。
   - [x] **限时重传（nack）**。
     - 控制端发现缺包就发一个 `nack`（帧序号 + 缺的包序号，12 + 2n 字节；n = 0 表示整帧一个包都没到）。被控端留着最近 32 帧，收到就把那几个包重发一遍；那一帧已经不在了就不理。整帧重发只对不超过 8 个包的帧做。
     - **帧现在按顺序交付**：前面的帧缺包时，后面到齐了的帧等它，最多等 100 ms（`kMaxReorderWaitUs`）；等不到就放弃，改要关键帧。关键帧不等前面的帧。以前是"来了新的帧就把旧的扔掉"，所以一乱序就丢帧。
     - **怎么看出丢了**：同一帧里被后面的包越过去的；后面的帧已经有包到了而这一帧没齐的；最新的一帧 12 ms 没来新包的（帧尾丢包）；帧序号有空缺的（整帧丢了）。
     - **先等一下再催**（grace）：从 3 ms 起，看到"记成缺、没催就自己到了"的包晚了多久，就把等待调到它的 1.25 倍 + 1 ms（上限 20 ms），每秒再降 10%。不这样做的话，`jitter=5` 时 10 秒里白催了 381 次、多发 37% 的包；现在是 1–2 次。
     - 同一帧最多催 4 次，两次之间隔 1.5 倍往返时间 + 5 ms（10–100 ms 之间）。等关键帧期间不催非关键帧；但前面有一个拼到一半的关键帧时，后面的帧要等它，不能把它挤掉。
     - 单元测试在 `media_packet_test`（中间丢、帧尾丢、整帧丢、等不到放弃、关键帧不等、乱序不催、nack 包的读写）。
     - **实测，只有重传、还没有 FEC 时**（`tests\net_sim.ps1`，`stress` 画面约 18 Mbps、每帧约 30 个包，各 10 秒各跑一次，回环，往返 0.2 ms）。"收到帧数"满分约 600。加了 FEC 之后的数字在下面 FEC 那一条里：

       | PF_NET_SIM | 没有重传时 | 有重传：帧数 / 丢帧 / 催的次数 | 编码完 → 收齐 p50 / p95 / 最大 (ms) |
       |---|---|---|---|
       | （不开） | 597 帧 | 598 / 0 / 0 | 0.8 / 1.7 / 3.7 |
       | `loss=0.1` | 536 帧，17 个关键帧 | 599 / 0 / 13 | 0.8 / 2.4 / 15.8 |
       | `loss=1` | 76 帧 | 601 / 0 / 144 | 0.9 / 16.4 / 34.5 |
       | `loss=5` | 2 帧（测试失败） | 599 / 0 / 422 | 8.7 / 28.0 / 44.4 |
       | `loss=10` | 没测 | 599 / 0 / 694 | 14.2 / 34.3 / 63.2 |
       | `jitter=5` | 没丢帧 | 599 / 0 / 1 | 13.2 / 17.5 / 18.7 |
       | `dup=5` | 没丢帧 | 599 / 0 / 0 | 0.5 / 1.7 / 5.2 |
       | `loss=2,jitter=5` | 没测 | 599 / 0 / 364 | 30.1 / 51.3 / 65.0 |
       | `delay=20,jitter=10,loss=1` | 61 帧 | 594 / 0 / 480 | 59.7 / 95.1 / 110.7 |

       （`loss=0.1` 那一行是加自适应等待之前跑的，其余是最后的代码。）
     - **读这张表要注意的**：
       - 往返只有 0.2 ms，重传几乎是立刻到的。真实网络上补一个包要多花一个往返，往返 50 ms 以上时 100 ms 的等待期里只够催一两次，效果会差很多。这正是 FEC 要解决的。
       - 丢包时延迟的增加不只是"重传要时间"：帧按顺序交付，一帧卡住，后面的都跟着等。`loss=5` 时每帧约有 80% 的概率至少丢一个包，所以中位数也上去了。
       - `delay` 模拟的是单向的固定延迟，对时会把它算成时钟差的一部分，所以它不出现在往返时间里；表里那一行的"编码完 → 收齐"包含了这 20 ms。
       - 带 `jitter` 又带 `loss` 的两行延迟高（30–60 ms）：等乱序的时间和等重传的时间叠在一起了，而且重传的包自己也要过一遍抖动。没有细查还能不能再压。
     - 被控端每帧多拷一份码流留着（约 35 KB），没量它的代价，回环下"不开模拟"的数字和以前没差别。
   - [x] **FEC**（`core/src/net/fec.*`，自己写的，没有加依赖）。
     - **算法**：GF(2^8) 上的 Cauchy Reed-Solomon。一帧的 k 个数据包后面跟 m 个冗余包，丢了其中任意不超过 m 个都能算回来，不用等重传。一块最多 128 个数据包、64 个冗余包；更大的帧均分成几块。
     - **加多少**：按 `client_report` 反馈的丢包率调整；非零丢包时基准为 `2% + 3 × 丢包率`，上限 50%。2026-12-17 起，首帧开始的 1.5 s 内及所有关键帧至少 10%。禁用 NACK 时，后续帧在有丢包时至少 10%，无丢包时至少 2%。低 RTT 直连、零丢包时，起播期后的普通帧仍可不发冗余。
     - **和重传的关系**：冗余包够就直接恢复；启用 NACK 时可补发缺失的数据包，冗余包自己不重传。中继或 RTT `>= 25 ms` 关闭视频 NACK；若 FEC 不足则请求恢复帧或关键帧。首帧交付前关键帧重试间隔为 `2 × RTT + 35 ms`，限制在 120–500 ms。
     - 环境变量 `PF_FEC=<百分比>` 可以把比例定死（`0` = 关掉），对比用。
     - 协议版本升到 2（视频包头最后 2 字节从"保留"变成发送序号，`client_report` 多了丢包率，新包类型 4）。
     - 顺带把控制端的解码队列上限从 4 帧调到 12 帧：等重传时后面的帧会攒着一起交付，4 帧会被冲爆、白要一次关键帧（实测 `delay=40,loss=2` 下出现过，调完之后没再出现）。
     - **实测**（同上的测法，各 12 秒各一次，满分约 720 帧。"救回"是靠冗余包算回来的数据包数）：

       | PF_NET_SIM | 帧数 / 丢帧 / 关键帧请求 | 救回 / 催的次数 | 编码完 → 收齐 p50 / p95 / p99 / 最大 (ms) |
       |---|---|---|---|
       | （不开） | 719 / 0 / 0 | 0 / 0 | 0.5 / 1.6 / 2.6 / 3.4 |
       | `loss=0.1` | 719 / 0 / 0 | 9 / 4 | 0.6 / 1.6 / 2.8 / 10.6 |
       | `loss=1` | 717 / 0 / 0 | 169 / 26 | 0.8 / 2.4 / 15.1 / 19.2 |
       | `loss=5` | 718 / 0 / 0 | 841 / 59 | 0.7 / 10.5 / 17.9 / 33.7 |
       | `loss=10` | 719 / 0 / 0 | 2128 / 91 | 1.0 / 13.6 / 31.2 / 44.3 |
       | `jitter=5` | 718 / 0 / 0 | 1349 / 0 | 12.6 / 17.5 / 18.1 / 18.9 |
       | `dup=5` | 720 / 0 / 0 | 0 / 0 | 0.8 / 1.6 / 2.4 / 3.8 |
       | `loss=2,jitter=5` | 718 / 0 / 0 | 1798 / 40 | 13.3 / 19.8 / 48.1 / 50.7 |
       | `delay=40,loss=2` | 717 / 0 / 0 | 291 / 111 | 48.9 / 92.0 / 111.0 / 128.8 |
       | `delay=40,loss=2`，`PF_FEC=0` | 713 / 0 / 0 | 0 / 1156 | 93.7 / 115.5 / 121.6 / 129.0 |
       | `delay=40,jitter=10,loss=5` | 716 / 0 / 0 | 2886 / 236 | 51.2 / 115.6 / 130.0 / 165.5 |
       | `delay=40,jitter=10,loss=5`，`PF_FEC=0` | 701 / 11 / 1 | 0 / 2134 | 120.3 / 139.1 / 148.4 / 153.1 |

     - **读这张表要注意的**：
       - 有 FEC 之后，丢包对中位数延迟几乎没有影响了（`loss=5`：只有重传时 8.7 ms，现在 0.7 ms）；带 40 ms 延迟时中位数从 94 ms 降到 49 ms（其中 40 是模拟的延迟本身）。尾部（p95 以上）还是靠重传在救，没怎么变。
       - **`delay` 不是真的往返延迟**：它只拖被控端发出的视频包，report 和 nack 不受影响，所以量到的往返还是 0.2 ms，控制端催得比真实情况勤得多（4 次催促在 40 ms 里就用完了）。带 `delay` 的几行只能说明"重传要等很久时 FEC 有用"，数字不能当成真实 40 ms 网络的预期。要测准得让模拟也拖住反方向的包，没做。
       - **乱序会被量成丢包**：`jitter=5` 一个包没丢，量出来是 0.8%，于是也加了冗余，并且"救回"了 1349 个其实只是晚到的包（延迟没因此变差，带宽多花了几个百分点）。量丢包的办法太简单，按 1 秒的窗口数个数，跨窗口的晚到包被算成丢了。
       - 冗余比例跟着丢包率走有 1–2 秒的滞后，而且模拟的是每个包独立丢。真实网络是成串丢的，同样的平均丢包率下一帧里一次丢好几个，这套比例很可能不够，要到真实网络上再调。
       - 编解码 FEC 的 CPU 代价没有单独量；"不开"那一行不发冗余包，看不出来。
     - 单元测试：`media_packet_test` 里的 `test_fec_math`（各种 k / m、随机丢、随机挑冗余）、`test_fec_recovery`（经过分包和重组的整条路、分块、和 nack 配合、坏包）、`test_loss_meter`。
   - [x] **参考帧失效**（2026-12-02 完成）。重传和 FEC 都救不回来时，控制端带着手里的 `last_good`（最后交付给解码器的帧序号）求救；被控端在编码器参考窗口（默认 `W=12`，60 fps 下约 183 ms，可用 `PF_REF_WINDOW` 覆盖，最大 15）内把 `last_good` 之后的帧都排除掉，只参考 `last_good`（或更早确认有效的帧）编出一个普通 P 帧救场，不再打整张关键帧；只有 `last_good` 已经滑出窗口或编码器不服从控制时才退回关键帧。
     - **编码端（Intel VPL，`vpl_encoder.cpp`）**：
       - 用 `playfast-refprobe` 实证了这台核显（VPL API 2.15）在 H.264 和 HEVC 下都支持 `mfxExtAVCRefListCtrl`（每帧显式指定 `PreferredRefList` 1 张 + `RejectedRefList` 排除中间丢掉的帧，且 `NumRefActiveP[0]=1` 保证每帧只依赖 1 张参考帧）和 `mfxExtAVCEncodedFrameInfo`（回读硬件实际使用的 `UsedRefListL0` 验证它真的听了话）。
       - **运行时自动降级链**（已在真实硬件上用临时故障注入分别测通两条分支后还原）：第 0 帧 `EncodeFrameAsync` 若拒收 `mfxExtAVCEncodedFrameInfo`，清空 `ExtParam` 重试并关闭参考帧失效；若运行中发现驱动未填写或误报 `UsedRefList`，立刻置 `can_recover() = false` 并打警告，后续通过 `VideoFrameMeta::recovery = false` 通知控制端改走纯关键帧策略。
     - **协议与组装（协议版本升到 3，`media_packet.*`、`stream_client.cpp`、`stream_host.cpp`）**：
       - 视频包和冗余包头第 8–9 字节改为 `ref_distance`（依赖前面第几帧，关键帧为 0）；`VideoFrameMeta` 增加 `reference_window` 和 `recovery` 标志位；`ClientReport` 扩到 28 字节带上 `have_last_good` 和 `last_good`。
       - `FrameAssembler` 改为按参考距离交付：一帧只要它依赖的那一帧已经交付过就立刻放行（不再傻等被恢复帧越过去的旧帧）；明确解不了的帧直接放弃、不催 nack；控制端根据 `recovery` 和往返时间动态调整求救耐心，避免刚等完重传就滑出参考窗口。
     - **踩过的大坑 1 —— HEVC D3D11VA/DXVA2 恢复帧静默花屏（已根治）**：
       - 现象：H.264 逐字节 100% 匹配，但 HEVC 参考帧失效后的恢复帧在 Intel D3D11VA 硬解上偶发块状静默花屏（FFmpeg 和 D3D11 全程零报错；同一份码流用软解完全正常）。
       - 根因（经 DXVA2/D3D11VA 提交参数拦截实证）：HEVC 恢复帧的 RPS（`ST_FOLL`）里仍列着没收到的帧（`used_by_curr_pic=0`），FFmpeg 的 `hevc/refs.c:generate_missing_ref()` 会从共用 LIFO `AVBufferPool` 拿一块早先真实解码过、刚滑出窗口的旧 D3D11 表面做占位，而 `dxva2_hevc.c` 把带 `SHORT_REF` 的占位帧照样写进 `DXVA_PicParams_HEVC::RefPicList[15]`。Intel 驱动里该旧表面关联的 DMV（temporal MVP collocated MV）槽位已被回收给新参考帧，但旧表面上的 DMV 索引未清零，与真实参考帧同批提交时发生槽位别名冲突，破坏恢复帧里的 TMVP 运动矢量。
       - 修复（纯公开 FFmpeg API，`core/src/win/d3d11va_decoder.*`）：`get_format()` 建好硬件帧池后，预先取出并攥住 `min(W, 15)` 张**从未作为解码目标写入过**的专用占位切片；通过 `get_buffer2` 回调把单次 `avcodec_send_packet()` 内的第 2+ 次 `AV_GET_BUFFER_FLAG_REF` 分配（在 `libavcodec/hevc` 中唯一来源即 `generate_missing_ref`）路由到这些干净切片（`ref_count == 1` 未被当前 DPB 占用者），仅填充缓冲/格式字段而不覆盖帧属性。同时真实帧池与占位切片分开计容（`W=15` 时总池深 `26 + 15 = 41`，远低于 `DXVA_PicEntry_HEVC::Index7Bits` 上限 127）。
       - 验证：`reference_invalidation_test` 含 E1–E8 全部边界（含 E8：IDR 后立即丢帧并直接恢复到 `POC 0` / `dmvIdx == 0`）+ 随机丢帧压测，额外跑了 **8 组**不同窗口/种子/分辨率组合（HEVC 720p `W=6/8/10/15`、HEVC 1080p `W=12/15`、H.264 720p `W=15` 与 1080p `W=12`），**全部 100% 逐字节零差异**。
     - **踩过的大坑 2 —— Windows 11 `select()` 默认 15.6 ms 定时粒度（已修复）**：
       - 实测发现：Windows 11 默认系统时钟粒度下，`select(..., 2 ms)` 实际等待中位数达 **15.58 ms**（此前 `PF_NET_SIM` 调了 `timeBeginPeriod(1)` 掩盖了这个问题）；开启 `timeBeginPeriod(1)` 后降为 **2.30 ms**。
       - 修复：在 `d3d11_util.*` 增加 RAII `HighResolutionTimer`（`timeBeginPeriod(1)` / `timeEndPeriod(1)`）；控制端接收线程全程持有，被控端采集线程仅在有控制端连接时持有，空闲时不抬高系统时钟粒度。
     - **端到端对比实测（2026-12-02，对齐口径：双向 `delay` / `outage`，`1080p stress`，各 12 秒，单次运行）**：

       | Codec / 配置 | PF_NET_SIM | 帧数 (fps) / 丢帧 | 关键帧 / 恢复帧 | 码率 (kbps) | 编码完 → 收齐 p50 / p95 / p99 (ms) |
       |---|---|---|---|---|---|
       | HEVC `W=12`（默认开） | `loss=5`（RTT ~0.4 ms） | 583 (48.5) / 0 | 1 / 2 | 13350 | 2.56 / 6.33 / 8.39 |
       | HEVC `W=1`（关 RFI） | `loss=5`（RTT ~0.6 ms） | 573 (47.7) / 0 | 1 / 0 | 12962 | 2.41 / 5.80 / 16.69 |
       | HEVC `W=12` | `delay=20,loss=2`（RTT ~42 ms） | 618 (51.5) / 0 | 1 / 2 | 13385 | 23.48 / 66.48 / 79.37 |
       | HEVC `W=12` | `delay=20,loss=5`（RTT ~42 ms） | 601 (50.1) / 11 | 1 / 5 | 13475 | 23.37 / 68.36 / 123.52 |
       | HEVC `W=1` | `delay=20,loss=5`（RTT ~43 ms） | 601 (49.9) / 14 | 2 / 0 | 13406 | 23.38 / 68.76 / 106.12 |
       | HEVC `W=12` | `delay=20,jitter=10,loss=5` | 596 (49.6) / 7 | 1 / 4 | 13320 | 29.91 / 85.93 / 138.29 |
       | HEVC `W=12` | `delay=15,outage=60,period=2000` | 566 (47.1) / 31 | **1 / 6** | **12418** | 18.28 / 20.81 / 22.55 |
       | HEVC `W=1` | `delay=15,outage=60,period=2000` | 574 (47.8) / 41 | **7 / 0** | **13890** | 18.15 / 20.56 / 22.03 |
       | HEVC `W=12` | `delay=15,outage=100,period=2000` | 549 (45.7) / 54 | **2 / 5** | **12017** | 18.04 / 20.51 / 21.25 |
       | HEVC `W=1` | `delay=15,outage=100,period=2000` | 551 (45.9) / 45 | **7 / 0** | **13553** | 18.21 / 20.64 / 21.81 |
       | HEVC `W=12`，`PF_FEC=0` | `delay=20,loss=2` | 600 (49.9) / 20 | **1 / 12** | 13187 | 51.93 / 89.56 / 138.17 |
       | HEVC `W=12`，`PF_FEC=0` | `delay=20,loss=5` | 555 (46.1) / 63 | **1 / 37** | 13373 | 69.33 / 137.33 / 140.37 |
       | HEVC `W=1`，`PF_FEC=0` | `delay=20,loss=5` | 539 (44.7) / 75 | **8 / 0** | 12596 | 69.25 / 138.06 / 141.92 |
       | H.264 `W=12` | `delay=15,outage=60,period=2000` | 526 (43.7) / 34 | **1 / 6** | 14566 | 19.36 / 22.07 / 23.59 |
       | H.264 `W=1` | `delay=15,outage=60,period=2000` | 525 (43.7) / 36 | **7 / 0** | 14965 | 19.40 / 22.01 / 23.60 |

     - **读这张表要注意的**：
       - 周期性断流下（FEC 和重传都无能为力），`W=12` 把每 2 秒一次的关键帧几乎清零（`outage=60` 全部 6 次都由恢复帧接住，总关键帧从 7 降到 1，码率省约 12%；`outage=100` 刚好贴近 `W=12` 的 183 ms 窗口边缘，5 次恢复帧成功、1 次自动回退 IDR，验证了越界回退路径）。
       - 另跑过一次 30 秒 `delay=20,loss=5` 长跑（HEVC `W=12`，默认开 FEC）：1501 帧（50.0 fps），全程仅 1 个初始关键帧（0 次关键帧请求），总共只丢 1 帧且发生在启动首秒（`LossMeter` 第一个 1 秒窗口尚未出统计、FEC 还是 0%），被 1 个恢复帧在 38 ms 内接住；之后 29 秒零丢帧。暂不急着缩短 `LossMeter` 首窗口，免得冷启动误开 FEC，留待真实网络再评估。
       - 局限与未验证：目前只在本机 Intel UHD（VPL API 2.15）上实测；`W=12` 固定按 60 fps 估算（183 ms），更高帧率时覆盖时间会按比例变短；高码率跨公网/真实路由器成串丢包和 NVENC / AMF 硬件尚未验证。
5. [x] **ngtcp2 控制面**（2026-12-03 完成）：基于 `ngtcp2 1.17.0` + `OpenSSL 3.6.0`（TLS 1.3），与自研 UDP 媒体面按 RFC 9443 共用单 UDP 端口，完成持久设备身份、通道绑定 SPAKE2 双向认证、真实 GPU 硬件能力协商与媒体会话密钥导出。
   - **持久设备身份**（`core/src/net/identity.*`）：
     - **ID 码**：默认 6 位纯数字（首位非 0），存储与控制协议预留 6..32 位纯数字（保留前导零）以便机器数量增加后无缝扩充；首次启动尽量基于本机硬件/系统信息（Windows `MachineGuid` + 计算机名 + SHA-256）确定性派生，并预留后续接信令服务器校验唯一性与冲突重分配的修改接口（`pf_set_host_identity`）。
     - **校验码**：8 位 ASCII 数字/英文，首次随机生成，支持手动修改（`pf_set_host_identity` / 主界面编辑）。
     - **持久化**：ID 码、校验码与 ECDSA P-256 自签证书/私钥（Windows 上施加仅当前用户可读写 DACL）原子写盘到 `%LOCALAPPDATA%\playfast\`（可用 `--data-dir` 覆盖），除非手动修改否则跨重启永久不变；`--loopback` 使用纯内存临时身份不写盘。
   - **控制面安全与分流**（`core/src/net/quic_control.*`、`spake2.*`、`control_protocol.*`）：
     - **RFC 9443 单端口共用**：`ngtcp2` 禁用 `grease_quic_bit` 与 QUIC DATAGRAM；`is_quic_packet` 识别首字节 `64..127` / `192..255`，与媒体面 `128..191` 零重叠。
     - **通道绑定 RFC 9382 SPAKE2**：TLS 1.3（ALPN `playfast-ctrl/1`）握手后双方通过 `SSL_export_keying_material("EXPORTER-playfast-auth-v1", 32)` 绑定当前 TLS 通道，在控制流（Stream 0）上交换 P-256 SPAKE2 `pA`/`pB` 与双向确认 MAC，防御主动 MITM 与离线字典爆破；支持可选设备 ID 与 64 位 SHA-256 证书指纹钉扎；按来源 IP 做失败限速（5 次错码封禁 60 秒）。
     - **认证前置与显式反馈**：认证通过前不采集不编码、丢弃未授权媒体包；错码 / 忙碌 / 无共同硬件 codec / 设备 ID 或指纹不匹配均即时显式拒绝（实测 ~200 ms，无需等 5 s 超时）；控制端优雅关闭时立即通知被控端停采停编并释放槽位；已认证会话遇主机重启（优雅关闭或强杀 1.5 s 静默）在 5 s 窗口内自动重新握手恢复。
     - **媒体会话密钥导出**：认证完成后通过 `SSL_export_keying_material("EXPORTER-playfast-media-v1", 32)` + HKDF-SHA256 与 SPAKE2 会话密钥联合派生双向 32 字节 `host_to_client_key` / `client_to_host_key`（第 6 步媒体 AEAD 直接使用）。
   - **真实硬件编解码能力协商**：
     - 被控端用 `probe_vpl_encoder_codecs`（`MFXVideoENCODE_Query`）真实探测硬件编码掩码（开发机 Intel UHD 实测：`HEVC, H.264`）；控制端用 `probe_d3d11_decoder_codecs`（`ID3D11VideoDevice` profile 枚举 + `libavcodec` D3D11 检查）真实探测硬解掩码（开发机实测：`AV1, HEVC, H.264`）。
     - 默认按 **AV1 > HEVC > H.264** 取交集自动选最高优先级 codec（开发机自动协商为 **HEVC**）；任一端显式指定 `--codec` 时按指定求交集；交集为空时立刻返回 `PF_ERR_UNSUPPORTED`，绝不退回软编软解。
   - **实测结果（2026-12-03，开发机，MSVC 2022 `/W4` 0 警告）**：
     - `ctest` 5/5 全部通过：`core_smoke`、`media_packet_test`、`quic_control_test`（含丢包 PTO 重传、主动 MITM 拦截、错码/忙碌/无共同 codec/限速/HostError/优雅关闭、双端导出媒体密钥一致）、`loopback_smoke`（自动协商 HEVC，3.0 s 179 帧 59.6 fps，0 丢帧 0 坏包，延迟 avg 10.95 ms / p50 10.45 ms）、`reference_invalidation_test`（HEVC & H.264 均逐字节零差异）。
     - `tests/two_process.ps1` 8 组场景 A–H 全过：LAN 地址 QUIC+SPAKE2+自动协商 HEVC（6.0 s 359 帧 59.7 fps，0 丢帧 0 坏包，延迟 avg 11.09 ms）、先起控制端后起主机、无主机 5 s 超时、主机中途重启自动重连（`re-authenticated ... resynchronizing`）、第二控制端 239 ms 即时忙碌拒绝且前控制端优雅退出后 500 ms 内即允许第三控制端接入、`--allow` 过滤、错码 203 ms 即时 `PF_ERR_AUTH` 且 0 帧编码、不兼容 codec（主机 H.264 对控制端 HEVC）196 ms 即时 `PF_ERR_UNSUPPORTED` 且 0 帧编码。
     - 显式 `--codec h264` 回环通过（118 帧 58.7 fps）；显式 `--codec av1` 回环即时报错 `PF_ERR_UNSUPPORTED`（绝不软编）；`playfast-host` + `playfast-session`（含 `--code`、`--id`、`--fingerprint`）真实窗口实测通过且两次启动同一 `--data-dir` 持久身份完全一致。
     - `tests/net_sim.ps1` 全套 8 组坏网络回归（空、`loss=0.1/1/5`、`jitter=5`、`dup=5`、`delay=20,jitter=10,loss=1`、`delay=15,outage=60,period=2000`）全部 `exit=0` 且 `0 invalid datagrams`（RFC 9443 分流在丢包/乱序/断流下无串包）。
     - **未验证项**：真实两台机器跨局域网连通、Qt 主界面点击操作、NVENC / AMF 与支持 AV1 硬编的显卡。
6. [x] **媒体加密**（2026-12-03 完成）：基于 `OpenSSL 3.6.0` `EVP_aes_256_gcm()` 与第 5 步导出的双向 32 字节 `MediaSessionKeys` 实现全媒体面认证加密与防重放（`core/src/net/media_crypto.*`），并全量接入 `StreamHost` 与 `RemoteSession`。
   - **密钥派生与复用**：由各自方向 32 字节会话密钥经 `HMAC-SHA256` 派生 `enc_key`（32 B）与 `iv_base`（12 B），`nonce = iv_base XOR (0x00000000 || big_endian(packet_number))`；发送端与接收端各自复用单个 `EVP_CIPHER_CTX` 避免每包分配；`clear()` 与析构均用 `OPENSSL_cleanse` 擦除敏感内存。
   - **线路格式与 RFC 9443 兼容**：`0xA0`（1 B，落在 128–191 区间与 QUIC 零重叠）+ 8 B 大端单调 `packet_number`（从 1 起递增，达 `UINT64_MAX` 拒发绝不复用 nonce）+ 密文 + 16 B GCM Tag，外层 9 B 头作 AAD，总封装开销 `kMediaCipherOverhead = kAeadOverhead = 25` 字节，`kMaxVideoPayload = 1159`。
   - **防重放滑动窗口**：窗口大小 `kMediaReplayWindow = 2048`，底层采用 64 个 `uint64_t`（4096-bit）环形位图避免边缘字碰撞；解密前只读预检，验签通过后才更新窗口（防止伪造超大包号 DoS 滑动窗口）；区分 `replayed`（静默忽略，兼容网络重复包零误报）与 `auth_failed` / `invalid`（验签失败清零输出缓冲并计入非法包）。
   - **并发与会话切换隔离**：`StreamHost` 经 `media_tx_mutex_` 同步发送加密器、`media_tx_generation_` 与 `send_sequence_`，切换或断开控制端时立刻擦除旧密钥并阻断旧 generation 尾包；`RemoteSession` 提供线程安全 `send_encrypted_media` 供输入通道复用。
   - **实测结果（2026-12-03，开发机，MSVC `/W4` 0 警告）**：
     - `media_crypto_test` 全绿通过（往返、方向隔离、篡改清零、2048 边界精确测试、伪造大包号抵抗、`UINT64_MAX` 耗尽拒发、真实 `QuicControl` 导出密钥与视频分包/FEC/最大 Nack 集成）。
     - `tests/two_process.ps1` 8 组场景 A–H 全过（A 组 LAN 6.0 s 352–358 帧 58.6–59.6 fps，0 丢帧 0 坏包，`encoded -> received` avg 0.24–0.29 ms；D 组主机重启自动重新握手并换用新会话密钥 0 丢帧）。
     - `tests/net_sim.ps1` 8 组坏网络全过（全部 `exit=0`、`0 invalid datagrams`、`0 queue overflows`）：基准 stress（~17.7 Mbps）`encoded -> received` avg 1.07 ms / p50 0.93 ms；`dup=5` 下 973 个重复密文包被防重放窗口精准静默丢弃且 0 误报；`delay=15,outage=60,period=2000` 下 5 次断流全由恢复帧接住。
7. [x] **输入通道**（2026-12-03 完成）：自研低延迟加密 UDP 键鼠输入通道（`core/src/net/input_channel.*`），直接复用第 6 步 AES-256-GCM 媒体通道；仅包含协议、传输、确认/去重/保序交付与 `playfast-session` 输入采集（Windows `SendInput` 操作系统级注入归 M3）。
   - **协议与冗余机制**：在 `media_packet.h` 注册 `PacketType::input = 5`（`0x85`）与 `PacketType::input_ack = 6`（`0x86`）。每条事件采用 16 字节定长编码（大端，含 32 位回绕安全序号、事件类型、状态标志及坐标/键码），单包最多捎带 **32 条**未确认事件（最大明文 520 B，加 25 B AEAD = 545 B << MTU）。每次新输入立即发包并带上所有未确认事件，丢包免等待重传；高频鼠标移动撑满 32 槽时优先淘汰最老 `PF_INPUT_POINTER_MOTION` 保护离散按键/点击/滚轮不掉队；连续离散爆发超过 32 条时本地缓冲至 128 条并在收到 `input_ack` 后立即接力发送；用户停手后若尾包丢失由接收线程按 RTT 动态定时（15–100 ms）补发直到收到确认，杜绝松键丢失导致粘键。
   - **纯 C API 与客户端接入**：`core.h` 新增 `pf_input_event_type` / `pf_mouse_button` / `pf_input_event` / `pf_input_callback`、`pf_session_send_pointer_motion` / `pf_session_send_pointer_button` / `pf_session_send_pointer_wheel` / `pf_session_send_key`（键盘键码采用跨平台 USB HID Usage Page 0x07 扫描码，与 `SDL_Scancode` 一致）、被控端 `pf_host_config.on_input` 回调及双端输入计数统计。`playfast-session` 已接入鼠标移动、5 键点击、滚轮（含翻转方向）、键盘按下/松开（本地 `Ctrl+Alt+Enter` / `Ctrl+Alt+G` 热键消费不转发，窗口失焦自动补发松开防粘键）。
   - **实测结果（2026-12-03，开发机，MSVC `/W4` 0 警告）**：
     - `ctest` **7/7 全部通过**（`core_smoke`、`media_packet_test`、`quic_control_test`、`media_crypto_test`、`input_channel_test`、`loopback_smoke`、`reference_invalidation_test`）。
     - `input_channel_test` 实测覆盖 9 项场景：含连续丢 9 包单包补齐、乱序重复去重、尾包停手防粘键补发、80 条高频移动保护按键、50 条纯离散爆发接力、32 位序号回绕、50% 丢包 + 30% ACK 丢包 + 20% 密文重复 AES-256-GCM 压测（200/200 零失误），以及真实双端 `pf_host` ↔ `pf_session` UDP 加密输入端到端验证（10/10 精确交付）；额外叠加 `PF_NET_SIM=delay=20,outage=80,period=500`（RTT 42.5 ms + 80 ms 双向周期断流切掉 13 包）实测主机仅靠 3 个存活输入包即完整按序还原全部 10/10 条事件且双向确认完毕。
     - `tests/two_process.ps1` 8 组场景 A–H 全量回归通过（LAN 358 帧 59.6 fps，0 丢帧 0 坏包，`encoded -> received` avg 0.24 ms）。

M2 传输层至此全部收官并通过双机局域网实测。

### M3　被控端（2026-12-05 全部完成，待管理员真机与多屏体验复测）

- [x] **跨平台统一单可执行文件（启动即双向：自动托管本地被控端 + 控制远端）**（2026-12-03 完成，双机实测通过）：`launcher/` 单入口 `playfast` 按子命令动态加载 `playfast_ui` / `playfast_host` / `playfast_session` / `playfast_service`，`--parent-stdin` 跨平台防孤儿退出、`--ipc-status` 实时上报被控状态。
- [x] **Windows `SendInput` 键鼠输入注入**（2026-12-03 完成，2026-12-04 双机实测通过，`core/src/win/input_injector.*`）：支持多显示器负坐标与 DPI 缩放精准绝对坐标投影、完整 USB HID Usage Page 0x07 → Windows PS/2 Set 1 硬件扫描码映射、平滑滚轮累加、断连/超时/退出自动 `release_all()` 防粘键；`playfast host` 默认开启、`--no-inject` / 主界面开关可切仅观看。
- [x] **端到端低延迟音频（WASAPI Loopback + Opus 1.5.2 + SDL3 AudioStream）**（2026-12-04 完成，`core/src/net/audio_channel.*`、`core/src/win/wasapi_capture.*`）：
  - 48 kHz 立体声 10 ms 帧（`OPUS_APPLICATION_RESTRICTED_LOWDELAY`，默认 128 kbps，24..320 kbps 可调），走 `PacketType::audio (0x87)` 与外层 AES-256-GCM AEAD 复用单 UDP 端口；每包附带上一帧（`seq - 1`）1-frame 冗余载荷（128 kbps 实测 ~341 B/包，最大 1043 B < MTU），单包丢失零等待无损恢复（0 PLC）。
  - 接收端 32 槽抖动缓冲（20 ms 预缓冲、60 ms 防漂移裁剪、连续丢包 5 帧 Opus PLC 淡出回 idle、起播/跳帧 32 样本淡入），锁与视频完全隔离；Windows WASAPI Loopback 支持 `AUTOCONVERTPCM` 与内置格式/重采样回退、设备热切换与 `AUDCLNT_E_DEVICE_INVALIDATED` 自动恢复、200 ms 静音尾帧停发。
  - 客户端 `SDL_AudioStream` 拉取播放，远端非本机默认开声、本机 `127.x`/`localhost` 默认静音防回授啸叫、`Ctrl+Alt+M` 静音切换（标题 `[MUTED]`）；主界面新增“共享系统音频”实时开关。
  - **实测结果（2026-12-04，开发机，MSVC `/W4` 0 警告）**：`dev` 与 `dev-release` 均 `ctest` **8/8 全部通过**（`audio_channel_test` 7 项覆盖线路校验、440/880 Hz 立体声 DFT 隔离保真、单包丢包 0 PLC 无损恢复、突丢 PLC 淡出/断续重启、乱序防漂移、AEAD 防篡改/防重放、WASAPI 烟雾与真实双端 E2E）；`tests/two_process.ps1` A–H 全过；实测 `playfast.exe host` ↔ `playfast.exe session` 播放 1 秒 440 Hz 声音完成 WASAPI 采编 121 帧（41299 B）、对端解密解码 121/121 帧（0 丢包、0 坏包、停声后 5 帧 PLC 淡出）。用户已简单测试播放正常。
- [x] **光标形状本地绘制与被控端 5 秒本地键鼠防争抢优化**（2026-12-04 完成，`core/src/net/cursor_shape.*`、`core/src/net/input_arbiter.*`、`core/src/win/local_input_monitor.*`）：
  - **光标本地硬件绘制**：`DxgiCapture` 实时采集 `COLOR` / `MONOCHROME` / `MASKED_COLOR` 指针（含静态屏幕 `cursor_only` 即时响应），统一转 RGBA32（XOR 反色像素加 1 px 白色描边）+ RLE 压缩 + 16 项对称 LRU 缓存，经 20-bit 扩展控制帧（上限 260 KiB）通过 QUIC 控制流可靠下发；`playfast_session` 通过 `pf_session_poll_cursor` 创建 SDL3 彩色硬件光标，仅在远程画面视口内激活，移入黑边/离窗/失焦自动还原系统默认光标。
  - **5 秒本地键鼠防争抢**：`WinInputInjector` 为每条 `SendInput` 注入事件打标 `kInjectedInputTag`；`LocalInputMonitor` 在 `HWND_MESSAGE` + `RIDEV_INPUTSINK` 线程监听 Raw Input，过滤 `hDevice == nullptr` 与注入标签杜绝自激；检测到被控端物理键鼠活动后（按键/点击/滚轮即刻触发，鼠标移动带 4 px / 300 ms 防微动死区），立刻调用 `release_all()` 防粘键并在 5 秒内屏蔽远端注入（持续本地操作自动续满 5 秒，屏蔽期照常回发 `input_ack` 杜绝 5 秒到期后积压重放，可用 `--local-hold <ms>` 配置，0 关闭）；经 QUIC `InputStateMsg` 与 `STATUS` IPC 在会话窗标题栏（`[LOCAL INPUT Xs]`）和 Qt 主界面（`本地键鼠优先（剩 Xs）`）实时展示倒计时。用户已实测本地抢占生效。
- [x] **双向文本剪贴板同步 + 多显示器热切换 + 安全桌面跟随底层**（2026-12-05 完成，`core/src/win/clipboard_monitor.*`、`core/src/win/desktop_util.*`、`core/src/net/control_protocol.*`）：
  - **双向文本剪贴板**：QUIC 控制流新增 `clipboard_text (9)`（上限 256 KiB UTF-8），被控端通过 `AddClipboardFormatListener` 独立线程监听（支持安全桌面跟随）+ SHA-256 哈希防回环，控制端通过 `SDL_EVENT_CLIPBOARD_UPDATE` + `pf_session_send/poll_clipboard_text` 同步（回环连接自动关闭防自循环），支持被控端 `--no-clipboard`、主界面和托盘右键开关实时控制。
  - **多显示器热切换**：QUIC 控制流新增 `display_list (10)` 与 `select_display (11)`；活跃会话内无须断连即可动态重建 `DxgiCapture`、编码器与坐标映射并发出关键帧；控制端多屏时在标题显示 `[DISP X/N]`，支持 `Ctrl+Alt+N` 循环切屏与 `Ctrl+Alt+1..9` 直切指定屏。
  - **安全桌面跟随**：`desktop_util` 封装 `OpenInputDesktop` / `GetUserObjectInformationW` / `SetThreadDesktop`，当 `pf_host_config.follow_input_desktop = 1` 时采集、注入、剪贴板三线程同步跟随系统输入桌面（如 `Default` ↔ `Winlogon`），并由 `pf_host_stats.active_desktop` 向上层回报当前桌面名。
  - **实测结果（2026-12-05，真实双显示器实测）**：本机双屏拓扑 `DISPLAY1 1920x1080 @ (0,0) 60 Hz 125% DPI` + `DISPLAY2 1920x1080 @ (9,-1080) 75 Hz 100% DPI`（虚拟桌面 `(0,-1080)..(1929,1080)` 1929×2160）：
    - `clipboard_and_display_test` 全绿：覆盖 256 KiB 剪贴板边界、防回声、150 KiB QUIC 流式续传，并在真双屏上实测 4 轮连续往返热切换（`0 -> 1 -> 0 -> 1 -> 0`，单次切屏收到新屏关键帧约 374–544 ms，全程 0 丢帧、0 坏包、0 溢出，5 次关键帧 + 5 次光标同步）与两块屏四角/中心点经 `map_pointer_to_virtual_desktop()` 投影至真实负坐标混合 DPI 虚拟桌面（最大误差 `0.014 px`）。
    - `loopback_smoke` 与双进程（`playfast host --output 1 --ipc-status` ↔ `loopback_smoke --connect`）：副屏 75 Hz 动态 HEVC 60.2 fps（p50 9.53 ms）、H.264 59.8 fps（p50 11.39 ms）、双进程副屏 HEVC 58.8 fps（p50 9.20 ms，IPC 正确上报 `disp=2/2`）、静止两屏首帧均完整非黑屏。
    - `playfast session --loopback` 双屏自动跨屏避让：采 `DISPLAY1` 自动开窗在 `DISPLAY2`、采 `DISPLAY2` 自动开窗在 `DISPLAY1`（消除单屏自激循环，副屏 ticker 稳态 59.9–61.0 fps、端到端含 Present 总延迟 9.02–9.10 ms），两屏 `--dump` BMP 内容哈希不同。
- [x] **Windows SYSTEM 服务（`playfast service`）与本地 Named Pipe IPC**（2026-12-05 完成，`service/`、`launcher/`）：
  - 新增 `playfast_service.dll`（零 Qt/SDL）与 `playfast_service_ipc` 静态库；提供 `install [--start]`（开机自启 + 3 级崩溃自动重启策略）、`uninstall`、`start`、`stop`、`status`、`--run`、`--worker` 子命令。
  - Session 0 SCM 守护监听 `SERVICE_CONTROL_STOP/SHUTDOWN/SESSIONCHANGE` 与 `WTSGetActiveConsoleSessionId()`，复制自身 SYSTEM Token 修改 `TokenSessionId` 后经 `CreateProcessAsUserW(..., L"winsta0\\default")` 在当前交互会话拉起 `NT AUTHORITY\SYSTEM` Worker 托管 `pf_host`（开启 `follow_input_desktop`），配置/身份/2 MiB 轮转日志存于 `%ProgramData%\playfast`。
  - Worker 在单主线程串行调度 IPC 写命令并暴露 `\\.\pipe\playfast_service_v1`（`PIPE_REJECT_REMOTE_CLIENTS`，DACL 为 `D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)`），支持 `STATUS` / `SET_CONFIG` / `SET_IDENTITY` / `DISCONNECT`。
  - **实测结果（2026-12-05）**：`service_ipc_test` 全绿（覆盖配置原子读写、转义编解码、只读 SCM 状态查询、并发 Named Pipe 往返与停服，以及真实拉起 `playfast.exe service --worker --port 36991` 端到端验证全套命令与命名事件优雅退出）；管理员权限安装及真实 Winlogon/UAC 安全桌面抓取待真机实测。
- [x] **纯 Win32 系统托盘常驻 + Qt 主界面无缝联动（零 `Qt6::Widgets`）**（2026-12-05 完成，`app/TrayController.*`、`app/SessionLauncher.*`、`app/Main.qml`）：
  - `TrayController` 基于原生 Win32 `Shell_NotifyIconW` + 隐藏顶层窗口（监听 `TaskbarCreated` 自动在 `explorer.exe` 重启后恢复）+ 32-bit BGRA DIB 动态状态圆标（含 SYSTEM 服务青白小徽点）+ 原生右键菜单，点击关闭主窗口自动最小化至托盘并弹首次气泡提醒；经 `dumpbin` 确认 `playfast_ui.dll` 零 `Qt6Widgets` 依赖。
  - `SessionLauncher` 启动及每 1200 ms 后台异步探测 `PlayfastService` 与 Named Pipe：服务在线时自动接管并停掉用户态 `playfast host` 杜绝 UDP 36880 端口冲突，停服时自动恢复用户态被控；主界面新增“共享剪贴板”开关、“SYSTEM 服务”徽标及“无人值守后台服务”管理卡片（普通权限经 `ShellExecuteExW(..., L"runas")` 一键 UAC 安装并启动/启动/停止/卸载，用户取消 UAC 时自动恢复用户态被控）。
  - **实测结果（2026-12-05）**：Debug 与 Release（`dev-release`）均 MSVC `/W4` 0 警告编译通过，`ctest` **11/11 全部通过**，`tests/two_process.ps1` A–H 全过。

### M4　其他厂商的编码器与 4:4:4 可选档（2026-12-06 全部完成）

- [x] **NVENC 硬件编码器**（2026-12-06 完成，NVIDIA GeForce RTX 3080 Laptop GPU 实测通过，`core/src/win/nvenc_encoder.*`）：
  - 动态加载 `System32\nvEncodeAPI64.dll`（向后兼容 12.1 结构版本宏），支持 H.264、HEVC、AV1（Ada+），支持 D3D11 `NV12`（4:2:0）与 `AYUV`（4:4:4）纹理零拷贝注册直读；`ULTRA_LOW_LATENCY` + VBR + 零 B 帧 + 零 lookahead。
  - 接入 `nvEncInvalidateRefFrames` 参考帧失效（带 `OUTPUT_SPSPPS` 与拒收自动回退 IDR）：RTX 3080 上 `reference_invalidation_test`（E1–E8 全边界 + 随机丢帧，W=12）H.264 与 HEVC 均 **100% 逐字节零误差通过**；1080p RelWithDebInfo 实测 HEVC 4:2:0 平均编码 7.99 ms/帧、HEVC 4:4:4 平均编码 6.23 ms/帧（恢复帧 38.9 KB vs IDR 109.0 KB）。
- [x] **AMF 硬件编解码器与混合双显卡适配**（2026-12-06 完成，AMD Radeon Graphics Vega 8 核显输出 + RTX 3080 混合双显卡真机实测通过，`core/src/win/amf_encoder.*`、`amf_decoder.*`、`hw_decoder.cpp`、`session/d3d11_renderer.cpp`）：
  - **编码端（`AmfEncoder`）**：动态加载 `System32\amfrt64.dll`（析构先释放全部 AMF COM 接口再卸载 DLL，`VendorId == 0x1002` 严格隔离），支持 H.264（`VCE_AVC`）、HEVC、AV1（RDNA3+）硬件 4:2:0 编码、4 槽 D3D11 NV12 零拷贝输入、`ULTRA_LOW_LATENCY` 低延迟 VBR；解决 VCN 2.x HEVC 1-based LTR 槽位（`1..W`）、AMF 1.4.26 回读槽位序号与 `MaxPicOrderCntLsb = 16` 窗口上限（HEVC `W = 7`、H.264 `W = 12`）及恢复锚点槽位避让，1080p / 2560×1600 平均编码 **5.6 / 8.0 ms/帧**。
  - **解码端（`AmfDecoder`）与混合双显卡协同**：新增原生 `AmfDecoder`（`AMFVideoDecoderUVD_H264_AVC` 直出零拷贝 D3D11 `NV12`，720p 平均 **0.44 ms/帧**）绕开 AMD D3D11VA H.264 在 RFI `frame_num` 跳变时的冻结问题，AMD HEVC/AV1 则走 `D3D11vaDecoder`（**0.38 ms/帧**）绕开 AMF 1.4.26 HEVC LTR 第 17 帧固件缺陷；新增 `pf_can_decode_d3d11`、AMD 核显带屏笔记本按需自动切换独显硬解渲染（CASO `FLIP_DISCARD`）与跨卡多显示器热切换实时重协商。`reference_invalidation_test` 与 `m4_gpu_pipeline_test` 跨 AMD↔NVIDIA 双向 RFI 均 100% 逐字节零误差通过。
- [x] **codec 与色度能力联合协商**（2026-12-03 M2 完成 4:2:0 协商，2026-12-06 M4 扩充至 v2 联合协商，`core/src/net/control_protocol.*`）：
  - 6-bit 硬件能力掩码同时表达 4:2:0 与 4:4:4；支持 `PF_CHROMA_420`（默认）、`PF_CHROMA_444`（双方硬件支持时优先 4:4:4，否则自动回退硬件 4:2:0）与 `PF_CHROMA_444_STRICT`（严格要求硬件 4:4:4，否则返回 `PF_ERR_UNSUPPORTED`），全程零软件回退。
- [x] **全显存硬件 4:4:4 可选档**（2026-12-06 完成，RTX 3080 端到端实测通过）：
  - **主机端**：`bgra_to_ayuv.hlsl` D3D11 像素着色器直接将 BGRA 转为 BT.709 `AYUV`（绕过 NVIDIA VideoProcessor 不输出 `AYUV` 的限制，实测着色器往返 PSNR 52.20 dB），配合 NVENC H.264/HEVC 4:4:4 与 Intel VPL HEVC RExt 4:4:4 零拷贝编码。
  - **控制端**：新增 NVIDIA `NvdecDecoder`（动态加载 `nvcuda.dll` + `nvcuvid.dll` 硬解 HEVC 4:4:4 + CUDA–D3D11 3 切片 `R8_UNORM` 纹理数组互操作，按实际编码尺寸建池将双解码器显存占用从 >12 GB 压回正常区间，720p 硬解+互操作 1.37 ms/帧）与 Intel `VplDecoder`（oneVPL HEVC RExt 4:4:4 直出 D3D11 `AYUV`）；`D3D11Renderer` 新增 `ps_yuv444` 与 `ps_ayuv` 像素着色器直接上屏；CLI（`--chroma 420|444|444-strict` / `--444`）、Qt 主界面“4:4:4 锐利文字模式”与 `playfast-refprobe` 全部打通。
  - **实测画质收益（RTX 3080，1280×720 @ 25 Mbps，`m4_gpu_pipeline_test`）**：上半屏平滑渐变+运动块 RGB PSNR 从 39.14 dB 提升至 **49.01 dB**；下半屏 **1 像素宽红蓝/青品/IDE 彩色语法小字笔画 RGB PSNR 从 4:2:0 的 10.11 dB 跃升至 HEVC 4:4:4 的 44.22 dB（净增 +34.12 dB）**，且在每帧丢首包（FEC 恢复）+ 连续丢 3 帧（RFI 恢复）复合场景下 11/11 帧三平面逐字节零误差恢复。

### M5　公网可用（2026-12-07 核心能力全部完成，TCP 兜底按低延迟需求延后）

- [x] **零 IDR 码率自适应（ABR）与中继低延迟 NACK-off**（2026-12-07 完成，`core/src/net/abr_controller.*`、`nvenc_encoder.cpp`、`amf_encoder.cpp`、`vpl_encoder.cpp`）：
  - NVENC（`nvEncReconfigureEncoder` 无重置无 IDR）、AMF（动态 `TARGET_BITRATE`/`PEAK_BITRATE`）、Intel VPL（`MFXVideoENCODE_Reset`）全部实现运行期零 IDR 动态切码率。
  - 接收端 `ArrivalDelayTracker`（首包单向排队延迟，免疫静态时钟差与大帧串行化）+ 40 B 扩展 `ClientReport`；主机端 `AbrController`（静态桌面 App-Limited 防塌缩、排队/快丢包速降、`RelayBindAck` 中继带宽上限封顶）；中继或 RTT `>= 25 ms` 自动关闭视频 NACK、收紧乱序等待至 6 ms，通过单帧 FEC、RFI 或关键帧恢复。
  - **真机实测（`abr_controller_test`）**：AMD AMF HEVC/H.264 与 NVIDIA NVENC HEVC/H.264 共 4 组硬编跨越 `16M → 8M → 2M → 12M → 20M` 五档各 40 帧，全部 **0 次意外 IDR**、硬解 100% 正常，2 Mbps 与 20 Mbps 帧体积显著响应。
- [x] **单端口信令服务、防探测黑洞密钥与 6 位设备 ID 寻址**（2026-12-07 完成，`server/`、`core/src/net/wan_protocol.*`）：
  - 独立跨平台服务器 `playfast-server`（支持 `-DPLAYFAST_SERVER_ONLY=ON` 极简编译与 `playfast server ...` 启动），默认单 UDP 端口 `36881`（编译期 `-DPF_DEFAULT_SERVER_PORT` 与运行期 `-p`/`--port` 均可自定义），`dumpbin` 确认仅依赖 `libcrypto-3-x64.dll` 与系统 DLL。
  - `server.key` 首次启动 CSPRNG 生成 192-bit `pfk_...` 并显著打印一次，后续静默加载不打印明文，`--reset-key` 轮换并再次显著打印；所有 `0x0E` 信令包强制携带 `8B 盐 + 16B HMAC` 尾签，未授权扫描探测 0 字节静默丢弃；无状态 Cookie + ECDSA P-256 `devices.tab` 持久化与 6 位 ID 冲突自动重分配。
- [x] **P2P 打洞、4 字节零拷贝裸 UDP 中继与运行期不断流热升级**（2026-12-07 完成，`server/io_win_rio.cpp`、`io_linux_mmsg.cpp`、`relay_worker.*`、`core/src/net/nat_traversal.*`）：
  - 4 字节固定中继头（`0x08`/`0x09` + 24-bit `slot_token24`，零外层 QUIC、零加密、零排队、零重传），`O(1)` 槽位查表 + 源端点核对 + 令牌桶限速；Windows 采用原生 Winsock RIO 统一锁页零拷贝缓冲池 + `RIO_MSG_DEFER`/`RIO_MSG_COMMIT_ONLY` 批量提交 + `SpscRing` 无锁剥离 `0x0E` 信令，Linux 实现 `SO_REUSEPORT` + 免特权 `SO_ATTACH_REUSEPORT_CBPF` + `epoll` + `recvmmsg/sendmmsg`。
  - 客户端与主机采用逻辑对端路由隔离底层物理路径，支持 200 ms P2P 优先窗口、4B 中继秒出画面及前 2.5 s 后台无缝 `Relay -> Direct P2P` 零重鉴权热升级。
  - **全链路与压测实测（`dev` & `dev-release`，MSVC `/W4` 0 警告，`ctest` 15/15 零失败）**：
    - `wan_protocol_test`、`abr_controller_test`、`wan_e2e_test` 全过：验证自定义端口 `46881`、`Windows-RIO` 引擎、未持密钥黑洞静默、离线 ID 46 ms 秒拒、6 位 ID P2P 直连（`rtt ~0.46 ms`）、强制 4B 中继（`nack_disabled=1`）、`Relay -> Direct P2P` 不断流热升级（5/5 加密输入交付）及 `server.key` 静默加载与 `--reset-key` 轮换。
    - `playfast-relay-bench`（Release，1204 B 线长包，含双程 Windows 回环协议栈）：
      - 单端口 1 核 Windows-RIO（200 并发会话 @ 400 Mbps，`41,527 pps`）：**100.00% 交付，p50 = 33.3 us，p95 = 55.1 us，p99 = 116.1 us**；
      - 多端口 4 核 Windows-RIO（500 并发会话 @ 1.00 Gbps，`103,816 pps`）：**100.00% 交付，p50 = 71.7 us，p95 = 271.3 us，p99 = 1.74 ms**；
      - 多端口 4 核 Windows-RIO 极限冲刷（500 并发会话）：**138,180 转发 PPS（1.33 Gbps 转发 / 2.66 Gbps 回环总吞吐）**，0 非法包，0 崩溃。
- [ ] UDP 完全封禁网络下的 TCP 中继兜底（当前按极低延迟策略优先完成纯 UDP 中继，后续按需扩展）。
- [ ] Linux VPS 实机编译压测 `io_linux_mmsg.cpp`（`SO_REUSEPORT` + `CBPF` + `recvmmsg`）与真实跨运营商双机公网 NAT 实测。

### M6　其他平台

- [ ] macOS：ScreenCaptureKit + VideoToolbox + Metal。
- [ ] Linux：PipeWire / KMS + VA-API / NVENC。

## 4. M1 细化

- [x] **依赖**：`ffmpeg[avcodec]` + `libvpl`（overlay port）。
- [x] **探测**：`playfast-probe`。
- [x] **采集**：DXGI Desktop Duplication。
  - [x] 多显示器：按"接在桌面上的输出"编号，`--output <n>` 选。
  - [x] `DXGI_ERROR_ACCESS_LOST` 后重建（2026-11-27 用户手测：锁屏、UAC、改分辨率后都能恢复）。
  - [x] 虚拟显示适配器：实测发现它们在 DXGI 里显示为另外两个"Intel(R) UHD Graphics"适配器，没有输出，按输出枚举时自然就跳过了，不用特殊处理。
- [x] **颜色转换**：D3D11 Video Processor。
- [x] **编码**：`VideoEncoder` 接口 + VPL 实现，H.264 和 HEVC。
- [x] **解码**：libavcodec D3D11VA。
- [x] **上屏**：flip-model swapchain + NV12 着色器。
- [x] **接口**：`core.h` 改成 GPU 纹理句柄。
- [x] **测延迟**：采集、转换、编码、解码、present 五个点。

**收尾（还没做）**

- [x] **编码耗时查清了**（2026-11-27，数据和结论见 §1"编码耗时"）。拷贝占约 0.8 ms，已去掉；LowDelayBRC 占约 2.5 ms、TU 4 比 TU 7 多约 2 ms，这两项都是拿延迟换码率控制 / 压缩效率，现在保持不变。
  - [ ] 等 M2 有了真实网络，再定 LowDelayBRC 和 TU 要不要改。
  - [ ] TU 7 在 VBR 下画面很轻时码率涨到 ~12 Mbps 的原因没查。
- [x] **去掉了编码器输入的那次拷贝**（2026-11-27）。用的是外部分配器；`ImportFrameSurface` 走不通。见 §1"去掉拷贝时试过的三条路"。
- [x] **拍照量了端到端延迟**（2026-11-27）：9 张里 8 张两边数字相同，1 张差 13 ms。分辨率只有一帧，见 §1"用户手测过的"。
- [x] **启动时的延迟尖峰查清了**（2026-11-27，`loopback_smoke` 现在会把超过 30 ms 的帧逐条打出来）。连跑 4 次、每次 8 秒，慢帧全部是开头的 3–5 帧，都在启动后 170 ms 以内，之后一帧也没有：
  - 第一帧（关键帧，约 110 KB）编码要 17–34 ms，平时是 7–10 ms。
  - 第一次解码调用要 24–45 ms，平时是 0.5 ms（推测是 libavcodec 这时才建 D3D11VA 解码器和纹理池，没有进一步确认）。
  - 这两段时间里采集端又出了几帧，在队列里排队，所以紧跟着的几帧也慢，然后在 1–3 ms 内被连续解掉。
  - 没有改：它只在会话开始时发生一次，量级比以后的网络握手小。要改的话，方向是在连接建立阶段先把解码器热起来。
  - 之前 3 秒的短测试里 `encoded -> decoded` 的 p99 偶尔有 30–90 ms，也是这几帧（180 帧里占了 1% 以上）。
- [x] **用大幅变化的画面测过了**。合成画面已经测了（`--pattern stress`，见 §1 表 2）：20 Mbps 目标下实际 17.5 Mbps，最大帧 115 KB，编码 p95 12.7 ms；有一次 10 秒的运行里出现过 1 次帧序号不连续并重发了关键帧。真实视频用户手测过（2026-11-27）：正常，无花屏，没记具体数字。
- [x] 拖动窗口边框时画面保持比例（2026-11-27 用户手测通过）。
- [x] 从主界面点"连接"拉起会话进程（2026-11-27 用户手测通过：输入 127.0.0.1 后会话窗口出现）。
- [ ] 解码端的帧间隔控制：现在是"来一帧画一帧"，不等垂直同步（允许撕裂的 present）。要不要按显示器刷新对齐，等有了网络抖动再定。

## 5. 杂项待办

- [x] `git init`。工程已是 git 仓库；`.gitignore`、`cmake/vcpkg-overlay/` 和 `vcpkg-configuration.json` 已入库。
- [ ] 加 `windeployqt` 步骤，让 `playfast.exe` 能直接双击运行。
- [ ] 发布时的 DLL：`avcodec-61.dll`、`avutil-59.dll`、`libvpl.dll`（调试版叫 `libvpld.dll`）、`SDL3.dll`、`opus.dll`、`ngtcp2.dll`、`ngtcp2_crypto_ossl.dll`、`libssl-3-x64.dll`、`libcrypto-3-x64.dll` 与 Qt 6 DLL 要和可执行文件放在一起。FFmpeg 与 Qt 是 LGPL，发布时要附许可证文本并说明用的是哪个版本、怎么换；Opus 为 BSD-3-Clause。
- [ ] design.md §8 的未决和待核实清单。

## 6. 开发机备忘

### 硬件

- CPU：13th Gen Intel Core i7-13620H。
- 显卡：只有 Intel UHD Graphics（核显，设备 ID 0xa7a8，驱动 32.0.101.7088）。没有 NVIDIA 或 AMD 显卡。
- 另有向日葵（OrayIddDriver）和 Parsec 的虚拟显示适配器。
- 显示器两块，都是 1920x1080。主屏（`DISPLAY1`，笔记本内屏 BOE）60 Hz，缩放 125%；第二块屏（`DISPLAY2`，AOC 2401）在主屏上方（桌面坐标 (9,-1080)），2026-11-27 探测到的刷新率是 75 Hz（之前记的是 60 Hz）。第二块屏有时不在：2026-11-27 凌晨会话程序只检测到一块屏。

### `playfast-probe` 的实测结果（2026-11-26）

**适配器**：DXGI 里有 4 个——带两块输出的 Intel UHD、两个没有输出的"Intel(R) UHD Graphics"（LUID 不同，应该就是那两个虚拟显示适配器，没有进一步确认）、Microsoft Basic Render Driver。

**Desktop Duplication**：两块输出都能抓，1920x1080，BGRA（`DXGI_FORMAT_B8G8R8A8_UNORM`），图像在显存里。

**D3D11VA 解码**：

| 格式 | 能解 | 输出格式 |
|---|---|---|
| H.264 | 是 | NV12 |
| HEVC Main / Main10 | 是 | NV12 / P010 |
| VP9 Profile0 / Profile2 10bit | 是 | NV12 / P010 |
| AV1 Profile0 | 是 | NV12、P010 |
| AV1 Profile1、2 | 否 | |

HEVC 4:4:4 的 D3D11VA 解码没查（它用的是厂商自定义的 profile GUID，探测工具的表里没列）。

**VPL 编码**（1920x1080，各实际编出一帧）：

| 格式 | 结果 |
|---|---|
| H.264 4:2:0 8bit | 能 |
| HEVC 4:2:0 8bit / 10bit | 能 |
| HEVC 4:4:4 8bit / 10bit | 能 |
| VP9 4:2:0、4:4:4 8bit | 能 |
| AV1 8bit / 10bit | **不能**（`Query` 返回 `MFX_ERR_UNSUPPORTED`，运行时声称的编码器列表里也没有 AV1） |

全部是 VDEnc（`LowPower=on`），喂一帧出一帧。

**VPL 运行时**：dispatcher 找到的是驱动自带的 `libmfx64-gen.dll`（`C:\Windows\System32\DriverStore\FileRepository\iigd_dch.inf_amd64_...\`），文件描述 "Intel® VPL library"，版本 26.02.04，API 2.15，D3D11 加速。应用不用自带 GPU runtime，只带 dispatcher（`libvpl.dll`）。

系统里注册的那个 AV1 Encoder MFT 文件描述是 "Intel® **Hybrid** AV1 Encoder MFT"，配套 `mfxplugin64_av1e_gacc.dll`（"AV1 GPU Assisted Encode"）。看名字不是纯硬件编码，所以和"VPL 说不能编 AV1"并不矛盾——这是从文件描述推断的，没有进一步验证。

### 第二台验证机实测记录（2026-12-06，NVIDIA RTX 3080 Laptop GPU）

- **显卡与驱动**：NVIDIA GeForce RTX 3080 Laptop GPU（Ampere，`vendor=0x10de`，`device=0x24dc`，16 GB GDDR6，Driver 560.94，NvEncodeAPI 12.2，CUDA 12.6），主屏 `\\.\DISPLAY1` 2560×1600。
- **`playfast-probe` 探测结论**：
  - DXGI 存在两个相同 LUID 的 NVIDIA 适配器条目（adapter 0 带输出且 `cuD3D11GetDevice` 互操作成功；adapter 1 无输出且 `cuD3D11GetDevice` 返回错误——编码/解码探测按具体 `ID3D11Device` 实测因此天然隔离）。
  - D3D11 VideoProcessor 支持 `BGRA/RGBA/NV12/P010/AYUV` 输入，但输出仅支持 `BGRA/RGBA/NV12/P010`（**不支持 `AYUV` 输出**）；`DXGI_FORMAT_AYUV` 原生支持 `RENDER_TARGET` + `SHADER_SAMPLE`，验证了自研 `bgra_to_ayuv.hlsl` 着色器路线的必要性。
  - NVENC 硬编支持：H.264（最高 4096×4096，含 4:4:4，RFI=1，max_ltr=8）、HEVC（最高 8192×8192，含 10-bit 与 4:4:4，RFI=1，max_ltr=7），`NV12`/`AYUV`/`BGRA` 带 `RENDER_TARGET` 纹理均可零拷贝直读；Ampere 不支持 AV1 硬编。
  - D3D11VA 硬解支持 H.264 / HEVC / AV1（4:2:0）；NVDEC 硬解额外支持 **HEVC 4:4:4 8/10-bit**（不支持 H.264 4:4:4 和 AV1 4:4:4 硬解），且 `CUDA -> D3D11 R8x3 Texture2DArray` 显存互操作实测通过。

### 第三台验证机 / 混合双显卡实测记录（2026-12-06，AMD Radeon Graphics 核显输出 + NVIDIA RTX 3080 Laptop GPU）

- **拓扑与驱动**：笔记本混合双显卡直连模式——Adapter 0 为 **AMD Radeon(TM) Graphics**（Cezanne Vega 8 / VCN 2.x，`vendor=0x1002`，`device=0x1638`，4 GB 专用显存 + 14 GB 共享内存，AMF 运行时 `1.4.26.0`，编译头文件 `1.4.36.0`），直接驱动内屏 `\\.\DISPLAY1`（`2560×1600 @ 165 Hz`）；Adapter 1 为 **NVIDIA GeForce RTX 3080 Laptop GPU**（`vendor=0x10de`，`device=0x24dc`，Driver 560.94，`outputs: none` 无直连输出）；Adapter 2 为 Amyuni 虚拟显示镜像驱动（`outputs: none`）。
- **`playfast-probe` 探测结论**：
  - AMD 核显 D3D11 VideoProcessor 支持 `BGRA/RGBA/NV12/P010` 输入输出（不支持 `AYUV`）；D3D11VA 硬解支持 H.264、HEVC Main/Main10、VP9 Profile0/2（VCN 2.x 不支持 AV1 硬解）。
  - AMD AMF 硬编支持 H.264（最高 4096×4096，`max_ltr=16`，4:2:0）与 HEVC（最高 4096×4096，8/10-bit，`max_ltr=16`，4:2:0），1920×1080 D3D11 `RENDER_TARGET` NV12 零拷贝直读编码 + AMF UVD `SHADER_RESOURCE` NV12 零拷贝解码实测通过；VCN 2.x 不支持 AV1 与 4:4:4 硬编。
- **踩实并解决的 4 项 AMD 真硅片 / 驱动特性**：
  1. **AMF HEVC 1-based LTR 槽位与回读格式差异**：`HevcMarkCurrentWithLTRIndex` 属性默认值为 `0`（传 `0` 不打标，输出 `HevcMarkedLTRIndex = 0xFFFFFFFF`），且 `amfrt64.dll` 1.4.26 的 `HevcReferencedLTRIndexBitfield` 直接填入槽位号 `k`（`1..15`）而非位掩码 `(1 << k)`；改为分配 `W + 1` 个槽位、使用 `1..W` 轮转并在 `verify_ltr_readback` 兼容两种编码后解决。
  2. **VCN 2.x HEVC 固定 `MaxPicOrderCntLsb = 16` 与 AMF HEVC 硬解第 17 帧缺陷**：无论 `HevcGOPSize` 设多大，VCN 2.x HEVC SPS 恒定输出 `log2_max_pic_order_cnt_lsb_minus4 = 0`（`MaxPicOrderCntLsb = 16`），恢复跨度 `>= 8` 会触发 ITU-T H.265 §8.3.1 Eq.(8-1) `PicOrderCntMsb` 反向回绕报 `Duplicate POC`；同时 `AMFVideoDecoderHW_H265_HEVC` 1.4.26 在多槽位 LTR 码流第 17 帧出现 RPS 错乱花屏。通过将 AMD AMF HEVC 窗口上限设为 `W = 7`（`< 8`）并将 AMD HEVC/AV1 硬解路由至 `D3D11vaDecoder` 彻底解决。
  3. **AMD D3D11VA H.264 在 RFI `frame_num` 跳变时冻结**：无论码流来自 AMD AMF 还是 NVIDIA NVENC，只要出现 RFI 跳帧令 `dxva2_h264.c` 置 `NonExistingFrameFlags != 0`，AMD D3D11VA H.264 驱动就会在恢复帧下一帧触发错误隐藏导致失配；通过自研 `AmfDecoder`（`AMFVideoDecoderUVD_H264_AVC` 零拷贝 NV12）接管 AMD H.264 硬解后 100% 逐字节恢复。
  4. **VCN 2.x HEVC 非 16 对齐宽度右缘行为**：在 `1366×768`（`1366 % 16 = 6`）下 VCN 2.x 按 1408×768 编码并精确裁剪回 1366×768，但最右侧余出的 6 列（`x = 1360..1365`）亮度填零；所有 16 对齐分辨率（`1280×720`、`1920×1080`、`2560×1600`）全幅零边缘伪影。
- **实测性能与互操作结果（`dev-release`）**：
  - `playfast-refprobe --encoder amf`（44 帧，连丢 20..22）：**1920×1080 @ 20 Mbps** 下 HEVC（`W=7`）平均编码 **5.61 ms**（恢复帧 42.7 KB，显存 196 MB）、H.264（`W=12`）平均编码 **5.58 ms**（恢复帧 44.7 KB，显存 373 MB）；原生 **2560×1600 @ 20 Mbps** 下 HEVC 平均编码 **7.97 ms**（恢复帧 41.9 KB，显存 363 MB）、H.264 平均编码 **7.98 ms**（恢复帧 41.7 KB，显存 799 MB），4 组全部 `21/21` 逐字节 `RESULT: OK`。
  - `reference_invalidation_test`（720p 与 1080p）：自动跑通 Adapter 0（AMD AMF HEVC `W=7` + H.264 `W=12`）与 Adapter 1（NVIDIA NVENC HEVC `W=12` + H.264 `W=12`）全部 **8/8** 组 E1–E8 + 随机丢帧逐字节校验。
  - `m4_gpu_pipeline_test`：720p@25Mbps 下 AMD H.264 编码 **4.13 ms** / `AmfDecoder` 解码 **0.44 ms**（PSNR 38.72 dB），AMD HEVC 编码 **3.77 ms** / `D3D11vaDecoder` 解码 **0.38 ms**（PSNR 38.70 dB）；`AMD AMF -> NVIDIA D3D11VA` 与 `NVIDIA NVENC -> AMD AmfDecoder / D3D11vaDecoder` 双向 H.264/HEVC 跨厂商硬编硬解及 RFI 全部 **9/9 帧逐字节吻合**。

### vcpkg

- 位置 `C:\vcpkg`，checkout 在 `9c147d5304087fe85104b776b019c45745fa9c11`（2025-11-05），和工程 `vcpkg.json` 的 `builtin-baseline` 一致。
- 这份 vcpkg 的 classic 模式下还装着别的包（boost、openssl、python3 等），说明别的工程也在用它。**不要随手 `git pull` 或改它的 checkout。**
- 进了 MSVC 环境后 `VCPKG_ROOT` 会被设成 VS 自带的那份（`...\BuildTools\VC\vcpkg`）；`dev` preset 里直接写了工具链文件的路径，不受它影响。

这份 checkout 里和本项目有关的端口：

| 端口 | 版本 | 许可 | 备注 |
|---|---|---|---|
| sdl3 | 3.2.24 | zlib | 已用 |
| ffmpeg | 7.1.2 | 端口没标；装出来的 copyright 是 LGPL | 已用，只开 `avcodec` |
| libvpl | 2.17.0 | MIT | 已用；本地 checkout 没有，用的是仓库里从上游拷来的 overlay port |
| amd-amf | 1.4.36 | MIT | M4 已用（仅头文件，运行时动态加载 `amfrt64.dll`） |
| ffnvcodec | 12.2.72.0 | MIT（已核对 `copyright`） | M4 已用（仅头文件，运行时动态加载 `nvEncodeAPI64.dll` / `nvcuda.dll` / `nvcuvid.dll`） |
| ngtcp2 | 1.17.0 | MIT | 已用；feature：`openssl` / `gnutls` / `wolfssl`，没有默认 feature |
| openssl | 3.6.0 | Apache-2.0 | 已用 |
| boringssl | 2025-08-18 | Apache-2.0 | ngtcp2 端口没有对应的 feature |
| wolfssl | 5.8.2 | GPL-3.0-or-later | 不能用 |
| opus | 1.5.2 | BSD-3-Clause | 已用 |

### 其他

- `fxc.exe`：`C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe`。
- Ninja：`C:\Qt\Tools\Ninja\ninja.exe`，不在 PATH 上。

## 7. 更新记录

| 日期 | 内容 |
|---|---|
| 2026-11-25 | 定下 GUI 和架构选型；装好环境；工程骨架跑通并验证；定下"只做硬件编解码"的基调 |
| 2026-11-26 | 定下传输方案（自研 UDP 媒体面 + QUIC 控制面）；做了 M1 的准备调研；写了这两份文档 |
| 2026-11-26（晚） | M1 主链路完成：依赖、探测工具、采集、颜色转换、VPL 编码、D3D11VA 解码、D3D11 上屏、`core.h` 新接口、延迟统计；实测 13–15 ms（到 Present 返回）；发现代码页 936 下全新 configure 会失败，改用 UTF-8 |
| 2026-11-27 | M1 收尾完成（查清启动尖峰；修了拖动窗口时画面变形；用户手测了快捷键、缩放、真实视频、锁屏 / UAC / 改分辨率后的恢复、从主界面连接）。M2 开工：TLS 后端定为 OpenSSL；加入 ngtcp2 依赖；媒体包分包 / 重组；本机回环改成走 UDP |
| 2026-11-27 | 去掉编码器输入的显存拷贝（外部分配器）；查清编码耗时的构成并记下各项设置的实测代价；`loopback_smoke` 和 `playfast-ticker` 加了 `--pattern stress` 和帧大小统计 |
| 2026-11-27 | M2 第 3 步：拆成被控端（`pf_host`、`playfast-host`）和控制端两个角色，加了 report 包、对时、流编号；两个进程实测通过，两台机器还没测。修了"连上后第一个关键帧是黑图"的 bug |
| 2026-11-27 | M2 第 4 步的前一半：坏网络模拟（`PF_NET_SIM`）、限时重传（nack）、帧按顺序交付。模拟 1% 丢包下从 7.6 fps 回到 60 fps |
| 2026-11-27 | M2 第 4 步：FEC（Reed-Solomon，冗余比例跟着量到的丢包率走），协议版本升到 2。模拟 5% 丢包下"编码完 → 收齐"的中位数从 8.7 ms 回到 0.7 ms。参考帧失效没做；数字都来自模拟 |
| 2026-12-02 | M2 第 4 步收官：完成参考帧失效（VPL `mfxExtAVCRefListCtrl` + `mfxExtAVCEncodedFrameInfo` 运行时验真与降级链，协议升至版本 3，按参考距离交付，双向 `delay`/`outage` 模拟）；根治 HEVC Intel D3D11VA 占位表面 DMV 槽位别名静默花屏（`get_buffer2` 隔离专用占位切片，8 组对抗压测逐字节零差异）；用 `HighResolutionTimer` 修复 Windows 11 `select()` 默认 15.6 ms 粒度问题 |
| 2026-12-03 | M2 第 5 步完成：`ngtcp2 1.17.0 + OpenSSL 3.6.0` QUIC 控制面与自研 UDP 媒体面按 RFC 9443 共用单端口；实现持久设备身份（默认 6 位纯数字 ID、预留 6..32 位扩充 + 8 位校验码 + ECDSA P-256 证书）、通道绑定 RFC 9382 SPAKE2 双向认证与限速、真实 GPU 硬件编解码能力探测与 `AV1 > HEVC > H.264` 协商（无交集绝不退回软编软解）、优雅关闭/主机重启自动重连，以及双向 32 字节 TLS 媒体会话密钥导出；适配 `playfast-host`、`playfast-session` 和 Qt 主界面；`ctest` 5/5、`two_process.ps1` A–H 及 `net_sim.ps1` 8 组坏网络回归全部通过 |
| 2026-12-03 | M2 第 6–7 步与 M3 第 1 步完成，并首次通过真实双机局域网加密串流与键鼠控制实测：全媒体面 AES-256-GCM AEAD + 2048 防重放窗口；加密 UDP 键鼠输入通道（32 条冗余捎带 + 防粘键尾部补发）；统一单可执行文件 `playfast` 多角色动态加载（启动即同时可被控 + 可控远端）与 Windows `SendInput` 多屏/DPI 键鼠注入 |
| 2026-12-04 | M3 第 2 步完成：端到端低延迟系统音频（Windows WASAPI Loopback + Opus 1.5.2 `RESTRICTED_LOWDELAY` 48 kHz 立体声 10 ms + AES-256-GCM UDP + 1-frame 冗余捎带零等待单包恢复 + 20 ms 抖动缓冲/PLC 淡入淡出 + SDL3 AudioStream 播放与 `Ctrl+Alt+M` 静音 + 主界面“共享系统音频”开关）；`dev`/`dev-release` 均 `ctest` 8/8 通过、`two_process.ps1` 全过、实时双进程 WASAPI→Opus→SDL3 闭环 121/121 帧零丢包；用户双机简单测试正常 |
| 2026-12-04 | M3 第 3 步完成：光标形状分离传输与本地硬件绘制（DXGI 三格式采集含 `cursor_only` → RGBA32 归一化与 XOR 反色描边 → RLE + 16 项同步 LRU → 20-bit QUIC 控制流 → SDL3 彩色硬件光标视口内零延迟渲染）+ 被控端 5 秒本地物理键鼠防争抢（`SendInput` 注入打标 + Raw Input `HWND_MESSAGE`/`RIDEV_INPUTSINK` 双重反自激过滤 + 4 px 防误触死区 + 立即释放防粘键 + 屏蔽期保持 `input_ack` 杜绝积压重放 + 5 秒续期与双端倒计时提示）；`dev`/`dev-release` 均 `/W4` 0 警告且 `ctest` 9/9 通过、`two_process.ps1` A–H 全过 |
| 2026-12-05 | M3 第 4–6 步全部完成：双向文本剪贴板（256 KiB UTF-8 + SHA-256 防回环）、多显示器热切换（`Ctrl+Alt+N` / `1..9` 不断流切屏）、Windows SYSTEM 服务（`playfast service` Session 0 跨会话派生 + 安全桌面跟随 + 本地 Named Pipe IPC）与纯 Win32 系统托盘常驻（零 `Qt6::Widgets`）；`ctest` 11/11 全绿 |
| 2026-12-06 | M4 全部完成：新增 NVIDIA NVENC 硬编（H.264/HEVC/AV1 + 4:4:4 + `nvEncInvalidateRefFrames` RFI）、AMD AMF 硬编（H.264/HEVC/AV1 + LTR 环形 RFI 验真）、Intel VPL AV1 & HEVC RExt 4:4:4 硬编与 `VplDecoder` 4:4:4 硬解、NVIDIA `NvdecDecoder` HEVC 4:4:4 硬解（CUDA–D3D11 `R8x3` 纹理数组互操作）、`bgra_to_ayuv.hlsl` 与 `ps_yuv444`/`ps_ayuv` 全显存 4:4:4 着色器、控制协议 v2 软/硬 4:4:4 能力联合协商及 CLI/Service/UI/`refprobe` 集成；在 RTX 3080 上通过 `dev` 与 `dev-release` 全量 `/W4` 0 警告编译、`dumpbin` 角色与驱动 DLL 隔离审计及 12/12 `ctest` 测试（1px 彩色文字 HEVC 4:4:4 较 4:2:0 提升 +34.12 dB，RFI 100% 逐字节一致） |
| 2026-12-06 | 完成 AMD 核显输出 + NVIDIA 独显混合双显卡平台补全与真硅片验证：修复 `AmfEncoder` HEVC 1-based LTR 槽位、AMF 1.4.26 回读格式、`MaxPicOrderCntLsb = 16` 窗口上限（`W=7`）及恢复锚点槽位保护；新增原生 `AmfDecoder`（`AMFVideoDecoderUVD` 零拷贝 D3D11 NV12）根治 AMD D3D11VA H.264 RFI 冻结并分流 HEVC/AV1 至 `D3D11vaDecoder`；新增 `pf_can_decode_d3d11`、控制端混合双显卡按需切换独显渲染（CASO `FLIP_DISCARD`）、被控端跨卡切屏能力重协商与非回环远端 `preferred_chroma` 传递修复；扩充 `playfast-probe`、`playfast-refprobe`、`reference_invalidation_test` 与 `m4_gpu_pipeline_test` 跨厂商互操作测试，`dev`/`dev-release` 零警告全绿通过 |
| 2026-12-07 | M5 核心全部完成：实现独立跨平台单端口信令 + 4 字节零拷贝裸 UDP 中继服务器 `playfast-server`（默认端口 `36881` 支持编译/运行期自定义、首启显著打印/后续静默/`--reset-key` 轮换的防探测黑洞密钥 `server.key`、Windows 原生零拷贝 RIO + Linux `SO_REUSEPORT`/`CBPF`/`recvmmsg`）、单端口 P2P 打洞 + 4B 中继 + 不断流 `Relay -> Direct P2P` 热升级、中继/高 RTT 自动关视频 NACK、三厂商编码器零 IDR 动态调码率 ABR 及 CLI/Service/Qt UI 集成；`dev`/`dev-release` 107/107 目标 MSVC `/W4` 0 警告、`ctest` 15/15 零失败，`playfast-relay-bench` 单核 200 会话 400 Mbps 实测 100% 交付 p50=33.3 us / p99=116.1 us，4 核 500 会话 1.00 Gbps 实测 100% 交付 p50=71.7 us |
| 2026-12-08 | 打通 Linux aarch64 服务器交叉编译（WSL Alpine + clang/lld + apk 装的 aarch64 sysroot，全静态 musl，qemu 冒烟通过）；Windows 便携包去掉无用的 `dxcompiler.dll` / `dxil.dll`（`windeployqt --no-system-dxc-compiler`）；客户端和服务器的打包步骤写进"2. 怎么接着干 / 打包发布" |
| 2026-12-09 | [代码审核与功能测试报告](audit-report-2026-12-09.md)：记录高 RTT 起播丢帧、Windows 启动器及 UI、WAN 连接与密钥传递、单屏自激等问题 |
| 2026-12-17 | 审计修复：补齐起播 FEC、按 RTT 重试关键帧，信令端点反射替代公共 STUN，识别本机会话并控制采集节拍；修正 Windows 启动器的退出与参数转发，完善 UI 单实例、错误提示、WAN 凭据保护、连接失败检测和测试脚本。报告中的 Fusion 复选框已在新版界面移除。dev-release 弱网复测（4 组各 4 秒，单程延迟 20 ms、丢包 0.3% 或 1%，含 10 ms 抖动）均从第 0 帧交付，首帧 192–199 ms，零丢帧 |
| 2026-12-25 | [代码审核与功能测试报告](audit-report-2026-12-25.md)：`dev`/`dev-release` `ctest` 18/18、QML 48/48、two_process A–H、launcher、net_sim 8 组、WAN 审计、UI 单实例全部通过；定位 `VplDecoder` 未容忍 `MFX_WRN_VIDEO_PARAM_CHANGED (3)` 导致 HEVC 4:4:4 真实采集回环失败，并列出相对鼠标/UIPI/relay-bench 等中低优先级风险；修复 `build/dev` 936 代码页导致的 ninja 依赖记录失效 |
