# Android 控制端架构与开发细则

本文件定义 Playfast Android 端的架构边界、目录规范、跨平台 `core` 解耦契约、音视频/触控办公交互准则与安全构建要求，供人类开发者与 AI Agent 协作遵循。

---

## 1. 定位与核心红线

- **首期角色范围**：专注 **Android 控制端**（手机 / 平板远控桌面电脑，核心面向**移动办公 / 运维 + MiniSkydive AI 语音控屏**）。暂不包含 Android 被控端与 iOS 端，但 `core` 的目录划分与 C ABI 保持多平台对称扩展能力。
- **系统与 ABI 基线**：**`minSdk = 30`（Android 11+）**，`compileSdk / targetSdk >= 34`，首期聚焦 **`arm64-v8a`**。
  - 选择 API 30 作为底线可直接启用标准低延迟硬解参数 `AMEDIACODEC_KEY_LOW_LATENCY`、`MediaCodecInfo.isHardwareAccelerated()` 硬解精确判定、`Surface.setFrameRate()` 高刷同步、成熟 `AAudio` 低延迟音频以及 `WindowInsets` 软键盘动画。
- **技术栈定型**：**`Kotlin + Jetpack Compose`（薄原生 UI 壳） + `JNI` + `Android NDK C++20`（直接复用 `core/` 与 `agent/`）**。

### 四条不可突破的红线

1. **纯硬件解码与真零拷贝上屏**：
   - 视频解码仅使用 Android NDK `<media/NdkMediaCodec.h>`（`libmediandk.so`），并将 `SurfaceView` 的 `ANativeWindow*` 直接绑定到 `AMediaCodec_configure()`，由 `AMediaCodec_releaseOutputBuffer(..., render=true)` 将显存 `AHardwareBuffer` 直送系统 SurfaceFlinger / HWC 硬件叠加层。
   - 探测解码器时必须强制校验硬件加速（`isHardwareAccelerated() && !isSoftwareOnly()`，剔除 `c2.android.*`、`OMX.google.*` 等软解器）；两端无共同硬件编解码格式时直接返回 `PF_ERR_UNSUPPORTED`，**严禁回退软件解码**。
2. **极简宽松许可依赖（保留闭源商用自由）**：
   - Android Native 层仅通过 vcpkg（`arm64-android` triplet，产出 Android `arm64-v8a` ABI）静态链接 **`OpenSSL 3.6`（Apache-2.0）+ `ngtcp2`（MIT）+ `Opus`（BSD-3-Clause）** 进入单一 `libplayfast_jni.so`，其余均使用 Android NDK 系统自带动态库（`mediandk`、`aaudio`、`android`、`log`）。
   - **严禁在 Android 端引入 GPL 库，亦不引入 Qt、SDL3 或 FFmpeg（`libavcodec`）**，规避移动端 APK 内满足 LGPL 动态替换重签名的法务合规风险与包体积膨胀。
3. **跨平台分层纯洁性与桌面构建零干扰**：
   - `core/src/` 公共层与 `core/src/net/` 必须保持纯标准 C++20（及受控 POSIX/Win32 系统套接字分支），**严禁向 `core/` 渗入 `<jni.h>`、JVM 引用、D3D11/Win32 专属头文件或上层 UI 状态**。
   - 桌面端根 `CMakeLists.txt` 默认不进入 `android/`；在未安装 Android SDK / NDK 的机器上，Windows 桌面端与 Linux `playfast-server` 的编译及 `ctest` 必须 100% 独立通过。
4. **上游 `third_party/miniskydive` 只读**：
   - Android 控制端不在本地打包 Python 运行时；AI 语音与任务控制完全复用已认证的 QUIC 控制流加密隧道（`core/include/playfast/agent.h`）与远端被控主机上的 MiniSkydive 宿主通信，严禁修改 `third_party/miniskydive` 子模块。

---

## 2. 目录结构与模块职责边界

桌面端各子模块统一归拢于 `desktop/`（`launcher/`、`app/`、`host/`、`session/`、`service/`、`installer/`），与 `core/`、`agent/`、`server/`、`android/`、`scripts/` 并列；所有构建缓存、编译中间目录（含 Android Gradle / `.cxx`）与发版产物集中输出至 `.gitignore` 排除的 `out/{cache,build,dist}`：

