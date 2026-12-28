# playfast 代码审核与功能测试报告（2026-12-25）

- 审核范围：当前工作区源码，重点覆盖 2026-12-25 上午新改动（视口自适应编码分辨率、FPS/3D 相对鼠标、UIPI/管理员窗口检测、托盘图标、UI 单实例）以及 2026-12-22 桌面首页、12-23 STUN、12-24 内存优化等近期改动。
- 测试环境：Windows 11 Pro 10.0.26300，i7-13620H（6 核 12 线程），Intel UHD Graphics（本机仅核显，无 NVIDIA/AMD 独显），MSVC 2022 Build Tools 14.44，CMake 3.30 + Ninja，Qt 6.12.1，vcpkg manifest（`C:\lzy\vcpkg`）。测试期间后台运行 hyperConnect、rustdesk、WXWork、codex 等进程，CPU 采样 2.8%–10%，性能基准结果受环境影响。
- 构建目录：`build/dev`（Debug）与 `build/dev-release`（RelWithDebInfo）。
- 本次未修改任何产品源码；未终止用户正在运行的 `playfast.exe`；未改动 `C:\lzy\vcpkg`。

## 1. 结论摘要

| 等级 | 数量 | 说明 |
|---|---|---|
| 高（High） | 1 | VPL HEVC 4:4:4 解码器把 `MFX_WRN_VIDEO_PARAM_CHANGED (3)` 当致命错误，真实采集移动画面下 4:4:4 回环必失败 |
| 中（Medium） | 7 | 输入注入无范围 clamp、UIPI/完整性检测降级分支、相对鼠标启发式误判风险、相对鼠标本地控制细节、AYUV 降采样 16-tap 上限、relay-bench 退出码与性能数字差距、roadmap 未同步 |
| 低（Low） | 5 | `build/dev` 代码页 stale object（本次已修复）、QML qrc 测试警告、4:4:4/新路径测试覆盖缺口、服务目录 DACL、新功能边界/日志细节 |
| 通过项 | — | 18/18 ctest（Debug/Release 各一轮）、48/48 QML、two_process A–H、launcher、net_sim 8 组、WAN 审计、UI 单实例、延迟加载/打包核验等 |

整体：除 H-1 外，本次改动（自适应分辨率、相对鼠标、UIPI 检测、托盘图标、UI 单实例、服务轮询重构）静态审核未发现阻塞性缺陷；H-1 属于 12-24 之前就存在的 `VplDecoder` 健壮性缺陷，但直接影响 4:4:4 功能，建议优先修复。

## 2. 缺陷与风险清单

### 高（High）

#### H-1 `core/src/win/vpl_decoder.cpp:194-203`：`MFX_WRN_VIDEO_PARAM_CHANGED (3)` 被当作致命错误，HEVC 4:4:4 真实采集回环失败

- **位置**：`core/src/win/vpl_decoder.cpp:163-203`；关联 `core/src/win/stream_client.cpp:324-334`。
- **现象**：`loopback_smoke --seconds 4 --chroma 444`、`--chroma 444-strict`、`--pattern stress --chroma 444`、`--bitrate 3000 --chroma 444`、`PF_REF_WINDOW=1/8/12` 全部 `exit=1`，输出：
  - `first frame: texture 1920x1088 dxgi_format=100 array=1 bind=0x208, ~107KB, keyframe=1`
  - `slow frame #0 ... queue/decode ~267-380 ms`
  - `FAILED: pf_session_acquire_frame: device error (MFXVideoDECODE_DecodeFrameAsync: mfxStatus 3)`
  - stderr 中 `decode failed (MFXVideoDECODE_DecodeFrameAsync: mfxStatus 3); requesting a keyframe` 出现 2 条，随后 `transport: 19-24 frames delivered, 1 lost, 1 queue overflow, 6-7 keyframe requests`，`host: sent 22-27 frames (5 keyframes...)`。
