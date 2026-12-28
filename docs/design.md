# playfast 技术方案

最后更新：2026-12-06（M1–M4 全部完成：跨厂商硬件编码 NVENC / AMF / Intel VPL、硬件 4:4:4 零色度抽样全显存管线与能力协商、统一单可执行文件、系统音频、光标/剪贴板/多屏、Windows SYSTEM 服务与系统托盘） ｜ 进度和待办见 [roadmap.md](roadmap.md)

这里记录已经定下来的技术方案和理由，以后接着做时不用重新讨论一遍。

每条结论后面的标记表示它有多可靠：

| 标记 | 含义 |
|---|---|
| **[已查]** | 查过一手资料（RFC、官方文档、源码），或者在开发机上实测过 |
| **[经验]** | 凭经验写的，没有逐条核对；实现之前要先核实 |
| **[未决]** | 还没定 |

## 1. 目标和基调

- **产品**：远程桌面软件，主要用 C++。
- **平台**：桌面端 Windows、macOS、Linux；移动端以后用其他语言单独开发，复用 `core`。
- **商业**：要考虑商业化，开源还是闭源还没定。所以每个依赖都必须在"闭源商用"和"开源"两种情况下都能用。
- **基调**（2026-11-25 定）：追求极致的性能、延迟和画质，所以**视频只做硬件编码和硬件解码，不做软件编解码**。从采集到编码、从解码到上屏，画面全程留在显存里。

这个基调带来三个后果：

1. 连接时两端要协商 codec 能力；交集为空就明确报错，不悄悄降级。
2. 没有硬件编码器的被控端不支持，比如没有显卡的服务器、多数虚拟机、很老的显卡。
3. 4:4:4 色度只能做成可选档，因为不是每家硬件都能编能解（已在 M4 实现软偏好自动回退与严格模式，见 §4、§5、§6.2）：
   - **Intel** 从 Tiger Lake 起 HEVC RExt 4:4:4 能硬编也能硬解（`MFX_FOURCC_AYUV`）**[已查]**（intel/media-driver 支持表与 oneVPL 2.17 头文件核对）。
   - **NVIDIA** NVENC 支持 H.264 High 4:4:4 Predictive 与 HEVC Main 4:4:4 硬编（`NV_ENC_BUFFER_FORMAT_AYUV` D3D11 零拷贝输入），NVDEC 仅支持 **HEVC 4:4:4** 硬解（不支持 H.264 4:4:4 和 AV1 4:4:4 硬解）**[已查]**（RTX 3080 Laptop GPU / Driver 560.94 实测）。
   - **AMD** AMF 1.4.36 公开头文件中 H.264 / HEVC / AV1 均不提供硬件 4:4:4 编码能力 **[已查]**（AMF SDK 1.4.36 头文件核对），遇到 4:4:4 软偏好请求时自动协商回退硬件 4:2:0（AV1 > HEVC > H.264）。

音频采用 Opus 1.5.2（BSD-3-Clause，`OPUS_APPLICATION_RESTRICTED_LOWDELAY`，48 kHz 立体声 10 ms 帧），已在 M3 第 2 步完成端到端实现 **[已查]**（见 §6.3）；视频“只做硬编硬解”的基调仅针对视频。

## 2. 总体架构

产品在 Windows、macOS、Linux 三端均采用**单可执行文件多角色动态加载架构（Multi-Call Binary + Role Modules）**：面向用户只有一个程序（Windows `playfast.exe`、Linux `playfast`、macOS `Playfast.app`），启动后同时具备**被控**与**控制远端**能力，同时在进程边界和运行时依赖上保持彻底隔离。

| 组成 | 产物形态 | 技术 | 说明 |
|---|---|---|---|
| `playfast` 统一启动器（`launcher/`） | 唯一可执行文件（~30 KB） | 纯 C++20 + OS 动态加载器 | 不静态链接 Qt、SDL、FFmpeg；Windows 上使用 `SUBSYSTEM:WINDOWS`（无黑框闪烁）、启用 Per-Monitor V2 DPI 感知，仅在 CLI 角色未重定向标准流时附加父控制台。按首参数子命令用 `LoadLibraryW` / `dlopen` 加载对应角色模块 |
| `playfast_ui`（`app/`） | 共享模块（`.dll` / `.so` / `.dylib`） | Qt 6（`Network` / `Quick` / `QuickControls2`，**零 `Qt6::Widgets`**）+ 纯 Win32 托盘 + `playfast_service_ipc` + `core` | 默认入口（无角色子命令，双击打开）。Windows 下关闭主窗口自动缩进系统托盘（`TrayController` 基于原生 `Shell_NotifyIconW` + GDI DIB 动态状态图标 + `TaskbarCreated` 自动重建）；启动后后台探测 `PlayfastService` SYSTEM 服务，在线时通过本地 Named Pipe 无缝接管配置/身份/状态/断连并避免重复占用 36880 端口，未运行时自动托管本地用户态 `playfast host`；支持经 UAC `runas` 一键安装/启动/停止/卸载 SYSTEM 服务、切换远程连接/键鼠/音频/剪贴板开关并发起多个远端控制会话 |
| `playfast_host`（`host/`） | 共享模块（`.dll` / `.so` / `.dylib`） | 纯 `core`（零 Qt、零 SDL） | 子命令 `playfast host [...]`。负责本机屏幕采集、硬件编码、WASAPI Loopback 系统音频采集与 Opus 编码、QUIC+SPAKE2 认证、加密媒体传输、操作系统级键鼠注入（默认启用，`--no-inject` 切仅观看、`--no-audio` 关音频、`--no-clipboard` 关剪贴板、`--audio-bitrate` 设码率）、双向剪贴板监控与多显示器热切换。支持 `--parent-stdin`（跨平台通过 stdin 管道 EOF / `"quit"` 优雅退出，防父进程崩溃留孤儿）和 `--ipc-status`（stdout 结构化状态上报） |
| `playfast_session`（`session/`） | 共享模块（`.dll` / `.so` / `.dylib`） | SDL3 + `core` + 原生图形 API（零 Qt） | 子命令 `playfast session [...]`。每个远程连接一个独立进程，SDL3 管窗口、键鼠输入、本地彩色硬件光标、剪贴板同步与音频拉取播放（`SDL_AudioStream`，`Ctrl+Alt+M` 静音、`Ctrl+Alt+N` / `Ctrl+Alt+1..9` 切换远端显示器），画面用平台原生 API（D3D11 / Metal / Vulkan）零拷贝上屏；单会话崩溃不影响主界面和本机被控端 |
| `playfast_service`（`service/`） | 共享模块（`.dll`）+ `playfast_service_ipc` 静态库 | 纯 Win32 SCM / WTS / Named Pipe + `core`（零 Qt、零 SDL） | 子命令 `playfast service [install [--start] \| uninstall \| start \| stop \| status \| --run \| --worker]`。Windows Session 0 守护服务以 `NT AUTHORITY\SYSTEM` 运行，监听 `WTSGetActiveConsoleSessionId()` 与会话切换事件，通过复制 SYSTEM Token + `TokenSessionId` + `CreateProcessAsUserW(..., L"winsta0\\default")` 在当前交互会话派生 SYSTEM 权限 Worker 托管 `pf_host`（开启 `follow_input_desktop` 跟随 Winlogon/UAC 安全桌面并突破 UIPI），对外暴露限本地访问的 Named Pipe `\\.\pipe\playfast_service_v1`（`PIPE_REJECT_REMOTE_CLIENTS`，DACL 仅放行 SYSTEM / Administrators / 交互用户）供主界面管理；配置、身份与 2 MiB 轮转日志存于 `%ProgramData%\playfast` |
| `core`（`core/`） | 纯 C++ 静态库 | DXGI / NVENC / AMF / VPL / D3D11VA / NVDEC / WASAPI / Opus / `SendInput` / Raw Input / Clipboard / Input Desktop / ngtcp2 / OpenSSL | 音视频采集、跨厂商硬编硬解（含全显存 4:4:4）、传输、抖动缓冲、输入通道、光标同步、双向剪贴板、多屏切换、安全桌面跟随与系统注入都在这里。不依赖 Qt 和 SDL；NVIDIA 与 AMD 驱动运行时均在运行期从 `System32` 动态加载，无编译期硬链接依赖；对外只暴露纯 C ABI（`core/include/playfast/core.h`），移动端可直接绑定 |

- **跨平台模块布局**：Windows / Linux 开发及便携包中 `playfast` 与 `playfast_{ui,host,session}` 动态模块位于同一 `bin/` 目录；Linux 安装包支持回退搜索 `../lib/playfast/`；macOS `.app` 包优先搜索 `Contents/Frameworks/` 再回退同目录。
- **跨平台多进程边界的优势**：
  - 角色资源零浪费：独立被控端（或未来系统服务）绝不加载 Qt / SDL；控制会话绝不加载 Qt。
  - 故障隔离与三端统一：主界面通过 `QCoreApplication::applicationFilePath()` 派生自身子命令，Windows/macOS/Linux 逻辑完全一致；未来在 Windows Session 0 服务、macOS TCC 权限与 Dock 图标管理上天然兼容。

**许可证规则**

