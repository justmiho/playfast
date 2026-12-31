#include "playfast/client_common.h"

#include "json_lite.h"
#include "utf8_util.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>

namespace pf::client {
namespace {

constexpr const char *kOpenAiRealtimeUrl = "wss://api.openai.com/v1/realtime";
constexpr const char *kOpenAiRealtimeModel = "gpt-4o-realtime-preview";
constexpr const char *kGeminiLiveUrl =
    "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
constexpr const char *kGeminiLiveModel = "gemini-2.0-flash-live-001";

constexpr int64_t kVoiceAsrTimeoutMs = 15000;
constexpr int64_t kPendingCommandTimeoutMs = 12000;
constexpr int64_t kDoubleEscWindowMs = 600;

bool is_known_preset_url(std::string_view url)
{
    const std::string_view t = trim_ascii(url);
    return t.empty() || t == "http://127.0.0.1:8000/v1" || t == kOpenAiRealtimeUrl || t == kGeminiLiveUrl;
}

bool is_known_preset_model(std::string_view model)
{
    const std::string_view t = trim_ascii(model);
    return t.empty() || t == "your-vision-model" || t == kOpenAiRealtimeModel || t == kGeminiLiveModel;
}

bool is_working_token(std::string_view raw)
{
    const std::string s = to_lower_ascii(trim_ascii(raw));
    return s == "working" || s == "thinking" || s == "planning" || s == "action" || s == "search" || s == "tool";
}

bool is_hex_color_token(std::string_view s)
{
    if (s.size() != 4 && s.size() != 7) {
        return false;
    }
    if (s[0] != '#') {
        return false;
    }
    for (size_t i = 1; i < s.size(); ++i) {
        if (!is_hex_digit(s[i])) {
            return false;
        }
    }
    return true;
}

// Pure UTF-8 DSML tag scanner (avoids locale-dependent std::regex on multi-byte UTF-8).
bool is_dsml_tag_prefix(std::string_view s)
{
    if (s.empty() || s[0] != '<') {
        return false;
    }
    s.remove_prefix(1);
    if (!s.empty() && s[0] == '/') {
        s.remove_prefix(1);
    }
    // Check fullwidth U+FF5C ("｜" = EF BD 9C) and ASCII '|' markers around "DSML".
    static constexpr std::array<std::string_view, 4> kMarkers = {
        "\xEF\xBD\x9C\xEF\xBD\x9C" "DSML" "\xEF\xBD\x9C\xEF\xBD\x9C",
        "||DSML||",
        "\xEF\xBD\x9C" "DSML" "\xEF\xBD\x9C",
        "|DSML|",
    };
    for (std::string_view m : kMarkers) {
        if (s.size() >= m.size() && s.substr(0, m.size()) == m) {
            return true;
        }
    }
    return false;
}

void skip_ws(std::string_view s, size_t &i) noexcept
{
    while (i < s.size() && is_ascii_space(static_cast<unsigned char>(s[i]))) {
        ++i;
    }
}

bool consume_icase(std::string_view s, size_t &i, std::string_view lit) noexcept
{
    if (s.size() - i < lit.size()) {
        return false;
    }
    if (!iequals_ascii(s.substr(i, lit.size()), lit)) {
        return false;
    }
    i += lit.size();
    return true;
}

bool consume_quoted(std::string_view s, size_t &i) noexcept
{
    if (i >= s.size() || (s[i] != '"' && s[i] != '\'')) {
        return false;
    }
    const char quote = s[i++];
    const size_t end = s.find(quote, i);
    if (end == std::string_view::npos) {
        return false;
    }
    i = end + 1;
    return true;
}

// Matches leading: (?:(?:name|key)\s*=\s*["'][^"']*["']\s+)?string\s*=\s*["'](?:true|false)["']\s*>\s*
size_t match_leading_dsml_inline_attr(std::string_view s) noexcept
{
    size_t i = 0;
    if (consume_icase(s, i, "name") || consume_icase(s, i, "key")) {
        skip_ws(s, i);
        if (i < s.size() && s[i] == '=') {
            ++i;
            skip_ws(s, i);
            if (!consume_quoted(s, i)) {
                return 0;
            }
            const size_t ws_start = i;
            skip_ws(s, i);
            if (i == ws_start) {
                return 0;
            }
        } else {
            i = 0;
        }
    }
    if (!consume_icase(s, i, "string")) {
        return 0;
    }
    skip_ws(s, i);
    if (i >= s.size() || s[i] != '=') {
        return 0;
    }
    ++i;
    skip_ws(s, i);
    if (i >= s.size() || (s[i] != '"' && s[i] != '\'')) {
        return 0;
    }
    const char quote = s[i++];
    if (!consume_icase(s, i, "true") && !consume_icase(s, i, "false")) {
        return 0;
    }
    if (i >= s.size() || s[i] != quote) {
        return 0;
    }
    ++i;
    skip_ws(s, i);
    if (i >= s.size() || s[i] != '>') {
        return 0;
    }
    ++i;
    skip_ws(s, i);
    return i;
}

std::string extract_rpc_error_message(const json::Value *body, int status)
{
    std::string raw;
    if (body != nullptr && body->is_object()) {
        raw = std::string(trim_ascii(body->get_string("error")));
        if (raw.empty()) raw = std::string(trim_ascii(body->get_string("detail")));
        if (raw.empty()) raw = std::string(trim_ascii(body->get_string("text")));
    }
    if (!raw.empty()) {
        std::string clipped;
        size_t pos = 0;
        size_t cp_count = 0;
        uint32_t cp = 0;
        while (cp_count < 180 && utf8_next_codepoint(raw, pos, cp)) {
            utf8_append_codepoint(clipped, cp);
            ++cp_count;
        }
        return "远端 AI 服务返回错误 (HTTP " + std::to_string(status) + ")：" + clipped;
    }
    return "远端 AI 服务请求失败 (HTTP " + std::to_string(status) + ")";
}

std::string truncate_codepoints(std::string_view raw, size_t max_cp)
{
    std::string out;
    size_t pos = 0;
    size_t count = 0;
    uint32_t cp = 0;
    while (count < max_cp && utf8_next_codepoint(raw, pos, cp)) {
        utf8_append_codepoint(out, cp);
        ++count;
    }
    return out;
}

bool starts_with_mic_emoji(std::string_view s) noexcept
{
    // UTF-8 for U+1F399 (🎙) = F0 9F 8E 99
    return s.size() >= 4 && static_cast<unsigned char>(s[0]) == 0xF0u && static_cast<unsigned char>(s[1]) == 0x9Fu &&
           static_cast<unsigned char>(s[2]) == 0x8Eu && static_cast<unsigned char>(s[3]) == 0x99u;
}

} // namespace

// ---------------------------------------------------------------------------
// Settings helpers
// ---------------------------------------------------------------------------
std::string clean_ascii_field(std::string_view raw)
{
    std::string normalized;
    normalized.reserve(raw.size());
    size_t pos = 0;
    uint32_t cp = 0;
    while (utf8_next_codepoint(raw, pos, cp)) {
        if ((cp >= 0x2010u && cp <= 0x2015u) || cp == 0x2212u || cp == 0xFE58u || cp == 0xFE63u || cp == 0xFF0Du) {
            normalized.push_back('-');
        } else if (cp == 0xFF1Au) {
            normalized.push_back(':');
        } else if (cp == 0xFF0Fu) {
            normalized.push_back('/');
        } else if (cp >= 0x21u && cp <= 0x7Eu) {
            normalized.push_back(static_cast<char>(cp));
        }
        // Spaces and invisible/non-ASCII code points (e.g. U+200B) are dropped.
    }
    return normalized;
}

std::string normalize_dialect(std::string_view raw)
{
    const std::string_view t = trim_ascii(raw);
    if (t == "openai_realtime") return "openai_realtime";
    if (t == "gemini_live") return "gemini_live";
    return "deepseek";
}

std::string normalize_asr_mode(std::string_view raw)
{
    return (trim_ascii(raw) == "http") ? "http" : "local";
}

std::string normalize_asr_profile(std::string_view raw)
{
    const std::string_view t = trim_ascii(raw);
    return t.empty() ? "sensevoice-small" : std::string(t);
}

std::string normalize_device_target(std::string_view raw)
{
    return (trim_ascii(raw) == "android") ? "android" : "windows";
}

std::string normalize_display_target(std::string_view raw)
{
    const std::string_view t = trim_ascii(raw);
    return t.empty() ? "auto" : std::string(t);
}

std::string dialect_preset_url(std::string_view dialect)
{
    const std::string d = normalize_dialect(dialect);
    if (d == "openai_realtime") return kOpenAiRealtimeUrl;
    if (d == "gemini_live") return kGeminiLiveUrl;
    return {};
}

std::string dialect_preset_model(std::string_view dialect)
{
    const std::string d = normalize_dialect(dialect);
    if (d == "openai_realtime") return kOpenAiRealtimeModel;
    if (d == "gemini_live") return kGeminiLiveModel;
    return {};
}

std::pair<std::string, std::string> select_dialect_presets(std::string_view current_url,
                                                           std::string_view current_model,
                                                           std::string_view next_dialect)
{
    const std::string next_url = is_known_preset_url(current_url) ? dialect_preset_url(next_dialect) : std::string(current_url);
    const std::string next_model =
        is_known_preset_model(current_model) ? dialect_preset_model(next_dialect) : std::string(current_model);
    return {next_url, next_model};
}

std::string build_remote_config_payload_json(const AgentSettingsData &settings, std::string_view plain_api_key,
                                             std::string_view plain_asr_api_key, bool include_secrets)
{
    json::Value obj = json::Value::make_object();
    obj.set("dialect", normalize_dialect(settings.dialect));
    if (!settings.url.empty()) obj.set("url", settings.url);
    if (!settings.model.empty()) obj.set("model", settings.model);
    if (include_secrets) {
        obj.set("token", std::string(plain_api_key));
    }

    json::Value asr = json::Value::make_object();
    asr.set("mode", normalize_asr_mode(settings.asr_mode));
    asr.set("local_profile", normalize_asr_profile(settings.asr_profile));
    if (!settings.asr_endpoint.empty()) asr.set("endpoint", settings.asr_endpoint);
    if (!settings.asr_model.empty()) asr.set("model", settings.asr_model);
    if (include_secrets) {
        asr.set("api_key", std::string(plain_asr_api_key));
    }
    obj.set("asr", std::move(asr));

    json::Value tts = json::Value::make_object();
    tts.set("enabled", settings.tts_enabled);
    obj.set("tts", std::move(tts));

    json::Value capture = json::Value::make_object();
    capture.set("max_edge", std::clamp(settings.capture_max_edge, kMinCaptureEdge, kMaxCaptureEdge));
    capture.set("jpeg_quality", std::clamp(settings.capture_jpeg_quality, kMinJpegQuality, kMaxJpegQuality));
    obj.set("capture", std::move(capture));

    obj.set("virtual_cursor", settings.virtual_cursor);
    obj.set("display_target", normalize_display_target(settings.display_target));

    json::Value pf_ext = json::Value::make_object();
    pf_ext.set("max_steps_per_task", std::clamp(settings.max_steps_per_task, kMinMaxStepsPerTask, kMaxMaxStepsPerTask));
    pf_ext.set("click_hover_ms", std::clamp(settings.click_hover_ms, kMinClickMs, kMaxClickMs));
    pf_ext.set("click_hold_ms", std::clamp(settings.click_hold_ms, kMinClickMs, kMaxClickMs));
    pf_ext.set("remote_esc_stop", settings.remote_esc_stop);
    obj.set("playfast", std::move(pf_ext));

    return json::dump(obj);
}

std::string build_playfast_patch_json(int max_steps_per_task, int click_hover_ms, int click_hold_ms,
                                      bool remote_esc_stop)
{
    json::Value pf_ext = json::Value::make_object();
    pf_ext.set("max_steps_per_task", std::clamp(max_steps_per_task, kMinMaxStepsPerTask, kMaxMaxStepsPerTask));
    pf_ext.set("click_hover_ms", std::clamp(click_hover_ms, kMinClickMs, kMaxClickMs));
    pf_ext.set("click_hold_ms", std::clamp(click_hold_ms, kMinClickMs, kMaxClickMs));
    pf_ext.set("remote_esc_stop", remote_esc_stop);
    json::Value payload = json::Value::make_object();
    payload.set("playfast", std::move(pf_ext));
    return json::dump(payload);
}

std::string sanitize_model_display_text(std::string_view raw)
{
    const std::string_view trimmed = trim_ascii(raw);
    if (trimmed.empty()) {
        return {};
    }
    std::string out;
    out.reserve(trimmed.size());
    size_t i = 0;
    while (i < trimmed.size()) {
        if (trimmed[i] == '<' && is_dsml_tag_prefix(trimmed.substr(i))) {
            const size_t close = trimmed.find('>', i + 1);
            if (close != std::string_view::npos) {
                i = close + 1;
                continue;
            }
        }
        out.push_back(trimmed[i++]);
    }
    std::string_view sv = trim_ascii(out);
    if (sv.empty()) {
        return {};
    }
    const size_t attr_len = match_leading_dsml_inline_attr(sv);
    if (attr_len > 0) {
        sv.remove_prefix(attr_len);
        sv = trim_ascii(sv);
    }
    return std::string(sv);
}

std::string ink_color_hex(std::string_view name)
{
    const std::string key = to_lower_ascii(trim_ascii(name));
    if (is_hex_color_token(key)) {
        return key;
    }
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 22> kPalette = {{
        {"coral", "#FF685C"},  {"amber", "#FFB547"},  {"gold", "#F5C451"},   {"sky", "#38BDF8"},
        {"cyan", "#22D3EE"},   {"mint", "#34D399"},   {"emerald", "#10B981"},{"green", "#22C55E"},
        {"rose", "#F472B6"},   {"pink", "#EC4899"},   {"red", "#EF4444"},    {"violet", "#A78BFA"},
        {"purple", "#9333EA"}, {"blue", "#3B82F6"},   {"orange", "#FB923C"}, {"yellow", "#FACC15"},
        {"white", "#F8FAFC"},  {"ink", "#162235"},    {"black", "#111827"},  {"gray", "#94A3B8"},
        {"grey", "#94A3B8"},   {"brown", "#92400E"},
    }};
    for (const auto &entry : kPalette) {
        if (entry.first == key) {
            return std::string(entry.second);
        }
    }
    return "#38BDF8";
}

// ---------------------------------------------------------------------------
// AgentUiStateData computed properties
// ---------------------------------------------------------------------------
bool AgentUiStateData::has_active_task() const
{
    for (const auto &row : tasks) {
        if (row.state == "active") {
            return true;
        }
    }
    return false;
}

bool AgentUiStateData::busy() const
{
    if (goal_running() || awaiting_voice_asr || pending_command_deadline_ms > 0) {
        return true;
    }
    if (has_active_task()) {
        return true;
    }
    const std::string l = to_lower_ascii(trim_ascii(status_label));
    const std::string d = to_lower_ascii(trim_ascii(status_detail));
    return is_working_token(l) || is_working_token(d) || l == "hearing" || d == "hearing";
}

std::string AgentUiStateData::status_badge() const
{
    const std::string raw = to_lower_ascii(trim_ascii(status_detail.empty() ? status_label : status_detail));
    if (raw == "listening") return "监听中";
    if (raw == "live") return "在线";
    if (raw == "hearing") return "识别中";
    if (raw == "thinking") return "思考中";
    if (raw == "planning") return "规划中";
    if (raw == "working" || raw == "action") return "执行中";
    if (raw == "search") return "检索中";
    if (raw == "tool") return "工具";
    if (raw == "paused") return "已暂停";
    if (raw == "idle") return "待机";
    if (raw == "connecting") return "同步中";
    if (raw == "reconnecting") return "重连中";
    if (!host_available) return "离线";
    return live_on ? "监听中" : "已暂停";
}

std::string AgentUiStateData::status_color() const
{
    if (!host_available) return "#F59E0B";
    if (to_lower_ascii(trim_ascii(status_label)) == "hearing") return "#38BDF8";
    if (busy()) return "#22D3EE";
    if (live_on) return "#10B981";
    return "#94A3B8";
}

// ---------------------------------------------------------------------------
// AgentProtocolReducer
// ---------------------------------------------------------------------------
AgentProtocolReducer::AgentProtocolReducer(AgentReducerOptions options, AgentConfigProviderFn config_provider)
    : options_(std::move(options)), config_provider_(std::move(config_provider))
{
    state_.bar_visible = options_.initial_bar_visible;
}

void AgentProtocolReducer::update_settings_meta(bool is_configured, bool virtual_cursor, bool route_replies_to_captions,
                                                bool tts_enabled, std::string_view display_target)
{
    state_.is_configured = is_configured;
    state_.virtual_cursor_enabled = virtual_cursor;
    state_.route_replies_to_captions = route_replies_to_captions;
    state_.tts_enabled = tts_enabled;
    state_.display_target = normalize_display_target(display_target);
}

bool AgentProtocolReducer::consume_pending_hydrate()
{
    const bool v = pending_hydrate_;
    pending_hydrate_ = false;
    return v;
}

std::string AgentProtocolReducer::make_ws_frame(std::string_view type, std::string_view data_json)
{
    std::string out;
    out.reserve(type.size() + data_json.size() + 32);
    out.append("{\"type\":");
    json::Value t(type);
    out.append(json::dump(t));
    out.append(",\"data\":");
    out.append(data_json.empty() ? "{}" : data_json);
    out.push_back('}');
    return out;
}

std::string AgentProtocolReducer::send_rpc_frame(std::string_view method, std::string_view path,
                                                 std::string_view body_json, int &out_id)
{
    out_id = next_rpc_id_++;
    std::string out;
    out.reserve(method.size() + path.size() + body_json.size() + 48);
    out.append("{\"id\":");
    out.append(std::to_string(out_id));
    out.append(",\"method\":");
    out.append(json::dump(json::Value(method)));
    out.append(",\"path\":");
    out.append(json::dump(json::Value(path)));
    if (!body_json.empty()) {
        out.append(",\"body\":");
        out.append(body_json);
    }
    out.push_back('}');
    return out;
}

std::vector<AgentSideEffect> AgentProtocolReducer::fulfill_hydrate(std::string cfg_payload_json,
                                                                   std::string_view device_target)
{
    pending_hydrate_ = false;
    std::vector<AgentSideEffect> fx;

    int cfg_id = 0;
    std::string cfg_frame = send_rpc_frame("POST", "/v1/config", cfg_payload_json, cfg_id);
    secure_wipe(cfg_payload_json);
    pending_config_rpc_id_ = cfg_id;
    fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_rpc_request, std::move(cfg_frame), false, 1.0f});

    const std::string_view dev = trim_ascii(device_target);
    if (!dev.empty()) {
        json::Value dev_body = json::Value::make_object();
        dev_body.set("device_target", std::string(dev));
        int dev_id = 0;
        std::string dev_frame = send_rpc_frame("POST", "/v1/device", json::dump(dev_body), dev_id);
        fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_rpc_request, std::move(dev_frame), false, 1.0f});
    }

    int disp_id = 0;
    std::string disp_frame = send_rpc_frame("GET", "/v1/displays", "", disp_id);
    pending_displays_rpc_id_ = disp_id;
    fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_rpc_request, std::move(disp_frame), false, 1.0f});
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::build_hydrate_effects()
{
    if (!remote_active_) {
        return {};
    }
    if (config_provider_) {
        auto [cfg_json, dev_target] = config_provider_();
        return fulfill_hydrate(std::move(cfg_json), dev_target);
    }
    pending_hydrate_ = true;
    return {};
}