```text
playfast/
├── CMakeLists.txt                # 桌面/服务端根构建（抽离 builtin_server 生成逻辑供桌面与 Android 共用）
├── desktop/                      # Windows 桌面端模块归拢（app/ launcher/ host/ session/ service/ installer/）
├── server/                       # 跨平台信令/中继/账号网关（playfast-server）
├── agent/                        # MiniSkydive C++ 宿主与 Python 桥接/插件（agent/miniskydive/）
│
├── core/
│   ├── CMakeLists.txt            # 按 WIN32 / ANDROID 分支挂载平台后端；Android 控制端不拉入 host_core 与 FFmpeg
│   ├── include/playfast/
│   │   ├── core.h                # 纯 C ABI：扩展通用 native_window 渲染目标与运行期窗口热换绑接口
│   │   ├── agent.h               # MiniSkydive QUIC 隧道 C ABI（桌面与 Android 完全共用）
│   │   ├── builtin_server.h      # 编译期内置默认信令/中继服务器读取接口
│   │   └── server_key.h          # pfk_ 密钥格式校验
│   └── src/
│       ├── decoder.h             # 平台无关硬件解码器抽象（不含任何 D3D11 / Win32 头文件）
│       ├── stream_client.cpp     # 跨平台控制端核心状态机（QUIC+SPAKE2、NAT 打洞/4B 中继热升级、
│       │                         #   拼帧/FEC/NACK/RFI、ABR 排队延迟遥测、Opus 接收缓冲、Agent 隧道）
│       ├── net/
│       │   ├── ...               # 全部跨平台协议与密码学实现
│       │   ├── udp_socket_win.cpp    # Windows Winsock2 + WSASendTo 实现
│       │   └── udp_socket_posix.cpp  # POSIX socket + sendmsg(iovec) + getifaddrs（Android/Linux/macOS 共用）
│       ├── win/                  # Windows 专属采集、硬编硬解（NVENC/NVDEC/AMF/VPL/D3D11VA）、注入、剪贴板与 stream_host
│       └── android/              # Android 纯 NDK 平台后端（禁止出现 JNI / Kotlin 依赖）
│           ├── mediacodec_decoder.h
│           └── mediacodec_decoder.cpp # AMediaCodec 硬解能力掩码探测与 ANativeWindow* 零拷贝硬解输出
│       └── client/               # 纯 C++20 跨端共享控制端逻辑（playfast::client_common，零外链依赖）
│           ├── json_lite.*       # 自包含 RFC 8259 JSON DOM/编解码（含 UTF-16 代理对）
│           ├── sha256.*          # 自包含 FIPS 180-4 SHA-256 流式与 UTF-8 路径文件哈希
│           ├── device_history_core.cpp  # 控制码/指纹/IP/server_key 校验、PF_AUTHENTICATED 解析、LRU 与路由判定
│           ├── update_manifest_core.cpp # 更新源预设、SemVer/日期比较、manifest.json 解析与 APK 扫尾判定
│           └── agent_client_core.cpp    # MiniSkydive 配置清洗、DSML 标签剥离与 AgentProtocolReducer 状态机
│
├── android/                      # 独立 Android Gradle 工程（Android Studio 直接打开此目录）
│   ├── settings.gradle.kts / build.gradle.kts / gradle.properties
│   └── app/
│       ├── build.gradle.kts      # minSdk 30, arm64-v8a, Jetpack Compose, externalNativeBuild 挂载 CMake
│       └── src/main/
│           ├── AndroidManifest.xml
│           ├── cpp/              # Android 应用层 Native 胶水（产物：单一 libplayfast_jni.so）
│           │   ├── CMakeLists.txt        # 反向引入根仓库 core/ 与 agent/，链接 OpenSSL/ngtcp2/Opus 及 mediandk/aaudio
│           │   ├── playfast_jni.cpp      # JNI 桥接（ANativeWindow_fromSurface、会话控制、输入、统计、Agent 隧道）
│           │   ├── playfast_client_jni.cpp # 平台无关 JNI 桥接（纯 jbyteArray UTF-8，同时供宿主机 JVM 单测编译为 playfast_client_jni.dll）
│           │   ├── host_jni/CMakeLists.txt # JVM 单元测试宿主机共享库构建入口
│           │   ├── aaudio_player.*       # AAudio 低延迟播放（回调实时拉取 pf_session_read_audio 48kHz 立体声）
│           │   └── aaudio_mic_capture.*  # AAudio 24kHz 单声道 PCM16 麦克风采集（直推 PF_AGENT_MSG_WS_AUDIO）
│           └── kotlin/com/playfast/android/
│               ├── MainActivity.kt
│               ├── nativebridge/         # PlayfastNative.kt + PlayfastClientNative.kt（类型安全 JNI 封装）
│               ├── data/                 # Keystore 加密凭据 + 委托 C++ 的设备历史/服务器解析/设置/更新清单薄壳
│               ├── agent/                # AgentClient.kt（委托 C++ AgentProtocolReducer 的薄壳）
│               └── ui/
│                   ├── theme/            # 视觉主题与组件样式
│                   ├── home/             # 首页（9 位分组控制码 / IP 直连切换、我的设备列表、设置页）
│                   ├── session/          # 会话页（SurfaceView 视频画布、远端彩色光标层、触控手势引擎、悬浮办公快捷键栏）
│                   └── agent/            # AI 语音悬浮胶囊、实时字幕回复卡片、AI 虚拟光标与点击波纹层
│
├── scripts/
│   ├── check-all.ps1 / check-win.ps1     # 双端联合编译与单测门禁脚本
│   ├── gen_ui_theme.py                   # UI 设计令牌跨端代码生成器
│   └── packaging/
│       ├── release.ps1                   # 全平台统一打包发布总控入口（合并输出 out/dist/<Version>/manifest.json）
│       ├── windows/release_windows.ps1   # Windows 双形态主包与 AI/语音数据包构建脚本
│       ├── android/release_android.ps1   # Android 依赖构建、双门禁审计（ELF + apksigner）与签名 APK 打包脚本
│       └── server/release_server.ps1     # Linux Server 双架构静态二进制构建打包脚本
│
└── out/                          # 全仓唯一构建输出目录（.gitignore 排除：cache/ build/ dist/）
```