- Qt 按 LGPLv3 使用，只能动态链接（当前使用 `Qt6::Network`、`Qt6::Quick`、`Qt6::QuickControls2`，均为 LGPL）。
- 避开 GPL-only 的 Qt 模块：Qt Charts、Qt Virtual Keyboard、Qt Quick 3D、Qt HTTP Server 等。
- Qt Shader Tools 只当构建期工具（`qsb`）用，不链接它的库。
- 新增任何依赖前先查协议。GPL 的不用；LGPL 的只能动态链接。
- H.264 和 HEVC 有专利许可问题，商用前要找专业人士确认 **[未决]**。AV1 免版税。

## 3. 采集

| 平台 | 首选 | 备注 |
|---|---|---|
| Windows | DXGI Desktop Duplication | 直接给 D3D11 纹理，带脏矩形。登录界面和 UAC 要 SYSTEM 服务才抓得到 |
| macOS | ScreenCaptureKit | 给 `IOSurface`，可以直接喂 VideoToolbox。需要屏幕录制权限 |
| Linux（Wayland） | xdg-desktop-portal + PipeWire（DMA-BUF） | 有授权弹窗 |
| Linux（X11、无人值守） | KMS 抓取 | 需要 `CAP_SYS_ADMIN`。NVIDIA 另有 NvFBC，只支持 X11 |

- 上表对各平台 API 的描述都是 **[经验]**。
- macOS 给 VNC 类应用准备了一个持续抓屏的 entitlement：`com.apple.developer.persistent-content-capture`。macOS 14.4 起提供，boolean 类型，必须向 Apple 提交申请表 **[已查]**（Apple 开发者文档）。
- Linux 是三端里最碎的，放在最后做。

## 4. 编码

| 厂商 | 硬件模块 | 对接的 SDK | 平台 |
|---|---|---|---|
| NVIDIA | NVENC | Video Codec SDK（头文件用 nv-codec-headers） | Windows、Linux |
| AMD | VCN | AMF | Windows、Linux |
| Intel | Quick Sync | VPL（旧平台是 Media SDK） | Windows、Linux |
| Apple | — | VideoToolbox | macOS |

VCN 是 AMD 的硬件模块名，写代码时对接的 SDK 叫 AMF。

**做法**

- 三家都直接对接原生 SDK，藏在一个统一的编码器接口后面。不经过 FFmpeg 或 Media Foundation，因为要用到参考帧失效、intra refresh、D3D11 纹理直接输入，多一层就不好控制。
- 低延迟设置：不用 B 帧，不做 lookahead，每帧立即输出。
- 丢包恢复优先用参考帧失效，不发整张 IDR（见 §6.3）。

**现状**（2026-12-06，M4 完成）：统一接口为 `core/src/encoder.h` 的 `VideoEncoder`，由 `core/src/win/hw_encoder.*` 按采集输出所属 `ID3D11Device` 的适配器 `VendorId` 分发三家原生硬件编码实现（无匹配硬件立即报 `PF_ERR_UNSUPPORTED`，绝不软编）：

1. **色彩空间转换（`core/src/win/video_converter.*` + `core/src/shaders/bgra_to_ayuv.hlsl`）**：
   - **4:2:0（`DXGI_FORMAT_NV12`）**：由 D3D11 Video Processor 将采集的 BGRA 转为 BT.709 limited range NV12，直接写入编码器提供的显存输入纹理。
   - **4:4:4（`DXGI_FORMAT_AYUV`）**：实测 NVIDIA D3D11 Video Processor 虽支持 `AYUV` 输入但**不支持 `AYUV` 输出**，而 `DXGI_FORMAT_AYUV` 原生支持 `D3D11_FORMAT_SUPPORT_RENDER_TARGET | SHADER_SAMPLE` **[已查]**（RTX 3080 `playfast-probe` 实测）。因此采用构建期 `fxc` 预编译的全屏三角形 HLSL 像素着色器（`bgra_to_ayuv.hlsl`），以 `DXGI_FORMAT_R8G8B8A8_UNORM` 创建 RTV 直接把 BGRA 精确转换为 BT.709 studio range `AYUV`（内存字节序 `VUYA`），直写编码器显存输入纹理，零拷贝、跨三家显卡通用（实测 GPU 着色器往返 PSNR 52.20 dB）。
2. **NVIDIA NVENC（`core/src/win/nvenc_encoder.*`）**[已查]（RTX 3080 / NvEncodeAPI 12.2 实测）：
   - 仅依赖 MIT 许可的 `ffnvcodec` 头文件，运行时以 `LOAD_LIBRARY_SEARCH_SYSTEM32` 动态加载 `nvEncodeAPI64.dll`；通过向后兼容结构版本宏（`12.1` 基线）同时兼容 530+ 旧驱动与 560+ 新驱动。
   - 支持 H.264、HEVC、AV1（Ada RTX 40+；Ampere RTX 30 探测自动排除 AV1），4:2:0 用 `NV_ENC_BUFFER_FORMAT_NV12`、4:4:4（H.264 High 4:4:4 Predictive / HEVC Main 4:4:4）用 `NV_ENC_BUFFER_FORMAT_AYUV`；通过 `nvEncRegisterResource(NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX)` 直接映射带 `RENDER_TARGET` 的 D3D11 纹理池（4 槽环形），零显存拷贝。
   - 超低延迟配置：`NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY`、`P4` 预设、`enablePTD = 1`、`frameIntervalP = 1`（无 B 帧）、`rcMode = VBR`、零 lookahead、无限 GOP（`NVENC_INFINITE_GOPLENGTH`，仅按需发 IDR）。
   - **参考帧失效（RFI）**：当 `NV_ENC_CAPS_SUPPORT_REF_PIC_INVALIDATION` 可用时，设 `maxNumRefFrames = clamp(W + 1, 2, 16)` 且每帧单调分配 `inputTimeStamp = seq_no`；收到 `FrameRequest::recover` 时对 `(last_good, current)` 区间逐帧调用 `nvEncInvalidateRefFrames(encoder, ts)` 并在本帧置 `NV_ENC_PIC_FLAG_OUTPUT_SPSPPS`（若硬件拒收则当场自动回退 `FORCEIDR`）。RTX 3080 实测 H.264 4:2:0、HEVC 4:2:0 与 HEVC 4:4:4 在 E1–E8 边界及随机丢帧下均 **100% 逐字节与无丢包解码器一致**（1080p HEVC 4:4:4 恢复帧 38.9 KB，仅为 IDR 109.0 KB 的 36%）。
3. **Intel Quick Sync VPL（`core/src/win/vpl_encoder.*`）**[已查]（Intel UHD 实测 H.264/HEVC 4:2:0；AV1 与 HEVC RExt 4:4:4 经 oneVPL 2.17 头文件核对编译）：
   - 支持 H.264 High、HEVC Main、AV1 Main（4:2:0，最大参考窗口 7）以及 **HEVC RExt 4:4:4**（`MFX_PROFILE_HEVC_REXT` + `MFX_FOURCC_AYUV` + `MFX_CHROMAFORMAT_YUV444`）。
   - 通过 `MFXVideoCORE_SetFrameAllocator` 外部分配器直接把带 `RENDER_TARGET` 的 `NV12` / `AYUV` D3D11 纹理交给硬件 VDEnc 编码，零显存拷贝；码率控制用 VBR + `LowDelayBRC`，关掉 HRD。
   - **参考帧失效**：H.264 / HEVC（含 4:4:4）默认保留 `reference_window = 12` 帧，`NumRefActiveP[0] = 1`；恢复时通过 `mfxExtAVCRefListCtrl` 填写 `RejectedRefList` 与 `PreferredRefList`，并挂接 `mfxExtAVCEncodedFrameInfo` 在运行时回读 `UsedRefListL0` 验真，不服从时立即置 `can_recover() = false` 切回关键帧策略。