std::vector<AgentSideEffect> AgentProtocolReducer::on_remote_connected()
{
    remote_active_ = true;
    if (state_.host_available) {
        if (!state_.session_connected) {
            state_.status_label = "Paused";
            state_.status_detail.clear();
            const bool should_hydrate =
                (options_.hydrate_on_bar_visible ? state_.bar_visible : state_.bar_expanded) || state_.is_configured;
            if (should_hydrate) {
                return build_hydrate_effects();
            }
        }
    } else {
        state_.session_connected = false;
        state_.live_on = false;
        state_.status_label = "Connecting";
        state_.status_detail.clear();
    }
    return {};
}

std::vector<AgentSideEffect> AgentProtocolReducer::on_tunnel_message(uint32_t kind, std::string_view json_utf8,
                                                                     int64_t now_ms)
{
    auto parsed = json::parse(json_utf8);
    if (!parsed || !parsed->is_object()) {
        return {};
    }
    std::vector<AgentSideEffect> fx;
    if (kind == options_.msg_host_status) {
        const bool avail = parsed->get_bool("available", false);
        if (!avail) {
            const std::string err = parsed->get_string("error");
            state_.host_available = false;
            state_.session_connected = false;
            state_.live_on = false;
            state_.ptt_recording = false;
            state_.awaiting_voice_asr = false;
            state_.awaiting_voice_deadline_ms = 0;
            state_.pending_command_deadline_ms = 0;
            state_.status_label = "Offline";
            state_.status_detail.clear();
            if (state_.goal_running()) {
                state_.goal_state = "paused";
            }
            end_stale_tasks("stopped", false);
            state_.remote_displays.clear();
            state_.saving_config = false;
            fx.push_back({AgentSideEffectKind::SetMicActive, 0, {}, false, 1.0f});
            if (!err.empty()) {
                show_say(err, true, now_ms);
            }
        } else {
            state_.host_available = true;
            state_.status_label = "Paused";
            state_.status_detail.clear();
            const bool should_hydrate =
                (options_.hydrate_on_bar_visible ? state_.bar_visible : state_.bar_expanded) || state_.is_configured;
            if (should_hydrate) {
                auto hfx = build_hydrate_effects();
                fx.insert(fx.end(), hfx.begin(), hfx.end());
            }
        }
    } else if (kind == options_.msg_rpc_response) {
        handle_rpc_response(&(*parsed), now_ms);
    } else if (kind == options_.msg_ws_json) {
        handle_ws_event(&(*parsed), now_ms, fx);
    }
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::on_toolbar_ai_clicked()
{
    if (!state_.bar_visible) {
        state_.bar_visible = true;
        state_.bar_expanded = true;
        if (state_.host_available && !state_.session_connected) {
            return build_hydrate_effects();
        }
        return {};
    }
    state_.bar_expanded = !state_.bar_expanded;
    if (!state_.bar_expanded) {
        state_.active_drawer.clear();
    }
    if (state_.bar_expanded && state_.host_available && !state_.session_connected) {
        return build_hydrate_effects();
    }
    return {};
}

std::vector<AgentSideEffect> AgentProtocolReducer::set_bar_visible(bool visible)
{
    state_.bar_visible = visible;
    if (!visible) {
        state_.bar_expanded = false;
        state_.active_drawer.clear();
    } else if (options_.hydrate_on_bar_visible && remote_active_ && state_.host_available && !state_.session_connected) {
        return build_hydrate_effects();
    }
    return {};
}

std::vector<AgentSideEffect> AgentProtocolReducer::set_bar_expanded(bool expanded)
{
    if (expanded) {
        state_.bar_visible = true;
    }
    state_.bar_expanded = expanded;
    if (!expanded) {
        state_.active_drawer.clear();
    }
    if (expanded && state_.host_available && !state_.session_connected) {
        return build_hydrate_effects();
    }
    return {};
}

void AgentProtocolReducer::toggle_drawer(std::string_view drawer)
{
    if (state_.active_drawer == drawer) {
        state_.active_drawer.clear();
    } else {
        state_.active_drawer = std::string(drawer);
    }
}

void AgentProtocolReducer::set_goal_bar_shown(bool shown)
{
    state_.goal_bar_shown = shown;
}

std::vector<AgentSideEffect> AgentProtocolReducer::sync_updated_config()
{
    if (remote_active_ && state_.host_available) {
        state_.saving_config = true;
        state_.save_notice = options_.messages.config_applying;
        state_.save_notice_ok = true;
        return build_hydrate_effects();
    }
    state_.saving_config = false;
    state_.save_notice = options_.messages.config_saved_offline;
    state_.save_notice_ok = true;
    return {};
}

std::vector<AgentSideEffect> AgentProtocolReducer::push_partial_config(std::string_view patch_json)
{
    if (!remote_active_ || !state_.host_available) {
        return {};
    }
    int id = 0;
    std::string frame = send_rpc_frame("POST", "/v1/config", patch_json, id);
    return {{AgentSideEffectKind::SendTunnel, options_.msg_rpc_request, std::move(frame), false, 1.0f}};
}

std::vector<AgentSideEffect> AgentProtocolReducer::push_device_target(std::string_view device_target)
{
    if (!remote_active_ || !state_.host_available) {
        return {};
    }
    json::Value body = json::Value::make_object();
    body.set("device_target", normalize_device_target(device_target));
    int id = 0;
    std::string frame = send_rpc_frame("POST", "/v1/device", json::dump(body), id);
    return {{AgentSideEffectKind::SendTunnel, options_.msg_rpc_request, std::move(frame), false, 1.0f}};
}

std::vector<AgentSideEffect> AgentProtocolReducer::refresh_remote_displays()
{
    if (!remote_active_ || !state_.host_available) {
        return {};
    }
    int id = 0;
    std::string frame = send_rpc_frame("GET", "/v1/displays", "", id);
    pending_displays_rpc_id_ = id;
    return {{AgentSideEffectKind::SendTunnel, options_.msg_rpc_request, std::move(frame), false, 1.0f}};
}

std::vector<AgentSideEffect> AgentProtocolReducer::set_live(bool on, int64_t now_ms)
{
    if (on) {
        if (!remote_active_ || !state_.host_available) {
            show_say(options_.messages.host_unavailable, true, now_ms);
            return {};
        }
        if (options_.require_local_config && !state_.is_configured) {
            show_say(options_.messages.not_configured, true, now_ms);
            return {};
        }
    }
    std::vector<AgentSideEffect> fx;
    if (on && !state_.session_connected) {
        fx = build_hydrate_effects();
    }
    state_.live_on = on;
    if (on) {
        state_.ptt_recording = false;
    }
    if (!state_.busy()) {
        state_.status_label = on ? "Listening" : "Paused";
        state_.status_detail.clear();
    }
    fx.push_back({AgentSideEffectKind::SetMicActive, 0, {}, on, 1.0f});
    if (remote_active_ && state_.host_available) {
        fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json,
                      make_ws_frame(on ? "live.start" : "live.stop", "{}"), false, 1.0f});
    }
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::start_push_to_talk(int64_t now_ms)
{
    if (!remote_active_ || !state_.host_available) {
        show_say(options_.messages.host_unavailable, true, now_ms);
        return {};
    }
    if (options_.require_local_config && !state_.is_configured) {
        show_say(options_.messages.not_configured, true, now_ms);
        return {};
    }
    if (state_.ptt_recording) {
        return {};
    }
    std::vector<AgentSideEffect> fx;
    if (!state_.session_connected) {
        fx = build_hydrate_effects();
    }
    if (state_.live_on) {
        fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json, make_ws_frame("live.stop", "{}"), false, 1.0f});
    }
    state_.live_on = false;
    state_.ptt_recording = true;
    state_.status_label = "Listening";
    state_.status_detail.clear();
    state_.reply_warning = false;
    fx.push_back({AgentSideEffectKind::SetMicActive, 0, {}, true, 1.0f});
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::finish_push_to_talk(int64_t now_ms, bool cancelled)
{
    if (!state_.ptt_recording) {
        return {};
    }
    if (cancelled) {
        state_.ptt_recording = false;
        state_.awaiting_voice_asr = false;
        state_.awaiting_voice_deadline_ms = 0;
        state_.pending_command_deadline_ms = 0;
        state_.status_label = "Paused";
        state_.status_detail.clear();
    } else {
        state_.ptt_recording = false;
        state_.awaiting_voice_asr = true;
        state_.awaiting_voice_deadline_ms = now_ms + kVoiceAsrTimeoutMs;
        state_.pending_command_deadline_ms = 0;
        state_.status_label = "Hearing";
        state_.status_detail.clear();
        state_.caption_text.clear();
        state_.caption_expiry_ms = 0;
        state_.reply_text.clear();
        state_.reply_warning = false;
        state_.reply_expiry_ms = 0;
    }
    std::vector<AgentSideEffect> fx;
    fx.push_back({AgentSideEffectKind::SetMicActive, 0, {}, false, 1.0f});
    if (remote_active_ && state_.host_available) {
        fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json,
                      make_ws_frame(cancelled ? "live.stop" : "input.audio.end", "{}"), false, 1.0f});
    }
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::on_mic_silence_detected(int64_t now_ms)
{
    state_.ptt_recording = false;
    state_.awaiting_voice_asr = false;
    state_.awaiting_voice_deadline_ms = 0;
    state_.pending_command_deadline_ms = 0;
    state_.status_label = state_.live_on ? "Listening" : "Paused";
    state_.status_detail.clear();
    show_say("未检测到麦克风声音（模拟器或设备麦克风可能处于静音），请检查麦克风输入或短按 AI 球输入文字。", true, now_ms);
    if (!remote_active_ || !state_.host_available) {
        return {};
    }
    return {{AgentSideEffectKind::SendTunnel, options_.msg_ws_json, make_ws_frame("live.stop", "{}"), false, 1.0f}};
}