### 跨层职责速查表

| 功能点 | 必须放置的位置 | 禁止事项 |
|---|---|---|
| QUIC / SPAKE2 / 打洞 / 4B 中继 / FEC / RFI / Opus 解码缓冲 | `core/src/` + `core/src/net/` | 禁止在 `android/` 里另写一套网络或协议逻辑 |
| AI 协议状态机与配置清洗、设备历史与路由决策、控制码/指纹/`server_key` 校验、更新清单解析与 SHA-256 | `core/src/client/`（`playfast::client_common`） | 禁止在 `desktop/app/`（Qt）或 `android/`（Kotlin）另写或分叉同类逻辑 |
| `AMediaCodec` 硬解配置、NAL/OBU 喂帧、`ANativeWindow` 释放送显 | `core/src/android/` | 禁止在此层使用 `JNIEnv*` 或回调 Kotlin 方法 |
| `Surface` 转 `ANativeWindow*`、`AAudio` 播放与麦克风设备流、JNI 导出 | `android/app/src/main/cpp/` | 禁止在 `AAudio` 实时音频线程做 JNI 反射、阻塞锁或堆分配；任意 UTF-8 文本/JSON 跨 JNI 必须走 `jbyteArray`（禁用 `NewStringUTF` 防 4 字节 Emoji CheckJNI 崩溃） |
| 触控状态机、软键盘/中文粘贴、Keystore 加密存储、UI 与前后台生命周期 | `android/app/src/main/kotlin/` | 禁止明文落盘配对码或 `server.key` |

---

## 3. `core` 跨平台解耦与 C ABI 契约细则

1. **`DecodedFrame` 与渲染目标去 D3D11 绑定**：
   - `core/src/decoder.h` 不得包含 `win/d3d11_util.h`；帧句柄统一使用平台不透明指针，新增 `PF_FRAME_FORMAT_ANDROID_SURFACE` 标识帧已由解码器零拷贝提交给绑定的 `ANativeWindow*`。
   - `pf_session_config` 保持对桌面端 `d3d11_device` 字段的二进制与源码兼容，同时扩展原生窗口句柄字段供 Android 传入 `ANativeWindow*`。
