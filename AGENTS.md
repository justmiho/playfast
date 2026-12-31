# AGENTS.md — Playfast 开发指南

本文件记录核心架构红线与关键工作流文档入口，供人类开发者与 AI Agent 协作遵循。

## 架构红线

1. **单可执行文件 + 动态角色模块**：唯一用户入口为 `playfast.exe`，按子命令动态加载 `playfast_ui`、`playfast_host`、`playfast_session`、`playfast_service`、`playfast_service_worker`。角色间禁止越界依赖（`host` / `service` 严禁依赖 Qt/SDL，`session` 严禁依赖 Qt）。
2. **Qt LGPLv3 合规**：`playfast_ui` 仅动态链接 LGPL Qt 6 模块（`Qt6::Quick`、`Qt6::QuickControls2`），禁止引入 `Qt6::Widgets` 或静态链接 Qt。
3. **上游 `third_party/miniskydive` 只读**：禁止直接修改子模块内源码；Playfast 专属集成、协议适配与扩展统一维护在 `integrations/miniskydive/host_bridge.py` 与 `agent/` 中。
4. **安全与权限边界**：
   - `PlayfastService`（`NT AUTHORITY\SYSTEM`）启动 MiniSkydive 时，Python 必须经 `WTSQueryUserToken` 降权回普通交互用户，**严禁以 `LOCAL SYSTEM` 运行 Python 或 `bash` 工具**。
   - 穿透管理员窗口 UIPI 统一走 `agent/miniskydive_host_win.cpp` 的私有管道 `msg_host_input_inject (7)` / `msg_host_input_result (8)` 代理 `SendInput`（该两类帧严禁进入 QUIC 网络隧道）。
5. **Windows 双形态与数据包解耦**：
   - **安装版**（原生 `installer/` → `playfast-setup.exe`）：默认注册并启动 `PlayfastService`，写入 `.playfast_manifest` 并预建可写的 `%ProgramData%\playfast\packages`。
   - **绿色携带版**（`portable.zip`）：无 `.playfast_manifest`，首次运行弹出 `ServiceGuideDialog.qml` 引导授权并持久化记忆。
   - **AI Core 与离线语音包**：独立纯数据包（`.zip` + `manifest.json`），主包仅内嵌 32 KB `bridge/host_bridge.py`，运行时按 `<exe_dir>\packages\` → `%ProgramData%\playfast\packages\` → `%LOCALAPPDATA%\playfast\packages\` 自动发现并热加载。

## 细则与文档索引

- **升级上游 `third_party/miniskydive` 细则（SOP）**：[docs/miniskydive-upstream-sync.md](docs/miniskydive-upstream-sync.md)
- **技术方案与架构设计**：[docs/design.md](docs/design.md)
- **打包发布与里程碑记录**：[docs/roadmap.md](docs/roadmap.md)
- **内存与显存优化说明**：[docs/memory-optimization.md](docs/memory-optimization.md)