std::vector<AgentSideEffect> AgentProtocolReducer::on_mic_error(int64_t now_ms)
{
    std::vector<AgentSideEffect> fx;
    if (state_.ptt_recording) {
        fx = finish_push_to_talk(now_ms, true);
    } else if (state_.live_on) {
        fx = set_live(false, now_ms);
    }
    show_say(options_.messages.mic_error, true, now_ms);
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::send_text(std::string_view text, int64_t now_ms)
{
    const std::string_view cleaned = trim_ascii(text);
    if (cleaned.empty()) {
        return {};
    }
    if (!remote_active_ || !state_.host_available) {
        show_say(options_.messages.host_unavailable, true, now_ms);
        return {};
    }
    if (options_.require_local_config && !state_.is_configured) {
        show_say(options_.messages.not_configured, true, now_ms);
        return {};
    }
    std::vector<AgentSideEffect> fx;
    if (!state_.session_connected) {
        fx = build_hydrate_effects();
    }
    state_.awaiting_voice_asr = false;
    state_.awaiting_voice_deadline_ms = 0;
    state_.pending_command_deadline_ms = now_ms + kPendingCommandTimeoutMs;
    state_.status_label = "Working";
    state_.status_detail = "Thinking";
    state_.reply_warning = false;
    show_message(cleaned, "user", false, now_ms);

    json::Value data = json::Value::make_object();
    data.set("text", std::string(cleaned));
    fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json,
                  make_ws_frame("input.text.append", json::dump(data)), false, 1.0f});
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::set_goal(std::string_view text, bool start_now, int64_t now_ms)
{
    const std::string_view cleaned = trim_ascii(text);
    if (cleaned.empty()) {
        return clear_goal();
    }
    if (options_.require_local_config && !state_.is_configured) {
        show_message(options_.messages.not_configured, "warning", false, now_ms);
        return {};
    }
    state_.goal_text = std::string(cleaned);
    if (!remote_active_ || !state_.host_available) {
        state_.goal_state = "paused";
        if (start_now) {
            show_message(options_.messages.goal_staged_offline, "warning", false, now_ms);
        }
        return {};
    }
    std::vector<AgentSideEffect> fx;
    if (!state_.session_connected) {
        fx = build_hydrate_effects();
    }
    state_.goal_state = start_now ? "running" : "paused";
    if (start_now) {
        state_.awaiting_voice_asr = false;
        state_.awaiting_voice_deadline_ms = 0;
        state_.pending_command_deadline_ms = now_ms + kPendingCommandTimeoutMs;
        state_.status_label = "Working";
        state_.status_detail = "Thinking";
    }
    json::Value data = json::Value::make_object();
    data.set("text", std::string(cleaned));
    data.set("active", start_now);
    fx.push_back(
        {AgentSideEffectKind::SendTunnel, options_.msg_ws_json, make_ws_frame("goal.set", json::dump(data)), false, 1.0f});
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::pause_goal()
{
    if (state_.goal_text.empty()) {
        return {};
    }
    end_stale_tasks("stopped", false);
    state_.goal_state = "paused";
    state_.pending_command_deadline_ms = 0;
    state_.status_label = state_.live_on ? "Listening" : "Paused";
    state_.status_detail.clear();
    std::vector<AgentSideEffect> fx;
    fx.push_back({AgentSideEffectKind::StopTts, 0, {}, false, 1.0f});
    if (remote_active_ && state_.host_available) {
        fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json, make_ws_frame("goal.pause", "{}"), false, 1.0f});
    }
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::resume_goal(int64_t now_ms)
{
    if (state_.goal_text.empty()) {
        return {};
    }
    if (!remote_active_ || !state_.host_available) {
        show_message(options_.messages.goal_resume_offline, "warning", false, now_ms);
        return {};
    }
    if (options_.require_local_config && !state_.is_configured) {
        show_message(options_.messages.not_configured, "warning", false, now_ms);
        return {};
    }
    std::vector<AgentSideEffect> fx;
    if (!state_.session_connected) {
        fx = build_hydrate_effects();
    }
    state_.goal_state = "running";
    state_.awaiting_voice_asr = false;
    state_.awaiting_voice_deadline_ms = 0;
    state_.pending_command_deadline_ms = now_ms + kPendingCommandTimeoutMs;
    state_.status_label = "Working";
    state_.status_detail = "Thinking";
    json::Value data = json::Value::make_object();
    data.set("text", state_.goal_text);
    fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json, make_ws_frame("goal.resume", json::dump(data)),
                  false, 1.0f});
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::toggle_goal_running(int64_t now_ms)
{
    if (state_.goal_text.empty()) {
        return {};
    }
    return (state_.goal_state == "running") ? pause_goal() : resume_goal(now_ms);
}