2. **`Surface` 运行期热换绑（旋转屏幕 / 切后台看验证码不断连）**：
   - Android `SurfaceView` 在横竖屏旋转、分屏或短暂切后台（例如复制 2FA 验证码）时会销毁并重建底层 `Surface`。
   - `core.h` 提供 `pf_session_set_native_window(pf_session *session, void *native_window)`：
     - 当传入新 `ANativeWindow*` 时，优先通过 `AMediaCodec_setOutputSurface()` 原地换绑（若芯片组不支持原地换绑则标记在下一关键帧安全重建 `AMediaCodec` 并立即请求恢复帧/关键帧）；
     - 当 `Surface` 销毁传入 `NULL` 时，保持 QUIC 控制面心跳与会话存活，暂停向 `Surface` 送显（丢弃或排空待显帧防止积压爆队列），回到前台绑回新 `Surface` 后秒级恢复画面，**严禁因 `Surface` 生命周期变化直接销毁重连 `pf_session`**。
3. **POSIX 套接字实现要点（`udp_socket_posix.cpp`）**：
   - `send_to_prefix4()` 必须基于 `sendmsg()` + 2 项 `struct iovec`（4B 中继头 + 密文载荷）零拷贝发送，不得分配临时拼接缓冲区。
   - `enumerate_local_ipv4_candidates()` 基于 Android Bionic `<ifaddrs.h>`（`getifaddrs`）实现，仅收集 `AF_INET`、`IFF_UP`、非 `IFF_LOOPBACK` 的活动网卡地址（过滤 `tun`/`ppp`/`dummy` 等无效接口）。

---

## 4. 音视频、触控办公与 AI 语音交互规范

### 4.1 视频硬解与色度协商
- **低延迟参数**：配置 `AMediaFormat` 时必须开启 `AMEDIACODEC_KEY_LOW_LATENCY = 1`（API 30+）与 `AMEDIACODEC_KEY_PRIORITY = 0`（实时优先级），禁止额外引入多帧重排缓冲。
- **4:2:0 能力上报**：移动 SoC 普遍不支持硬件 YUV 4:4:4 解码；Android 控制端仅按真实硬件探测结果上报 `PF_FORMAT_BIT_H264`、`PF_FORMAT_BIT_HEVC`、`PF_FORMAT_BIT_AV1`（4:2:0 位），不上报 `*_444` 位。被控端默认或开启 `PF_CHROMA_444` 软偏好时会自动协商为硬件 4:2:0（AV1 > HEVC > H.264）；被控端若锁定 `PF_CHROMA_444_STRICT` 则按规范报错 `PF_ERR_UNSUPPORTED`。
- **视口分辨率联动**：根据 `SurfaceView` 物理像素尺寸（及用户放大检视状态）调用 `pf_session_set_view_size()`，触发被控端动态等比缩放编码分辨率，节约蜂窝流量与手机发热。

### 4.2 低延迟音频（`AAudio`）
- **系统声音播放**：固定 48 kHz、立体声、`AAUDIO_FORMAT_PCM_FLOAT`、`AAUDIO_PERFORMANCE_MODE_LOW_LATENCY`，回调直接调用 `pf_session_read_audio()`；遇到 `AAUDIO_ERROR_DISCONNECTED`（蓝牙/耳机切换）须在后台工作线程安全关闭并重建音频流。
- **AI 语音麦克风采集**：仅在用户开启语音控制且授予 `RECORD_AUDIO` 权限期间打开采集流，固定 **24 kHz、单声道、有符号 `PCM_I16` 小端**，按帧封装为 `PF_AGENT_MSG_WS_AUDIO (2)` 经 `pf_session_agent_send()` 发送；关闭语音或退出会话立即释放麦克风。

### 4.3 移动办公触控、光标与键盘规范
- **视频层与远端光标层分离**：视频必须用 `SurfaceView`（禁止用 `TextureView`，避免退化为 GPU 纹理拷贝合成并多加 1~2 帧延迟）；在其上方叠加轻量透明 Canvas，消费 `pf_session_poll_cursor()` 绘制远端彩色光标位图并对齐 `hotspot_x / hotspot_y`。当 `pf_cursor_shape.relative_mode != 0` 或外接蓝牙/USB 鼠标启用 `requestPointerCapture` 时，自动切换发送 `pf_session_send_pointer_relative()`。
- **双触控模式 + 本地无级缩放**：
  - **触控板相对模式（默认）**：单指滑动带加速度相对移动远端光标（手指不遮挡小图标/代码行）、单指轻点左键、双指轻点右键、长按短震反馈后拖拽为左键拖选/拖窗、双指滑动为平滑滚轮。
  - **直触绝对模式（可一键切换）**：单指点按直接映射远端坐标左键点击、长按右键。
  - **双指捏合缩放**：两种模式下均支持双指捏合在本地无级放大与平移画面视口，方便在手机小屏上阅读高分屏终端与代码。
