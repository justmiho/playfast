/*
 * playfast::client_common — pure C++20 cross-platform client logic shared by
 * Windows desktop (playfast_ui) and Android controller (libplayfast_jni / host JVM tests).
 *
 * Red lines:
 *   - Pure C++20 standard library only (zero Qt, Win32, JNI, FFmpeg, SDL3, or OpenSSL linkage).
 *   - Plaintext API keys / pairing codes / server keys are never persisted in reducer state.
 *     Callers decrypt OS-protected secrets (DPAPI / Android Keystore) only at hydration time
 *     and wipe temporary buffers with secure_wipe().
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pf::client {

// ---------------------------------------------------------------------------
// Security & hashing helpers
// ---------------------------------------------------------------------------
void secure_wipe(std::string &s) noexcept;
void secure_wipe(std::vector<uint8_t> &buf) noexcept;
bool is_valid_sha256_hex(std::string_view hex);
std::string sha256_bytes_hex(std::string_view data);
bool sha256_file_hex(const std::string &utf8_path, std::string &out_hex, std::string &out_error);

// ---------------------------------------------------------------------------
// Item 2: Device history, identity/server validation & direct/relay routing
// ---------------------------------------------------------------------------
inline constexpr size_t kMaxSavedDevices = 32;
inline constexpr size_t kMaxUnlockSecretBytes = 128;

struct AuthenticatedPeer {
    std::string device_id;
    std::string cert_fingerprint; // 64 lowercase hex
    std::string host_name;        // sanitized UTF-8
    std::string platform;         // normalized or ""
};

struct SavedDeviceRecord {
    std::string device_id;
    std::string host_name;
    std::string platform;
    std::string cert_fingerprint;
    int64_t last_connected_epoch_ms = 0;
    std::string encrypted_access_code; // Android Keystore or opaque base64 blob
    std::string preferred_codec;       // "", "h264", "hevc", "av1"
    bool preferred_chroma_444 = false;
    std::string last_direct_address;     // e.g. "10.0.2.2:36880"
    std::string encrypted_unlock_secret; // 本地加密保存的远端锁屏密码/PIN（严禁上传或落远端）
    std::string unlock_kind = "password"; // "password" | "pin"
    bool auto_unlock = true;              // 已存解锁密码时默认连上锁屏自动解锁（单次防锁死保护）
};

enum class ReconnectRouteKind {
    None,
    ServerRelay,
    DirectIp,
};

struct ReconnectRoute {
    ReconnectRouteKind kind = ReconnectRouteKind::None;
    std::string target;
    std::string cert_fingerprint;
};

bool is_valid_device_id_strict(std::string_view raw);
bool is_valid_device_id_input(std::string_view raw);
std::string normalize_device_id(std::string_view raw);
std::string format_device_id(std::string_view raw);
bool is_valid_access_code(std::string_view raw);
bool is_valid_unlock_secret(std::string_view raw);
std::string normalize_unlock_kind(std::string_view raw);
bool is_valid_cert_fingerprint(std::string_view raw, bool allow_uppercase = true);
std::string normalize_cert_fingerprint(std::string_view raw);
bool is_valid_direct_ip_target(std::string_view target);

std::pair<std::string, std::string> split_server_key_and_address(std::string_view raw);
bool is_valid_server_key(std::string_view key);
bool normalize_server_address_and_key(std::string &address, std::string &key);

std::string sanitize_host_name(std::string_view raw);
std::string normalize_platform(std::string_view raw, std::string_view fallback = "");
bool device_matches_query(std::string_view device_id, std::string_view host_name, std::string_view query);
std::string normalize_codec_name(std::string_view raw);
int codec_name_to_id(std::string_view raw);
std::string codec_id_to_name(int codec_id);

std::optional<AuthenticatedPeer> parse_authenticated_event(std::string_view line);

class DeviceHistoryStore {
public:
    const std::vector<SavedDeviceRecord> &devices() const { return devices_; }
    void clear() { devices_.clear(); }
    const SavedDeviceRecord *find(std::string_view device_id) const;

    bool upsert_confirmed(const SavedDeviceRecord &entry, bool preserve_existing_fields = true);
    bool set_preferred_format(std::string_view device_id, std::string_view codec_name, bool chroma_444);
    bool set_direct_address(std::string_view device_id, std::string_view direct_address);
    bool set_unlock_credential(std::string_view device_id, std::string_view encrypted_unlock_secret,
                               std::string_view unlock_kind, bool auto_unlock);
    bool clear_unlock_credential(std::string_view device_id);
    bool clear_credential(std::string_view device_id, std::string_view expected_fingerprint = "");
    bool remove(std::string_view device_id);

    ReconnectRoute resolve_reconnect_route(std::string_view device_id, bool has_configured_server) const;

    // JSON serialization compatible with Android DeviceHistoryRepository schema.
    std::string to_json(std::string_view default_platform = "windows") const;
    void from_json(std::string_view json_utf8, std::string_view default_platform = "windows");

private:
    void sort_and_trim();
    std::vector<SavedDeviceRecord> devices_;
};

// ---------------------------------------------------------------------------
// Item 3: Update sources, SemVer/date comparison & manifest.json parsing
// ---------------------------------------------------------------------------
std::string normalize_update_source_id(std::string_view raw);
std::string normalize_base_url(std::string_view raw);
std::string resolve_update_base_url(std::string_view source_id, std::string_view custom_url);
std::string join_update_url(std::string_view base_url, std::string_view relative_or_absolute);

int compare_versions(std::string_view lhs, std::string_view rhs);
std::string sanitize_package_file_name(std::string_view raw, std::string_view required_ext = "");
bool should_sweep_cached_apk(std::string_view file_name, std::string_view current_version);

enum class ManifestUpdateStatus {
    UpToDate,
    Available,
    Error,
};

struct ManifestUpdateResult {
    ManifestUpdateStatus status = ManifestUpdateStatus::Error;
    std::string version;
    std::string file_name;
    std::string sha256;
    int64_t size_bytes = 0;
    std::string download_url;
    std::string ai_core_version;
    std::string error_message;
};

ManifestUpdateResult check_manifest_update(std::string_view manifest_json, std::string_view base_url,
                                           std::string_view current_version, std::string_view primary_pkg_key,
                                           std::string_view fallback_pkg_key = "",
                                           std::string_view required_ext = "",
                                           std::string_view missing_pkg_label = "");

struct ManifestDataPackInfo {
    bool ok = false;
    std::string version;
    std::string file_name;
    std::string sha256;
    int64_t size_bytes = 0;
    std::string download_url;
    std::string error_message;
};

ManifestDataPackInfo parse_manifest_data_pack(std::string_view manifest_json, std::string_view base_url,
                                              std::string_view pkg_id);

std::string dump_manifest_update_result_json(const ManifestUpdateResult &res);

// ---------------------------------------------------------------------------
// Item 1: MiniSkydive AI settings normalization & protocol reducer
// ---------------------------------------------------------------------------
inline constexpr int kMinCaptureEdge = 640;
inline constexpr int kMaxCaptureEdge = 3840;
inline constexpr int kMinJpegQuality = 30;
inline constexpr int kMaxJpegQuality = 95;
inline constexpr int kMinMaxStepsPerTask = 10;
inline constexpr int kMaxMaxStepsPerTask = 1000;
inline constexpr int kMinContextMaxTokens = 16384;      // 16K
inline constexpr int kMaxContextMaxTokens = 1048576;    // 1024K (1M)
inline constexpr int kDefaultContextMaxTokens = 131072; // 128K (existing default)
inline constexpr int kMinClickMs = 0;
inline constexpr int kMaxClickMs = 300;
inline constexpr size_t kMaxProviderChannels = 24;
inline constexpr size_t kMaxModelsPerChannel = 128;

struct AgentProviderChannel {
    std::string id;                        // stable ASCII identifier, e.g. "ch_default", "ch_1"
    std::string name;                      // UTF-8 display name, e.g. "OpenRouter", "硅基流动"
    std::string dialect = "deepseek";      // deepseek (Chat Completions) | openai_responses | anthropic_messages | openai_realtime | gemini_live
    std::string base_url;                  // cleaned ASCII URL
    std::vector<std::string> models;       // enabled model IDs under this channel
    std::string encrypted_api_key;         // opaque local encrypted blob (DPAPI base64 / Android Keystore)
    bool enabled = true;
    std::string thinking_format = "auto";  // auto | openai | deepseek | qwen | zai | volcengine | vllm | none

    bool has_api_key() const { return !encrypted_api_key.empty(); }
};

struct AgentModelThinkingProfile {
    std::string resolved_protocol = "deepseek";
    std::string resolved_format = "openai";
    bool supports_thinking = true;
    bool supports_disable = true;
    std::string min_enabled_effort = "low";
    std::vector<std::string> supported_efforts;
};

struct AgentResolvedBrainEndpoints {
    std::string fast_provider_id;
    std::string fast_dialect = "deepseek";
    std::string fast_thinking_format = "auto";
    std::string fast_url;
    std::string fast_model;
    std::string fast_encrypted_api_key;
    std::string fast_reasoning_effort = "disabled"; // disabled | default | minimal | low | medium | high | max
    bool fast_is_realtime = false;

    bool slow_enabled = false;
    std::string slow_provider_id;
    std::string slow_dialect = "deepseek";
    std::string slow_thinking_format = "auto";
    std::string slow_url;
    std::string slow_model;
    std::string slow_encrypted_api_key;
    bool slow_inherit_key = true;
    std::string slow_reasoning_effort = "low"; // disabled | default | minimal | low | medium | high | max
};

struct AgentSettingsData {
    std::string dialect = "deepseek"; // deepseek | openai_responses | anthropic_messages | openai_realtime | gemini_live
    std::string url;
    std::string model;

    // Multi-channel provider pool & symmetrical Fast/Slow two-slot bindings (DSH / pi-ai paradigm)
    std::vector<AgentProviderChannel> channels;
    std::string fast_provider_id;
    std::string fast_model;
    std::string fast_reasoning_effort = "disabled"; // disabled | default | minimal | low | medium | high | max
    std::string slow_mode = "follow_fast"; // follow_fast | custom
    std::string slow_provider_id;
    std::string slow_model;
    std::string slow_reasoning_effort = "low"; // disabled | default | minimal | low | medium | high | max
    bool playbook_enabled = true;

    std::string asr_mode = "local";              // local | http
    std::string asr_profile = "sensevoice-small"; // sensevoice-small | paraformer-zh | whisper-small
    std::string asr_endpoint;
    std::string asr_model;

    int capture_max_edge = 1280;
    int capture_jpeg_quality = 58;

    std::string device_target = "windows"; // windows | android
    std::string display_target = "auto";

    bool virtual_cursor = true;
    bool route_replies_to_captions = true;
    bool tts_enabled = false;

    int max_steps_per_task = 160;
    int context_max_tokens = kDefaultContextMaxTokens;
    int click_hover_ms = 30;
    int click_hold_ms = 45;
    bool remote_esc_stop = false;
};

std::string clean_ascii_field(std::string_view raw);
int clamp_context_max_tokens(int tokens);
std::string normalize_dialect(std::string_view raw);
std::string normalize_thinking_format(std::string_view raw);
bool is_realtime_dialect(std::string_view dialect);
std::string normalize_slow_mode(std::string_view raw);
std::string normalize_reasoning_effort(std::string_view raw, std::string_view fallback = "low");
std::string normalize_fast_reasoning_effort(std::string_view raw);
std::string normalize_slow_reasoning_effort(std::string_view raw);
AgentModelThinkingProfile infer_model_thinking_profile(std::string_view model,
                                                       std::string_view dialect = "deepseek",
                                                       std::string_view thinking_format = "auto",
                                                       std::string_view base_url = "");
std::string infer_model_thinking_profile_json(std::string_view model,
                                              std::string_view dialect = "deepseek",
                                              std::string_view thinking_format = "auto",
                                              std::string_view base_url = "");
std::string snap_effort_to_profile(std::string_view effort,
                                   const AgentModelThinkingProfile &profile,
                                   bool is_slow_slot = false);
std::string sanitize_channel_id(std::string_view raw, size_t fallback_index = 1);
std::string default_channel_name_for_dialect(std::string_view dialect);
std::string agent_channels_to_json(const std::vector<AgentProviderChannel> &channels,
                                   bool redact_encrypted_blobs = false);
std::vector<AgentProviderChannel> agent_channels_from_json(std::string_view json_utf8);
void normalize_and_migrate_agent_settings(AgentSettingsData &settings,
                                          std::string_view legacy_encrypted_api_key = "");
AgentResolvedBrainEndpoints resolve_agent_brain_endpoints(const AgentSettingsData &settings,
                                                          std::string_view legacy_encrypted_api_key = "");
std::string build_openai_models_url(std::string_view base_url);
bool is_insecure_public_cleartext_endpoint(std::string_view endpoint_url, bool has_api_key);
std::vector<std::string> parse_openai_models_response(std::string_view json_utf8);
std::string parse_openai_models_response_json(std::string_view json_utf8);
std::string normalize_agent_settings_envelope_json(std::string_view input_json_utf8);

std::string normalize_asr_mode(std::string_view raw);
std::string normalize_asr_profile(std::string_view raw);
std::string normalize_device_target(std::string_view raw);
std::string normalize_display_target(std::string_view raw);
std::string dialect_preset_url(std::string_view dialect);
std::string dialect_preset_model(std::string_view dialect);
std::pair<std::string, std::string> select_dialect_presets(std::string_view current_url,
                                                           std::string_view current_model,
                                                           std::string_view next_dialect);

std::string build_remote_config_payload_json(const AgentSettingsData &settings, std::string_view plain_api_key,
                                             std::string_view plain_asr_api_key, bool include_secrets = true);
std::string build_remote_config_payload_json(const AgentSettingsData &settings, std::string_view plain_fast_api_key,
                                             std::string_view plain_slow_api_key, std::string_view plain_asr_api_key,
                                             bool include_secrets);
std::string build_playfast_patch_json(int max_steps_per_task, int click_hover_ms, int click_hold_ms,
                                      bool remote_esc_stop, bool playbook_enabled = true,
                                      int context_max_tokens = kDefaultContextMaxTokens);

std::string sanitize_model_display_text(std::string_view raw);
std::string ink_color_hex(std::string_view name);

struct AgentInkPoint {
    float x = 0.0f;
    float y = 0.0f;
};

struct AgentInkItem {
    std::string shape;
    std::string color_hex;
    float width = 4.0f;
    std::string text;
    std::vector<AgentInkPoint> points;
    bool has_xy = false;
    float nx = 0.0f;
    float ny = 0.0f;
    int64_t expires_at_ms = 0;
};

struct AgentRipple {
    float nx = 0.0f;
    float ny = 0.0f;
    int64_t started_at_ms = 0;
    int64_t expires_at_ms = 0;
};

struct AgentTaskRow {
    std::string key;
    std::string task_id;
    std::string title;
    std::string state = "active";
    std::vector<std::string> notes;
    int64_t at_epoch_s = 0;
};

struct AgentRemoteDisplay {
    std::string id;
    std::string device;
    int width = 0;
    int height = 0;
};

struct AgentUiStateData {
    bool host_available = false;
    bool session_connected = false;
    bool bar_visible = true;
    bool bar_expanded = false;
    bool goal_bar_shown = false;
    std::string active_drawer; // "" | "tasks" | "ink"
    bool live_on = false;
    bool ptt_recording = false;
    bool awaiting_voice_asr = false;
    int64_t awaiting_voice_deadline_ms = 0;
    int64_t pending_command_deadline_ms = 0;
    bool is_configured = false;
    std::string status_label = "Offline";
    std::string status_detail;
    std::string session_id;
    std::string reply_text;
    std::string reply_role = "ai";
    int reply_seq = 0;
    bool reply_warning = false;
    bool reply_voice = false;
    int64_t reply_expiry_ms = 0;
    std::string caption_text;
    std::string caption_role = "ai";
    int caption_seq = 0;
    int64_t caption_expiry_ms = 0;
    std::string goal_text;
    std::string goal_state; // "" | "running" | "paused" | "done"
    int goal_round = 0;
    bool cursor_visible = false;
    float cursor_nx = 0.5f;
    float cursor_ny = 0.5f;
    std::string cursor_verb = "move";
    int64_t cursor_expiry_ms = 0;
    std::vector<AgentInkItem> ink_items;
    std::vector<AgentRipple> ripples;
    std::vector<AgentTaskRow> tasks;
    bool tts_enabled = false;
    bool virtual_cursor_enabled = true;
    bool route_replies_to_captions = true;
    std::string display_target = "auto";
    std::vector<AgentRemoteDisplay> remote_displays;
    bool saving_config = false;
    std::string save_notice;
    bool save_notice_ok = true;

    // Self-evolving Playbook undo toast & entry counter
    std::string playbook_toast_id;
    std::string playbook_toast_label;
    std::string playbook_toast_rule;
    int64_t playbook_toast_expiry_ms = 0;
    int playbook_count = 0;

    bool has_playbook_toast() const { return !playbook_toast_id.empty() && !playbook_toast_rule.empty(); }
    bool has_goal() const { return !goal_text.empty(); }
    bool goal_running() const { return !goal_text.empty() && goal_state == "running"; }
    bool has_active_task() const;
    bool busy() const;
    std::string status_badge() const;
    std::string status_color() const;
};

enum class AgentSideEffectKind {
    SendTunnel,
    SetMicActive,
    SpeakTts,
    StopTts,
};

struct AgentSideEffect {
    AgentSideEffectKind kind = AgentSideEffectKind::StopTts;
    uint32_t tunnel_kind = 0;
    std::string text; // JSON payload for SendTunnel, speech text for SpeakTts
    bool mic_on = false;
    float tts_rate = 1.0f;
};

struct AgentReducerMessages {
    std::string host_unavailable =
        "当前被控电脑未安装或未启用 Playfast AI Core 数据包，请在电脑端 Playfast「设置 → AI 助手」安装 AI Core。";
    std::string not_configured = "尚未配置 AI 模型接口地址或 API 密钥，请在「设置 → AI 助手」中配置后再试。";
    std::string mic_error = "无法打开手机麦克风，请检查系统权限或设备录音设置。";
    std::string uipi_error = "目标窗口为管理员权限（Windows UIPI 拦截），请在被控端启用 Playfast 系统服务。";
    std::string config_saved_offline = "已保存到本机 Keystore，连接被控端后自动生效";
    std::string config_applying = "正在同步到被控端…";
    std::string config_applied = "设置已生效并同步至被控端";
    std::string stale_task_note = "连接已断开，任务已中断。";
    std::string goal_staged_offline = "当前未连接到被控端 MiniSkydive 服务，目标已暂存。";
    std::string goal_resume_offline = "当前未连接到被控端 MiniSkydive 服务，请连接后再试。";
};

struct AgentReducerOptions {
    uint32_t msg_ws_json = 1;
    uint32_t msg_rpc_request = 3;
    uint32_t msg_rpc_response = 4;
    uint32_t msg_host_status = 5;
    bool require_local_config = true;
    bool hydrate_on_bar_visible = false;
    bool initial_bar_visible = true;
    AgentReducerMessages messages;
};

using AgentConfigProviderFn = std::function<std::pair<std::string, std::string>()>;

class AgentProtocolReducer {
public:
    explicit AgentProtocolReducer(AgentReducerOptions options = {}, AgentConfigProviderFn config_provider = {});

    const AgentUiStateData &state() const { return state_; }
    const AgentReducerOptions &options() const { return options_; }

    void set_config_provider(AgentConfigProviderFn provider) { config_provider_ = std::move(provider); }
    void update_settings_meta(bool is_configured, bool virtual_cursor, bool route_replies_to_captions,
                              bool tts_enabled, std::string_view display_target);

    bool consume_pending_hydrate();
    std::vector<AgentSideEffect> fulfill_hydrate(std::string cfg_payload_json, std::string_view device_target);

    std::vector<AgentSideEffect> on_remote_connected();
    std::vector<AgentSideEffect> on_tunnel_message(uint32_t kind, std::string_view json_utf8, int64_t now_ms);
    std::vector<AgentSideEffect> on_toolbar_ai_clicked();
    std::vector<AgentSideEffect> set_bar_visible(bool visible);
    std::vector<AgentSideEffect> set_bar_expanded(bool expanded);
    void toggle_drawer(std::string_view drawer);
    void set_goal_bar_shown(bool shown);

    std::vector<AgentSideEffect> sync_updated_config();
    std::vector<AgentSideEffect> push_partial_config(std::string_view patch_json);
    std::vector<AgentSideEffect> push_device_target(std::string_view device_target);
    std::vector<AgentSideEffect> refresh_remote_displays();

    std::vector<AgentSideEffect> set_live(bool on, int64_t now_ms);
    std::vector<AgentSideEffect> start_push_to_talk(int64_t now_ms);
    std::vector<AgentSideEffect> finish_push_to_talk(int64_t now_ms, bool cancelled = false);
    std::vector<AgentSideEffect> on_mic_silence_detected(int64_t now_ms);
    std::vector<AgentSideEffect> on_mic_error(int64_t now_ms);

    std::vector<AgentSideEffect> send_text(std::string_view text, int64_t now_ms);
    std::vector<AgentSideEffect> set_goal(std::string_view text, bool start_now, int64_t now_ms);
    std::vector<AgentSideEffect> pause_goal();
    std::vector<AgentSideEffect> resume_goal(int64_t now_ms);
    std::vector<AgentSideEffect> toggle_goal_running(int64_t now_ms);
    std::vector<AgentSideEffect> clear_goal();

    std::vector<AgentSideEffect> rerun_task(std::string_view title, int64_t now_ms);
    void clear_completed_tasks();
    void clear_reply();
    void clear_caption();
    void clear_ink();
    void clear_save_notice();
    void set_save_notice(std::string_view message, bool ok);

    std::vector<AgentSideEffect> undo_playbook_entry(std::string_view entry_id = "");
    std::vector<AgentSideEffect> clear_playbook();
    void dismiss_playbook_toast();

    std::vector<AgentSideEffect> on_tts_speaking_changed(bool speaking);
    std::vector<AgentSideEffect> stop_task(bool pause_live, int64_t now_ms = 0);
    std::vector<AgentSideEffect> handle_escape_key(int64_t now_ms);

    bool tick_expiry(int64_t now_ms);
    void reset(bool keep_bar_visible = true);

    std::string dump_state_json() const;
    std::string dump_step_envelope_json(const std::vector<AgentSideEffect> &fx, bool need_hydrate) const;

private:
    std::vector<AgentSideEffect> build_hydrate_effects();
    void handle_rpc_response(const void *json_obj_ptr, int64_t now_ms);
    void handle_ws_event(const void *json_obj_ptr, int64_t now_ms, std::vector<AgentSideEffect> &fx);
    void handle_ink_draw(const void *json_obj_ptr, int64_t now_ms);
    void upsert_task(const void *json_obj_ptr, int64_t now_ms);
    void end_stale_tasks(std::string_view final_state, bool add_disconnect_note);
    void settle_idle_status_if_no_active_work();
    void show_say(std::string_view text, bool is_warning, int64_t now_ms);
    void show_message(std::string_view text, std::string_view role, bool is_voice, int64_t now_ms);
    std::string send_rpc_frame(std::string_view method, std::string_view path, std::string_view body_json, int &out_id);
    static std::string make_ws_frame(std::string_view type, std::string_view data_json);

    AgentReducerOptions options_;
    AgentConfigProviderFn config_provider_;
    AgentUiStateData state_;
    int next_rpc_id_ = 1;
    int pending_config_rpc_id_ = 0;
    int pending_displays_rpc_id_ = 0;
    int64_t last_esc_ms_ = 0;
    bool pending_hydrate_ = false;
    bool remote_active_ = true;
};

// ---------------------------------------------------------------------------
// Item 4: Stream resolution mode & bitrate normalization (shared Windows + Android)
// ---------------------------------------------------------------------------
inline constexpr uint32_t kStreamMinBitrateKbps = 2000;
inline constexpr uint32_t kStreamMaxBitrateKbps = 100000;
inline constexpr uint32_t kStreamDefaultBitrateKbps = 20000;

struct StreamViewTarget {
    uint32_t width = 0;  // 0 表示不限制，按被控端物理分辨率原生编码
    uint32_t height = 0;
};

// 规范化推流分辨率模式：
//   "match_device"（匹配本设备屏幕分辨率）、"native"（默认：原生物理分辨率，不降采样）、
//   "adaptive"（自适应客户端窗口）、
//   "cap_2160p" / "cap_1440p" / "cap_1080p" / "cap_720p"（最高编码分辨率上限）。
std::string normalize_resolution_mode(std::string_view raw);

// 规范化码率控制模式："auto"（默认：ABR 自适应上限）或 "fixed"（固定码率）。
std::string normalize_bitrate_mode(std::string_view raw);

// 裁剪目标码率至 [kStreamMinBitrateKbps, kStreamMaxBitrateKbps]（0 表示默认值 20000 kbps）。
uint32_t clamp_stream_bitrate_kbps(uint32_t bitrate_kbps);

// 根据分辨率模式、客户端视口物理像素尺寸与被控端当前屏幕物理尺寸（可选，用于竖屏自动翻转上限宽高）
// 计算应当发给 pf_session_set_view_size / config.view_{width,height} 的目标视口尺寸。
StreamViewTarget compute_effective_view_size(std::string_view resolution_mode, uint32_t viewport_w,
                                             uint32_t viewport_h, uint32_t remote_phys_w = 0,
                                             uint32_t remote_phys_h = 0);

// ---------------------------------------------------------------------------
// Item 5: Session failure classification & user-facing reason formatting
//         (shared by Windows desktop & Android controller)
// ---------------------------------------------------------------------------
// Error code constants mirror playfast/core.h pf_result values (zero header coupling).
inline constexpr int kSessionErrInvalidArgument = -1;
inline constexpr int kSessionErrOutOfMemory = -2;
inline constexpr int kSessionErrInternal = -3;
inline constexpr int kSessionErrUnsupported = -4;
inline constexpr int kSessionErrNotFound = -5;
inline constexpr int kSessionErrDevice = -6;
inline constexpr int kSessionErrConnection = -7;
inline constexpr int kSessionErrAuth = -8;
inline constexpr int kSessionErrBusy = -9;

struct SessionFailureContext {
    int error_code = 0;            // pf_result negative code (0 if unavailable)
    std::string raw_detail;        // pf_session_last_error() UTF-8 string (may be empty)
    bool direct_ip = false;        // true = LAN/Direct IP; false = signaling server control-code
    bool authenticated = false;    // true = dropped after authentication succeeded
    bool path_switching = false;   // true = switching P2P <-> UDP relay
    bool switching_to_relay = false;
};

struct SessionFailureInfo {
    std::string category;          // e.g. "busy", "offline", "signaling_timeout", "handshake_timeout", "auth_failed"
    std::string user_message;      // clear, actionable Chinese explanation for UI display
    bool should_invalidate_saved_code = false;
};

SessionFailureInfo classify_session_failure(const SessionFailureContext &ctx);
std::string dump_session_failure_json(const SessionFailureInfo &info);

// Shared input-block reason constants (mirroring pf_input_block_reason in core.h) & status helpers.
inline constexpr uint32_t kInputBlockNone = 0;
inline constexpr uint32_t kInputBlockLocalUser = 1;
inline constexpr uint32_t kInputBlockViewOnly = 2;
inline constexpr uint32_t kInputBlockElevated = 3;
inline constexpr uint32_t kInputBlockDesktopInaccessible = 4;
inline constexpr int kRelayUnavailableTimeoutMs = 5000;

std::string format_input_block_message(bool blocked, uint32_t reason, uint32_t remaining_ms);
std::string compute_relay_status(bool has_server_config, bool signaling_online, bool timed_out);
std::string compute_connection_stage(bool has_active_session, bool authenticated, bool frame_ready);

// ---------------------------------------------------------------------------
// Item 6: Server account login/register input validation & invite bundle parser
//         (pure C++20 stdlib, shared by Windows desktop & Android controller)
// ---------------------------------------------------------------------------
struct ParsedServerBundle {
    bool ok = false;
    bool use_tls = true;
    std::string host;
    uint16_t port = 443;
    std::string normalized_address; // e.g. "pf.example.com", "pf.example.com:8443", or "http://127.0.0.1:36882"
    std::string invite_code;        // uppercase invite code if "#inv=..." / "?inv=..." present
    std::string error_message;
};

ParsedServerBundle parse_server_bundle_input(std::string_view raw_input, uint16_t default_port = 443);
std::string dump_parsed_server_bundle_json(const ParsedServerBundle &bundle);
std::string build_server_web_portal_url(std::string_view raw_input, uint16_t default_port = 443);
bool is_valid_account_email_input(std::string_view raw, std::string &out_canonical);
bool is_valid_account_username_input(std::string_view raw, std::string &out_canonical);
bool is_valid_account_password_input(std::string_view raw);
bool is_valid_email_verification_code_input(std::string_view raw, std::string &out_code6);

} // namespace pf::client