std::vector<AgentSideEffect> AgentProtocolReducer::clear_goal()
{
    const bool was_running = state_.goal_running();
    if (was_running) {
        end_stale_tasks("stopped", false);
        state_.pending_command_deadline_ms = 0;
        state_.status_label = state_.live_on ? "Listening" : "Paused";
        state_.status_detail.clear();
    }
    state_.goal_text.clear();
    state_.goal_state.clear();
    state_.goal_bar_shown = false;
    std::vector<AgentSideEffect> fx;
    fx.push_back({AgentSideEffectKind::StopTts, 0, {}, false, 1.0f});
    if (remote_active_ && state_.host_available) {
        fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json, make_ws_frame("goal.clear", "{}"), false, 1.0f});
    }
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::rerun_task(std::string_view title, int64_t now_ms)
{
    return send_text(title, now_ms);
}

void AgentProtocolReducer::clear_completed_tasks()
{
    state_.tasks.erase(std::remove_if(state_.tasks.begin(), state_.tasks.end(),
                                      [](const AgentTaskRow &row) { return row.state != "active"; }),
                       state_.tasks.end());
}

void AgentProtocolReducer::clear_reply()
{
    state_.reply_text.clear();
    state_.reply_warning = false;
    state_.reply_voice = false;
    state_.reply_expiry_ms = 0;
    state_.caption_text.clear();
    state_.caption_expiry_ms = 0;
}