4. **AMD AMF（`core/src/win/amf_encoder.*`）**[已查]（AMD Radeon Graphics Vega 8 / VCN 2.x + AMF 1.4.26 运行时真机实测）：
   - 仅依赖 MIT 许可的 `amd-amf` 1.4.36 头文件，运行时以 `LOAD_LIBRARY_SEARCH_SYSTEM32` 动态加载 `amfrt64.dll`（析构严格保证先 `Terminate`/释放全部 AMF COM 智能指针再 `FreeLibrary`）；初始化前先校验 `ID3D11Device` 的适配器 `VendorId == 0x1002`，在混合双显卡机器上遇到非 AMD 设备立即置 `unsupported = true` 返回 `PF_ERR_UNSUPPORTED`。
   - 覆盖 H.264（`AMFVideoEncoderVCE_AVC`）、HEVC（`AMFVideoEncoder_HEVC`）与 AV1（`AMFVideoEncoder_AV1`，RDNA3+）硬件 4:2:0 编码；绑定采集同一个 `ID3D11Device`（`context->InitDX11`），维护 4 槽环形 `DXGI_FORMAT_NV12`（`D3D11_BIND_RENDER_TARGET`）输入纹理池经 `CreateSurfaceFromDX11Native` 零拷贝直读，驱动不接受时自动回退 `AllocSurface(AMF_MEMORY_DX11)` + 显存内 `CopyResource`。
   - 超低延迟配置：`ULTRA_LOW_LATENCY` usage、无 B 帧、关闭 PreAnalysis/lookahead、在 `Init` 前后同步写入低延迟 VBR 码率与帧率属性。
   - **LTR 环形槽位参考帧失效 + 真硅片适配与输出回读验真**：支持请求窗口阶梯降级初始化并在 `Init` 后回读硬件实际生效的 `MAX_LTR_FRAMES`；恢复帧打标时主动避开 `target->ltr_slot` 以免覆盖当前恢复锚点。经真机实测解决了两项 VCN 2.x / AMF 1.4.26 固件行为差异：
     - **HEVC 1-based LTR 槽位与 `MaxPicOrderCntLsb = 16` 窗口约束**：`HevcMarkCurrentWithLTRIndex` 默认值为 `0`（传入 `0` 会被运行时忽略，输出 `HevcMarkedLTRIndex = 0xFFFFFFFF`），且 `amfrt64.dll` 1.4.26 的 `HevcReferencedLTRIndexBitfield` 直接回填槽位序号 `k`（而非 `1 << k`）；同时 VCN 2.x HEVC 固定输出 `log2_max_pic_order_cnt_lsb_minus4 = 0`（`MaxPicOrderCntLsb = 16`），按 ITU-T H.265 §8.3.1 Eq.(8-1) 跨度 `>= 8` 的恢复跳转会引起合规解码器 `PicOrderCntMsb` 反向回绕报 `Duplicate POC`。因此 HEVC 分配 `HevcMaxOfLTRFrames = W + 1`、轮转使用 1-based 槽位 `1..W` 并将最大窗口限制在 `W = 7`（`< 8`，覆盖 60 fps 下 117 ms 突发断流），输出验真同时兼容 `(1 << slot)` 与 `slot`；H.264 采用 `0..W-1` 全槽位轮转（`W = 12`）。一旦检测到驱动未按请求打标或引用，立即置 `can_recover_ = false` 自动回退 IDR。
     - **实测性能**：AMD Radeon Graphics（Vega 8）零拷贝 VBR 20 Mbps 下，1920×1080 HEVC / H.264 平均编码 **5.61 / 5.58 ms/帧**，原生 2560×1600 HEVC / H.264 平均编码 **7.97 / 7.98 ms/帧**，`reference_invalidation_test` 全边界与随机丢帧均 100% 逐字节吻合。

**许可**

- AMF 头文件 MIT、libvpl MIT、`ffnvcodec`（nv-codec-headers）MIT **[已查]**（vcpkg 端口 `copyright` 文件逐一核对）。

## 5. 解码和上屏

| 平台 | 4:2:0 硬解 | 4:4:4 硬解 | 上屏 |
|---|---|---|---|
| Windows | D3D11VA（`libavcodec`，Intel / NVIDIA + AMD HEVC/AV1）+ AMD AMF UVD/VCN（AMD H.264 零拷贝 NV12） | NVIDIA NVDEC（CUDA–D3D11 互操作）+ Intel oneVPL（D3D11 AYUV） | D3D11（`ps_main` / `ps_yuv444` / `ps_ayuv`，支持混合双显卡选卡） |
| Linux | VA-API | VA-API / NVDEC **[未决]** | Vulkan 或 OpenGL **[未决]** |
| macOS | VideoToolbox | VideoToolbox | Metal |

- 统一解码器接口为 `core/src/decoder.h` 的 `VideoDecoder`，由 `core/src/win/hw_decoder.*` 分发（并经 `core.h` `pf_can_decode_d3d11` 对上层暴露指定 `ID3D11Device` 的真实硬解能力）：
  - **通用 4:2:0 路径（`D3D11vaDecoder`）**：用 FFmpeg `libavcodec`（LGPL 动态链接）走 D3D11VA，覆盖 Intel / NVIDIA 全部 H.264 / HEVC / AV1 硬解以及 AMD 的 HEVC / AV1 硬解；**在 `get_format` 回调里只接受 `AV_PIX_FMT_D3D11`**，绝不退回软解；输出 `PF_FRAME_FORMAT_D3D11_NV12`（AMD Radeon Graphics 720p HEVC 实测平均 **0.38 ms/帧**）。
  - **AMD 原生 H.264 4:2:0 路径（`AmfDecoder`，`core/src/win/amf_decoder.*`）**[已查]（AMD Radeon Graphics Vega 8 + AMF 1.4.26 实测）：
    - 真机实测发现两处驱动边界：① AMD 的 D3D11VA H.264 驱动在遇到参考帧失效引起的 `frame_num` 跳变（`libavcodec/dxva2_h264.c` 填入 `NonExistingFrameFlags != 0`，无论码流产自 AMD AMF 还是 NVIDIA NVENC）时，会在恢复帧的下一帧触发错误隐藏导致画面冻结；② 反过来 `amfrt64.dll` 1.4.26 的 `AMFVideoDecoderHW_H265_HEVC` 在解多槽位 LTR 码流时会在第 17 帧（`POC = 17` 跨过 `MaxPicOrderCntLsb = 16`）发生参考集错乱花屏，而 AMD D3D11VA HEVC 完全正常。
    - 因此 `hw_decoder` 在 AMD（`0x1002`）上按 codec 精准分流：**H.264 4:2:0 走原生 `AmfDecoder`（`AMFVideoDecoderUVD_H264_AVC`）**，**HEVC / AV1 4:2:0 优先走 `D3D11vaDecoder`（以 `AmfDecoder` 为硬件兜底）**。`AmfDecoder` 严格校验 `AMF_ACCEL_HARDWARE`（绝不接受软解/混合解码），开启 `AMF_VIDEO_DECODER_MODE_LOW_LATENCY`、`DPBSize = 16`、`SurfacePoolSize = 24`，内置 ITU-T H.264 SPS / H.265 SPS / AV1 `OBU_SEQUENCE_HEADER` 解析器预先拦截 10-bit 或非 4:2:0 码流并支持动态改分辨率无缝重建，直接输出带 `D3D11_BIND_SHADER_RESOURCE` 的零拷贝 `DXGI_FORMAT_NV12` 显存纹理（AMD Radeon Graphics 720p H.264 实测平均 **0.44 ms/帧**，跨 AMD/NVIDIA 双向 RFI 恢复 100% 逐字节吻合）。
  - **NVIDIA 4:4:4 路径（`NvdecDecoder`，`core/src/win/nvdec_decoder.*`）**[已查]（RTX 3080 实测）：FFmpeg D3D11VA 不暴露 NVIDIA HEVC 4:4:4 硬解 profile，因此通过 `ffnvcodec` 动态加载 `nvcuda.dll` + `nvcuvid.dll`，用 `cuD3D11GetDevice` 绑定渲染器的同一个适配器创建 NVDEC 硬解器（`cudaVideoCodec_HEVC` + `cudaVideoChromaFormat_444` + `ulMaxDisplayDelay = 0` + `ulErrorThreshold = 100` 兼容 RFI 缺失参考帧，DPB 表面池严格按当前 `coded_width × coded_height` 分配避免按 8K 上限浪费显存），解完在显存内经 `cuGraphicsD3D11RegisterResource` + `cuMemcpy2DAsync` 直接写入 3 切片 `DXGI_FORMAT_R8_UNORM` `Texture2DArray`（slice 0=Y, 1=U, 2=V），输出 `PF_FRAME_FORMAT_D3D11_YUV444`（RTX 3080 720p 实测硬解+互操作平均 **1.37 ms/帧**）。
  - **Intel 4:4:4 路径（`VplDecoder`，`core/src/win/vpl_decoder.*`）**[已查（oneVPL 2.17 头文件核对编译，待 Intel Tiger Lake+ 真机实测）]：绑定渲染器 `ID3D11Device`（`MFX_HANDLE_D3D11_DEVICE`），以 `MFX_IOPATTERN_OUT_VIDEO_MEMORY` + `DecodedOrder = 1` 零重排延迟硬解 HEVC RExt 4:4:4，通过 `surface->FrameInterface->GetNativeHandle` 直接取出 `DXGI_FORMAT_AYUV` D3D11 纹理，输出 `PF_FRAME_FORMAT_D3D11_AYUV`。
- **D3D11 多格式着色器零拷贝上屏与混合双显卡自适应（`session/d3d11_renderer.*` + `session/shaders/nv12.hlsl`）**：
  - 解出来的显存纹理与 `D3D11Renderer` 共用同一个 `ID3D11Device`，按 `pf_frame.format` 选择预编译像素着色器（`ps_main` 采样 NV12 `R8 + R8G8`、`ps_yuv444` 采样 3 切片 `R8` 数组、`ps_ayuv` 采样 `R8G8B8A8` 视图下的 `VUYA`）直接转成 BT.709 RGB 画进 flip-model swapchain，全程不经过系统内存。
  - **AMD 核显输出 + 独显混合双显卡协同** **[已查]**（AMD Radeon Graphics 核显带屏 + RTX 3080 无直连输出笔记本实测）：控制端默认绑定驱动显示器的 Adapter 0（AMD 核显）以获得零跨卡拷贝上屏；仅当用户显式请求主显核显不支持的硬解能力（如 `--444` / `--444-strict` 或 `--codec av1`）时，`D3D11Renderer::init` 自动枚举并切换到同时通过 `pf_can_decode_d3d11` 与 `CreateSwapChainForHwnd(DXGI_SWAP_EFFECT_FLIP_DISCARD)`（Windows CASO 跨适配器直通合成）的独立硬件 GPU。被控端在多显示器跨独显屏/AMD 核显屏热切换（`StreamHost::switch_capture_output`）时，依据已缓存的控制端硬件能力掩码与色度偏好实时重协商（例如从独显屏 `HEVC 4:4:4` 无缝切到 AMD 核显屏 `HEVC 4:2:0` 并立刻发出关键帧）。
