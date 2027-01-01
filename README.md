# playfast

`playfast` 是一款基于 C++20 构建的超低延迟、纯硬件加速远程桌面软件，采用**单可执行文件 + 多角色动态模块**架构，并自带轻量级单端口信令与零拷贝 UDP 中继服务端。

## 核心特性

- **全显存纯硬件视频管线**：从桌面采集（DXGI Desktop Duplication）、GPU 色彩空间转换、硬件编码到硬件解码与 D3D11 渲染全程留在显存中，不回退软件视频编解码。
  - 原生对接三家硬件 SDK：**NVIDIA**（NVENC / NVDEC）、**AMD**（AMF VCN / D3D11VA）、**Intel**（oneVPL Quick Sync / D3D11VA）。
  - 支持 **H.264 / HEVC / AV1（4:2:0）** 及**全显存硬件 4:4:4**（HEVC 4:4:4 锐利文字模式，支持软偏好自动协商回退或严格模式）。
  - 支持跨厂商**参考帧失效（RFI）**丢包恢复、**零 IDR 动态码率自适应（ABR）**与控制端视口自适应编码分辨率。
- **端到端加密传输与低延迟外设同步**：
  - **控制面**：基于 `ngtcp2` 的 QUIC + TLS 1.3 + SPAKE2（RFC 9382）双向认证与会话密钥派生，单 UDP 端口多路复用。
  - **媒体与输入面**：AES-256-GCM AEAD 加密、滑动窗口防重放、GF(2^8) Reed-Solomon FEC 前向纠错。
  - **音频与桌面体验**：WASAPI Loopback + Opus 低延迟立体声系统音频（10 ms 帧 + 单包冗余捎带）、彩色硬件光标分离同步、FPS/3D 相对鼠标模式、双向文本剪贴板、多显示器热切换及被控端本地物理键鼠防争抢。
- **单可执行文件多角色隔离**：面向用户仅一个 `playfast` 程序，按运行角色动态加载模块；被控端与系统服务零 Qt/SDL 依赖，控制会话零 Qt 依赖。
- **Windows SYSTEM 服务支持**：Session 0 守护服务联动当前交互会话 SYSTEM Worker，支持跟随 Winlogon 锁屏与 UAC 安全桌面，并与桌面主界面通过本地 Named Pipe 无缝协同。
- **自建账号门户 + 单端口信令与 4 字节裸 UDP 中继（`playfast-server`）**：
  - **干净反向代理网关**：Web 用户/管理二合一门户与 `/api/v1/*` 默认监听本地 `127.0.0.1:36882`，由 Caddy / Nginx 统一签发 HTTPS 证书反代；客户端仅需输入域名（如 `pf.example.com`）即可登录邮箱账号、自动发现名下设备免配对直控，无需手工拷贝指纹或服务器密钥。
  - **邮箱注册与邀请码管控**：默认开启**邀请码注册**（初始零预置邀请码，由管理员按需签发），支持可选配置 Google 邮箱（Gmail SMTP 16 位应用专用密码）开启 6 位注册邮箱验证码，支持普通用户自助注销账号与管理员后台用户/设备/限速管控。
  - **单 UDP 端口高速数据面**：单个 UDP 端口（默认 `36881`）同时承载防扫描静默黑洞信令（`pfc_...` 会话凭据）、NAT 穿透打洞与 4 字节头裸 UDP 中继；Linux 采用 `SO_REUSEPORT` + `CBPF` + `epoll` + `recvmmsg/sendmmsg`，Windows 采用原生 `Winsock RIO` 零拷贝缓冲池，支持中继起播后后台不断流热升级至 P2P 直连。

## 目录与模块结构

| 目录 | 产物 / 模块 | 说明 |
|---|---|---|
| `launcher/` | `playfast` | 统一轻量启动器，按首参数子命令动态加载对应角色模块 |
| `app/` | `playfast_ui` | Qt 6 Quick 桌面主界面 + 原生 Win32 系统托盘与服务/会话管理（无 `Qt6::Widgets` 依赖） |
| `host/` | `playfast_host` | 独立被控端模块（屏幕/音频采集、硬件编码、加密传输、键鼠注入、剪贴板） |
| `session/` | `playfast_session` | 独立远程控制会话模块（SDL3 输入/光标/音频 + 原生图形 API 零拷贝上屏） |
| `service/` | `playfast_service` | Windows `NT AUTHORITY\SYSTEM` 后台服务、安全桌面 Worker 与 Named Pipe IPC |
| `server/` | `playfast-server` | 独立跨平台信令与高并发 4B 裸 UDP 中继服务端（无 Qt/SDL/FFmpeg/D3D11 依赖） |
| `core/` | `playfast_core` | 核心静态库，对外暴露纯 C ABI（`core/include/playfast/core.h`） |
| `tools/` | `playfast-*` | 硬件能力探测（`probe`）、参考帧失效验证（`refprobe`）、延迟标尺（`ticker`）、中继压测（`relay_bench`） |
| `android/` | `com.playfast.android` | 独立 Android 控制端工程（Kotlin + Jetpack Compose + NDK `AMediaCodec` 纯硬解零拷贝 + `AAudio`） |
| `packaging/` | `release.ps1` | 全平台统一打包发布脚本（Windows 双形态/数据包 + Android 正式签名 APK + 统一 `manifest.json`） |
| `tests/` | 测试套件 | C/C++ 单元与集成测试、真 GPU 管线测试、QML UI 测试与多进程/弱网脚本 |
| `vcpkg-overlay/` | overlay ports | 仓库内置的 vcpkg 自定义端口（`libvpl`） |