void AgentProtocolReducer::clear_caption()
{
    state_.caption_text.clear();
    state_.caption_expiry_ms = 0;
}

void AgentProtocolReducer::clear_ink()
{
    state_.ink_items.clear();
    state_.cursor_visible = false;
    state_.cursor_expiry_ms = 0;
    state_.ripples.clear();
}

void AgentProtocolReducer::clear_save_notice()
{
    state_.save_notice.clear();
}

void AgentProtocolReducer::set_save_notice(std::string_view message, bool ok)
{
    state_.saving_config = false;
    state_.save_notice = std::string(message);
    state_.save_notice_ok = ok;
}

std::vector<AgentSideEffect> AgentProtocolReducer::on_tts_speaking_changed(bool speaking)
{
    if (!remote_active_ || !state_.host_available) {
        return {};
    }
    json::Value data = json::Value::make_object();
    data.set("speaking", speaking);
    return {{AgentSideEffectKind::SendTunnel, options_.msg_ws_json, make_ws_frame("tts.state", json::dump(data)), false,
             1.0f}};
}

std::vector<AgentSideEffect> AgentProtocolReducer::stop_task(bool pause_live, int64_t)
{
    std::vector<AgentSideEffect> fx;
    fx.push_back({AgentSideEffectKind::StopTts, 0, {}, false, 1.0f});
    if (state_.ptt_recording || (pause_live && state_.live_on)) {
        fx.push_back({AgentSideEffectKind::SetMicActive, 0, {}, false, 1.0f});
    }
    if (pause_live) {
        state_.live_on = false;
    }
    state_.ptt_recording = false;
    state_.awaiting_voice_asr = false;
    state_.awaiting_voice_deadline_ms = 0;
    state_.pending_command_deadline_ms = 0;
    if (state_.goal_running()) {
        state_.goal_state = "paused";
    }
    state_.status_label = state_.live_on ? "Listening" : "Paused";
    state_.status_detail.clear();
    end_stale_tasks("stopped", false);
    if (remote_active_ && state_.host_available) {
        json::Value data = json::Value::make_object();
        data.set("scope", pause_live ? "escape" : "user");
        fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json,
                      make_ws_frame("computer.input.nack", json::dump(data)), false, 1.0f});
    }
    return fx;
}

std::vector<AgentSideEffect> AgentProtocolReducer::handle_escape_key(int64_t now_ms)
{
    const bool is_double = (last_esc_ms_ > 0 && (now_ms - last_esc_ms_) <= kDoubleEscWindowMs);
    last_esc_ms_ = now_ms;
    return stop_task(is_double, now_ms);
}

bool AgentProtocolReducer::tick_expiry(int64_t now_ms)
{
    bool changed = false;
    if (!state_.reply_text.empty() && state_.reply_expiry_ms > 0 && now_ms >= state_.reply_expiry_ms) {
        state_.reply_text.clear();
        state_.reply_warning = false;
        state_.reply_voice = false;
        state_.reply_expiry_ms = 0;
        changed = true;
    }
    if (!state_.caption_text.empty() && state_.caption_expiry_ms > 0 && now_ms >= state_.caption_expiry_ms) {
        state_.caption_text.clear();
        state_.caption_expiry_ms = 0;
        changed = true;
    }
    if (state_.cursor_visible && state_.cursor_expiry_ms > 0 && now_ms >= state_.cursor_expiry_ms) {
        state_.cursor_visible = false;
        state_.cursor_expiry_ms = 0;
        changed = true;
    }
    const size_t ink_before = state_.ink_items.size();
    state_.ink_items.erase(std::remove_if(state_.ink_items.begin(), state_.ink_items.end(),
                                          [now_ms](const AgentInkItem &item) { return item.expires_at_ms <= now_ms; }),
                           state_.ink_items.end());
    if (state_.ink_items.size() != ink_before) {
        changed = true;
    }
    const size_t rip_before = state_.ripples.size();
    state_.ripples.erase(std::remove_if(state_.ripples.begin(), state_.ripples.end(),
                                        [now_ms](const AgentRipple &r) { return r.expires_at_ms <= now_ms; }),
                         state_.ripples.end());
    if (state_.ripples.size() != rip_before) {
        changed = true;
    }
    if (state_.pending_command_deadline_ms > 0 && now_ms >= state_.pending_command_deadline_ms) {
        const bool has_active = state_.has_active_task();
        state_.pending_command_deadline_ms = 0;
        if (!has_active) {
            state_.status_label = state_.live_on ? "Listening" : "Paused";
            state_.status_detail.clear();
            show_say("被控端 AI 引擎未响应，请重试或检查被控电脑 AI 状态。", true, now_ms);
        }
        changed = true;
    }
    if (state_.awaiting_voice_asr && state_.awaiting_voice_deadline_ms > 0 && now_ms >= state_.awaiting_voice_deadline_ms) {
        state_.awaiting_voice_asr = false;
        state_.awaiting_voice_deadline_ms = 0;
        state_.status_label = state_.live_on ? "Listening" : "Paused";
        state_.status_detail.clear();
        show_say(
            "远端语音识别超时（被控电脑可能正在首次下载离线语音模型或未安装离线语音包），可在 AI 设置切换在线语音识别或直接输入文字。",
            true, now_ms);
        changed = true;
    }
    return changed;
}

void AgentProtocolReducer::reset(bool keep_bar_visible)
{
    pending_config_rpc_id_ = 0;
    pending_displays_rpc_id_ = 0;
    pending_hydrate_ = false;
    last_esc_ms_ = 0;
    const bool keep_configured = state_.is_configured;
    const bool keep_vc = state_.virtual_cursor_enabled;
    const bool keep_cap = state_.route_replies_to_captions;
    const bool keep_tts = state_.tts_enabled;
    const std::string keep_disp = state_.display_target;
    const std::string keep_goal_text = keep_bar_visible ? std::string{} : state_.goal_text;
    const std::string keep_goal_state = (!keep_bar_visible && !keep_goal_text.empty() && state_.goal_running())
                                            ? std::string("paused")
                                            : (!keep_bar_visible ? state_.goal_state : std::string{});
    auto keep_tasks = keep_bar_visible ? std::vector<AgentTaskRow>{} : state_.tasks;
    if (!keep_bar_visible) {
        remote_active_ = false;
        for (auto &row : keep_tasks) {
            if (row.state == "active") {
                row.state = "stopped";
                if (!options_.messages.stale_task_note.empty() &&
                    std::find(row.notes.begin(), row.notes.end(), options_.messages.stale_task_note) == row.notes.end()) {
                    row.notes.push_back(options_.messages.stale_task_note);
                }
            }
        }
    }
    state_ = AgentUiStateData{};
    state_.bar_visible = keep_bar_visible ? options_.initial_bar_visible : false;
    state_.is_configured = keep_configured;
    state_.virtual_cursor_enabled = keep_vc;
    state_.route_replies_to_captions = keep_cap;
    state_.tts_enabled = keep_tts;
    state_.display_target = keep_disp;
    state_.goal_text = keep_goal_text;
    state_.goal_state = keep_goal_state;
    state_.tasks = std::move(keep_tasks);
}