- **HEVC 参考帧失效的 D3D11VA 占位表面隔离** **[已查]**（Intel、NVIDIA 与 AMD D3D11VA 三平台逐字节验证，`core/src/win/d3d11va_decoder.*`）：
  - 参考帧失效后的 HEVC 码流仍会在 RPS（`ST_FOLL`）里列出未收到的丢帧（`used_by_curr_pic = 0`）。FFmpeg 的 `hevc/refs.c:generate_missing_ref()` 会从硬件帧池拿一张旧表面占位，`dxva2_hevc.c` 又会把所有 `SHORT_REF`（含占位帧）写进 `DXVA_PicParams_HEVC::RefPicList[15]`。
  - 在 Intel D3D11VA 驱动上，复用到早先真实解码过的旧表面时，它残留的 DMV（TMVP collocated MV）槽位索引会与当前真实参考帧别名冲突，引起恢复帧静默花屏（FFmpeg 与 D3D11 均零报错）。
  - 解法只依赖公开 FFmpeg API：当 codec 为 HEVC 且 `reference_window > 1` 时，建池时额外预留 `min(W, 15)` 张从未作为解码目标写入过的专用占位切片并一直攥住；通过 `get_buffer2` 回调把单次 `avcodec_send_packet()` 里的第 2+ 次 `AV_GET_BUFFER_FLAG_REF` 分配（在 `libavcodec/hevc` 中唯一来源即 `generate_missing_ref`）路由到这些干净切片（`ref_count == 1` 未被当前 DPB 占用者），同时保证真实解码帧的池深不被占位帧挤占。H.264 不受此影响。

## 6. 传输

**结论**（2026-11-26 定）：视频、音频、键鼠输入走自研的 UDP 协议；握手和可靠数据走 QUIC；两者共用一个 UDP 端口。

### 6.1 为什么媒体不交给 QUIC

- **QUIC stream 可靠且有序**。同一条流里丢一个包，后面的数据都要等重传。对实时画面来说，迟到的帧不如不要。
- **QUIC DATAGRAM 不重传，但仍归 QUIC 的拥塞控制器管** **[已查]**（RFC 9221）：
  - §5.2："Although DATAGRAM frames are not retransmitted upon loss detection, they are ack-eliciting"
  - §5.4："DATAGRAM frames employ the QUIC connection's congestion controller"；发不出去时发送方 "MUST either delay sending the frame until the controller allows it or drop the frame without sending it"
- **拥塞控制器换不掉** **[已查]**（ngtcp2 头文件）：`ngtcp2_cc_algo` 只有 `NGTCP2_CC_ALGO_RENO`、`NGTCP2_CC_ALGO_CUBIC`、`NGTCP2_CC_ALGO_BBR`，公开头文件里没有看到自定义拥塞控制器的入口。
- **低延迟码率控制需要每个包的到达时间，QUIC 不给** **[已查]**（RoQ 草案 draft-ietf-avtcore-rtp-over-quic-14，是草案不是 RFC）：
  - §8.1：detailed arrival time feedback 在 QUIC 里 "without extensions" 不可用。
  - §8.2：在应用层再跑一套拥塞控制 "can have unintended effects"，原因是 "the interaction of two *nested* congestion controllers"。
  - §3.2："DATAGRAM frames do inherit the QUIC connection's congestion controller."

### 6.2 为什么控制面用 QUIC，以及具体方案

握手、认证、能力协商、剪贴板、文件传输要的是可靠、加密、多路复用。这些 QUIC 现成就有，没必要自己再造。

**现状（2026-12-03，M2 第 5 步完成）** **[已查]**（开发机与单元测试实证）：控制面基于 `ngtcp2 1.17.0 + OpenSSL 3.6.0`（TLS 1.3，ALPN `playfast-ctrl/1`），在 `core/src/net/` 下由 `identity.*`、`spake2.*`、`control_protocol.*`、`quic_control.*` 组成：

