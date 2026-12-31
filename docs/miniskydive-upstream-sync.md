# MiniSkydive 外部拓展边界与上游同步细则（SOP）

本文件记录 Git 子模块 `third_party/miniskydive`（直接跟踪官方上游 `https://github.com/MiG-NJU/MiniSkydive.git`，不维护 Fork 分支）的**只读红线**、主仓库外部插件拓展边界与同步官方上游版本流程。

> **最高红线（强制审批）**：
> `third_party/miniskydive` **严格保持与官方上游一致且只读**。**未经用户明确同意，严禁以任何理由修改 `third_party/miniskydive` 内的任何文件或在子模块中创建 Commit。**
> 所有桥接、协议适配与 Agent 能力增强一律通过主仓库 `integrations/miniskydive/` 与 `agent/` 无侵入实现。

---

## 一、代码职责边界

1. **主仓库 `integrations/miniskydive/` 与 `agent/`（唯一默认开发位置）**：
   - **远控薄桥接逻辑**（`host_bridge.py` + `agent/`）：匿名管道二进制帧收发、`PlayfastService`（`SYSTEM`）`SendInput` 代理注入、控制端叠加层全屏坐标回传、断线清空内存凭据、离线语音数据包目录挂载。
   - **外部无侵入拓展插件**（`integrations/miniskydive/plugins/`）：`roi_zoom.py`（1:1 局部高清放大）、`goal_supervisor.py`（持续目标监督）、`runtime_guards.py`（运行循环守护与步骤预算）、`win_desktop.py`（Windows 桌面进程解耦、鼠标轨迹与 `Esc` 门控等）。所有拓展随主程序轻量 `bridge/` 分发，无需修改上游或重下 `ai-core`。
2. **子模块 `third_party/miniskydive`（官方上游只读）**：
   - 直接锁定官方 `https://github.com/MiG-NJU/MiniSkydive.git` 的指定 Commit（`0` 定制改动），不维护 Fork 或定制分支。

---

## 二、克隆与子模块初始化

```powershell
git submodule sync --recursive
git submodule update --init --recursive
```

---

## 三、同步官方上游更新 SOP

### Step 1：拉取并审计上游变更范围

```powershell
git -C third_party/miniskydive fetch origin
git -C third_party/miniskydive log --oneline HEAD..origin/main
git -C third_party/miniskydive diff --stat HEAD..origin/main
```

重点审查以下文件：
- `src/skydive_agent/api/server.py`、`src/skydive_agent/config.py`（`/v1/config` 与配置项增删）
- `src/skydive_agent/api/skydive_session.py`、`src/skydive_agent/api/console_ui.py`（WebSocket 事件、`computer.commands`、`computer.label.updated` 状态语义）
- `src/skydive_agent/actions/windows_executor.py`（`SendInput`、点击时序、UIPI 检查、`display_mismatch` 校验）
- `src/skydive_agent/actions/parser.py`（动作语法与 DSML 解析）
- `src/skydive_agent/agent/prompts.py`、`runtime.py`、`context/memory.py`（提示词模板、循环终止条件、标注与上下文记忆）
- `windows/miniskydive_win.py`（官方 Windows 宿主参考实现）
- `pyproject.toml`（Python 依赖增减）

### Step 2：切换子模块指针

```powershell
git -C third_party/miniskydive checkout <target_commit>
```

### Step 3：核对控制端 UI、桥接层与外部插件锚点

1. **共享控制端逻辑与双端 UI 壳**（`core/src/client/agent_client_core.cpp`、`app/Agent*`、`android/.../agent/`）：
   - `/v1/config` 新增用户可配字段或 WebSocket 事件语义变化时，**统一在 `core/src/client/` 改并双向同步桌面与 Android UI**（注意 `busy()` 须同时判定 `m_statusLabel` 与 `m_statusDetail`，附属窗口不得添加全局 `Qt.WindowStaysOnTopHint`）。
2. **被控端桥接层与插件**（`integrations/miniskydive/host_bridge.py` & `plugins/`）：
   - 对照 `windows/miniskydive_win.py` 核对帧序号映射与新事件转发；
   - 核对 `win_desktop.py` 的 `--host-input-proxy`、`open_app` 委派与上游 `WindowsExecutor` 签名兼容；
   - 核对 `roi_zoom.py`、`runtime_guards.py`、`goal_supervisor.py` 所挂载的上游符号与提示词锚点（若上游未来已原生实现其中某项能力，评估下线对应外部插件以减少维护面）；
   - 核对 `--voice-pack` 与 `packaging/windows/release_windows.ps1` 的依赖裁剪规则未误伤新增依赖。

### Step 4：全量回归验证

```powershell
# 1. 双端共享逻辑与 UI 联检门禁
.\build\check-all.ps1

# 2. 桥接层与外部插件闭环测试
third_party\miniskydive\.venv\Scripts\python.exe tests\test_host_bridge.py

# 3. 确认子模块干净无改动
git -C third_party/miniskydive status --short
```