void AgentProtocolReducer::handle_rpc_response(const void *json_obj_ptr, int64_t now_ms)
{
    const auto &resp = *static_cast<const json::Value *>(json_obj_ptr);
    const int id = static_cast<int>(resp.get_int("id", 0));
    const int status = static_cast<int>(resp.get_int("status", 0));
    const json::Value *body = resp.find("body");

    if (id != 0 && id == pending_config_rpc_id_) {
        pending_config_rpc_id_ = 0;
        const bool ok = (status >= 200 && status < 300);
        if (ok) {
            state_.session_connected = true;
            if (state_.saving_config) {
                state_.saving_config = false;
                state_.save_notice_ok = true;
                state_.save_notice = options_.messages.config_applied;
            }
        } else {
            const std::string err_msg = extract_rpc_error_message(body, status);
            state_.saving_config = false;
            state_.save_notice_ok = false;
            state_.save_notice = err_msg;
            show_say(err_msg, true, now_ms);
        }
        return;
    }

    if (id != 0 && id == pending_displays_rpc_id_) {
        pending_displays_rpc_id_ = 0;
        if (status >= 200 && status < 300 && body != nullptr && body->is_object()) {
            const json::Value *arr = body->find("displays");
            if (arr != nullptr && arr->is_array()) {
                std::vector<AgentRemoteDisplay> out;
                for (const auto &v : arr->as_array()) {
                    if (!v.is_object()) continue;
                    AgentRemoteDisplay d;
                    d.id = std::to_string(v.get_int("id", 0));
                    d.device = v.get_string("device");
                    d.width = static_cast<int>(v.get_int("width", 0));
                    d.height = static_cast<int>(v.get_int("height", 0));
                    out.push_back(std::move(d));
                }
                state_.remote_displays = std::move(out);
            }
        }
        return;
    }

    if (status >= 400) {
        show_say(extract_rpc_error_message(body, status), true, now_ms);
    }
}

void AgentProtocolReducer::handle_ws_event(const void *json_obj_ptr, int64_t now_ms, std::vector<AgentSideEffect> &fx)
{
    const auto &msg = *static_cast<const json::Value *>(json_obj_ptr);
    const std::string etype = msg.get_string("type");
    const json::Value empty_obj = json::Value::make_object();
    const json::Value *dp = msg.find("data");
    const json::Value &d = (dp != nullptr && dp->is_object()) ? *dp : empty_obj;

    if (etype == "session.created") {
        const bool keep_pending = state_.pending_command_deadline_ms > 0;
        const std::string new_sid = d.get_string("session");
        const bool session_changed = !new_sid.empty() && !state_.session_id.empty() && new_sid != state_.session_id;
        if (!keep_pending || session_changed) {
            end_stale_tasks("stopped", false);
        }
        state_.session_connected = true;
        state_.session_id = new_sid;
        if (!keep_pending) {
            state_.status_label = state_.live_on ? "Listening" : "Paused";
            state_.status_detail.clear();
        }
        if (session_changed) {
            auto hfx = build_hydrate_effects();
            fx.insert(fx.end(), hfx.begin(), hfx.end());
        }
        if (!state_.goal_text.empty()) {
            json::Value gd = json::Value::make_object();
            gd.set("text", state_.goal_text);
            gd.set("active", state_.goal_state == "running");
            fx.push_back({AgentSideEffectKind::SendTunnel, options_.msg_ws_json,
                          make_ws_frame("goal.set", json::dump(gd)), false, 1.0f});
        }
        return;
    }

    if (etype == "live.state") {
        const bool on = d.get_bool("on", false);
        state_.live_on = on;
        if (!state_.busy()) {
            state_.status_label = on ? "Listening" : "Paused";
            state_.status_detail.clear();
        }
        fx.push_back({AgentSideEffectKind::SetMicActive, 0, {}, on, 1.0f});
        return;
    }

    if (etype == "computer.label.updated") {
        std::string label = d.get_string("label");
        if (trim_ascii(label).empty()) {
            label = state_.live_on ? "Listening" : "Paused";
        }
        std::string detail = d.get_string("detail");
        const std::string eff = to_lower_ascii(trim_ascii(detail.empty() ? label : detail));
        if (state_.pending_command_deadline_ms > 0 && !state_.session_connected && (eff == "idle" || eff == "paused")) {
            return;
        }
        const bool was_awaiting_voice = state_.awaiting_voice_asr;
        if (!state_.live_on && (eff == "idle" || eff == "listening")) {
            label = "Paused";
            detail.clear();
        }
        const bool empty_voice_result = was_awaiting_voice && (eff == "idle" || eff == "paused");
        state_.status_label = std::move(label);
        state_.status_detail = std::move(detail);
        if (is_working_token(eff)) {
            state_.pending_command_deadline_ms = 0;
        }
        if (empty_voice_result) {
            state_.awaiting_voice_asr = false;
            state_.awaiting_voice_deadline_ms = 0;
            show_say("未识别到有效语音指令，请重试或短按输入文字。", true, now_ms);
        }
        return;
    }

    if (etype == "live.activity") {
        if (d.get_bool("active", false)) {
            state_.status_label = "Hearing";
            state_.status_detail.clear();
        } else if (!state_.awaiting_voice_asr && iequals_ascii(state_.status_label, "Hearing")) {
            state_.status_label = state_.live_on ? "Listening" : "Paused";
            state_.status_detail.clear();
            settle_idle_status_if_no_active_work();
        }
        return;
    }

    if (etype == "live.transcript") {
        state_.awaiting_voice_asr = false;
        state_.awaiting_voice_deadline_ms = 0;
        state_.pending_command_deadline_ms = 0;
        const std::string txt = sanitize_model_display_text(d.get_string("text"));
        if (!txt.empty()) {
            show_message(txt, "user", true, now_ms);
        }
        return;
    }

    if (etype == "say") {
        state_.pending_command_deadline_ms = 0;
        const std::string txt = sanitize_model_display_text(d.get_string("text"));
        if (!txt.empty()) {
            show_message(txt, "ai", false, now_ms);
        }
        return;
    }

    if (etype == "goal.updated") {
        state_.pending_command_deadline_ms = 0;
        const std::string text = sanitize_model_display_text(d.get_string("text"));
        const std::string gstate_raw = d.get_string("state");
        const std::string_view gstate = trim_ascii(gstate_raw);
        if (gstate == "cleared" || text.empty()) {
            state_.goal_text.clear();
            state_.goal_state.clear();
            state_.goal_bar_shown = false;
        } else {
            state_.goal_text = text;
            state_.goal_state = (gstate == "running" || gstate == "done") ? std::string(gstate) : "paused";
        }
        if (!state_.goal_running()) {
            settle_idle_status_if_no_active_work();
        }
        const std::string reason = sanitize_model_display_text(d.get_string("reason"));
        if (d.get_bool("blocked", false) && !reason.empty()) {
            show_message(reason, "warning", false, now_ms);
        }
        return;
    }

    if (etype == "task.updated") {
        state_.awaiting_voice_asr = false;
        state_.awaiting_voice_deadline_ms = 0;
        state_.pending_command_deadline_ms = 0;
        upsert_task(&d, now_ms);
        const std::string tstate = d.get_string("state", "active");
        if (tstate != "active") {
            settle_idle_status_if_no_active_work();
        }
        return;
    }

    if (etype == "task.outcome") {
        const std::string outcome = d.get_string("outcome");
        std::string raw_id;
        if (const json::Value *tid = d.find("task_id"); tid != nullptr) {
            raw_id = tid->as_scalar_string();
        }
        const std::string raw_state = d.get_string("state");
        const std::string terminal_state =
            (!raw_state.empty() && raw_state != "active") ? raw_state : (outcome == "completed" ? "done" : "stopped");
        if (!raw_id.empty()) {
            const std::string prefixed = state_.session_id.empty() ? raw_id : (state_.session_id + "/" + raw_id);
            for (auto &row : state_.tasks) {
                const bool matched = row.task_id == raw_id || row.key == raw_id ||
                                     (!state_.session_id.empty() && row.key == prefixed);
                if (matched && row.state == "active") {
                    row.state = terminal_state;
                }
            }
        } else if (!state_.goal_running()) {
            for (auto &row : state_.tasks) {
                if (row.state == "active") {
                    row.state = terminal_state;
                }
            }
        }
        state_.awaiting_voice_asr = false;
        state_.awaiting_voice_deadline_ms = 0;
        state_.pending_command_deadline_ms = 0;
        settle_idle_status_if_no_active_work();
        if (outcome == "max_steps" && !state_.goal_running()) {
            show_say("已达到单次任务步数上限，发送“继续”即可接着执行。", true, now_ms);
        }
        return;
    }

    if (etype == "ink.draw") {
        state_.pending_command_deadline_ms = 0;
        handle_ink_draw(&d, now_ms);
        return;
    }

    if (etype == "cursor.move") {
        state_.pending_command_deadline_ms = 0;
        if (d.contains("nx") && d.contains("ny")) {
            state_.cursor_nx = static_cast<float>(std::clamp(d.get_double("nx", 0.5), 0.0, 1.0));
            state_.cursor_ny = static_cast<float>(std::clamp(d.get_double("ny", 0.5), 0.0, 1.0));
            state_.cursor_verb = d.get_string("verb", "move");
            state_.cursor_visible = true;
            state_.cursor_expiry_ms = now_ms + 4500;
        }
        return;
    }

    if (etype == "touch.ripple") {
        state_.pending_command_deadline_ms = 0;
        if (d.contains("nx") && d.contains("ny")) {
            AgentRipple r;
            r.nx = static_cast<float>(std::clamp(d.get_double("nx", 0.5), 0.0, 1.0));
            r.ny = static_cast<float>(std::clamp(d.get_double("ny", 0.5), 0.0, 1.0));
            r.started_at_ms = now_ms;
            r.expires_at_ms = now_ms + 650;
            if (state_.ripples.size() >= 8) {
                state_.ripples.erase(state_.ripples.begin());
            }
            state_.ripples.push_back(std::move(r));
        }
        return;
    }

    if (etype == "tts.speak") {
        const std::string txt = sanitize_model_display_text(d.get_string("text"));
        const float rate = static_cast<float>(d.get_double("rate", 1.0));
        if (state_.tts_enabled && !txt.empty()) {
            fx.push_back({AgentSideEffectKind::SpeakTts, 0, txt, false, rate});
        }
        return;
    }

    if (etype == "tts.stop") {
        fx.push_back({AgentSideEffectKind::StopTts, 0, {}, false, 1.0f});
        return;
    }

    if (etype == "error") {
        const bool has_active = state_.has_active_task();
        state_.awaiting_voice_asr = false;
        state_.awaiting_voice_deadline_ms = 0;
        state_.pending_command_deadline_ms = 0;
        if (!has_active) {
            state_.status_label = state_.live_on ? "Listening" : "Paused";
            state_.status_detail.clear();
        }
        const std::string code = d.get_string("code");
        const std::string err_msg = (code == "uipi") ? options_.messages.uipi_error
                                                     : std::string(trim_ascii(d.get_string("message")));
        if (!err_msg.empty()) {
            show_say(truncate_codepoints(err_msg, 240), true, now_ms);
        }
    }
}

