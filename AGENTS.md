# AGENTS.md — Playfast 开发指南

仅保留核心架构红线与文档入口；设计细节与 SOP 见下方细则。

## 架构红线

1. **动态角色与 Qt LGPLv3**：唯一入口 `playfast.exe` 动态加载 `playfast_{ui,host,session,service,service_worker}`；`host`/`service` 禁 Qt/SDL，`session` 禁 Qt；`playfast_ui` 仅动态链接 `Qt6::Quick` / `Qt6::QuickControls2`，禁 `Qt6::Widgets` 与静态 Qt。
2. **`third_party/miniskydive` 只读（严格跟踪官方上游，改子模块须审批）**：默认只读且直接跟踪官方 `MiG-NJU/MiniSkydive`，桥接、代理与 Agent 拓展一律在主仓库 `integrations/miniskydive/`（平台操作须经 OS 级接口抽象，细则见 [miniskydive-upstream-sync.md](docs/miniskydive-upstream-sync.md)）与 `agent/` 无侵入实现；**未经用户明确批准，严禁修改子模块内任何文件或提交**。
3. **安全与权限边界**：`PlayfastService`（`SYSTEM`）拉起 MiniSkydive 须 `WTSQueryUserToken` 降权，**严禁以 `SYSTEM` 运行 Python/`bash`**；管理员窗口 UIPI 走 `agent/miniskydive_host_win.cpp` 私有帧 `7`/`8` 代理 `SendInput`，严禁入 QUIC。
4. **Windows 双形态与数据包**：安装版默认启 `PlayfastService` 并写 `.playfast_manifest`；携带版首次引导授权并持久化；AI Core 与离线语音包为独立纯数据包，主包仅内嵌轻量 `bridge/` 热加载。
5. **跨平台 `core` 与 Android 边界**：`core/src/` 与 `core/src/net/` 保持纯跨平台 C++20（禁 Win32/D3D11/JNI）；Android 仅用 NDK `AMediaCodec` 纯硬解零拷贝直出 `SurfaceView`（禁软解），仅静态链 `OpenSSL`/`ngtcp2`/`Opus`（禁 Qt/SDL3/FFmpeg）；`android/` 独立构建，禁干扰桌面根 CMake。
6. **双端同源与 UI 双向同步**：
   - 控制端共享逻辑（AI 协议与配置、设备历史/路由、校验、更新清单与 SHA-256）**只允许改 `core/src/client/`**（补 `tests/client_common_test.cpp`），严禁在 `app/` 或 `android/` 双写；JNI 传文本/JSON 统一走 UTF-8 `jbyteArray`（禁 `NewStringUTF`）。
   - 改动 `app/` 或 `android/` 的 UI/设置/Tokens/术语，**同一任务内必须双向同步另一端**并对齐 `docs/ui-contract.json`；平台专有项须显式挂接 `PlatformCapabilities` 并同步 `docs/android-architecture.md` §7.3。
7. **双端联检门禁**：涉及 `core/src/client/` 或跨端 UI 的改动，完成前必须跑通 `build\check-all.ps1`。
8. **UI 设计系统单一真源**：颜色、玻璃、圆角、间距、字号、动效只允许在 `docs/ui-contract.json` 修改，并经 `tools/gen_ui_theme.py` 生成两端主题（生成物提交入库，禁手改）；页面禁止硬编码样式、只能使用 `Pf*` 组件；会话画面之上与视频同窗口叠加的玻璃一律 `overlay` 模式（禁止模糊）；独立顶层浮窗（如 AI 悬浮条）可用系统级背景模糊（Windows DWM 亚克力 / Android 12+ 跨窗口模糊），不支持时回退 `overlay`；界面文案须克制，禁冗余描述、括注、重复副标题、内部实现术语与 Emoji。细则见 [design-system.md](docs/design-system.md)。（过渡期：生成脚本与组件库落地前，新增或修改样式须先写入 `ui-contract.json` 再手工同步两端主题，禁止在页面新增硬编码样式。）

## 细则索引

- [Android 控制端架构与开发细则](docs/android-architecture.md)
- [跨端 UI 令牌与能力契约真源](docs/ui-contract.json)
- [液态玻璃 UI 设计系统规范](docs/design-system.md)（含 [C 方案全套参考原型](docs/design/playfast_c_full_prototype.html)）
- [`third_party/miniskydive` 外部拓展与上游同步 SOP](docs/miniskydive-upstream-sync.md)
- [技术方案与架构设计](docs/design.md)
- [打包发布与里程碑记录](docs/roadmap.md)
- [内存与显存优化说明](docs/memory-optimization.md)