## 构建指南

### 环境要求

- **CMake** >= 3.25 + **Ninja**
- **C++20 编译器**（Windows 推荐 Visual Studio 2022 Build Tools / MSVC；构建时请使用 UTF-8 代码页环境）
- **vcpkg**（Manifest 模式，配置 `VCPKG_ROOT` 环境变量；依赖定义见 [`vcpkg.json`](vcpkg.json)）
- **Qt 6**（开启 `PLAYFAST_BUILD_APP=ON` 时需要 `Network`、`Quick`、`QuickControls2`、`ShaderTools`）

### 完整客户端与服务端构建

可将本机的 Qt、vcpkg 路径及私有编译选项写入根目录的 `CMakeUserPresets.json`（该文件已被 `.gitignore` 忽略，不会进入版本库）。使用内置预设构建：

```powershell
cmake --preset release
cmake --build --preset release
ctest --preset release
```

常用 CMake 选项：

| 选项 | 默认值 | 说明 |
|---|---|---|
| `PLAYFAST_BUILD_APP` | `ON` | 构建 Qt Quick 桌面主界面模块（`playfast_ui`） |
| `PLAYFAST_BUILD_HOST` | `ON` | 构建被控端模块（`playfast_host`） |
| `PLAYFAST_BUILD_SESSION` | `ON` | 构建 SDL3 控制会话模块（`playfast_session`） |
| `PLAYFAST_BUILD_SERVICE` | `ON` | 构建 Windows SYSTEM 服务模块（`playfast_service`） |
| `PLAYFAST_BUILD_SERVER` | `ON` | 构建独立信令与中继服务器（`playfast-server`） |
| `PLAYFAST_SERVER_ONLY` | `OFF` | 仅构建 `playfast-server`（最小依赖：仅需 OpenSSL + 系统 Socket） |
| `PLAYFAST_BUILD_TESTS` | `ON` | 构建测试套件 |
| `PLAYFAST_BUILD_TOOLS` | `ON` | 构建开发者探测与基准测试工具 |
| `PLAYFAST_BUILD_AGENT` | `ON` | 编译 MiniSkydive 加密隧道与控制端同源 UI（上游 `third_party/miniskydive` 保持原样） |
| `PLAYFAST_BUILD_MICROPHONE` | `ON` | 编译控制端 24 kHz 实时语音麦克风上行支持 |
| `PF_DEFAULT_SERVER_PORT` | `36881` | 默认单端口信令与中继 UDP 端口 |
| `PF_DEFAULT_SERVER_ADDRESS` | `""` | 可选：编译期内置默认服务器网关域名（留空则不内置，请勿将私有地址提交至版本库） |

### 仅构建独立服务端（Linux VPS 推荐）

```bash
cmake -B build-server -G Ninja -DCMAKE_BUILD_TYPE=Release -DPLAYFAST_SERVER_ONLY=ON
cmake --build build-server
```

### 打包与多端发布

```powershell
# 一键打包 Windows + Android 到 build\dist\0.1.0\ 并合并生成统一 manifest.json
.\packaging\release.ps1 -Version 0.1.0

# 打包并发布到 GitHub Releases（强校验 Android 正式签名并排除 debug APK）
.\packaging\release.ps1 -Version 0.1.0 -Publish
```

## 运行与命令行速查

```text
playfast                    启动桌面主界面（自动接管 SYSTEM 服务或托管本机被控端）
playfast host [options]     以独立命令行被控端运行
playfast session [options]  启动独立远程控制会话窗口（支持设备 ID / 局域网 IP / --loopback）
playfast service [options]  管理或运行 Windows SYSTEM 服务（install / uninstall / start / stop / status）
playfast server [options]   启动单端口信令与 4B UDP 中继服务器（同 playfast-server）
```

各角色详细参数可通过 `playfast <role> --help` 查看。

## 文档导航

- [技术方案与架构设计](docs/design.md)
- [Android 控制端架构与开发细则](docs/android-architecture.md)
- [桌面端主界面与配置说明](docs/desktop-home.md)
- [Linux 信令与中继服务器部署指南](docs/linux-server-deploy.md)
- [内存与显存优化说明](docs/memory-optimization.md)
- [里程碑进度与实测记录](docs/roadmap.md)