- **对照**：
  - `--pattern none --chroma 444`（静止桌面）`exit=0`（6 frames，`loopback smoke test passed`）；
  - `--pattern none --chroma 444` 叠加 `PF_NET_SIM=loss=2/5/30/50` 均 `exit=0`（loss=50：11 frames，2 recovery frames，19 retransmission requests）；
  - `m4_gpu_pipeline_test` 两次 `exit=0`：合成 4:4:4 HEVC 1280x720/1920x1080/960x540 全部通过，RFI 11/11 逐字节一致，viewport adaptive 1080p→540p→720p→1080p OK。
- **根因**：
  - `mfxdefs.h:304` 定义 `MFX_WRN_VIDEO_PARAM_CHANGED = 3`；`mfxvideo.h:731/1008` 说明其含义为“解码器在码流中检测到新的 sequence header，视频参数可能变化”，是**正数警告**而非错误，此时 `surface_out` 可为 `nullptr`。
  - `vpl_decoder.cpp:173-190` 的 reinit 只处理 `MFX_ERR_INCOMPATIBLE_VIDEO_PARAM` / `MFX_WRN_INCOMPATIBLE_VIDEO_PARAM`；第 194-196 行只把 `MFX_ERR_MORE_DATA` / `MFX_ERR_MORE_SURFACE` 当作非致命；第 197 行 `if (st < MFX_ERR_NONE || out_surf == nullptr)` 将 `st = 3` 且 `out_surf = nullptr` 判为失败并返回 `false`。
  - `stream_client.cpp:324-333` 收到 `decode()` 返回 `false` 后 `pending_.clear(); ask_for_keyframe();`，`decode_failures_` 累加，达到 `kMaxConsecutiveDecodeFailures = 3` 时直接返回 `PF_ERR_DEVICE`（第 329-331 行先 return，未打印第 3 条 warning）。
  - 真实采集移动画面时 VPL 编码器会在运行中重新发送 VPS/SPS/PPS（新 sequence header，例如关键帧/码率或参考帧调整后），静止桌面与合成测试的短码流没有触发该路径，因此未被现有测试暴露。
- **修复建议**：
  1. 在 `vpl_decoder.cpp` 中把 `MFX_WRN_VIDEO_PARAM_CHANGED` 纳入 reinit 分支（与 `MFX_ERR_INCOMPATIBLE_VIDEO_PARAM` 同样释放 `held_surface_`/`srv_ring_`、`MFXVideoDECODE_Close`、`initialized_=false`、重置 `bs.DataOffset=0/DataLength=size` 后重新 `init_from_header()` 并重试本次解码）；若重试仍无法恢复，至少返回 `true`（跳过该帧/等待下一帧）而不是报错。
  2. 同时处理 `MFX_ERR_REALLOC_SURFACE`（`mfxdefs.h:295`，仅在 `EnableReallocRequest` 开启时返回）与 `MFX_WRN_ALLOC_TIMEOUT_EXPIRED`，只把真正 `< MFX_ERR_NONE` 的错误返回 `false`。
  3. `stream_client.cpp:329-332` 调整为先 `log` 再判断阈值，保留第 3 次失败日志。
  4. 将 `loopback_smoke --chroma 444`（修复后）纳入 `ctest`，避免同类问题回归。

### 中（Medium）

#### M-1 `core/src/win/input_injector.cpp:316-337`、`359-387`：相对鼠标与滚轮无范围 clamp

- `inject_pointer_relative()` 只检查 `isfinite(dx/dy)`；`total_x = dx + rel_rem_x_` 后 `static_cast<LONG>(std::trunc(total_x))`。若远端（或损坏/恶意输入包）给出超过 `LONG_MAX` 的浮点值，转换为 `LONG` 属未定义行为；即使未溢出，`MOUSEEVENTF_MOVE` 单次 `dx/dy` 也远超系统合理范围。
- `inject_pointer_wheel()` 的 `scaled = dy * WHEEL_DELTA + wheel_rem_y_` 与 `static_cast<long>(std::trunc(scaled))` 同样无 clamp，极端值会写入 `mouseData`。
- 建议：对 `dx/dy` 或 `step_x/step_y` clamp 到合理区间（如 `[-32768, 32767]` 或 `[-65535, 65535]`），余数保持在 `(-1, 1)`；滚轮单次 `delta` 限制在合理范围或分包发送。输入通道虽经 AEAD 加密且需已认证会话，但仍属防御性编程缺口。