void AgentProtocolReducer::handle_ink_draw(const void *json_obj_ptr, int64_t now_ms)
{
    const auto &d = *static_cast<const json::Value *>(json_obj_ptr);
    const std::string shape = to_lower_ascii(trim_ascii(d.get_string("shape")));
    if (shape == "clear") {
        clear_ink();
        return;
    }
    if (shape == "caption") {
        const std::string txt = sanitize_model_display_text(d.get_string("text"));
        const int64_t ttl = std::clamp<int64_t>(d.get_int("ttl_ms", 6500), 1500, 30000);
        if (!txt.empty()) {
            state_.caption_text = txt;
            state_.caption_role = "ai";
            ++state_.caption_seq;
            state_.caption_expiry_ms = now_ms + ttl;
            state_.reply_text.clear();
            state_.reply_warning = false;
            state_.reply_expiry_ms = 0;
        }
        return;
    }

    const double fw = std::max(1.0, d.get_double("frame_width", 1000.0));
    const double fh = std::max(1.0, d.get_double("frame_height", 1000.0));
    AgentInkItem item;
    item.shape = shape;
    item.color_hex = ink_color_hex(d.get_string("color"));
    item.width = static_cast<float>(d.get_double("width", 4.0));
    item.text = d.get_string("text");
    const int64_t ttl = std::clamp<int64_t>(d.get_int("ttl_ms", 5500), 1000, 25000);
    item.expires_at_ms = now_ms + ttl;

    if (const json::Value *pts = d.find("points"); pts != nullptr && pts->is_array()) {
        for (const auto &pv : pts->as_array()) {
            if (!pv.is_array() || pv.as_array().size() < 2) {
                continue;
            }
            double x = pv.as_array()[0].as_double(0.0);
            double y = pv.as_array()[1].as_double(0.0);
            if (x > 1.5 || y > 1.5) {
                x /= fw;
                y /= fh;
            }
            item.points.push_back(
                {static_cast<float>(std::clamp(x, 0.0, 1.0)), static_cast<float>(std::clamp(y, 0.0, 1.0))});
        }
    }
    if (d.contains("x") && d.contains("y")) {
        double x = d.get_double("x", 0.0);
        double y = d.get_double("y", 0.0);
        if (x > 1.5 || y > 1.5) {
            x /= fw;
            y /= fh;
        }
        item.has_xy = true;
        item.nx = static_cast<float>(std::clamp(x, 0.0, 1.0));
        item.ny = static_cast<float>(std::clamp(y, 0.0, 1.0));
    }
    if (state_.ink_items.size() >= 40) {
        state_.ink_items.erase(state_.ink_items.begin());
    }
    state_.ink_items.push_back(std::move(item));
}

void AgentProtocolReducer::upsert_task(const void *json_obj_ptr, int64_t now_ms)
{
    const auto &d = *static_cast<const json::Value *>(json_obj_ptr);
    const json::Value *tid_val = d.find("task_id");
    if (tid_val == nullptr) {
        return;
    }
    const std::string raw_id = tid_val->as_scalar_string();
    if (raw_id.empty()) {
        return;
    }
    const std::string key = state_.session_id.empty() ? raw_id : (state_.session_id + "/" + raw_id);
    const std::string title = d.get_string("title");
    const std::string tstate = d.get_string("state", "active");
    std::vector<std::string> notes;
    if (const json::Value *narr = d.find("notes"); narr != nullptr && narr->is_array()) {
        for (const auto &nv : narr->as_array()) {
            const std::string s(trim_ascii(nv.as_string_or("")));
            if (!s.empty()) {
                notes.push_back(s);
            }
        }
    }

    for (auto &row : state_.tasks) {
        const bool matched = row.key == key || (!state_.session_id.empty() && row.key == raw_id) ||
                             (state_.session_id.empty() && row.task_id == raw_id);
        if (matched) {
            row.key = key;
            if (!title.empty()) {
                row.title = title;
            }
            row.state = tstate;
            row.notes = std::move(notes);
            return;
        }
    }

    AgentTaskRow row;
    row.key = key;
    row.task_id = raw_id;
    row.title = title;
    row.state = tstate;
    row.notes = std::move(notes);
    row.at_epoch_s = now_ms / 1000;
    state_.tasks.insert(state_.tasks.begin(), std::move(row));
    if (state_.tasks.size() > 50) {
        state_.tasks.resize(50);
    }
}

void AgentProtocolReducer::end_stale_tasks(std::string_view final_state, bool add_disconnect_note)
{
    for (auto &row : state_.tasks) {
        if (row.state == "active") {
            row.state = std::string(final_state);
            if (add_disconnect_note && !options_.messages.stale_task_note.empty() &&
                std::find(row.notes.begin(), row.notes.end(), options_.messages.stale_task_note) == row.notes.end()) {
                row.notes.push_back(options_.messages.stale_task_note);
            }
        }
    }
}

void AgentProtocolReducer::settle_idle_status_if_no_active_work()
{
    if (state_.goal_running() || state_.ptt_recording || state_.awaiting_voice_asr ||
        state_.pending_command_deadline_ms > 0) {
        return;
    }
    if (state_.has_active_task()) {
        return;
    }
    const char *target = !state_.host_available ? "Offline" : (state_.live_on ? "Listening" : "Paused");
    if (state_.status_label != target || !state_.status_detail.empty()) {
        state_.status_label = target;
        state_.status_detail.clear();
    }
}