- **默认零遮挡悬浮层（C3 整体质感 + C1 `2×4` 网格菜单）**：
  - 平时仅保留顶部居中无框悬浮状态文字（延迟三色圆点 / 连接方式 / 编码 / 分辨率 / 帧率，菜单展开时平滑淡出）、左上可 2D 拖动的悬浮毛玻璃菜单圆球，以及（当用户已配置 AI 参数时）左侧可 2D 拖动的悬浮毛玻璃 AI 圆球；远端任务栏与窗口右上角关闭按钮保持 100% 零遮挡。
  - 菜单圆球原地灵动舒展为大圆角毛玻璃 `2×4` 网格面板（触控板/直触、键盘、屏选择/缩放、1:1、声音/静音、组合快捷键、中继热切、断开二次确认），顶栏内嵌编码徽标与剪贴板推拉小图标；AI 球支持长按按住说话（`input.audio.end` + `AAudio` 尾音排空）、松开发送，短按原地舒展为单行毛玻璃输入胶囊。
  - **按需悬浮软键盘与中英文双通道输入**：仅在点击“键盘”时在输入法正上方悬浮弹出圆角毛玻璃修饰键条（Sticky `Ctrl`、`Alt`、`Shift`、`Win` 及 `Esc`、`Tab`、`⌫`、`Del`、`↵`、方向键）与单行输入胶囊；ASCII 字符与组合快捷键统一映射为 **USB HID Usage Page `0x07` 扫描码**调用 `pf_session_send_key()`；手机拼音/语音输入法输入的**整句中文或非 ASCII 文本**通过 `pf_session_send_clipboard_text()`（配合可选粘贴快捷键）上屏。
- **Android 10+ 剪贴板规则**：遵循 Android 窗口焦点剪贴板访问限制，仅在会话页处于前台焦点时执行防回声剪贴板读取同步，并在悬浮栏提供显式“推送/拉取剪贴板”按钮。

### 4.4 MiniSkydive AI 语音控屏集成
- 控制端协议与状态机严格对齐桌面端 [app/AgentController.h](../app/AgentController.h)：
  - 连接建立后监听 `PF_AGENT_MSG_HOST_STATUS (5)`，仅当被控电脑上报 `available: true` 时展示 AI 语音/指令悬浮胶囊；
  - 支持实时语音（Live 模式）与文本指令发送、一键急停（对应 `Escape` / `stopTask`）、实时回复字幕卡片，以及在远端画面归一化坐标（`0..1`）上叠加 AI 虚拟光标与点击波纹。

---

## 5. 安全存储、构建与验证准则

1. **账密会话加密、裸 IP TLS 1.3 公钥钉扎与同号零知识免密直控**：
   - 客户端已淘汰手工 `server.key`（`pfk_...`）输入，改为填写自建服务器地址（或粘贴后台带指纹邀请接入串 `host:36881#fp=<16hex>&inv=<code>`）进行 **账号登录 / 注册**。
   - 严禁将历史设备的 8 位配对码（`access_code`）、账号会话凭据（`session_token` / `signal_token`）或本地派生的零知识密钥（`account_e2ee_key_hex`）明文存入磁盘或打印进 Logcat；全部使用 **Android Keystore（AES-256-GCM）** 加密保存。
   - **裸 IP 防中间人（SSH 式 TOFU + 指纹变更硬阻断）**：`core/src/net/server_https_client` 在发送任何 HTTP 凭据字节前提取 TLS 1.3 证书 64 位 SPKI SHA-256 指纹；首次裸 IP 连接自动钉扎（或按接入串 `#fp=` 首包校验），后续指纹一旦变化立即硬阻断并展示安全告警横幅，需用户显式点击「确认是管理员更换证书，信任并继续」方可更新钉扎。
   - **同服同号免密直控 vs 同服异号配对隔离**：登录账号后后台协程通过 `GET /api/v1/devices/mine` 长轮询实时发现同账号新绑定及冷启动上线主机，并在本地用 `account_e2ee_key` 解封出 32 位专属 `owner_secret`（`pfo_...`），在「我的设备」展示在线状态圆点并支持一键免配对端到端加密直控；同服异号仍须提供 9 位控制码 + 8 位配对码完成 SPAKE2 校验。编译期仅保留可选默认服务器地址 `-DPF_DEFAULT_SERVER_ADDRESS`。
   - **正式签名与更新安全门禁**：正式 Release Keystore 保存于独立私有仓库（本地 `.signing/`，主仓库 `.gitignore` 严格排除）；`scripts/packaging/android/release_android.ps1` 通过 `apksigner` 强校验并在 `-Publish` / `-RequireReleaseSigning` 下拦截 Debug 签名。端内更新仅从统一 `manifest.json` 的 `packages["android-arm64"]` 读取元数据，流式下载强制校验 64 位 SHA-256，校验失败或取消立即删除 `.part` 临时文件，再通过 `FileProvider` 调起系统安装器。