#### M-2 `core/src/win/desktop_util.cpp:9-26`、`122-171`：UIPI/完整性检测降级分支偏保守

- `query_token_integrity_rid()` 在 `GetTokenInformation` 失败或 SID 无效时默认返回 `SECURITY_MANDATORY_MEDIUM_RID`；若自身实际为低完整性/受限令牌，会被误当成 Medium，进而把目标窗口误判为“更高完整性”并显示 `[管理员窗口受限]`。
- `is_window_elevated_above_self()` 在 `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` 失败时返回 `GetLastError() == ERROR_ACCESS_DENIED`；对受保护进程（反作弊/系统进程）会返回 `ACCESS_DENIED`，从而被判为“更高完整性”而误报（方向偏安全，但会误导用户）。
- `is_foreground_uipi_blocked()` 在 `OpenInputDesktop(DESKTOP_WRITEOBJECTS)` 失败且 `ACCESS_DENIED` 时返回 `true`，锁屏/UAC 场景合理。
- 建议：查询失败时使用显式“未知”状态，不要默认 Medium 参与比较；补充 `tests/cursor_and_arbiter_test.cpp` 对降级分支的覆盖（当前仅覆盖 `is_window_elevated_above_self(nullptr)`）。

#### M-3 `core/src/win/dxgi_capture.cpp:148-232`：相对鼠标模式判定依赖启发式，存在误判风险

- `effective_relative = os_hidden || blank_shape || clipped_small`：
  - `os_hidden = os_cursor_known_ && !os_cursor_showing_`：视频播放器、浏览器全屏等主动隐藏光标的应用也会被判为 `relative_mode`，控制端可能进入相对鼠标模式并锁定/隐藏鼠标。
  - `blank_shape` 依赖 `dxgi_shape_transparent_` 与 `shape_cache_`；`GetFramePointerShape` 解析失败保留旧值时可能沿用错误的透明标记。
  - `clipped_small` 依赖 `GetClipCursor` 宽高 1..64 且 `dxgi_has_visible_ && !dxgi_visible_`；FPS 游戏是典型场景，但远程桌面/虚拟机/地图类应用也可能设置小 clip rect。
- 建议：把 `relative_mode` 定位为“建议”，客户端保留显式开关与 `Ctrl+Alt+R` 退出（已有），并结合前台窗口进程/窗口样式/`ClipCursor` 是否位于客户区中心等多信号降低误判；补充真实游戏、视频全屏、浏览器全屏的手工/自动化验证。

#### M-4 `session/main.cpp:859-970`：相对鼠标本地控制细节

- `disengage_relative()` 无条件 `ClipCursor(nullptr)` 会解除全局 clip 状态；若其他程序/系统同时设置了 clip，可能互相覆盖（Windows 无“恢复之前 clip rect”的可靠 API，属已知限制；建议失焦/退出时仅当当前 clip 仍位于自己的 1x1 矩形内才清除）。
- `handle_raw_mouse_input()` 绝对模式分支用 `raw_dx / 32.0` 把 0..65535 归一化坐标转成相对位移，这是经验系数；不同数位板/触摸板/DPI 设备量程不同，可能出现位移过小或过大，建议按屏幕分辨率/虚拟桌面尺寸换算。
- `on_viewport_mouse_down()` 回焦点击重新锁定并吞掉该次点击，符合“点击画面重新捕获”的常见交互，但点击画面上的工具栏/按钮时会被吞一次，需产品确认是否符合预期。

#### M-5 `core/src/shaders/bgra_to_ayuv.hlsl:37-38`：降采样每轴最多 16 taps