- **持久设备身份**（`identity.*`）：
  - **设备 ID**：默认 6 位纯数字（首位非 0），存储和协议预留 6..32 位纯数字（保留前导零）以便规模扩展；首次初始化从本机硬件/系统信息（Windows `HKLM\SOFTWARE\Microsoft\Cryptography\MachineGuid` + 计算机名，SHA-256 派生）确定性生成，并留出 `pf_set_host_identity` 以便未来接入信令服务器校验全局唯一性或冲突重分配。
  - **校验码**：8 位 ASCII 数字/英文，首次密码学随机生成，支持手动修改；客户端连接非回环主机时必须携带。
  - **自签证书**：持久化 ECDSA P-256 自签证书和私钥（私钥文件在 Windows 上施加仅当前用户可读写 DACL），连同设备 ID、校验码原子写盘到 `%LOCALAPPDATA%\playfast\`（可由 `data_dir` 覆盖），跨重启保持不变。本机回环（`loopback`）使用纯内存临时身份，不落盘。
- **通道绑定 SPAKE2 双向认证**（`spake2.*`、`control_protocol.*`）：
  - TLS 1.3 握手建立后，控制端先校验证书指纹（若调用方钉扎了 64 位 SHA-256 指纹），随后在 QUIC 双向流（Stream 0）上跑基于 P-256 的 RFC 9382 SPAKE2，将 `SSL_export_keying_material("EXPORTER-playfast-auth-v1", 32)` 绑定进会话上下文。
  - 这样即使自签证书无公共 CA，主动中间人也无法替换证书同时通过 SPAKE2 双向 MAC 校验，且攻击者无法离线字典爆破校验码；按来源 IP 统计错码次数（5 次失败封禁 60 s）。
  - 认证通过前，被控端绝不启动采集与编码，且静默忽略一切媒体 UDP 包；错码、忙碌、无共同硬件 codec、设备 ID/指纹不匹配等均即时回发显式拒绝消息并关闭控制流。
- **真实 GPU 硬件编解码与 4:4:4 色度能力联合协商**（`control_protocol.*`、`hw_encoder.*`、`hw_decoder.*`）：
  - 控制协议版本升至 `kControlProtocolVersion = 2`：能力位掩码低 3 位表示硬件 4:2:0（`H264 | HEVC | AV1`），`bit[5:3]` 表示硬件 4:4:4（`H264_444 | HEVC_444 | AV1_444`）；被控端通过 `probe_hw_encoder_codecs` 实测编码掩码，控制端通过 `probe_hw_decoder_codecs` 实测解码掩码，媒体帧头 `VideoFrameMeta` 同步携带 `kMetaFlagChroma444` 以支持按关键帧无缝切换解码器。
  - 色度偏好三档（`pf_chroma`）：默认 `PF_CHROMA_420` 走硬件 4:2:0（**AV1 > HEVC > H.264**）；任一端请求软偏好 `PF_CHROMA_444`（如客户端勾选“4:4:4 锐利文字模式”或传 `--444`）时，优先在双方硬件 4:4:4 交集中按 `AV1 > HEVC > H.264` 选取（例如 NVIDIA ↔ NVIDIA 或 Intel ↔ NVIDIA 自动选出 **HEVC 4:4:4**），若对端无硬件 4:4:4 能力（如 AMD 被控端）则自动无感回退硬件 4:2:0；任一端指定 `PF_CHROMA_444_STRICT`（`--chroma 444-strict`）时强求硬件 4:4:4，不满足立即报 `PF_ERR_UNSUPPORTED`。全程**绝不退回软编软解**。
- **媒体会话密钥导出**：认证通过后，双方分别用 `SSL_export_keying_material("EXPORTER-playfast-media-v1", 32)` 结合 SPAKE2 共享密钥通过 HKDF-SHA256 派生出方向隔离的 32 字节 `host_to_client_key` 与 `client_to_host_key`（单测已验证双端逐字节一致），并已由 M2 第 6 步接入媒体包 AES-256-GCM AEAD。
- **会话生命周期与自动重连**：控制端销毁时主动发 QUIC `CONNECTION_CLOSE`，被控端立即停采停编、释放占用槽位并用 `OPENSSL_cleanse` 擦除媒体密钥；已认证会话遇主机重启（优雅关闭或强杀 1.5 s 静默）在 5 s 窗口内自动重连、重新完成 QUIC + SPAKE2 握手并切换新会话密钥。
- **控制流 20-bit 扩展帧、远端光标形状同步与输入状态通知**（2026-12-04，M3 第 3 步完成，`control_protocol.*`、`cursor_shape.*`）：
  - 控制帧头复用 1 字节 `flags` 的低 4 bit 作为 `payload_len[19:16]`，把单帧上限从 64 KiB 无缝扩到 **260 KiB**（`kMaxControlPayload = 266240`，可装下最坏情况下未压缩的 256×256 RGBA32 光标位图与元数据），同步将 QUIC 流/连接流控窗口提升至 512 KiB / 1 MiB，旧消息 `flags=0` 完全向后兼容。
  - **光标形状分离传输与本地硬件绘制**（`ControlMessageType::cursor_shape = 7`）：被控端 `DxgiCapture` 实时采集系统指针形状（`COLOR` BGRA32、`MONOCHROME` 1bpp AND+XOR、`MASKED_COLOR` BGR+Mask32，并支持静态桌面 `Status::cursor_only` 零等待响应），统一归一化为 RGBA32（XOR 反色光标如文本 `I-Beam` 与十字线转成黑芯 + 1 px 白描边保证深浅背景清晰），经 4 字节 RGBA32 游程编码（RLE，压缩无效时自动回退原文）+ 双端完全对称的 **16 项 LRU 缓存**（64-bit FNV-1a `shape_hash` 索引）经 QUIC 控制流可靠下发（缓存命中仅发 13 字节帧）。控制端经纯 C API `pf_session_poll_cursor()` 拉取快照，由 `playfast_session` 内的 `LocalCursorController` 用 `SDL_CreateColorCursor` 直接设为系统硬件彩色光标——指针落在远程画面视口内零延迟跟随本地移动，移入黑边、离开窗口、失焦或隐藏光标时自动还原默认光标。
  - **输入控制权状态同步**（`ControlMessageType::input_state = 8`）：被控端在进入/退出仅观看模式（`view_only`）或触发本地键鼠优先屏蔽（`local_user_active`）时经 QUIC 控制流下发 `InputStateMsg`（含剩余毫秒数，本地持续操作续期时节流 400 ms 同步），控制端本地按单调时钟平滑倒计时展示在会话窗口标题栏（`[LOCAL INPUT Xs]` / `[VIEW ONLY]`）。
- **双向文本剪贴板同步与多显示器热切换**（2026-12-05，M3 第 4 步完成，`control_protocol.*`、`clipboard_monitor.*`、`desktop_util.*`、`dxgi_capture.*`）：
  - **双向文本剪贴板**（`ControlMessageType::clipboard_text = 9`）：单帧 UTF-8 文本上限 256 KiB（落在 260 KiB 20-bit 扩展帧内），控制面可靠加密传输。被控端 `WinClipboardMonitor` 在独立隐藏窗口线程注册 `AddClipboardFormatListener` 监听 `WM_CLIPBOARDUPDATE` 并支持安全桌面跟随；写入系统剪贴板前先计算并记录文本的 32 字节 SHA-256 哈希，回收到相同内容时自动抑制回环反弹，避免双端死循环；支持 500 ms 节流与 `enable_clipboard` 开关（被控端 `--no-clipboard`、主界面“共享剪贴板”、托盘右键菜单实时联动）。控制端 `playfast_session` 通过 `SDL_EVENT_CLIPBOARD_UPDATE` + `SDL_GetClipboardText` / `SDL_SetClipboardText` 配合 `pf_session_send_clipboard_text()` / `pf_session_poll_clipboard_text()` 完成双向同步（含自写哈希防回环，连本机回环时默认关闭剪贴板转发以防自循环）。
  - **多显示器列表与热切换**（`ControlMessageType::display_list = 10`、`select_display = 11`）：被控端认证通过及采集显示器变化时下发完整显示器列表（索引、名称、宽高、虚拟桌面坐标 `(left, top)`、主屏标记与当前激活索引），支持经 `pf_session_get_displays()` / `pf_session_select_display()` 动态切换。收到 `select_display` 后被控端在同一活跃 QUIC+UDP 会话内重建 `DxgiCapture`（切换 DXGI output）、按需重建编码器与颜色转换器、同步刷新 `WinInputInjector` 映射矩形与光标形状并强制发出关键帧，全程不断连；控制端 `playfast_session` 在多屏时于标题栏展示 `[DISP X/N]` 并支持 `Ctrl+Alt+N` 循环切屏与 `Ctrl+Alt+1..9` 直切指定屏。
  - **Windows 安全桌面跟随**（`core/src/win/desktop_util.*`）：`ensure_thread_on_input_desktop()` 通过 `OpenInputDesktop` + `GetUserObjectInformationW(UOI_NAME)` + `SetThreadDesktop` 检测桌面切换（如 `Default` ↔ `Winlogon` 锁屏/UAC 提示）并同步迁移采集线程、注入线程与剪贴板监听线程的线程桌面（采集线程同时重建 DXGI Duplication 与 `WinInputInjector` 句柄）；仅在 SYSTEM 服务模式（`pf_host_config.follow_input_desktop = 1`）启用，普通用户模式保持关闭以免因权限不足反复尝试。

### 6.3 媒体面怎么做

- **视频**：自己做分包、FEC、限时重传。重传赶不上显示就不重传。都救不回来时让编码器做参考帧失效，不发整张 IDR。
- **现状**（2026-12-03，M2 第 1–7 步全部完成）：分包、重组、FEC、限时重传、参考帧失效、全媒体面 AES-256-GCM 认证加密与防重放、低延迟键鼠输入通道全部就绪。包格式写在 `core/src/net/media_packet.h`、`media_crypto.h` 与 `input_channel.h` 的注释里，要点：
  - **外层 AEAD 封装与内层类型**：线上所有媒体数据报外层统一以 `0xA0`（落在 §6.4 的 128–191 里，不与 QUIC 冲突）+ 8 字节大端单调 `packet_number` + 密文 + 16 字节 GCM Tag 封装（共 25 字节固定开销）；解密后的内层明文首字节是 `0x80 | 类型`，类型覆盖：0 视频、1 `client_report`、2 `host_report`、3 `nack`、4 冗余包、5 `input`、6 `input_ack`、7 `audio`。协议版本 3。
  - **FEC**：每帧的数据包后面跟若干冗余包（GF(2^8) 上的 Cauchy Reed-Solomon，自己实现的，`core/src/net/fec.*`），一帧里丢的包不超过冗余包数就能直接算回来。按帧做而不是跨帧做，所以不引入额外的等待。冗余比例由被控端按控制端报上来的丢包率定（`2% + 丢包率 × 3`，上限 50%，无丢包时基础值为 0）。为覆盖统计窗口未收敛的阶段，起播前 1.5 秒和所有关键帧至少加 10%，后续关闭 NACK 时有丢包至少加 10%，无丢包至少加 2%。显式设置 `PF_FEC` 会覆盖自适应策略。选 Reed-Solomon 而不是简单的异或：一帧约 30 个包时，异或一组只能救 1 个，丢 2 个就废了。
  - **重传**：控制端发 `nack`（帧序号 + 缺的包序号），被控端从最近 32 帧里找出来重发。重传的包和原来的一模一样（发送时分配新的外层 `packet_number` 加密发出），控制端不区分。
  - **按参考距离交付与参考帧失效**：
    - 视频包和冗余包头第 8–9 字节是 `ref_distance`（这一帧依赖它前面第几帧，关键帧为 0）；`VideoFrameMeta` 带 `reference_window` 和 `recovery`（编码器能否发恢复帧）；`ClientReport`（28 字节）带 `have_last_good` 与 `last_good`（控制端最后交付给解码器的帧序号）。
    - `FrameAssembler` 只要确认一帧是关键帧、或者它依赖的那一帧（`index - ref_distance`）已经交付过，就立刻放行，不再傻等被恢复帧越过去的丢帧；确定解不了的帧直接放弃、不催 `nack`。
    - 帧到齐但其依赖帧还没到齐时，最多等 `max_wait`（默认 100 ms；这是拍的数，真实网络有数据后再调）。等不到就放弃前面的帧，带着 `last_good` 向被控端求救；被控端在参考窗口内发恢复帧，够不着（或解码器出错没有 `last_good`、或编码器 `can_recover() == false`）时才退回关键帧。
  - 丢包率是控制端用视频包头里的发送序号量的。乱序会被误算成丢包（已知，见 roadmap）。
  - 催之前先等一小段（3–20 ms，按观察到的乱序程度自己调），免得把乱序当丢包。
  - **Windows 定时器粒度** **[已查]**（Windows 11 实测）：默认 15.6 ms 系统时钟粒度下，Winsock `select(..., 2 ms)` 实际等待中位数达 15.58 ms；开启 `timeBeginPeriod(1)` 后降为 2.30 ms。现用 RAII `HighResolutionTimer`（`core/src/win/d3d11_util.*`）在会话活跃期把时钟粒度调到 1 ms（空闲的被控端不持有，避免增加待机功耗）。
  - 模拟丢包与双向延迟/断流下的实测数字和局限见 roadmap.md §3 M2 第 4 / 6 / 7 步（数字均来自本机模拟，尚未在两台机器的真实网络上测过）。
  - 每个数据报不超过 1200 字节，已扣足 25 字节 AEAD 封装开销（`kAeadOverhead = 25`，单包最大视频载荷 `kMaxVideoPayload = 1159`）。
  - 每帧码流前面有 24 字节的帧信息（codec、参考帧窗口、是否支持恢复帧、被控端的时间戳），和码流一起分包。
  - `client_report`（控制端每 100 ms 发）和 `host_report`（被控端回）留在媒体面负责保活、对时、报丢包率、求救，全部走 AES-256-GCM 认证加密且仅对 QUIC + SPAKE2 认证通过的活跃会话 peer 生效，未授权来源和伪造包一律拒绝。
  - 两端时钟的差用 NTP 式的来回对时估计，误差最多是往返时间的一半 **[已查]**（开发机上两个进程实测能用；两台机器之间还没测）。
- **键鼠输入**（2026-12-03，M2 第 7 步完成，`core/src/net/input_channel.*`）：
  - 直接复用加密 UDP 媒体面，使用内层包类型 `PacketType::input (0x85)` 与 `PacketType::input_ack (0x86)`；键盘码统一采用跨平台 USB HID Usage Page 0x07 扫描码（与 `SDL_Scancode` 完全一致）。
  - 每条输入事件固定编码为 16 字节（大端，含 32 位回绕安全序号、事件类型、状态标志及坐标/键码），单包最多捎带 **32 条**未确认事件（最大明文 520 B，加密后 545 B << 1200 B MTU）。每次有新输入立即发包并带上所有未确认事件，中间丢包无需等待重传，后续任意一包到达即可一次性按序补齐。
  - 未确认队列满 32 条时优先淘汰其中最老的 `PF_INPUT_POINTER_MOTION`，绝不挤掉离散按键、点击或滚轮；纯离散爆发超 32 条时最多本地缓冲 128 条并在收到 `input_ack` 后立即接力发送。
  - 用户停手后若尾包（如最后一次松键）丢失，接收线程按 RTT 动态间隔（`clamp(rtt * 3/2 + 10 ms, 15 ms, 100 ms)`，默认 25 ms）自动补发直到收到确认，杜绝粘键。被控端采用 32 位回绕安全序号严格按序去重交付 `on_input` 回调，并在收到合法或重复输入包时立即回发加密 12 B 累积 `input_ack`（Windows `SendInput` 注入已在 M3 第 1 步接入）。
  - **被控端本地物理键鼠优先防争抢**（2026-12-04，M3 第 3 步完成，`core/src/net/input_arbiter.*`、`core/src/win/local_input_monitor.*`）：
    - **双重反自激物理输入监测**：`WinInputInjector` 每次调用 `SendInput` 均在 `dwExtraInfo` 打入专属签名 `kInjectedInputTag = 0x5046494E`（`"PFIN"`）；`LocalInputMonitor` 在独立后台线程创建仅消息窗口（`HWND_MESSAGE`），以 `RIDEV_INPUTSINK` 注册键盘与鼠标 Windows Raw Input，过滤掉全部 `hDevice == nullptr`（系统级注入特征）及 `ExtraInformation == kInjectedInputTag` 的事件，仅对真实物理键鼠触发回调，绝不自激误判。
    - **5 秒仲裁与防粘键 / 防重放**：`LocalInputArbiter` 默认屏蔽窗口 `PF_DEFAULT_LOCAL_INPUT_HOLD_MS = 5000 ms`（`--local-hold <ms>` 可调、`0` 关闭）。物理按键/鼠标按键/滚轮零延迟立即抢占，物理鼠标移动设 4 px 曼哈顿距离 / 300 ms 微动死区过滤桌面震动；首次抢占立即触发 `input_injector_.release_all()` 松开所有远端按下键防粘键；5 秒内若被控端本机继续操作则自动续满 5 秒。
    - **屏蔽期间保持 `input_ack` 杜绝积压重放**：处于 5 秒屏蔽期时，`StreamHost` 仍照常执行 `input_rx_.accept()` 并回发加密 `input_ack`，仅跳过 `input_injector_.inject()`，这样控制端的 `InputSender` 不会把被拦截的旧键鼠攒在未确认队列里并在 5 秒到期后瞬间重放。被控端控制线程每 4 ms 检查刷新状态，同时通过 QUIC `InputStateMsg` 和 `STATUS` IPC 同步倒计时给控制端标题栏与 Qt 主界面。
- **低延迟音频**（2026-12-04，M3 第 2 步完成，`core/src/net/audio_channel.*`、`core/src/win/wasapi_capture.*`）**[已查]**（开发机单测与双进程实测）：
  - **格式与编码**：固定 **48 kHz、双声道立体声、交错 Float32、10 ms 帧长（480 帧/声道 = 960 个 float）**；采用 `Opus 1.5.2`（`BSD-3-Clause`）`OPUS_APPLICATION_RESTRICTED_LOWDELAY`、VBR 开启、complexity 5、默认码率 **128 kbps**（支持 `24..320 kbps` 配置），算法延迟极低（2.5 ms 编码前瞻 + 10 ms 帧长）。
  - **线路协议与 1-frame 冗余恢复**：内层包类型 `PacketType::audio (0x87)`，复走加密 UDP 媒体面（外层 `0xA0` AES-256-GCM AEAD + 2048 防重放窗口）。18 字节大端头（`0x87`、标志位 `0x01=has_prev`/`0x02=discontinuous`、32 位帧序号、64 位采集时间戳、本帧与前帧载荷长度）+ 当前 Opus 载荷（1..500 B）+ 上一帧冗余 Opus 载荷（`seq - 1`，1..500 B）。最大明文 1018 B + 25 B AEAD = 1043 B < 1200 B MTU；128 kbps 实测平均单包约 341 B。**单包丢失时由紧随其后的下一包零等待、无损补齐（0 次 PLC）**。
  - **抖动缓冲与防爆音**：接收端 `AudioReceiver` 维护 32 槽环形缓冲（320 ms），2 帧预缓冲目标（20 ms）、超 `target + 4`（60 ms）自动裁剪防两端时钟漂移攒延迟；突发多包连续丢失时调用 Opus PLC（`opus_decode_float(dec, nullptr, 0, ...)`）最多连续补 5 帧（50 ms）并平滑线性淡出回 `idle` 状态，起播或跳帧时做 32 样本淡入杜绝喀哒爆音；内部 `pcm_carry_` 适配声卡回调任意读取块长。经 `core.h` 纯 C API `pf_session_read_audio()` 对外暴露，独立 `audio_mutex_` 与视频链路锁彻底隔离。
  - **Windows 采集（WASAPI Loopback）**：`WasapiLoopbackCapture` 捕获系统默认渲染终端（`eRender` / `eConsole`），优先启用 `AUDCLNT_STREAMFLAGS_LOOPBACK | AUTOCONVERTPCM | SRC_DEFAULT_QUALITY` 直接输出 48 kHz Stereo Float32；若驱动拒收自动转换，回退原生 mix format + 内置 Float32/PCM16/24/32 解包、多声道降混与线性重采样。支持音频设备热切换与 `AUDCLNT_E_DEVICE_INVALIDATED` 自动重建、无声卡时 2 s 周期重试而不影响视频流；检测到主机静音连续 20 帧（200 ms 尾帧送完）后暂停发包，声响恢复时首包带 `discontinuous` 标志平滑重启。
  - **客户端播放与防回授**：`playfast_session` 使用 `SDL3` `SDL_AudioStream`（48 kHz Stereo `SDL_AUDIO_F32`）回调拉取 `pf_session_read_audio()`，RAII 析构顺序严格保证声卡回调线程先停止再销毁 `pf_session`。远端非本机连接默认开声；连 `127.x` / `localhost` 时默认静音启动（仍持续排空缓冲）防本机环回啸叫，可用 `--audio` 强制开声；`--loopback` 默认关闭音频采集除非传 `--audio`。会话窗口随时支持 `Ctrl+Alt+M` 切换静音并在标题栏显示 `[MUTED]`。
- **加密**（2026-12-03，M2 第 6 步完成，`core/src/net/media_crypto.*`）：
  - 基于 `OpenSSL 3.6.0` `EVP_aes_256_gcm()` 与 §6.2 导出的双向 32 字节会话密钥实现全媒体面认证加密；各方向经 `HMAC-SHA256` 派生 `enc_key`（32 B）与 `iv_base`（12 B），`nonce = iv_base XOR (0x00000000 || big_endian(packet_number))`，外层 9 字节头（`0xA0 || packet_number`）参与 AAD，复用 `EVP_CIPHER_CTX`，包号从 1 单调递增并在达到 `UINT64_MAX` 时拒发（绝不复用 nonce）。
  - 接收端维护 `kMediaReplayWindow = 2048` 滑动防重放窗口（底层 64×`uint64_t` = 4096-bit 环形位图无边缘碰撞），解密前只读预检、验签通过后才推进窗口（防伪造大包号 DoS）；区分 `replayed`（静默忽略不误报坏包）与 `auth_failed`（清零明文输出并计非法包），断连或切换会话立刻以 `OPENSSL_cleanse` 擦除密钥。

### 6.4 共用一个 UDP 端口

按 RFC 9443（2023-07，Standards Track）用首字节分流 **[已查]**：

| 首字节 | 归属 |
|---|---|
| 0–3 | STUN（保留兼容） |
| 4–7 | 丢弃 |
| 8 (`0x08`) | **Playfast 4 字节裸 UDP 中继（Client → Host）**（M5） |
| 9 (`0x09`) | **Playfast 4 字节裸 UDP 中继（Host → Client）**（M5） |
| 10 (`0x0A`) | **Playfast 中继槽位鉴权绑定（`RelayBind`，28 B）**（M5） |
| 11 (`0x0B`) | **Playfast 中继绑定确认（`RelayBindAck`，12 B）**（M5） |
| 12 (`0x0C`) | **Playfast P2P 打洞探测（`PunchProbe`，28 B）**（M5） |
| 13 (`0x0D`) | **Playfast P2P 打洞应答（`PunchAck`，28 B）**（M5） |
| 14 (`0x0E`) | **Playfast 加密信令帧（`SignalFrame`，`12B Nonce + AES-256-GCM 密文 + 16B Tag` 黑洞门禁）**（M5） |
| 15 | 丢弃 |
| 16–19 | ZRTP |
| 20–63 | DTLS |
| 64–79 | TURN Channel（来自 TURN 服务器时），否则 QUIC |
| 80–127 | QUIC |
| 128–191 | 媒体面外层 AEAD（`0xA0`）/ RTP |
| 192–255 | QUIC |

- 所以**媒体包的首字节落在 128–191**（外层固定 `0xA0`）、**M5 广域网控制与 4 字节中继包落在 8–14（`0x08..0x0E`）**，三者与 QUIC（64–127、192–255）零重叠，单 UDP socket 即可同端口复用。
- 共用端口时 QUIC 端 "MUST NOT send the grease_quic_bit transport parameter"。
- 0–3 留给 STUN；`0x08..0x0E` 属于 RFC 9443 为未知/私有协议保留的丢弃段，且在服务端与客户端均为自有协议端口。

### 6.5 QUIC 库：ngtcp2

选 ngtcp2 的理由与 1.17.0 实装核对 **[已查]**（ngtcp2 1.17.0 实际头文件与开发机实测）：

- MIT 许可。vcpkg 1.17.0 实际提供的库除 `ngtcp2::ngtcp2` 外还包含未在 `ngtcp2Targets.cmake` 导出的 `ngtcp2_crypto_ossl`（`core/CMakeLists.txt` 按构建配置分别定位其 Release/Debug 导入库）。
- **不碰 socket 和定时器**。应用自己收发 UDP 包，与媒体协议共用单 UDP socket，首字节由 `is_quic_packet()`（64–127、192–255）分流：
  - 收包：`ngtcp2_conn_read_pkt()`；发包：`ngtcp2_conn_writev_stream()` / `ngtcp2_conn_write_connection_close()`。
  - 定时器（1.17.0 无 `2` 后缀）：`ngtcp2_conn_get_expiry()` / `ngtcp2_conn_handle_expiry()`；`initial_rtt` 设为 100 ms（初始 PTO 300 ms，覆盖 5 s 握手窗口内多次重传）。
  - TLS 绑定（OpenSSL 3.6.0）：通过 `ngtcp2_crypto_ossl_ctx_new()`、`ngtcp2_crypto_ossl_configure_client_session()` / `ngtcp2_crypto_ossl_configure_server_session()` 与 `ngtcp2_conn_set_tls_native_handle()` 挂载，且必须设置 `ngtcp2_crypto_conn_ref` 回调。
  - `ngtcp2_transport_params` 显式设 `grease_quic_bit = 0`（满足 RFC 9443 约束）与 `max_datagram_frame_size = 0`（禁用 QUIC DATAGRAM）。
  - 服务端路径迁移与连接关闭：`ngtcp2_conn_in_closing_period()` / `ngtcp2_conn_in_draining_period()` 处理优雅关闭并快速释放槽位。

不选 MsQuic 的理由：

- 用 Schannel 时要求 Windows Server 2022 / Windows 11，且不支持 0-RTT **[已查]**（MsQuic 官方文档，下两条同）。
- 官方平台页只列了 Windows 和 Linux。
- 默认 Cubic；`DatagramReceiveEnabled` 默认是 0。
- 它自己管 socket，没有把收到的 UDP 包交给它处理的接口，所以没法和媒体协议共用端口 **[经验]**。

TLS 后端：**选 OpenSSL 3.6.0**（2026-11-27 用户定）。理由是 vcpkg 的 ngtcp2 端口直接支持，不用写 overlay port；ngtcp2 把 OpenSSL ≥ 3.5.0 的支持标为 experimental，以后可能要换，TLS 后端藏在 ngtcp2 的 crypto 辅助库后面，换的成本不大。当时比较的几个：

| 后端 | 情况 |
|---|---|
| wolfSSL | GPL-3.0-or-later，排除 |
| OpenSSL 3.6.0 | Apache-2.0，vcpkg 的 ngtcp2 端口直接支持；但 ngtcp2 的 README 把 OpenSSL ≥ 3.5.0 的支持标为 experimental |
| BoringSSL | Apache-2.0；vcpkg 的 ngtcp2 端口没有这个 feature，要自己写 overlay port |
| GnuTLS | LGPL，只能动态链接 |

### 6.6 零 IDR 码率自适应（ABR）与中继低延迟 NACK 策略（M5 已实装）

M5 实现了面向广域网与中继链路的**零 IDR 动态码率自适应**（`core/src/net/abr_controller.*`、`media_packet.*`、`nvenc_encoder.cpp`、`amf_encoder.cpp`、`vpl_encoder.cpp`）：

- **三厂商硬件编码器零 IDR 动态调码率（`VideoEncoder::set_bitrate_kbps()`）**：
  - **NVIDIA NVENC**：调用 `nvEncReconfigureEncoder`（`resetEncoder = 0`、`forceIDR = 0`），不断流、不清空 DPB/LTR。
  - **AMD AMF**：运行时直接写 `AMF_VIDEO_ENCODER*_TARGET_BITRATE` / `PEAK_BITRATE` 动态属性。
  - **Intel oneVPL**：`MFXVideoENCODE_GetVideoParam` + 按 `BRCParamMultiplier` 缩放后调用 `MFXVideoENCODE_Reset` 平滑重配 VBR。
  - 真机实测（AMD Radeon Graphics AMF + NVIDIA RTX 3080 NVENC，H.264 与 HEVC 共 4 组编码器各跨 5 档 16M→8M→2M→12M→20M）：**160 帧全程 0 次意外 IDR**，硬解 100% 正常。
- **接收端排队延迟与快速丢包遥测（`ArrivalDelayTracker` + 40 字节扩展 `ClientReport`）**：
  - 按每帧**首包到达时间**跟踪单向延迟偏移，天然免疫两端静态时钟差与大关键帧串行化耗时；维护 15 秒滑动基准 `base_delay_us`，提取纯净网络排队延迟 `standing_queue_us`（`min_delay_250ms - base_delay`）与 250 ms 窗口接收速率及快丢包率。
  - 兼容原有 28 字节 `ClientReport`，扩展至 40 字节（`write_client_report_ext`）向主机回传 `rx_kbps`、`standing_queue_us`、`fast_loss_permille`。
- **主机端 `AbrController`（防静态桌面码率塌缩 + 中继封顶）**：
  - **拥塞退避（快速）**：`standing_queue_us >= 25 ms` 或 `fast_loss >= 3%` 时按比例速降目标码率（下限 `min_bitrate_kbps`，默认 1500 kbps），最小调速冷却 300 ms、防抖阈值 `>= 10%`。
  - **应用受限保护（App-Limited）**：静态桌面下实际编码码率远低于目标码率时绝不误判为带宽不足而塌缩目标码率，但遇排队或丢包仍即时退避；网络顺畅且实际发码达到当前目标 70% 以上时按 12%/步稳步回升。
  - **中继限速封顶**：处于 4 字节 UDP 中继模式时，自动以服务端 `RelayBindAck` 下发的 `max_relay_kbps` 作为硬上限，避免把中继令牌桶打满引发丢包。
- **中继 / 高 RTT 场景自动关闭视频 NACK 重传**：
  - 遵循实时低延迟原则：当 `connection_mode == PF_CONN_RELAY` 或 `rtt_us >= 25000`（25 ms）时自动禁用视频包 NACK 重传（过时重传包到达时已错过显示窗口，反而加剧队头阻塞），并将 `FrameAssembler` 等待上限收紧至 6 ms（仅容忍轻微乱序），完全依靠单帧 Cauchy Reed-Solomon FEC + 硬件编码器参考帧失效（RFI）实现亚帧级无感恢复。控制面 QUIC、键鼠输入冗余捎带与音频 1-frame 冗余不受影响。

### 6.7 单端口信令、P2P 打洞与 4 字节裸 UDP 高性能中继服务器（`playfast-server`，M5 已实装）

独立轻量跨平台服务器 `playfast-server`（位于 `server/`，亦可由统一入口 `playfast server ...` 启动）零 GUI/Qt/SDL/FFmpeg/D3D11/ngtcp2 依赖，仅链接 `OpenSSL::Crypto` 与系统原生批量 UDP 接口（支持 `-DPLAYFAST_SERVER_ONLY=ON` 在 Linux VPS 极简编译）：

- **单 UDP 端口复用 + 可自定义默认端口**：
  - 默认监听单个 UDP 端口 `PF_DEFAULT_SERVER_PORT = 36881`（编译期 `-DPF_DEFAULT_SERVER_PORT=<port>` 与运行期 `-p` / `--port <1..65535>` 均可修改），同时承载 `0x0E` 信令、`0x0A/0x0B` 槽位绑定与 `0x08/0x09` 裸中继数据。
  - **Linux 生产后端（`server/io_linux_mmsg.cpp`）**：`SO_REUSEPORT` + 免特权 `SO_ATTACH_REUSEPORT_CBPF`（按首字节把 `0x0E` 路由到 Worker 0，把 `0x08`/`0x09`/`0x0A` 按 `slot_idx % N` 无锁直投至绑核 Worker）+ `epoll` + `recvmmsg(..., 64, MSG_DONTWAIT)` + 零拷贝 `sendmmsg`。
  - **Windows 原生后端（`server/io_win_rio.cpp`）**：Winsock Registered I/O（`WSAID_MULTIPLE_RIO`）+ 统一锁页内存池零拷贝原地转发（RX 槽直接交 `RIOSendEx`，零 `memcpy`）+ `RIO_MSG_DEFER` / `RIO_MSG_COMMIT_ONLY` 批量收发 + `RIONotify` 0% 空载 CPU；同端口收到的低频 `0x0E` 信令包经缓存行对齐无锁 `SpscRing` 交后台 Signaling 线程处理（绝不阻塞转发核）；可选 `--relay-port <base>` 启用 Windows 多核多端口 RIO 池。
- **防扫描探测服务器密钥（`server.key` 黑洞鉴权 + `--reset-key`）**：
  - 首次启动（`server.key` 不存在）由 CSPRNG 生成 192-bit 密钥（`pfk_` + 32 位 Base62），以受限权限原子落盘（Windows 当前用户 DACL / Linux `0600`），在日志中**显著打印一次明文**。
  - 服务器读取已有密钥与客户端配置使用同一校验规则：以 `pfk_` 开头的密钥必须严格符合上述格式；兼容不以 `pfk_` 开头的旧版自定义密钥（8–256 个可打印 ASCII 字符，不能包含空白或 `@`）。常规连接日志只输出公开 `key_id`，不显示密钥前缀。
  - 后续启动静默加载，**不再打印明文**（仅输出 8 位十六进制公开 `key_id`）；传 `--reset-key` 启动则重新生成覆盖、踢掉旧在线令牌并**再次显著打印**。
  - 所有 `0x0E` 信令包均使用 `server_key` 派生密钥 + 每包 `12B` 随机 Nonce 子密钥进行 **AES-256-GCM 全帧认证加密**（内层信令头与载荷均不裸露明文，附带 `16B` GCM Tag + 大容量时间窗口防重放查重），未持密钥或密钥错误者**静默丢弃、0 字节回包**（防公网端口扫描、链路嗅探抢绑与滥用）；而 `0x08/0x09` 中继数据包**不附带外层加密或尾签、热路径零密码学计算**，对转发延迟零影响。
- **4 字节零拷贝裸 UDP 中继头（不套外层 QUIC）**：
  - `0x08`（Client→Host）或 `0x09`（Host→Client）+ 24-bit `slot_token24 = (gen6 << 18) | idx18`。内层既有 QUIC TLS 1.3 控制面与 AES-256-GCM 媒体面透传（`1200 + 4 = 1204 B < 1232 B` IPv6 安全载荷）。
  - 转发核仅做 `O(1)` 数组索引 + 6-bit 世代核对 + 1 条 `uint64_t` 源端点比对 + 令牌桶单会话限速后原地转发（0 锁、0 `malloc`、0 排队、0 重传）。
- **无感穿透与运行期热升级（`core/src/net/nat_traversal.*`）**：
  - 自建 `playfast-server` 通过已认证信令提供地址反射：从注册和心跳更新被控端的 UDP 来源地址，从连接请求获取控制端的来源地址，分别通过 `CONNECT_GRANT` 和 `SESSION_OFFER` 下发给对方。优先使用局域网候选地址，并为反射地址保留一个位置。双方不再解析或探测第三方 STUN 服务，服务器也不开放匿名 STUN 接口。
  - 部署时应保留客户端原始 UDP 来源地址和端口；若容器网络或代理在转发到信令服务前改写了来源，公网候选可能不可达，打洞失败时回退到中继。
  - 被控端注册 5 秒仍未收到成功应答时记录告警，提示检查地址、密钥与网络；持续超时每 30 秒提醒一次，后台持续重试，注册成功后重置计时。
  - 客户端与主机使用逻辑虚拟对端标识隔离底层物理路径变化（避免 `ngtcp2` 在路径切换时触发重连或重新鉴权）。
  - 发起连接时并发执行双向 P2P 打洞（`0x0C/0x0D`，200 ms 优先窗口）与 `RelayBind`（`0x0A/0x0B`）：200 ms 内 P2P 成功即直连；超时立即切入 4B UDP 中继出画面，并在前 2.5 秒继续后台试探 P2P，一旦连通即在运行期零断流、零重鉴权热升级回直连（`Relay -> Direct P2P`）。

### 6.8 已知的限制

- UDP 被整个封掉的网络，纯 UDP 和 QUIC 都过不去。以后如需支持极端仅放行 443 TCP 的企业防火墙，再按需增补 TCP 中继兜底。
- 以后如果做免安装的网页客户端，浏览器里发不了裸 UDP，媒体只能走 WebTransport（QUIC）或 WebRTC。到那时这一节要重新考虑。

## 7. 依赖一览

版本是开发机上 vcpkg 能拿到的版本（见 [roadmap.md](roadmap.md) §6）。

| 依赖 | 版本 | 许可 | 用在哪 | 状态 |
|---|---|---|---|---|
| Qt | 6.12.1 | LGPLv3（动态链接） | 主界面 | 已用 |
| SDL3 | 3.2.24 | zlib | 会话窗口和输入 | 已用 |
| FFmpeg（只要 `libavcodec`） | 7.1.2 | LGPL-2.1+（不开 `gpl` / `nonfree` / `version3`），动态链接 | 硬件解码 | M1 加入 |
| libvpl | 2.17.0 | MIT | Intel 硬件编码（H.264/HEVC/AV1 + HEVC 4:4:4）与 HEVC 4:4:4 硬解 | M1 加入，M4 扩充 |
| amd-amf | 1.4.36 | MIT | AMD 硬件编码（H.264/HEVC/AV1）与 AMD H.264 UVD/VCN 零拷贝硬解（仅头文件，运行期动态加载 `amfrt64.dll`） | M4 已用 |
| ffnvcodec（nv-codec-headers） | 12.2.72.0 | MIT **[已查]** | NVIDIA NVENC 硬编（含 4:4:4）与 NVDEC HEVC 4:4:4 硬解（仅头文件，动态加载 `nvEncodeAPI64.dll`/`nvcuda.dll`/`nvcuvid.dll`） | M4 已用 |
| ngtcp2 | 1.17.0 | MIT | QUIC 控制面（单端口复用、握手、认证流） | M2 第 5 步已用 |
| openssl | 3.6.0 | Apache-2.0 | QUIC TLS 1.3、SPAKE2 P-256、证书、HKDF 与媒体面 AES-256-GCM AEAD | M2 第 5–6 步已用 |
| opus | 1.5.2 | BSD-3-Clause | 音频（48 kHz 立体声 10 ms 低延迟 Opus 编解码与 PLC） | M3 第 2 步已用 |

## 8. 未决和待核实

**要用户或专业人士拿主意的**

1. 开源还是闭源。
2. H.264 / HEVC 的专利许可（商用前）。
3. Visual Studio Build Tools 的商用授权条款。
4. macOS 的 `persistent-content-capture` entitlement 要向 Apple 申请。

**实现到那一步时要核实的**

5. ~~开发机上 AV1 能不能硬编~~ **已实测（2026-11-26）：不能。** VPL 的 `Query` 返回 `MFX_ERR_UNSUPPORTED`；AV1 能硬解。H.264、HEVC（含 10bit 和 4:4:4）、VP9 都能硬编。详见 roadmap.md §6。
6. ~~驱动自带的 `libmfx64-gen.dll` 是不是 VPL 的 GPU runtime~~ **已实测：是**（API 2.15，dispatcher 自动找到它）。
7. ~~NVIDIA 和 AMD 的 4:4:4 硬编支持情况（M4）~~ **已核实并实装（2026-12-06）**：NVIDIA NVENC 支持 H.264 与 HEVC 4:4:4 硬编、NVDEC 仅支持 HEVC 4:4:4 硬解（RTX 3080 实测跑通全显存 `BGRA->AYUV->NVENC->NVDEC->D3D11 R8x3->RGB` 管线，1px 彩色文字 RGB PSNR 较 4:2:0 提升 +34.12 dB）；Intel VPL 支持 HEVC RExt 4:4:4 硬编硬解；AMD AMF 1.4.36 不提供硬件 4:4:4，协商时自动回退硬件 4:2:0。见 §4、§5、§6.2。
8. ~~ngtcp2 的 TLS 后端选哪个~~ **已定（2026-11-27）：OpenSSL 3.6.0**，见 §6.5。
9. ~~ngtcp2 1.17.0 的实际 API 名~~ **已核实并实装（2026-12-03）**：`ngtcp2_conn_get_expiry`、`ngtcp2_conn_writev_stream`、`ngtcp2_crypto_ossl_configure_*_session` 等，详见 §6.5。
10. ~~从 TLS 会话导出媒体密钥的具体做法~~ **已核实并实装（2026-12-03）**：`SSL_export_keying_material("EXPORTER-playfast-media-v1", 32)` 与 SPAKE2 共享密钥经 HKDF-SHA256 导出双向 32 字节密钥，见 §6.2。
11. §3 里各平台采集 API 的描述（做到对应平台时）。

**还没讨论的**

12. ~~音频方案的细节~~ **已定并实装（2026-12-04）**：Windows WASAPI Loopback + Opus 1.5.2（48 kHz 立体声 10 ms `RESTRICTED_LOWDELAY`，默认 128 kbps）+ AES-256-GCM UDP + 1-frame 冗余捎带 + 20 ms 抖动缓冲/PLC + SDL3 AudioStream，见 §6.3。
13. ~~codec 的协商优先级（H.264、HEVC、AV1 谁先）~~ **已定并实装（2026-12-03）：AV1 > HEVC > H.264**，真实硬件能力交集为空则直接报 `PF_ERR_UNSUPPORTED`，绝不软编软解，见 §6.2。
14. Linux 上屏用 Vulkan 还是 OpenGL。