2. **双端联合回归要求**：
   - 凡涉及 `core/` 公共层（`core.h`、`decoder.h`、`stream_client.cpp`、`core/src/net/*`、`core/CMakeLists.txt`）、`core/src/client/` 共享控制端逻辑或跨端 UI/设置的改动，提交前**必须运行 `.\scripts\check-all.ps1`**（串联 Windows `scripts\check-win.ps1` 含 `client_common_test` / `home_page_test` 与 Android `:app:testDebugUnitTest` 含宿主机 JNI + `UiParityContractTest` 双向契约校验）；涉及视频/音频/JNI 改动时，还需额外验证 Android NDK `arm64-v8a` 构建与真机/模拟器连通测试。

---

## 6. 分阶段演进里程碑

- **A1 — `core` 跨平台解耦与桌面零回归**：解耦 `decoder.h`、上浮 `stream_client.cpp`、实装 `udp_socket_posix.cpp`、扩展 `core.h` 原生窗口热换绑接口，Windows `ctest` 全绿。
- **A2 — Android NDK 构建链路与硬解/音频最小闭环**：就位 `android/` Gradle + CMake + vcpkg `arm64-android`（产出 `arm64-v8a`，OpenSSL / ngtcp2 / Opus），实装 `AMediaCodec` 纯硬解直出 `SurfaceView` 与 `AAudio` 播放，打通局域网 IP 直连与 9 位控制码 P2P / 4B 中继音画串流。
- **A3 — Compose 办公 UI 与触控/键盘完整体验**：完成首页/我的设备（Keystore 加密 + 指纹钉扎）/设置页、远端彩色光标层、触控板/直触手势与双指无级缩放、Sticky 修饰键栏与中文输入上屏、多显示器切换及横竖屏/切后台不断连。
- **A4 — MiniSkydive AI 语音控屏与移动弱网打磨**：接入 `AAudio` 24 kHz 麦克风上行与 AI 悬浮胶囊/虚拟光标字幕层，完善 Wi-Fi ↔ 蜂窝网络切换恢复与功耗优化。

---

## 7. 跨端统一设计语言与功能平台开关矩阵（Route 3 契约）

桌面端（Qt 6 Quick QML）与 Android 端（Jetpack Compose）采用**「逻辑同源 + 原生薄壳」**策略：视觉规范、品牌标识、核心文案与功能结构共用同一套契约，仅按平台能力开关差异化裁剪，严禁各自演进出两套设计语言。

### 7.1 统一 Design Tokens（深色 / 浅色 / 跟随系统）

> 机器可读契约真源位于 [docs/ui-contract.json](ui-contract.json)，由 Windows `client_common_test` 与 Android `UiParityContractTest.kt` 双向自动校验。