- `x_end = min(x_end, x_start + 15)`、`y_end = min(y_end, y_start + 15)`，每轴最多 16 个源像素（最多 256 次 `tex_bgra.Load`）。当 `src/dst` 缩放比 > 16（例如 8K/4K 采集缩到 256px 或超宽极端视口），超出 16px 的源区域未参与面积积分，权重和虽归一化但几何覆盖偏左/偏上，右侧/下侧内容会丢失。
- 当前常见场景（1080p→540p/720p、4K→1080p/540p，缩放比 ≤ 8）不触发；`m4_gpu_pipeline_test` 的 1080p→960x540/1280x720 与 viewport adaptive 测试通过（51.44/51.49 dB，540p_smooth 40.28–47.47 dB）。
- 建议：对 `scale > 16` 回退到可分离两遍降采样或分块积分，或动态提高 tap 上限并在文档中注明限制。

#### M-6 `tools/relay_bench/main.cpp:506`：压测工具退出码不校验交付率，且本机实测与 roadmap 历史数字差距明显

- 退出码仅 `(server_fwd > 0 && rx_pkts > 0) ? 0 : 1`；即使 `delivery=49.29%` 或 `70.02%` 仍返回 0，CI/脚本无法发现交付率退化。建议增加 `--min-delivery-pct`（如默认 99.9 或 100），低于阈值返回非零。
- 本机（i7-13620H，后台有 hyperConnect/rustdesk/WXWork/codex 等，CPU 2.8%–10%）实测：
  - 100/200/250/300 Mbps（200 或 2100 会话）均 **100.00%** 交付，p50 48.6–69.3 us；
  - 350 Mbps：200 会话 99.75%（p50 1.55 ms），2100 会话 100.00%（p50 628.4 us）；
  - 400 Mbps 200 会话：首次 49.47%（p50 25.3 ms），后续 90.01%/93.13%/96.58%（p50 5.3–7.1 ms）；`--pairs 8` 76.25%；max blast 49.29%；2100 会话 400 Mbps 91.56%/94.92%（p50 25.9–27.1 ms）；
  - 4 核 500 会话 1 Gbps：70.02%，p50 24.2 ms / p95 89.0 ms / p99 112.4 ms。
  - 所有组 `server_fwd == rx_pkts`、`drop_rate=0`、`drop_unauth=0`，服务端统计无丢弃；交付缺口发生在 bench 自身 UDP 回环收发/本机调度或受后台负载影响。与 `docs/roadmap.md:716-718` 记录的 100.00% 交付、p50 33.3 us（200 会话 @ 400 Mbps）和 4 核 500 会话 1 Gbps p50 71.7 us 差距很大，**不能直接断言服务端回归**，需在空闲机器复测，并对比 12-24 P3-1 调整后的轻量档（RIO 深度 256、socket 4 MiB）与默认档。

#### M-7 `docs/roadmap.md` 与当前代码/测试状态不同步

- 第 3 行“最后更新：2026-12-17”；第 7 行链接 `audit-report-2026-12-09.md` 实际不存在（`docs/` 下仅有 `design.md`、`desktop-home.md`、`linux-server-deploy.md`、`memory-optimization.md`、`roadmap.md`），且仍称 `ctest` 15/15（当前 18 项）；第 37 行仍为“下一步进入 M6”；更新记录最后为 2026-12-17，未记录 12-22 桌面首页、12-23 STUN、12-24 内存优化、12-25 自适应分辨率/相对鼠标/UIPI/托盘图标/UI 单实例。
- 本次审核已同步更新 `docs/roadmap.md` 的最后更新日期、第 7 行引用与更新记录；`audit-report-2026-12-09.md` 仍缺失，建议找回或确认是否已被删除。

### 低（Low）

#### L-1 `build/dev` 曾因 936 代码页 configure 导致 ninja 依赖记录失效（本次已修复构建缓存）