void AgentProtocolReducer::show_say(std::string_view text, bool is_warning, int64_t now_ms)
{
    const std::string_view trimmed = trim_ascii(text);
    if (trimmed.empty()) {
        return;
    }
    const bool is_voice = starts_with_mic_emoji(trimmed);
    const std::string_view clean = is_voice ? trim_ascii(trimmed.substr(4)) : trimmed;
    const std::string_view role = is_warning ? "warning" : (is_voice ? "user" : "ai");
    show_message(clean, role, is_voice, now_ms);
}

void AgentProtocolReducer::show_message(std::string_view text, std::string_view role, bool is_voice, int64_t now_ms)
{
    const std::string_view clean = trim_ascii(text);
    if (clean.empty()) {
        return;
    }
    const bool is_warning = (role == "warning");
    const std::string norm_role = is_warning ? "warning" : (role == "user" ? "user" : "ai");
    const size_t cp_len = utf8_codepoint_count(clean);
    const size_t newline_count = static_cast<size_t>(std::count(clean.begin(), clean.end(), '\n'));

    if (state_.route_replies_to_captions && cp_len <= 600 && newline_count <= 8) {
        const int64_t dur = std::clamp<int64_t>(static_cast<int64_t>(cp_len) * 95, 6500, 24000);
        state_.caption_text = std::string(clean);
        state_.caption_role = norm_role;
        ++state_.caption_seq;
        state_.caption_expiry_ms = now_ms + dur;
        state_.reply_text.clear();
        state_.reply_warning = false;
        state_.reply_voice = false;
        state_.reply_expiry_ms = 0;
    } else {
        const int64_t dur = std::clamp<int64_t>(static_cast<int64_t>(cp_len) * 100, 8000, 40000);
        state_.caption_text.clear();
        state_.caption_expiry_ms = 0;
        state_.reply_text = std::string(clean);
        state_.reply_role = norm_role;
        ++state_.reply_seq;
        state_.reply_warning = is_warning;
        state_.reply_voice = is_voice;
        state_.reply_expiry_ms = now_ms + dur;
    }
}

std::string AgentProtocolReducer::dump_state_json() const
{
    json::Value o = json::Value::make_object();
    o.set("hostAvailable", state_.host_available);
    o.set("sessionConnected", state_.session_connected);
    o.set("barVisible", state_.bar_visible);
    o.set("barExpanded", state_.bar_expanded);
    o.set("goalBarShown", state_.goal_bar_shown);
    o.set("activeDrawer", state_.active_drawer);
    o.set("liveOn", state_.live_on);
    o.set("pttRecording", state_.ptt_recording);
    o.set("awaitingVoiceAsr", state_.awaiting_voice_asr);
    o.set("awaitingVoiceDeadlineMs", state_.awaiting_voice_deadline_ms);
    o.set("pendingCommandDeadlineMs", state_.pending_command_deadline_ms);
    o.set("isConfigured", state_.is_configured);
    o.set("statusLabel", state_.status_label);
    o.set("statusDetail", state_.status_detail);
    o.set("statusBadge", state_.status_badge());
    o.set("statusColor", state_.status_color());
    o.set("busy", state_.busy());
    o.set("sessionId", state_.session_id);
    o.set("replyText", state_.reply_text);
    o.set("replyRole", state_.reply_role);
    o.set("replySeq", state_.reply_seq);
    o.set("replyWarning", state_.reply_warning);
    o.set("replyVoice", state_.reply_voice);
    o.set("replyExpiryMs", state_.reply_expiry_ms);
    o.set("captionText", state_.caption_text);
    o.set("captionRole", state_.caption_role);
    o.set("captionSeq", state_.caption_seq);
    o.set("captionExpiryMs", state_.caption_expiry_ms);
    o.set("goalText", state_.goal_text);
    o.set("goalState", state_.goal_state);
    o.set("cursorVisible", state_.cursor_visible);
    o.set("cursorNx", static_cast<double>(state_.cursor_nx));
    o.set("cursorNy", static_cast<double>(state_.cursor_ny));
    o.set("cursorVerb", state_.cursor_verb);
    o.set("cursorExpiryMs", state_.cursor_expiry_ms);

    json::Value::Array ink_arr;
    ink_arr.reserve(state_.ink_items.size());
    for (const auto &it : state_.ink_items) {
        json::Value io = json::Value::make_object();
        io.set("shape", it.shape);
        io.set("colorHex", it.color_hex);
        io.set("width", static_cast<double>(it.width));
        io.set("text", it.text);
        json::Value::Array pts_arr;
        pts_arr.reserve(it.points.size());
        for (const auto &p : it.points) {
            json::Value po = json::Value::make_object();
            po.set("x", static_cast<double>(p.x));
            po.set("y", static_cast<double>(p.y));
            pts_arr.push_back(std::move(po));
        }
        io.set("points", json::Value(std::move(pts_arr)));
        if (it.has_xy) {
            io.set("nx", static_cast<double>(it.nx));
            io.set("ny", static_cast<double>(it.ny));
        }
        io.set("expiresAtMs", it.expires_at_ms);
        ink_arr.push_back(std::move(io));
    }
    o.set("inkItems", json::Value(std::move(ink_arr)));

    json::Value::Array rip_arr;
    rip_arr.reserve(state_.ripples.size());
    for (const auto &r : state_.ripples) {
        json::Value ro = json::Value::make_object();
        ro.set("nx", static_cast<double>(r.nx));
        ro.set("ny", static_cast<double>(r.ny));
        ro.set("startedAtMs", r.started_at_ms);
        ro.set("expiresAtMs", r.expires_at_ms);
        rip_arr.push_back(std::move(ro));
    }
    o.set("ripples", json::Value(std::move(rip_arr)));

    json::Value::Array task_arr;
    task_arr.reserve(state_.tasks.size());
    for (const auto &t : state_.tasks) {
        json::Value to = json::Value::make_object();
        to.set("key", t.key);
        to.set("taskId", t.task_id);
        to.set("title", t.title);
        to.set("state", t.state);
        json::Value::Array notes_arr;
        notes_arr.reserve(t.notes.size());
        for (const auto &n : t.notes) {
            notes_arr.emplace_back(n);
        }
        to.set("notes", json::Value(std::move(notes_arr)));
        to.set("at", t.at_epoch_s);
        task_arr.push_back(std::move(to));
    }
    o.set("tasks", json::Value(std::move(task_arr)));

    o.set("ttsEnabled", state_.tts_enabled);
    o.set("virtualCursorEnabled", state_.virtual_cursor_enabled);
    o.set("routeRepliesToCaptions", state_.route_replies_to_captions);
    o.set("displayTarget", state_.display_target);

    json::Value::Array disp_arr;
    disp_arr.reserve(state_.remote_displays.size());
    for (const auto &d : state_.remote_displays) {
        json::Value d_obj = json::Value::make_object();
        d_obj.set("id", d.id);
        d_obj.set("device", d.device);
        d_obj.set("width", d.width);
        d_obj.set("height", d.height);
        disp_arr.push_back(std::move(d_obj));
    }
    o.set("remoteDisplays", json::Value(std::move(disp_arr)));

    o.set("savingConfig", state_.saving_config);
    o.set("saveNotice", state_.save_notice);
    o.set("saveNoticeOk", state_.save_notice_ok);
    return json::dump(o);
}

std::string AgentProtocolReducer::dump_step_envelope_json(const std::vector<AgentSideEffect> &fx,
                                                          bool need_hydrate) const
{
    json::Value o = json::Value::make_object();
    o.set("needHydrate", need_hydrate);
    json::Value::Array fx_arr;
    fx_arr.reserve(fx.size());
    for (const auto &f : fx) {
        json::Value fo = json::Value::make_object();
        switch (f.kind) {
        case AgentSideEffectKind::SendTunnel:
            fo.set("type", "send_tunnel");
            fo.set("kind", static_cast<int64_t>(f.tunnel_kind));
            fo.set("json", f.text);
            break;
        case AgentSideEffectKind::SetMicActive:
            fo.set("type", "set_mic");
            fo.set("on", f.mic_on);
            break;
        case AgentSideEffectKind::SpeakTts:
            fo.set("type", "speak_tts");
            fo.set("text", f.text);
            fo.set("rate", static_cast<double>(f.tts_rate));
            break;
        case AgentSideEffectKind::StopTts:
            fo.set("type", "stop_tts");
            break;
        }
        fx_arr.push_back(std::move(fo));
    }
    o.set("effects", json::Value(std::move(fx_arr)));
    o.set("stateJson", dump_state_json());
    return json::dump(o);
}

} // namespace pf::client