| Token | 深色模式（Dark） | 浅色模式（Light） | 用途 |
|---|---|---|---|
| `bg` / `sidebarBg` | `#0A0A0C` | `#F5F6F8` / `#EFEFF4` | 页面背景与设置页侧边栏 |
| `panel` | `#19191C` | `#FFFFFF` | 主卡片、弹窗、工具栏底色 |
| `inset` | `#202024` | `#F6F7FA` | 嵌套区、次级容器、设备图标底 |
| `well` | `#131315` | `#F1F3F7` | 输入框凹槽、分段控件底槽 |
| `line` | `#303036` | `#DCE0E6` | 1 px 分割线与卡片描边 |
| `ink` | `#F2F3F6` | `#20252D` | 主标题与正文文字 |
| `muted` | `#A7A9B4` | `#5D6572` | 辅助说明与占位符 |
| `accent` | `#0A84FF` | `#007AFF` | 品牌主强调色（按钮、选中态、焦点框） |
| `onAccent` | `#FFFFFF` | `#FFFFFF` | 强调色底上的文字与图标 |
| `success` | `#67DA96` | `#167642` | 在线、低延迟（`< 30 ms`）、成功提示 |
| `caution` | `#F5C542` | `#9A6700` | 中延迟（`30–79 ms`）、待配置提示 |
| `warning` | `#FFAB9B` | `#AC392D` | 错误提示与校验告警 |
| `dangerFill` / `dangerInk` | `#CF3D32` / `#FF7B72` | `#C9372C` / `#C6372C` | 高延迟（`>= 80 ms`）、删除/断开危险按钮 |

- **品牌资产与图标同源**：桌面 `assets/ios_icon_1024.png`、`CustomTitleBar.qml` 单路径 `playfast` 矢量字标与 `HomeIcon.qml` 平台图标（`windows`、`macos`、`android`、`ios`、`device`）在 Android 端以同一 SVG Path / PNG 资源渲染。
- **核心术语统一**：首页统一使用 `远程控制` / `远控伙伴设备` / `伙伴的控制码` / `伙伴的配对码` / `IP 直连` / `连接` / `我的设备` / `上次连接`。

### 7.2 平台能力开关（`PlatformCapabilities`）

| 开关 | Desktop Windows | Android Controller | 说明 |
|---|---|---|---|
| `supportsHostRole` | `true` | `false` | 控制首页「本机」被控卡片与「被控端共享权限」设置组 |
| `isTouchDevice` | `false` | `true` | 切换底部触控板/直触/Sticky 修饰键栏与触控手势说明 |
| `supportsLocalAiPackages` | `true` | `false` | 控制被控端本机 AI Core / 离线语音包下载器 |
| `supportsWindowsService` | `true` | `false` | 控制「系统服务」Tab（`PlayfastService` / UIPI） |
| `supportsSystemKeyGrab` | `true` | `false` | 控制 `Win / Alt+Tab / Alt+F4` 系统键锁定开关与快捷键 |
| `supportsLocalPlaybookFile` | `true` | `false` | 控制桌面设置页直接用系统编辑器打开本机 `agent_playbook.json` 记忆文件 |
| `supportsDesktopFileDrop` | `true` | `false` | 控制桌面端 PNG 剪贴板双向同步、OLE 延迟渲染 `Ctrl+C/V` 传文件与窗口拖拽传文件 |

### 7.3 桌面端 ↔ Android 全量 UI 功能核对表

今后每次在桌面端 `app/` 或移动端 `android/` 新增或修改 UI 功能、设置项或核心文案，**同一任务内必须对照下表与 [docs/ui-contract.json](ui-contract.json) 双向同步更新两端**（平台专有项须在 `PlatformCapabilities` 显式挂接开关）：