- 现象：`build/dev/CMakeFiles/rules.ninja` 的 `msvc_deps_prefix` 为乱码 `娉ㄦ剰: 鍖呭惈鏂囦欢:`（正确为 `注意: 包含文件:  `），ninja 无法匹配中文 `cl /showIncludes` 输出，对象依赖记为 `#deps 0`，头文件变化不触发重编；`wan_e2e_test.cpp.obj` 等对象与 12-24 新 `server_instance.h` ABI 不匹配，导致 Debug `wan_e2e_test` 崩溃（`0xC0000409`/exit 3，cdb 定位 `PlayfastServer::start → stop() → std::thread::join` 抛 `std::system_error`）。
- 修复：在 UTF-8（65001）下删除 `build/dev/CMakeFiles`、`CMakeCache.txt`、`.ninja_deps`、`.ninja_log`（保留 `vcpkg_installed`），重新 `cmake --preset dev` 与 `cmake --build --preset dev -j 3`；重建后 `rules.ninja` 正确，`wan_e2e_test.cpp.obj` 记录 `#deps 9`，Debug `ctest` 18/18 通过（71.32s）。
- 建议：在构建文档中明确“必须在 UTF-8 代码页下 configure；若误在 936 下 configure 需删除上述缓存文件重建”；可在 CMake 配置阶段检测 `rules.ninja` 的 `msvc_deps_prefix` 并告警。

#### L-2 `tests/qml` 独立 `qmltestrunner` 的 qrc 资源警告（测试覆盖缺口）

- 运行 `qmltestrunner tests/qml` 时出现 8 条 `QWARN QQuickImage: Cannot open: qrc:/icons/ios_icon_1024.png`（`SettingsPage.qml:1073`、`CustomTitleBar.qml:68`），原因是 `qmltestrunner` 未加载 `playfast_ui.dll` 中 `qt_add_resources` 注册的资源；测试仍 48/48 通过。产品运行时 `app/CMakeLists.txt:21` 已 `qt_add_resources`，非产品缺陷；建议在测试 CMake 中为 `qmltestrunner` 注入同一 qrc 或调整断言。

#### L-3 `tests/loopback_smoke` 默认未覆盖 4:4:4 与相对鼠标/UIPI 新路径

- `ctest` 的 `loopback_smoke` 默认 `--chroma 420`，未覆盖 4:4:4（故 H-1 未被 CI 捕获）；`two_process.ps1` 未覆盖相对鼠标、`ClipCursor`、UIPI、真实窗口缩放（视口自适应由 `m4_gpu_pipeline_test` 合成覆盖，`session` 窗口 `sync_view_size()` 未在自动化中验证）。建议修复 H-1 后将 `loopback_smoke --chroma 444` 加入 ctest，并在 `two_process.ps1` 增加真实窗口 resize 场景。

#### L-4 `service/service_config.cpp:168-178`：服务数据目录未显式收紧 DACL

- `ensure_directory()` 仅 `create_directories`；`service/main.cpp` 只对 `seed_identity_files_if_missing()` 复制的 `identity.conf`/`host_key.pem` 调用 `restrict_path_to_system_and_admins()`，未对 `%ProgramData%\playfast` 目录本身设置 SDDL `D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)`。`service.conf` 含 `server_address` 与 DPAPI 密文（普通用户无法解密，但可读取/篡改配置；Worker 以 SYSTEM 运行会读取该配置），建议对数据目录加受限 DACL；`server/server_key.cpp:81-124` 已对 `server.key` 单独 `restrict_file_permissions`，`data` 目录本身也建议按部署环境收紧。

#### L-5 新功能边界与日志细节

- `stream_client.cpp:329-332` 第 3 次解码失败直接返回 `PF_ERR_DEVICE` 未打印 warning（见 H-1 修复建议）。
- `control_protocol.cpp` `decode_set_view_size()` 只校验两个 u32 与 `at_end`，无范围校验；`stream_host.cpp:1866-1886` `on_remote_set_view_size()` 只检查半零与相同值。虽然 `compute_target_encode_size()` 会 clamp 到 `[min_dim, cap]`，仍建议在协议入口限制合理范围（如 1..16384），防御恶意控制端。
- `session/main.cpp:1561-1588` `sync_view_size()` 跳过客户区 <64 像素/非嵌入最小化/`IsIconic`，避免最小化时发送异常尺寸，恢复后正常发送，逻辑核对无误。

## 3. 已核对通过项

- `app/ServerSettings.h:61-80` `normalize()` 支持 `key@address` 快捷格式，`SettingsPage.qml:74-100` 在 `addr.includes("@")` 时允许省略 KEY，前后端一致；`wan_protocol_test.cpp:81-90` 有覆盖（此前怀疑的 `SettingsPage.qml:82` 不是缺陷）。
- `launcher/playfast.rc` 与 `app/playfast_ui.rc` 均含 101/102 图标资源；`TrayController` 彩色/灰度 ICO 资源 ID 对应正确。
- `dumpbin /imports`：`playfast.exe` 仅依赖 SHELL32/USER32/KERNEL32/MSVC runtime；`playfast_service.dll` 零 core/SSL/FFmpeg/D3D11/VPL/Opus 依赖；`playfast_host.dll`/`playfast_session.dll`/`playfast_service_worker.dll` 的 `libvpl.dll` 位于 delay load imports 段；`playfast_ui.dll` 无 delay load。
- `build/dist/playfast-win64-20261225.zip` 含全部角色 DLL、Qt 运行时、SDL3/avcodec/avutil/opus/ngtcp2/libssl/libcrypto/libvpl、MSVC runtime、`imageformats/qico.dll`、`platforms/qwindows.dll`、`qml/...`；未见 `dxcompiler.dll`/`dxil.dll`/`qsvg.dll`；角色 DLL 时间戳 10:51:40–10:51:44 与 `build/dev-release/bin` 10:51:41–10:51:45 一致。
- `SessionLauncher.cpp` 服务轮询重构（单线程 `m_servicePollThread` + 条件变量 + `postMutex/alive` 保护 `QMetaObject::invokeMethod`）、`runElevatedServiceCommand()` 25s 等待、`saveServerConfig()` 的 `m_serviceManaged` 分支与 `restartLocalHost()` 分支、`startSession()` 的 `--parent-hwnd/--rect/--ui-session/--id/--server/--server-key-stdin/--force-relay/--codec/--chroma` 参数传递与 `PF_AUTHENTICATED` 历史设备解析均核对无误。
- `Main.qml` 关闭转托盘、3s `releaseResourcesForTray()`、1.5s `reclaimMemoryAfterSession()`、`bringToFront()`、`remoteViewport.syncRect()` inset 计算、`TrayController` 的 `relayConnected: launcher.signalingOnline` 绑定核对无误；`WindowChromeController::refreshShapesInWindow()` 切换 `preferredRendererType` 1↔4 后 16ms 还原的 workaround 与 `window_resize_test` 通过结果一致。
- `service/main.cpp` SDDL、`cmd_install` 恢复策略、`spawn_worker_in_session()` Token 复制/`TokenSessionId`/`CreateProcessAsUserW`/`CreateEnvironmentBlock`、`scm_service_main` 会话迁移、`stop_worker_process()` 6s 宽限、`--worker` 子命令拒绝直接调用、`service_config.cpp` DPAPI/原子写/legacy 迁移/`validate_server_config` 核对无误（除 L-4 目录 DACL）。
- `server/server_instance.cpp` `single_port_mode && requested_workers > 1` 强制 1 worker（Windows）、`sig_depth`/`max_slots` clamp、`sig_thread_` 消费循环核对无误；`io_win_rio.cpp` 轻量档/默认档参数、RIO 注册与回退路径、`relay_worker.cpp` 令牌桶/槽位表/代次/源端点校验、`spsc_ring.h` 无锁 SPSC 核对无误。
- `core/src/net/control_protocol.cpp` `compute_target_encode_size()` / `scale_bitrate_for_resolution()` / `encode_set_view_size()` / `decode_set_view_size()` 边界与 `m4_gpu_pipeline_test` viewport adaptive 结果一致（1080p→540p→720p→1080p，540p_smooth 40.28/40.38/47.47 dB，bytes saved 68%–74%）。
- `vpl_encoder.cpp` 参考帧账本、`mfxExtAVCRefListCtrl`/`mfxExtAVCEncodedFrameInfo`、`MFXVideoENCODE_Reset` 动态调码率、`begin_own_frame/begin_vpl_frame` 零拷贝输入路径核对无误；`playfast-refprobe` 21 帧 RFI 逐字节一致（HEVC 1920x1080 ref_window=12，recovery frame 26615 bytes，encode avg 10.25 ms，GPU 1→435 MB）。
- `session/main.cpp` `LocalCursorController` 的 `RAWINPUTDEVICE` 注册/注销、`subclass_proc` 消息处理、`Ctrl+Alt+R` 暂停、`WM_KILLFOCUS/WM_ACTIVATEAPP` 释放按键、`release_remote_inputs()` 核对无误（除 M-4 细节）。
- `app/main.cpp` 单实例事件 `Local\playfast.ui.activate.v1` + `QWinEventNotifier` + `SetQuitOnLastWindowClosed(false)` + 主题读取核对无误；`ui-singleton.ps1` 通过。
- `core/src/net/stun_client.*`（12-23 新增）与 `PF_STUN_SERVERS` 仅静态阅读，未发现与信令端点反射的明显冲突；未在真机公网验证。