| 模块 | 桌面端入口 | Android 端状态与处理 |
|---|---|---|
| 首页 — 本机被控卡片 | `HomePage.qml` | 由 `supportsHostRole=false` 隐藏 |
| 首页 — 远控伙伴设备（控制码/IP直连/配对码显隐） | `HomePage.qml` | 已对齐（统一术语与视觉） |
| 首页 — 我的设备（同账号实时在线圆点与一键免密直控/异号历史设备/本地加密远程解锁密码/解绑与删除二次确认） | `HomePage.qml` | 已对齐（含长轮询实时上线感知、`pfo_...` 免配对直控、Keystore 加密远程解锁弹窗与 `PlatformGlyphIcon`） |
| 设置 — `显示`（跟随系统 / 浅色 / 深色 + 预览卡 + 默认远程分辨率模式 + 默认码率 ABR/固定/滑块） | `SettingsPage.qml` | 已对齐（全屏自适应多 Tab 设置页） |
| 设置 — `控制`（默认触控模式/默认静音/手势说明） | `SettingsPage.qml` | 按 `isTouchDevice=true` 适配 |
| 设置 — `网络`（服务器账号登录与注册切换/带指纹邀请接入串自动解析/已登录卡片与在线设备计数/TLS 指纹变更硬阻断与信任恢复横幅/退出登录/强制 4B 中继开关） | `SettingsPage.qml` | 已对齐（共用 `core/src/net/server_account_client` 与 `core/src/client/server_auth_core`） |
| 设置 — `AI 助手`（多渠道模型池/拉取 `/models`/快慢异构双脑与思考档位/上下文窗口上限（默认 128K，支持 64K/128K/200K/256K 快捷档与 16–1024K 自定义）/持久经验手册开关与清空及桌面 `打开记忆文件`/ASR/截图质量/叠加开关/桌面全局 AI 悬浮条常驻置顶与被远控强制禁唤起） | `AgentSettingsPanel.qml` | 已对齐（Keystore 按渠道加密密钥，隐藏 `supportsLocalAiPackages`、`supportsLocalPlaybookFile` 与桌面本机悬浮条/全局热键 `Ctrl+Alt+Space`） |
| 设置 — `系统服务` | `SettingsPage.qml` | 由 `supportsWindowsService=false` 隐藏 |
| 设置 — `关于`（图标字标/版本/手动检查更新/多源切换/硬解组件/安全传输/开源许可） | `SettingsPage.qml` | 已对齐（`AppUpdateManager.kt` + `FileProvider` SHA-256 校验安装） |
| 会话 — 延迟三色圆点（`<30ms`/`<80ms`/`>=80ms`） | `RemoteToolbar.qml` | 已对齐 |
| 会话 — 分辨率热切（原生物理/自适应/上限档位 + 远端系统物理分辨率切换与断连自动恢复） | `RemoteToolbar.qml` | 已对齐（悬浮菜单内联分辨率面板） |
| 会话 — 码率热切（ABR 自适应上限 / 固定码率 + 画质预设 + 2~100 Mbps 滑块，零 IDR 生效） | `RemoteToolbar.qml` | 已对齐（悬浮菜单内联码率面板） |
| 会话 — 连接方式热切（`P2P直连` ↔ `强制中继` / `切回直连`） | `RemoteToolbar.qml` | 已对齐（含 `PF_ERR_BUSY` 重试切换） |
| 会话 — 多屏切换（含 `主屏` 标记）& 硬解格式切换 | `RemoteToolbar.qml` | 已对齐 |
| 会话 — `1:1` 像素缩放切换 | `RemoteToolbar.qml` | 已对齐 |
| 会话 — 被控端 100% 纯黑隐私屏（`WDA_EXCLUDEFROMCAPTURE` 零采集污染 + 断连/3s 心跳/被控端 `Ctrl+Alt+P` 物理逃生） | `RemoteToolbar.qml` | 已对齐（悬浮菜单顶栏图标、快捷芯片与顶部状态标记） |
| 会话 — 剪贴板 PNG 图片双向同步、`Ctrl+C/V` 虚拟文件延迟拉取与窗口拖拽传文件（QUIC 独立单向流零阻塞） | `RemoteToolbar.qml` / `Main.qml` | 由 `supportsDesktopFileDrop=false` 标记为桌面端专有（Android 端保留防回声文本剪贴板推拉） |
| 会话 — 断开连接二次确认弹窗 | `CloseRemoteDialog.qml` | 已对齐（右上角 `✕` 与系统返回键均触发） |
| AI — 悬浮球/胶囊、快慢脑切换、经验自学习一键撤销轻提示、任务历史与会话内模型设置 | `AgentFloatingWindow.qml` | 已对齐（零常驻遮挡 + C3 灵动毛玻璃 + AI 球长按说话/短按单行胶囊 + 经验撤销胶囊 + 底部点击穿透羽化字幕） |
| 会话 — 悬浮圆角毛玻璃菜单（C3 原地舒展 + C1 `2×4` 网格） | `RemoteToolbar.qml` | 已对齐（顶部无框状态自动淡出、按需悬浮键盘修饰条、零遮挡任务栏与窗口控制区） |
| AI — 完整任务历史弹窗（清空已完成/停止/重跑） | `AgentHistoryWindow.qml` | 已对齐（`AgentHistoryDialog`） |