## 4. 功能测试结果汇总

| # | 测试 | 命令/入口 | 结果 | 关键数据 | 日志 |
|---|---|---|---|---|---|
| 1 | ctest（dev-release） | `ctest --output-on-failure -j 1`（`build/dev-release`） | **18/18 通过**（48.82s） | home_page_test 16.23s、m4_gpu_pipeline_test 10.76s、reference_invalidation_test 6.74s、loopback_smoke 3.18s、wan_e2e_test 1.39s | `build/audit-devrelease-ctest.log` |
| 2 | ctest（dev） | `ctest --output-on-failure -j 1`（`build/dev`，重建后） | **18/18 通过**（71.32s） | 修复 936 代码页 stale object 后 | `build/audit-dev-ctest2.log` |
| 3 | QML 测试 | `qmltestrunner tests/qml` | **48/48 通过**（17.075s） | 8 条 qrc 资源 warning（L-2） | `build/qml-result.txt` |
| 4 | `loopback_smoke` | `build/dev-release/bin/loopback_smoke.exe` 多场景 | 见说明 | `stress-hevc420` exit=0（227 frames/5s，45.2fps，13560kbps，0 lost）；`h264-420` exit=0（216 frames/4s，53.8fps，3803kbps）；`h264-444` exit=0（协商 H.264 4:2:0）；`native-res` exit=0（191 frames/4s，47.6fps，579kbps）；`hevc-444` 移动 exit=1（H-1）；`hevc-444 none` exit=0（6 frames）；`hevc-444 none` loss=2/5/30/50 均 exit=0；`hevc-444 stress`/`bitrate=3000`/`PF_REF_WINDOW=1,8,12`/`444-strict` 均 exit=1。通过场景均 0 lost / 0 invalid / 0 retransmission，RTT 0.13–0.22 ms | `build/audit-444-*.log*`、`build/audit-smoke-*.log` |
| 5 | `playfast-refprobe` | `build/dev-release/bin/playfast-refprobe.exe` | **exit=0** | Intel VPL HEVC 1920x1080 ref_window=12 can_recover=yes；recovery frame 26615 bytes；encode avg 10.25 ms；GPU 1→435 MB；21 帧 bit-for-bit | `build/audit-refprobe.out.txt` |
| 6 | `wan_e2e_test` | `build/dev-release/bin/wan_e2e_test.exe` | **exit=0** | Test A 31ms、B/C/D/E 全 OK；server_forwarded=35 pkts、5/5 input | ctest 输出 |
| 7 | `m4_gpu_pipeline_test` | `build/dev-release/bin/m4_gpu_pipeline_test.exe`（两次） | **exit=0** | hw encode mask 0x13 [HEVC, H.264, HEVC(4:4:4)]；hw decode mask 0x17 [AV1, HEVC, H.264, HEVC(4:4:4)]；HEVC 4:4:4 1280x720 full=46.51 dB、1px_colored_text=45.19 dB、RFI=11/11 bit-exact；viewport adaptive 1080p→540p→720p→1080p OK，540p_smooth=47.47 dB，bytes 1080p=317.3 KB vs 540p=82.7 KB（saved 74%）；single GPU，cross-GPU skipped | `build/audit-m4-gpu-2.log` |
| 8 | `tests/two_process.ps1` | PowerShell | **ALL PASSED** | A LAN IP exit=0（301 frames/6s，50fps，0 gaps，8311kbps，0 lost）；B client first exit=0；C no host exit=1 after 5s；D host restart exit=0（543 frames，1 gap）；E busy exit=1 in 207ms，third exit=0；F address filter exit=1；G wrong access code exit=1 in 604ms；H incompatible codec exit=1 in 147ms | `build/audit-two-process.log` |
| 9 | `tests/launcher.ps1` | `-BuildDir build\dev-release` | **exit=0** | unknown command、quoting、Ctrl+C、forced launcher exit and port release | — |
| 10 | `tests/net_sim.ps1` | `-BuildDir build\dev-release` | **8 组全 exit=0** | 无丢包 526 frames/0 lost；loss=0.1 494/11 FEC；loss=1 494/140 FEC；loss=5 481/763 FEC；jitter=5 496/0 lost；dup=5 464/0 lost；delay=20,jitter=10,loss=1 451/1883 FEC；outage=60,period=2000 443 frames/31 lost/5 gaps/5 recovery/4 keyframe | `build/audit-net-sim.log` |
| 11 | WAN 审计脚本 | `build/test-audit-wan.ps1` | **全 PASS** | Conflict exit=1 IPC=ERROR -6 bind 10048；Closed port session exit=1；Incorrect key warning=1 offline=True；Host signaling online exit=0；Relay exit=0 auth/stats/relay=True；Embedded local peer notification | — |
| 12 | UI 单实例 | `build/launcher-check/ui-singleton.ps1` | **exit=0** | `Fresh=True Signaled=True ExitCode=0` | — |
| 13 | `playfast-relay-bench` | 多组（dev-release） | 见 M-6 | 100–300 Mbps 100.00%；350 Mbps 99.75%–100.00%；400 Mbps 49.47%–96.58%（受环境/回环影响）；4 核 500 会话 1 Gbps 70.02% | `build/audit-bench-*.log` |
| 14 | 依赖/延迟加载核验 | `dumpbin /imports` | 通过 | 见 §3 | `build/audit-delayload*.txt`、`build/audit-imports-*.txt` |
| 15 | 便携包核验 | 解压 `playfast-win64-20261225.zip` | 通过 | 见 §3 | — |

## 5. 本次操作对工作区的影响

- 产品源码：**未修改**。
- 文档：新增本报告 `docs/audit-report-2026-12-25.md`；更新 `docs/roadmap.md` 的最后更新日期、第 7 行引用与更新记录。
- 构建目录：`build/dev` 删除并重建了 `CMakeFiles`、`CMakeCache.txt`、`.ninja_deps`、`.ninja_log`（保留 `vcpkg_installed`），用于修复 936 代码页导致的 stale object；`build/dev-release` 未重新 configure。
- 临时日志：`build/audit-*`、`build/qml-result.txt`。
- 未终止用户正在运行的 `playfast.exe`；未改动 `C:\lzy\vcpkg`。

## 6. 建议的修复优先级

1. **先修 H-1**（`vpl_decoder.cpp` 容忍 `MFX_WRN_VIDEO_PARAM_CHANGED` 并重新初始化），并将 `loopback_smoke --chroma 444` 纳入 ctest。
2. 修 M-1（输入 clamp）、M-2/M-3/M-4（UIPI 与相对鼠标健壮性），在真实游戏、全屏视频、管理员窗口场景手测。
3. 处理 M-6（relay-bench 增加交付率阈值并在空闲机器复测）与 M-7（找回/移除缺失的 12-09 报告引用）。
4. M-5 shader tap 上限、L-1~L-5 按需处理。
