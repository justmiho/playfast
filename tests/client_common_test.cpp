#include "playfast/client_common.h"

#include "client/json_lite.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#define CHECK(cond)                                                                                    \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "client_common_test CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, \
                         #cond);                                                                       \
            std::fflush(stderr);                                                                       \
            return 1;                                                                                  \
        }                                                                                              \
    } while (0)

int main()
{
    using namespace pf::client;

    // 1. JSON surrogate pair & 64-bit integer round-trip
    {
        auto parsed = pf::json::parse(R"({"emoji":"\uD83C\uDF99","size":50627047,"neg":-42,"ok":true,"arr":[1,2]})");
        CHECK(parsed.has_value() && parsed->is_object());
        CHECK(parsed->get_string("emoji") == "\xF0\x9F\x8E\x99"); // U+1F399 🎙
        CHECK(parsed->get_int("size") == 50627047);
        CHECK(parsed->get_int("neg") == -42);
        CHECK(parsed->get_bool("ok") == true);
        const std::string dumped = pf::json::dump(*parsed);
        auto reparsed = pf::json::parse(dumped);
        CHECK(reparsed.has_value());
        CHECK(reparsed->get_string("emoji") == "\xF0\x9F\x8E\x99");
        CHECK(reparsed->get_int("size") == 50627047);
        // Bounded recursion depth rejection
        std::string deep(100, '[');
        deep.append(100, ']');
        CHECK(!pf::json::parse(deep, 32).has_value());
    }

    // 2. FIPS 180-4 SHA-256 NIST vectors & Unicode UTF-8 file path hashing
    {
        CHECK(sha256_bytes_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        CHECK(sha256_bytes_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        CHECK(is_valid_sha256_hex("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"));
        CHECK(!is_valid_sha256_hex("xyz"));

        const std::u8string u8_dir = u8"pf_sha_测试_dir";
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::filesystem::path(u8_dir);
        std::filesystem::create_directories(dir);
        const std::filesystem::path fpath = dir / std::filesystem::path(u8"测试.bin");
        {
            std::ofstream ofs(fpath, std::ios::binary | std::ios::trunc);
            CHECK(ofs.is_open());
            ofs.write("abc", 3);
        }
        const auto u8_path = fpath.u8string();
        const std::string utf8_str(reinterpret_cast<const char *>(u8_path.data()), u8_path.size());
        std::string hex, err;
        CHECK(sha256_file_hex(utf8_str, hex, err));
        CHECK(hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        std::filesystem::remove_all(dir);
    }

    // 3. Device history, server key strictness & direct/relay routing
    {
        CHECK(is_valid_device_id_input("123 456 789"));
        CHECK(!is_valid_device_id_strict("123 456 789"));
        CHECK(is_valid_device_id_strict("012345678"));
        CHECK(!is_valid_device_id_input("000000000"));
        CHECK(format_device_id("381651713") == "381 651 713");
        CHECK(is_valid_access_code("Ab12Cd34"));
        CHECK(!is_valid_access_code("Ab12!d34"));
        CHECK(is_valid_direct_ip_target("10.0.2.2:36880"));
        CHECK(is_valid_direct_ip_target("192.168.1.5"));
        CHECK(!is_valid_direct_ip_target("0.0.0.0:36880"));
        CHECK(!is_valid_direct_ip_target("999.1.1.1"));
        CHECK(!is_valid_direct_ip_target("192.168.1.1:0"));
        CHECK(!is_valid_direct_ip_target("192.168.1.1:70000"));

        // pfk_ keys strictly forbid underscores in the 32-char suffix (matching server_key.h)
        CHECK(is_valid_server_key("pfk_0123456789abcdef0123456789abcdef"));
        CHECK(!is_valid_server_key("pfk_0123456789abcdef0123456789abcde_"));

        auto [ekey, eaddr] = split_server_key_and_address("pfk_0123456789abcdef0123456789abcdef@relay.example.com:36881");
        CHECK(ekey == "pfk_0123456789abcdef0123456789abcdef");
        CHECK(eaddr == "relay.example.com:36881");

        CHECK(normalize_platform("Linux") == "linux");
        CHECK(normalize_platform("unknown", "").empty());
        CHECK(normalize_platform("unknown", "windows") == "windows");

        const std::string fp(64, 'a');
        auto peer = parse_authenticated_event("PF_AUTHENTICATED 381651713 " + fp + " Studio%20PC linux\r\n");
        CHECK(peer.has_value());
        CHECK(peer->device_id == "381651713");
        CHECK(peer->host_name == "Studio PC");
        CHECK(peer->platform == "linux");
        CHECK(!parse_authenticated_event("PF_AUTHENTICATED 381651713 badfp").has_value());

        DeviceHistoryStore store;
        for (int i = 1; i <= 40; ++i) {
            SavedDeviceRecord r;
            r.device_id = std::to_string(100000000 + i);
            r.host_name = "PC-" + std::to_string(i);
            r.platform = "windows";
            r.cert_fingerprint = fp;
            r.last_connected_epoch_ms = static_cast<int64_t>(i) * 1000;
            r.encrypted_access_code = "enc" + std::to_string(i);
            if (i == 40) r.last_direct_address = "10.0.2.2:36980";
            CHECK(store.upsert_confirmed(r));
        }
        CHECK(store.devices().size() == 32);
        CHECK(store.devices().front().device_id == "100000040");
        auto relay_route = store.resolve_reconnect_route("100000040", true);
        CHECK(relay_route.kind == ReconnectRouteKind::ServerRelay && relay_route.target == "100000040");
        auto direct_route = store.resolve_reconnect_route("100000040", false);
        CHECK(direct_route.kind == ReconnectRouteKind::DirectIp && direct_route.target == "10.0.2.2:36980");
        const std::string json_out = store.to_json("windows");
        DeviceHistoryStore loaded;
        loaded.from_json(json_out, "windows");
        CHECK(loaded.devices().size() == 32);
        CHECK(loaded.find("100000040") != nullptr);
        CHECK(loaded.find("100000040")->last_direct_address == "10.0.2.2:36980");
    }

    // 4. Update source resolution, SemVer comparison & manifest parsing
    {
        CHECK(compare_versions("0.1.0", "0.1.0") == 0);
        CHECK(compare_versions("v0.1.0", "0.1.0") == 0);
        CHECK(compare_versions("0.1", "0.1.0") == 0);
        CHECK(compare_versions("0.2.0", "0.10.0") < 0);
        CHECK(compare_versions("0.1.0-dev", "0.1.0") < 0);
        CHECK(compare_versions("0.2.0-beta.1", "0.2.0-beta.2") < 0);
        CHECK(compare_versions("20261230", "20261231") < 0);
        CHECK(should_sweep_cached_apk("a.apk.part", "0.1.0"));
        CHECK(should_sweep_cached_apk("playfast-android-arm64-0.1.0-release.apk", "0.1.0"));
        CHECK(!should_sweep_cached_apk("playfast-android-arm64-0.2.0-release.apk", "0.1.0"));

        const std::string valid_sha(64, 'b');
        const std::string manifest =
            R"({"schema":1,"version":"0.2.0","packages":{)"
            R"("ai-core":{"version":"0.2.1","file":"playfast-ai-core.zip","size":1234,"sha256":")" + valid_sha + R"("},)"
            R"("android-arm64":{"version":"0.2.0","file":"playfast-android-arm64-0.2.0-release.apk","size_bytes":50627047,"sha256":")"
            + valid_sha + R"("}}})";
        const auto res = check_manifest_update(manifest, "https://example.com/rel", "0.1.0", "android-arm64", "android",
                                               ".apk", "Android");
        CHECK(res.status == ManifestUpdateStatus::Available);
        CHECK(res.version == "0.2.0");
        CHECK(res.size_bytes == 50627047);
        CHECK(res.ai_core_version == "0.2.1");
        CHECK(res.download_url == "https://example.com/rel/playfast-android-arm64-0.2.0-release.apk");

        const std::string bad_manifest =
            R"({"schema":1,"version":"0.2.0","packages":{"android-arm64":{"file":"../evil.apk","sha256":")" + valid_sha +
            R"("}}})";
        CHECK(check_manifest_update(bad_manifest, "https://example.com/", "0.1.0", "android-arm64", "android", ".apk")
                  .status == ManifestUpdateStatus::Error);
    }

    // 5. Agent settings normalization, DSML stripping & protocol reducer convergence
    {
        CHECK(clean_ascii_field(" https\xEF\xBC\x9A\xEF\xBC\x8F/api.openai.com\xEF\xBC\x8Fv1 ") ==
              "https://api.openai.com/v1");
        CHECK(clean_ascii_field("sk\xE2\x80\x93test\xE2\x80\x94" "123\xE2\x80\x8B") == "sk-test-123");

        CHECK(clamp_context_max_tokens(0) == kDefaultContextMaxTokens);
        CHECK(clamp_context_max_tokens(-5) == kDefaultContextMaxTokens);
        CHECK(clamp_context_max_tokens(4096) == kMinContextMaxTokens);
        CHECK(clamp_context_max_tokens(204800) == 204800);
        CHECK(clamp_context_max_tokens(262144) == 262144);
        CHECK(clamp_context_max_tokens(9999999) == kMaxContextMaxTokens);

        AgentSettingsData cfg_def;
        const std::string def_payload = build_remote_config_payload_json(cfg_def, "k", "", true);
        auto def_pj = pf::json::parse(def_payload);
        CHECK(def_pj.has_value());
        CHECK(def_pj->find("playfast")->get_int("context_max_tokens") == 131072);

        AgentSettingsData cfg;
        cfg.dialect = "gemini_live";
        cfg.capture_max_edge = 100;
        cfg.capture_jpeg_quality = 999;
        cfg.max_steps_per_task = 240;
        cfg.context_max_tokens = 262144;
        cfg.click_hover_ms = 35;
        cfg.click_hold_ms = 50;
        cfg.remote_esc_stop = true;
        const std::string payload = build_remote_config_payload_json(cfg, "gm-key", "", true);
        auto pj = pf::json::parse(payload);
        CHECK(pj.has_value());
        CHECK(pj->get_string("token") == "gm-key");
        CHECK(pj->find("capture")->get_int("max_edge") == 640);
        CHECK(pj->find("capture")->get_int("jpeg_quality") == 95);
        CHECK(pj->find("playfast")->get_int("max_steps_per_task") == 240);
        CHECK(pj->find("playfast")->get_int("context_max_tokens") == 262144);
        CHECK(pj->find("playfast")->get_int("click_hold_ms") == 50);
        CHECK(pj->find("playfast")->get_bool("remote_esc_stop") == true);

        const std::string patch_ctx = build_playfast_patch_json(160, 30, 45, false, true, 204800);
        auto patch_pj = pf::json::parse(patch_ctx);
        CHECK(patch_pj.has_value());
        CHECK(patch_pj->find("playfast")->get_int("context_max_tokens") == 204800);

        const std::string norm_keep = normalize_agent_settings_envelope_json(R"({"contextMaxTokens":262144})");
        auto norm_keep_pj = pf::json::parse(norm_keep);
        CHECK(norm_keep_pj.has_value());
        CHECK(norm_keep_pj->get_int("contextMaxTokens") == 262144);

        const std::string norm_low = normalize_agent_settings_envelope_json(R"({"contextMaxTokens":2048})");
        auto norm_low_pj = pf::json::parse(norm_low);
        CHECK(norm_low_pj.has_value());
        CHECK(norm_low_pj->get_int("contextMaxTokens") == kMinContextMaxTokens);

        CHECK(sanitize_model_display_text(R"(string="true">我啥都能干点儿)") == "我啥都能干点儿");
        CHECK(sanitize_model_display_text(
                  "<\xEF\xBD\x9C" "DSML" "\xEF\xBD\x9C" "calls>string=\"true\">你好</\xEF\xBD\x9C" "DSML"
                  "\xEF\xBD\x9C" "calls>") == "你好");
        CHECK(sanitize_model_display_text("普通回复不受影响（a > b 且含 string=1）") ==
              "普通回复不受影响（a > b 且含 string=1）");

        // Reducer: pre-session task key upgrade + terminal state convergence + 12s watchdog
        AgentProtocolReducer reducer;
        reducer.update_settings_meta(true, true, true, false, "auto");
        reducer.on_tunnel_message(5, R"({"available":true})", 100);
        CHECK(reducer.consume_pending_hydrate());
        auto hfx = reducer.fulfill_hydrate(R"({"dialect":"deepseek"})", "windows");
        CHECK(hfx.size() == 3);

        reducer.send_text("打开wegame", 200);
        CHECK(reducer.state().busy());
        CHECK(reducer.state().pending_command_deadline_ms == 12200);
        reducer.on_tunnel_message(1, R"({"type":"task.updated","data":{"task_id":"1","title":"预会话任务","state":"active"}})", 210);
        CHECK(reducer.state().pending_command_deadline_ms == 0);
        reducer.on_tunnel_message(1, R"({"type":"session.created","data":{"session":"s_9"}})", 220);
        reducer.on_tunnel_message(1, R"({"type":"computer.label.updated","data":{"label":"Working","detail":"Planning"}})", 230);
        reducer.on_tunnel_message(1, R"({"type":"task.updated","data":{"task_id":"1","title":"预会话任务","state":"done"}})", 250);
        CHECK(reducer.state().tasks.size() == 1);
        CHECK(reducer.state().tasks[0].key == "s_9/1");
        CHECK(!reducer.state().busy());
        CHECK(reducer.state().status_label == "Paused");
        CHECK(reducer.state().status_detail.empty());

        // Watchdog expiry on unanswered command (user caption expires at 7500ms, watchdog fires at 13000ms)
        reducer.send_text("无响应命令", 1000);
        CHECK(reducer.state().busy());
        CHECK(reducer.tick_expiry(12999));
        CHECK(reducer.state().caption_text.empty());
        CHECK(reducer.state().pending_command_deadline_ms == 13000);
        CHECK(reducer.state().busy());
        CHECK(reducer.tick_expiry(13000));
        CHECK(!reducer.state().busy());
        CHECK(reducer.state().caption_role == "warning");

        // Double-ESC within 600ms pauses live
        reducer.set_live(true, 20000);
        CHECK(reducer.state().live_on);
        reducer.handle_escape_key(20100);
        CHECK(reducer.state().live_on);
        reducer.handle_escape_key(20500);
        CHECK(!reducer.state().live_on);

        // Verify caption UTF-8 codepoint TTL (4 Chinese chars = 4 * 95 = 380 -> clamped to 6500)
        reducer.send_text("你好世界", 30000);
        CHECK(reducer.state().caption_expiry_ms == 36500);
    }

    // 6. Bidirectional docs/ui-contract.json parity verification (Windows side)
#ifdef PF_REPO_ROOT
    {
        auto read_utf8_file = [](const std::filesystem::path &p) -> std::string {
            std::ifstream ifs(p, std::ios::binary);
            if (!ifs.is_open()) return {};
            std::ostringstream oss;
            oss << ifs.rdbuf();
            return oss.str();
        };
        auto to_lower_str = [](std::string s) -> std::string {
            for (char &ch : s) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            return s;
        };

        const std::filesystem::path repo_root(PF_REPO_ROOT);
        const std::string contract_text = read_utf8_file(repo_root / "docs" / "ui-contract.json");
        CHECK(!contract_text.empty());
        // Must be UTF-8 without BOM
        CHECK(!(contract_text.size() >= 3 && static_cast<unsigned char>(contract_text[0]) == 0xEF &&
                static_cast<unsigned char>(contract_text[1]) == 0xBB &&
                static_cast<unsigned char>(contract_text[2]) == 0xBF));
        auto contract = pf::json::parse(contract_text);
        CHECK(contract.has_value() && contract->is_object());

        const auto *thresholds = contract->find("thresholds");
        CHECK(thresholds != nullptr && thresholds->is_object());
        CHECK(static_cast<size_t>(thresholds->get_int("max_saved_devices")) == kMaxSavedDevices);

        const int64_t expected_watchdog = thresholds->get_int("agent_command_watchdog_ms");
        const int64_t expected_asr_timeout = thresholds->get_int("agent_voice_asr_timeout_ms");
        AgentProtocolReducer tr;
        tr.update_settings_meta(true, true, true, false, "auto");
        tr.on_tunnel_message(5, R"({"available":true})", 100);
        tr.send_text("test", 1000);
        CHECK(tr.state().pending_command_deadline_ms == 1000 + expected_watchdog);
        tr.start_push_to_talk(2000);
        tr.finish_push_to_talk(2500, false);
        CHECK(tr.state().awaiting_voice_deadline_ms == 2500 + expected_asr_timeout);

        const std::string home_qml = read_utf8_file(repo_root / "desktop" / "app" / "HomePage.qml");
        const std::string theme_qml = read_utf8_file(repo_root / "desktop" / "app" / "Theme.qml");
        CHECK(!home_qml.empty());
        CHECK(!theme_qml.empty());
        const std::string theme_qml_lower = to_lower_str(theme_qml);
        const auto *lg = contract->find("liquid_glass");
        CHECK(lg != nullptr && lg->is_object());
        const auto *dark_lg = lg->find("dark");
        const auto *light_lg = lg->find("light");
        CHECK(dark_lg != nullptr && light_lg != nullptr);
        const char *lg_keys[] = {"page",   "wall",   "ink",    "muted",  "faint",  "g1",     "g2",
                                 "gs1",    "gs2",    "field",  "rimA",   "accent", "ok",     "warn",
                                 "err",    "errFill","info",   "hair",   "scrim",  "menuBg", "crystalA"};
        for (const char *key : lg_keys) {
            const std::string dhex = to_lower_str(dark_lg->get_string(key));
            const std::string lhex = to_lower_str(light_lg->get_string(key));
            CHECK(!dhex.empty() && theme_qml_lower.find(dhex) != std::string::npos);
            CHECK(!lhex.empty() && theme_qml_lower.find(lhex) != std::string::npos);
        }

        const auto *core_terms = contract->find("core_terms");
        CHECK(core_terms != nullptr && core_terms->is_array());
        for (const auto &term_val : core_terms->as_array()) {
            const std::string term = term_val.as_string();
            CHECK(!term.empty() && home_qml.find(term) != std::string::npos);
        }

        const std::string settings_qml = read_utf8_file(repo_root / "desktop" / "app" / "SettingsPage.qml");
        CHECK(!settings_qml.empty());
        const auto *tabs = contract->find("settings_tabs");
        CHECK(tabs != nullptr && tabs->is_array());
        for (const auto &tab_val : tabs->as_array()) {
            const std::string id = tab_val.get_string("id");
            const std::string needle = "id: \"" + id + "\"";
            CHECK(!id.empty() && settings_qml.find(needle) != std::string::npos);
        }

        const std::string toolbar_qml = read_utf8_file(repo_root / "desktop" / "app" / "RemoteToolbar.qml");
        CHECK(!toolbar_qml.empty());
        const std::string good_prop =
            "latencyGoodBelowMs: " + std::to_string(thresholds->get_int("latency_good_below_ms"));
        const std::string warn_prop =
            "latencyWarnBelowMs: " + std::to_string(thresholds->get_int("latency_warn_below_ms"));
        CHECK(theme_qml.find(good_prop) != std::string::npos);
        CHECK(theme_qml.find(warn_prop) != std::string::npos);
        CHECK(toolbar_qml.find("theme.latencyColor(bar.latencyMs)") != std::string::npos);

        CHECK(thresholds->get_int("server_default_port") == 36881);
        CHECK(thresholds->get_int("server_default_https_port") == 443);
        const std::string auth_dlg_qml = read_utf8_file(repo_root / "desktop" / "app" / "ServerAuthDialog.qml");
        const std::string main_qml = read_utf8_file(repo_root / "desktop" / "app" / "Main.qml");
        CHECK(!auth_dlg_qml.empty() && !main_qml.empty());
        const auto *auth_terms = contract->find("server_auth_terms");
        CHECK(auth_terms != nullptr && auth_terms->is_array());
        for (const auto &t : auth_terms->as_array()) {
            const std::string term = t.as_string();
            CHECK(!term.empty()
                  && (settings_qml.find(term) != std::string::npos || home_qml.find(term) != std::string::npos
                      || auth_dlg_qml.find(term) != std::string::npos || main_qml.find(term) != std::string::npos));
        }

        // Stream resolution mode & bitrate contract parity
        CHECK(static_cast<uint32_t>(thresholds->get_int("stream_min_bitrate_kbps")) == kStreamMinBitrateKbps);
        CHECK(static_cast<uint32_t>(thresholds->get_int("stream_max_bitrate_kbps")) == kStreamMaxBitrateKbps);
        CHECK(static_cast<uint32_t>(thresholds->get_int("stream_default_bitrate_kbps")) == kStreamDefaultBitrateKbps);
        const auto *res_modes = contract->find("stream_resolution_modes");
        CHECK(res_modes != nullptr && res_modes->is_array());
        for (const auto &v : res_modes->as_array()) {
            const std::string m = v.as_string();
            CHECK(normalize_resolution_mode(m) == m);
            CHECK(settings_qml.find(m) != std::string::npos);
            CHECK(toolbar_qml.find(m) != std::string::npos);
        }
        const auto *br_modes = contract->find("stream_bitrate_modes");
        CHECK(br_modes != nullptr && br_modes->is_array());
        for (const auto &v : br_modes->as_array()) {
            const std::string m = v.as_string();
            CHECK(normalize_bitrate_mode(m) == m);
        }
        const auto *dialects = contract->find("agent_dialects");
        CHECK(dialects != nullptr && dialects->is_array());
        for (const auto &v : dialects->as_array()) {
            const std::string d = v.as_string();
            CHECK(normalize_dialect(d) == d);
        }
        const auto *tfs = contract->find("agent_thinking_formats");
        CHECK(tfs != nullptr && tfs->is_array());
        for (const auto &v : tfs->as_array()) {
            const std::string tf = v.as_string();
            CHECK(normalize_thinking_format(tf) == tf);
        }
        const auto *all_efforts = contract->find("agent_reasoning_efforts");
        CHECK(all_efforts != nullptr && all_efforts->is_array());
        for (const auto &v : all_efforts->as_array()) {
            const std::string ef = v.as_string();
            CHECK(normalize_fast_reasoning_effort(ef) == ef);
            CHECK(normalize_slow_reasoning_effort(ef) == ef);
        }
        const auto *efforts = contract->find("slow_reasoning_efforts");
        CHECK(efforts != nullptr && efforts->is_array());
        for (const auto &v : efforts->as_array()) {
            const std::string ef = v.as_string();
            CHECK(normalize_slow_reasoning_effort(ef) == ef);
        }

        CHECK(normalize_agent_settings_envelope_json(R"({"contextMaxTokens":2147483648})")
                  .find(R"("contextMaxTokens":1048576)")
              != std::string::npos);
        CHECK(normalize_agent_settings_envelope_json(R"({"contextMaxTokens":4294967296})")
                  .find(R"("contextMaxTokens":1048576)")
              != std::string::npos);
        CHECK(sanitize_model_display_text("正在点击<｜DSML|invoke name=\"click\">按钮") == "正在点击按钮");
        CHECK(sanitize_model_display_text("正在点击按钮<｜｜DSML｜｜ invoke name=\"click") == "正在点击按钮");

        const std::string agent_settings_qml = read_utf8_file(repo_root / "desktop" / "app" / "AgentSettingsPanel.qml");
        CHECK(!agent_settings_qml.empty());
        CHECK(agent_settings_qml.find("打开记忆文件") != std::string::npos);
        CHECK(toolbar_qml.find("隐私屏") != std::string::npos);
        CHECK(thresholds->get_int("agent_min_context_tokens") == kMinContextMaxTokens);
        CHECK(thresholds->get_int("agent_max_context_tokens") == kMaxContextMaxTokens);
        CHECK(thresholds->get_int("agent_default_context_tokens") == kDefaultContextMaxTokens);
        const auto *ctx_presets = contract->find("agent_context_window_presets_tokens");
        CHECK(ctx_presets != nullptr && ctx_presets->is_array() && !ctx_presets->as_array().empty());
        for (const auto &pv : ctx_presets->as_array()) {
            const int64_t pk = pv.as_int() / 1024;
            CHECK(agent_settings_qml.find(std::to_string(pk)) != std::string::npos);
        }
        CHECK(theme_qml_lower.find("#ff05070c") != std::string::npos);
        CHECK(theme_qml_lower.find("#ffeef1f8") != std::string::npos);
        CHECK(theme_qml.find("captionUserInk:") != std::string::npos);
        CHECK(theme_qml.find("captionAiInk:") != std::string::npos);
        CHECK(theme_qml.find("overlayBrightness: dark ? 0.68") != std::string::npos);
        CHECK(theme_qml.find("overlaySaturate: dark ? 1.85") != std::string::npos);
        CHECK(theme_qml.find("accentInk:") != std::string::npos);
        CHECK(theme_qml.find("property color onAccent") == std::string::npos);
        CHECK(theme_qml.find("property color onSecondary") == std::string::npos);
        CHECK(settings_qml.find("Theme") != std::string::npos);
        CHECK(settings_qml.find("有未保存的修改") != std::string::npos);

        const std::string pf_glass_qml = read_utf8_file(repo_root / "desktop" / "app" / "PfGlass.qml");
        CHECK(!pf_glass_qml.empty());
        CHECK(pf_glass_qml.find("maskThresholdMin: 0.5") != std::string::npos);
        CHECK(pf_glass_qml.find("maskSpreadAtMin: 1.0") != std::string::npos);

        const std::string proto_html =
            read_utf8_file(repo_root / "docs" / "design" / "playfast_c_full_prototype.html");
        CHECK(!proto_html.empty());
        CHECK(proto_html.find("GLASS_MODES") == std::string::npos);
        CHECK(proto_html.find("data-glass") == std::string::npos);
    }
#endif

    // 7. Stream resolution mode & bitrate helpers
    {
        CHECK(normalize_resolution_mode("") == "native");
        CHECK(normalize_resolution_mode("NATIVE") == "native");
        CHECK(normalize_resolution_mode("match_device") == "match_device");
        CHECK(normalize_resolution_mode("MATCH_DEVICE") == "match_device");
        CHECK(normalize_resolution_mode("window") == "adaptive");
        CHECK(normalize_resolution_mode("4k") == "cap_2160p");
        CHECK(normalize_resolution_mode("2K") == "cap_1440p");
        CHECK(normalize_resolution_mode("1080p") == "cap_1080p");
        CHECK(normalize_resolution_mode("720p") == "cap_720p");

        CHECK(normalize_bitrate_mode("") == "auto");
        CHECK(normalize_bitrate_mode("FIXED") == "fixed");
        CHECK(normalize_bitrate_mode("cbr") == "fixed");

        CHECK(clamp_stream_bitrate_kbps(0) == kStreamDefaultBitrateKbps);
        CHECK(clamp_stream_bitrate_kbps(500) == kStreamMinBitrateKbps);
        CHECK(clamp_stream_bitrate_kbps(500000) == kStreamMaxBitrateKbps);
        CHECK(clamp_stream_bitrate_kbps(35000) == 35000);

        const auto v_native = compute_effective_view_size("native", 1280, 720, 2560, 1440);
        CHECK(v_native.width == 0 && v_native.height == 0);
        const auto v_match = compute_effective_view_size("match_device", 1280, 720, 2560, 1440);
        CHECK(v_match.width == 0 && v_match.height == 0);
        const auto v_adapt = compute_effective_view_size("adaptive", 1280, 720, 2560, 1440);
        CHECK(v_adapt.width == 1280 && v_adapt.height == 720);
        const auto v_1080 = compute_effective_view_size("cap_1080p", 1280, 720, 2560, 1440);
        CHECK(v_1080.width == 1920 && v_1080.height == 1080);
        // Portrait remote screen auto-flips cap long/short edge
        const auto v_portrait = compute_effective_view_size("cap_1080p", 1280, 720, 1440, 2560);
        CHECK(v_portrait.width == 1080 && v_portrait.height == 1920);
    }

    // 7b. Local-only device unlock credential store & fingerprint-change auto-wipe
    {
        CHECK(normalize_unlock_kind("") == "password");
        CHECK(normalize_unlock_kind("PIN") == "pin");
        CHECK(is_valid_unlock_secret("P@ss1234"));
        CHECK(is_valid_unlock_secret("Pass 密码 2026!"));
        CHECK(!is_valid_unlock_secret(""));
        CHECK(!is_valid_unlock_secret("abc\ndef"));
        CHECK(!is_valid_unlock_secret("abc\tdef"));
        CHECK(!is_valid_unlock_secret("abc\x1b" "def"));
        CHECK(!is_valid_unlock_secret("abc\x7f" "def"));
        CHECK(!is_valid_unlock_secret(std::string_view("ab\0cd", 5)));
        CHECK(!is_valid_unlock_secret("\xFF\xFE"));
        CHECK(!is_valid_unlock_secret("\xC0\xAF"));       // overlong UTF-8
        CHECK(!is_valid_unlock_secret("\xED\xA0\x80"));   // UTF-16 surrogate
        CHECK(!is_valid_unlock_secret("\xE4\xB8"));       // truncated 3-byte UTF-8

        DeviceHistoryStore store;
        SavedDeviceRecord rec;
        rec.device_id = "123456789";
        rec.host_name = "MyPC";
        rec.platform = "windows";
        rec.cert_fingerprint = std::string(64, 'a');
        rec.last_connected_epoch_ms = 1000;
        rec.encrypted_access_code = "ENC_PAIR";
        CHECK(store.upsert_confirmed(rec, true));

        CHECK(store.set_unlock_credential("123456789", "ENC_UNLOCK_BLOB", "pin", true));
        const auto *saved = store.find("123456789");
        CHECK(saved != nullptr && saved->encrypted_unlock_secret == "ENC_UNLOCK_BLOB"
              && saved->unlock_kind == "pin" && saved->auto_unlock);

        DeviceHistoryStore reloaded;
        reloaded.from_json(store.to_json("windows"), "windows");
        const auto *r = reloaded.find("123456789");
        CHECK(r != nullptr && r->encrypted_unlock_secret == "ENC_UNLOCK_BLOB" && r->unlock_kind == "pin"
              && r->auto_unlock);

        // Reconnect with same fingerprint preserves unlock credential
        rec.last_connected_epoch_ms = 2000;
        CHECK(reloaded.upsert_confirmed(rec, true));
        CHECK(reloaded.find("123456789")->encrypted_unlock_secret == "ENC_UNLOCK_BLOB");

        // Fingerprint change MUST wipe stored unlock credential to prevent replay to a changed/impersonated host
        rec.cert_fingerprint = std::string(64, 'b');
        rec.last_connected_epoch_ms = 3000;
        CHECK(reloaded.upsert_confirmed(rec, true));
        CHECK(reloaded.find("123456789")->encrypted_unlock_secret.empty());
    }

    // 8. Session failure classification & user-facing reason formatting (shared Windows + Android)
    {
        // 8a. Busy (other controller active) — never invalidates saved pairing code
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrBusy;
            ctx.raw_detail = "remote host is busy";
            const auto info = classify_session_failure(ctx);
            CHECK(info.category == "busy");
            CHECK(!info.should_invalidate_saved_code);
            CHECK(info.user_message.find("其他远控端控制") != std::string::npos);
            CHECK(info.user_message.find("无需重新配对") != std::string::npos);
            auto parsed = pf::json::parse(dump_session_failure_json(info));
            CHECK(parsed.has_value() && parsed->get_string("category") == "busy");
            CHECK(parsed->get_bool("shouldInvalidateSavedCode") == false);
        }

        // 8b. Offline target via signaling
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrConnection;
            ctx.raw_detail = "signaling rejected connection to device 123456789: offline";
            const auto info = classify_session_failure(ctx);
            CHECK(info.category == "offline");
            CHECK(!info.should_invalidate_saved_code);
            CHECK(info.user_message.find("不在线") != std::string::npos);
        }

        // 8c. Signaling server unreachable
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrConnection;
            ctx.raw_detail = "signaling server 1.2.3.4:36881 did not respond (verify server address, port, and server key)";
            const auto info = classify_session_failure(ctx);
            CHECK(info.category == "signaling_timeout");
            CHECK(info.user_message.find("信令服务器无响应") != std::string::npos);
        }

        // 8d. Unbound relay handshake timeout gives actionable busy/network hint
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrConnection;
            ctx.raw_detail = "QUIC handshake timed out (no direct or relay response; relay unbound)";
            const auto info = classify_session_failure(ctx);
            CHECK(info.category == "handshake_timeout");
            CHECK(info.user_message.find("其他远控端控制") != std::string::npos);
        }

        // 8e. Auth rate-limit must NOT wipe saved pairing code
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrAuth;
            ctx.raw_detail = "too many failed authentication attempts; try again later";
            const auto info = classify_session_failure(ctx);
            CHECK(info.category == "rate_limited");
            CHECK(!info.should_invalidate_saved_code);
            CHECK(info.user_message.find("30 秒") != std::string::npos);
        }

        // 8f. Wrong pairing code invalidates saved code on server mode, not on direct IP mode
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrAuth;
            ctx.raw_detail = "invalid access code";
            const auto srv = classify_session_failure(ctx);
            CHECK(srv.category == "auth_failed");
            CHECK(srv.should_invalidate_saved_code);
            ctx.direct_ip = true;
            const auto lan = classify_session_failure(ctx);
            CHECK(lan.category == "auth_failed");
            CHECK(!lan.should_invalidate_saved_code);
        }

        // 8g. Cert fingerprint mismatch vs local computation error
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrAuth;
            ctx.raw_detail = "host certificate fingerprint mismatch";
            const auto info = classify_session_failure(ctx);
            CHECK(info.category == "cert_mismatch");
            CHECK(info.should_invalidate_saved_code);
            CHECK(info.user_message.find("证书指纹") != std::string::npos);

            ctx.raw_detail = "host did not present a TLS certificate";
            const auto nocert = classify_session_failure(ctx);
            CHECK(nocert.category == "cert_mismatch");
            CHECK(nocert.should_invalidate_saved_code);

            // Local OpenSSL fingerprint calculation error must NOT be misclassified as peer cert mismatch
            ctx.raw_detail = "failed to compute host certificate fingerprint";
            const auto calc_err = classify_session_failure(ctx);
            CHECK(calc_err.category != "cert_mismatch");
        }

        // 8g2. Auth failure during path switching MUST NOT be swallowed by path_switch_failed
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrAuth;
            ctx.path_switching = true;
            ctx.switching_to_relay = true;
            ctx.authenticated = false;
            ctx.raw_detail = "invalid access code";
            const auto auth_sw = classify_session_failure(ctx);
            CHECK(auth_sw.category == "auth_failed");
            CHECK(auth_sw.should_invalidate_saved_code);

            ctx.raw_detail = "host certificate fingerprint mismatch";
            const auto cert_sw = classify_session_failure(ctx);
            CHECK(cert_sw.category == "cert_mismatch");
            CHECK(cert_sw.should_invalidate_saved_code);

            ctx.raw_detail = "too many failed authentication attempts";
            const auto rate_sw = classify_session_failure(ctx);
            CHECK(rate_sw.category == "rate_limited");
            CHECK(!rate_sw.should_invalidate_saved_code);

            // Connection error during path switching still classifies as path switch failure
            ctx.error_code = kSessionErrConnection;
            ctx.raw_detail = "QUIC handshake timed out";
            const auto conn_sw = classify_session_failure(ctx);
            CHECK(conn_sw.category == "handshake_timeout");
            CHECK(conn_sw.user_message.find("切换到 UDP 中继失败") != std::string::npos);
        }

        // 8h. Unsupported hardware codec (4:2:0 vs 4:4:4)
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrUnsupported;
            ctx.raw_detail = "no common hardware codec (chroma: 4:4:4)";
            const auto c444 = classify_session_failure(ctx);
            CHECK(c444.category == "unsupported_codec");
            CHECK(c444.user_message.find("4:4:4") != std::string::npos);
        }

        // 8i. Post-authentication host disconnect vs network timeout
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrConnection;
            ctx.authenticated = true;
            ctx.raw_detail = "disconnected by host";
            const auto disc = classify_session_failure(ctx);
            CHECK(disc.category == "host_disconnected");
            CHECK(disc.user_message.find("对方主动断开") != std::string::npos);
        }

        // 8j. Invalid server key / server address detail gives targeted guidance
        {
            SessionFailureContext ctx{};
            ctx.error_code = kSessionErrInvalidArgument;
            ctx.raw_detail = "missing or invalid server key (expected pfk_ followed by 32 letters or digits)";
            const auto bad_key = classify_session_failure(ctx);
            CHECK(bad_key.category == "invalid_server_key");
            CHECK(!bad_key.should_invalidate_saved_code);
            CHECK(bad_key.user_message.find("pfk_") != std::string::npos);

            ctx.raw_detail = "invalid server port";
            const auto bad_addr = classify_session_failure(ctx);
            CHECK(bad_addr.category == "invalid_server_address");
            CHECK(bad_addr.user_message.find("服务器地址") != std::string::npos);
        }
    }

    // 9. Multi-Channel Model Pool (DSH paradigm), Heterogeneous Fast/Slow Dual-Brain & Playbook Reducer
    {
        // 9a. Legacy single-model settings seamlessly migrate to Channel #1 ("ch_default")
        AgentSettingsData legacy;
        legacy.dialect = "deepseek";
        legacy.url = "https://api.deepseek.com/v1";
        legacy.model = "deepseek-vl-fast";
        normalize_and_migrate_agent_settings(legacy, "ENC_LEGACY_KEY");
        CHECK(legacy.channels.size() == 1);
        CHECK(legacy.channels[0].id == "ch_default");
        CHECK(legacy.channels[0].encrypted_api_key == "ENC_LEGACY_KEY");
        CHECK(legacy.fast_provider_id == "ch_default");
        CHECK(legacy.fast_model == "deepseek-vl-fast");

        // Redacted UI JSON never leaks encryptedApiKey blob
        const std::string ui_json = agent_channels_to_json(legacy.channels, true);
        CHECK(ui_json.find("ENC_LEGACY_KEY") == std::string::npos);
        CHECK(ui_json.find("\"hasApiKey\":true") != std::string::npos);

        // 9b. Cross-channel Fast + Slow Brain resolution & minimal secret isolation
        AgentProviderChannel ch_fast;
        ch_fast.id = "ch_local";
        ch_fast.name = "本机 vLLM";
        ch_fast.dialect = "deepseek";
        ch_fast.base_url = "http://127.0.0.1:8000/v1";
        ch_fast.models = {"qwen2.5-vl-7b"};
        ch_fast.encrypted_api_key = "ENC_FAST";

        AgentProviderChannel ch_slow;
        ch_slow.id = "ch_openrouter";
        ch_slow.name = "OpenRouter";
        ch_slow.dialect = "deepseek";
        ch_slow.base_url = "https://openrouter.ai/api/v1";
        ch_slow.models = {"anthropic/claude-sonnet-4", "google/gemini-2.5-pro"};
        ch_slow.encrypted_api_key = "ENC_SLOW";

        AgentProviderChannel ch_unused;
        ch_unused.id = "ch_unused";
        ch_unused.name = "Unused Secret";
        ch_unused.dialect = "deepseek";
        ch_unused.base_url = "https://unused.example/v1";
        ch_unused.models = {"unused-m"};
        ch_unused.encrypted_api_key = "ENC_UNUSED_NEVER_SENT";

        AgentProviderChannel ch_live;
        ch_live.id = "ch_live";
        ch_live.name = "Gemini Live";
        ch_live.dialect = "gemini_live";
        ch_live.models = {"gemini-2.0-flash-live-001"};
        ch_live.encrypted_api_key = "ENC_LIVE";

        AgentSettingsData multi;
        multi.channels = {ch_fast, ch_slow, ch_unused, ch_live};
        multi.fast_provider_id = "ch_local";
        multi.fast_model = "qwen2.5-vl-7b";
        multi.slow_mode = "custom";
        multi.slow_provider_id = "ch_openrouter";
        multi.slow_model = "anthropic/claude-sonnet-4";
        multi.slow_reasoning_effort = "high";
        multi.playbook_enabled = true;

        const auto ep = resolve_agent_brain_endpoints(multi);
        CHECK(!ep.fast_is_realtime);
        CHECK(ep.fast_encrypted_api_key == "ENC_FAST");
        CHECK(ep.slow_enabled);
        CHECK(!ep.slow_inherit_key);
        CHECK(ep.slow_encrypted_api_key == "ENC_SLOW");
        CHECK(ep.slow_url == "https://openrouter.ai/api/v1");
        CHECK(ep.slow_model == "anthropic/claude-sonnet-4");
        CHECK(ep.slow_reasoning_effort == "high");

        const std::string dual_payload =
            build_remote_config_payload_json(multi, "plain-fast-k", "plain-slow-k", "", true);
        auto dp = pf::json::parse(dual_payload);
        CHECK(dp.has_value());
        CHECK(dp->get_string("url") == "http://127.0.0.1:8000/v1");
        CHECK(dp->get_string("model") == "qwen2.5-vl-7b");
        CHECK(dp->get_string("token") == "plain-fast-k");
        const auto *pf_node = dp->find("playfast");
        CHECK(pf_node != nullptr && pf_node->get_bool("playbook_enabled") == true);
        const auto *fast_node = pf_node->find("fast_llm");
        CHECK(fast_node != nullptr && fast_node->get_string("reasoning_effort") == "disabled");
        const auto *slow_node = pf_node->find("slow_llm");
        CHECK(slow_node != nullptr && slow_node->get_bool("enabled") == true);
        CHECK(slow_node->get_string("url") == "https://openrouter.ai/api/v1");
        CHECK(slow_node->get_string("model") == "anthropic/claude-sonnet-4");
        CHECK(slow_node->get_string("token") == "plain-slow-k");
        CHECK(slow_node->get_string("reasoning_effort") == "high");
        CHECK(dual_payload.find("ENC_UNUSED") == std::string::npos);

        // Verify model thinking capability inference (forced-thinking GLM-5.3 vs disable-capable DeepSeek Flash vs non-thinking Qwen2.5-VL)
        const auto prof_ds = infer_model_thinking_profile("tencent-deepseek-v4.1-flash-1214", "deepseek", "auto", "https://aihub.example.com/v1");
        CHECK(prof_ds.supports_thinking && prof_ds.supports_disable && prof_ds.resolved_format == "deepseek");
        const auto prof_glm53 = infer_model_thinking_profile("glm-5.3-flash", "deepseek", "auto", "https://open.bigmodel.cn/api/paas/v4");
        CHECK(prof_glm53.supports_thinking && !prof_glm53.supports_disable);
        const auto prof_q25 = infer_model_thinking_profile("qwen2.5-vl-72b", "deepseek", "auto", "https://dashscope.aliyuncs.com/compatible-mode/v1");
        CHECK(!prof_q25.supports_thinking);
        // LAN / local proxy forwarding proprietary cloud models must use vendor profile rather than `vllm`,
        // while open-weights LAN models resolve to `vllm` 1:1 with Python `llm_dialect.py`.
        const auto prof_lan_vllm = infer_model_thinking_profile("qwen-fast", "deepseek", "auto", "http://192.168.1.50:8000/v1");
        CHECK(prof_lan_vllm.resolved_format == "vllm" && prof_lan_vllm.supports_thinking);
        const auto prof_lan_gpt4o = infer_model_thinking_profile("gpt-4o", "deepseek", "auto", "http://192.168.1.50:3000/v1");
        CHECK(prof_lan_gpt4o.resolved_format == "none" && !prof_lan_gpt4o.supports_thinking);
        const auto prof_local_glm53 = infer_model_thinking_profile("glm-5.3-flash", "deepseek", "auto", "http://127.0.0.1:3000/v1");
        CHECK(prof_local_glm53.resolved_format == "openai" && !prof_local_glm53.supports_disable);
        // Effort snapping ensures switching models never leaves a dangling unselected effort
        CHECK(snap_effort_to_profile("disabled", prof_glm53, false) == "low");
        CHECK(snap_effort_to_profile("medium", prof_ds, false) == "low");
        CHECK(snap_effort_to_profile("medium", prof_ds, true) == "high");
        const auto prof_k25 = infer_model_thinking_profile("kimi-k2.5", "deepseek", "auto", "https://api.moonshot.cn/v1");
        CHECK(snap_effort_to_profile("low", prof_k25, true) == "default");
        CHECK(build_openai_models_url("https://api.openai.com/v1/responses") == "https://api.openai.com/v1/models");
        CHECK(build_openai_models_url("https://api.anthropic.com/v1/messages") == "https://api.anthropic.com/v1/models");

        // Selecting a Realtime / Gemini Live primary model auto-collapses Slow Brain!
        multi.fast_provider_id = "ch_live";
        multi.fast_model = "gemini-2.0-flash-live-001";
        const auto ep_live = resolve_agent_brain_endpoints(multi);
        CHECK(ep_live.fast_is_realtime);
        CHECK(!ep_live.slow_enabled);
        const std::string live_payload =
            build_remote_config_payload_json(multi, "plain-live-k", "plain-slow-k", "", true);
        auto lp = pf::json::parse(live_payload);
        CHECK(lp.has_value());
        CHECK(lp->find("playfast")->find("slow_llm")->get_bool("enabled") == false);
        CHECK(lp->find("playfast")->find("slow_llm")->get_string("token").empty());

        // Selecting a keyless channel in multi-channel mode must NOT resurrect legacy_encrypted_api_key
        {
            AgentProviderChannel ch_nokey = ch_fast;
            ch_nokey.id = "ch_nokey";
            ch_nokey.encrypted_api_key.clear();
            AgentSettingsData keyless_cfg;
            keyless_cfg.channels = {ch_nokey, ch_slow};
            keyless_cfg.fast_provider_id = "ch_nokey";
            keyless_cfg.fast_model = "qwen2.5-vl-7b";
            const auto ep_nokey = resolve_agent_brain_endpoints(keyless_cfg, "ENC_STALE_LEGACY");
            CHECK(ep_nokey.fast_encrypted_api_key.empty());
        }

        // 40-char channel ID deduplication stays <= 40 chars and round-trips identically
        {
            const std::string long_id(40, 'a');
            const std::string dup_json =
                R"([{"id":")" + long_id + R"(","name":"A","dialect":"deepseek","baseUrl":"http://127.0.0.1:8000/v1","models":["m1"]},)"
                R"({"id":")" + long_id + R"(","name":"B","dialect":"deepseek","baseUrl":"http://127.0.0.1:8001/v1","models":["m2"]}])";
            const auto parsed_chs = agent_channels_from_json(dup_json);
            CHECK(parsed_chs.size() == 2);
            CHECK(parsed_chs[0].id == long_id);
            CHECK(parsed_chs[1].id.size() <= 40);
            CHECK(parsed_chs[1].id != parsed_chs[0].id);
            const auto roundtrip_chs = agent_channels_from_json(agent_channels_to_json(parsed_chs, false));
            CHECK(roundtrip_chs.size() == 2 && roundtrip_chs[1].id == parsed_chs[1].id);
        }

        // 9c. `/models` endpoint URL builder (including ?query & #fragment) & OpenAI/Gemini list parser (>128 models)
        CHECK(build_openai_models_url("https://api.openai.com/v1") == "https://api.openai.com/v1/models");
        CHECK(build_openai_models_url("https://api.openai.com") == "https://api.openai.com/v1/models");
        CHECK(build_openai_models_url("https://openrouter.ai/api/v1/") == "https://openrouter.ai/api/v1/models");
        CHECK(build_openai_models_url(
                  "https://res.openai.azure.com/openai/deployments/gpt4/chat/completions?api-version=2024-06-01#frag") ==
              "https://res.openai.azure.com/openai/deployments/gpt4/models?api-version=2024-06-01");
        CHECK(build_openai_models_url("https://res.openai.azure.com/openai/models/?api-version=2024-06-01#sec") ==
              "https://res.openai.azure.com/openai/models?api-version=2024-06-01");
        CHECK(build_openai_models_url("https://res.openai.azure.com/?api-version=2024-06-01") ==
              "https://res.openai.azure.com/v1/models?api-version=2024-06-01");
        CHECK(build_openai_models_url("wss://api.openai.com/v1/realtime").empty());
        const auto parsed_models = parse_openai_models_response(
            R"({"data":[{"id":"gpt-4.1-mini"},{"id":"claude-sonnet-4"},{"id":"gpt-4.1-mini"}]})");
        CHECK(parsed_models.size() == 2 && parsed_models[0] == "gpt-4.1-mini" &&
              parsed_models[1] == "claude-sonnet-4");
        const auto gemini_models =
            parse_openai_models_response(R"({"models":[{"name":"models/gemini-2.5-flash"}]})");
        CHECK(gemini_models.size() == 1 && gemini_models[0] == "gemini-2.5-flash");
        {
            std::string big_models_json = R"({"data":[)";
            for (int i = 0; i < 1100; ++i) {
                if (i > 0) big_models_json.push_back(',');
                big_models_json += R"({"id":"m_)" + std::to_string(i) + R"("})";
            }
            big_models_json += "]}";
            const auto big_models = parse_openai_models_response(big_models_json);
            CHECK(big_models.size() == 1024);
        }

        // 9d. Playbook undo toast, empty label fallback, count clamping & offline guards in AgentProtocolReducer
        AgentProtocolReducer pb_red;
        pb_red.update_settings_meta(true, true, true, false, "auto");
        pb_red.on_tunnel_message(5, R"({"available":true})", 100);
        pb_red.on_tunnel_message(
            1,
            R"({"type":"playbook.learned","data":{"id":"pb_12ab","label":"wegame.exe","rule":"桌面图标需双击打开","source":"auto","count":7}})",
            500);
        CHECK(pb_red.state().has_playbook_toast());
        CHECK(pb_red.state().playbook_toast_id == "pb_12ab");
        CHECK(pb_red.state().playbook_toast_label == "wegame.exe");
        CHECK(pb_red.state().playbook_count == 7);
        auto ufx = pb_red.undo_playbook_entry();
        CHECK(!pb_red.state().has_playbook_toast());
        CHECK(ufx.size() == 1 && ufx[0].text.find("playbook.undo") != std::string::npos &&
              ufx[0].text.find("pb_12ab") != std::string::npos);

        // Empty label falls back to "全局" & huge count clamps to 1000000
        pb_red.on_tunnel_message(
            1,
            R"({"type":"playbook.learned","data":{"id":"pb_empty","label":"   ","rule":"规则二","source":"auto","count":999999999}})",
            550);
        CHECK(pb_red.state().has_playbook_toast());
        CHECK(pb_red.state().playbook_toast_label == "全局");
        CHECK(pb_red.state().playbook_count == 1000000);

        // host_status available=false resets playbook_count & dismisses toast
        pb_red.on_tunnel_message(5, R"({"available":false})", 600);
        CHECK(!pb_red.state().has_playbook_toast());
        CHECK(pb_red.state().playbook_count == 0);

        // Offline clear_playbook & undo_playbook_entry return failure notice without clearing local state
        {
            AgentProtocolReducer pb_off;
            pb_off.update_settings_meta(true, true, true, false, "auto");
            pb_off.on_tunnel_message(
                1,
                R"({"type":"playbook.learned","data":{"id":"pb_off1","label":"","rule":"离线规则","source":"auto","count":5}})",
                100);
            CHECK(pb_off.state().playbook_count == 5);
            CHECK(pb_off.state().has_playbook_toast());
            CHECK(pb_off.state().playbook_toast_label == "全局");
            auto cfx_off = pb_off.clear_playbook();
            CHECK(cfx_off.empty());
            CHECK(!pb_off.state().save_notice_ok && !pb_off.state().save_notice.empty());
            CHECK(pb_off.state().playbook_count == 5);
            CHECK(pb_off.state().has_playbook_toast());
            pb_off.clear_save_notice();
            auto ufx_off = pb_off.undo_playbook_entry();
            CHECK(ufx_off.empty());
            CHECK(!pb_off.state().save_notice_ok && !pb_off.state().save_notice.empty());
        }

        // Online clear succeeds
        pb_red.on_tunnel_message(5, R"({"available":true})", 700);
        pb_red.on_tunnel_message(
            1,
            R"({"type":"playbook.learned","data":{"id":"pb_3","label":"app","rule":"规则三","source":"auto","count":3}})",
            750);
        auto cfx = pb_red.clear_playbook();
        CHECK(pb_red.state().playbook_count == 0);
        CHECK(!pb_red.state().has_playbook_toast());
        CHECK(cfx.size() == 1 && cfx[0].text.find("playbook.clear") != std::string::npos);

        // 9e. Cleartext HTTP/WS secret leakage guard (allows localhost/LAN/Tailscale, blocks public HTTP+key)
        CHECK(!is_insecure_public_cleartext_endpoint("https://api.openai.com/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("wss://api.openai.com/v1/realtime", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://api.example.com/v1", false));
        CHECK(!is_insecure_public_cleartext_endpoint("http://127.0.0.1:8000/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://localhost:11434/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://192.168.1.50:8000/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://10.0.0.8:8000/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://172.20.1.3:8000/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://100.90.12.4:8000/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://[::1]:8000/v1", true));
        CHECK(!is_insecure_public_cleartext_endpoint("http://vllm-box.local:8000/v1", true));
        CHECK(is_insecure_public_cleartext_endpoint("http://api.openai.com/v1", true));
        CHECK(is_insecure_public_cleartext_endpoint("http://8.8.8.8:8000/v1", true));
        CHECK(is_insecure_public_cleartext_endpoint("ws://api.openai.com/v1/realtime", true));

        // 9f. Fallback channel ID does not steal later explicit "ch_1"
        {
            const std::string raw = R"([
                {"name":"NoId","dialect":"deepseek","baseUrl":"https://a.example/v1","models":["m-a"]},
                {"id":"ch_1","name":"ExplicitOne","dialect":"deepseek","baseUrl":"https://b.example/v1","models":["m-b"]}
            ])";
            const auto parsed_chs = agent_channels_from_json(raw);
            CHECK(parsed_chs.size() == 2);
            CHECK(parsed_chs[0].id != "ch_1");
            CHECK(parsed_chs[1].id == "ch_1");
        }

        // 9g. Deleted/invalid slow channel falls back to follow_fast (never rebinds to another billing channel)
        {
            AgentSettingsData st;
            st.channels = {
                {"ch_fast", "Fast", "deepseek", "https://fast.example/v1", {"fast-m"}, "enc_fast", true},
                {"ch_other", "Other", "deepseek", "https://other.example/v1", {"other-m"}, "enc_other", true},
            };
            st.fast_provider_id = "ch_fast";
            st.fast_model = "fast-m";
            st.slow_mode = "custom";
            st.slow_provider_id = "ch_deleted";
            st.slow_model = "gone-m";
            normalize_and_migrate_agent_settings(st, "");
            CHECK(st.slow_mode == "follow_fast");
            CHECK(st.slow_provider_id.empty());
            CHECK(st.slow_model.empty());
        }

        // 9h. Slow channel with empty baseUrl inherits fast_url AND fast_encrypted_api_key
        {
            AgentSettingsData st;
            st.channels = {
                {"ch_fast", "Fast", "deepseek", "https://gw.example/v1", {"fast-m"}, "enc_fast", true},
                {"ch_slow", "Slow", "deepseek", "", {"slow-m"}, "", true},
            };
            st.fast_provider_id = "ch_fast";
            st.fast_model = "fast-m";
            st.slow_mode = "custom";
            st.slow_provider_id = "ch_slow";
            st.slow_model = "slow-m";
            const auto ep_inherit = resolve_agent_brain_endpoints(st, "");
            CHECK(ep_inherit.slow_enabled);
            CHECK(ep_inherit.slow_url == "https://gw.example/v1");
            CHECK(ep_inherit.slow_inherit_key);
            CHECK(ep_inherit.slow_encrypted_api_key == "enc_fast");
        }

        // 9i. Targeted undo of another entry ID does not dismiss the currently displayed toast
        {
            AgentProtocolReducer r;
            r.update_settings_meta(true, true, true, false, "auto");
            r.on_tunnel_message(5, R"({"available":true})", 100);
            r.on_tunnel_message(
                1,
                R"({"type":"playbook.learned","data":{"id":"pb_cur","label":"app","rule":"当前提示","source":"auto","count":2}})",
                120);
            CHECK(r.state().playbook_toast_id == "pb_cur");
            auto fx_other = r.undo_playbook_entry("pb_other");
            CHECK(fx_other.size() == 1);
            CHECK(r.state().playbook_toast_id == "pb_cur");
            auto fx_cur = r.undo_playbook_entry("pb_cur");
            CHECK(fx_cur.size() == 1);
            CHECK(r.state().playbook_toast_id.empty());
        }
    }

    // 10. Server gateway bundle parser & email/username/password/code validation
    {
        const auto b1 = parse_server_bundle_input("pf.example.com");
        CHECK(b1.ok && b1.use_tls && b1.host == "pf.example.com" && b1.port == 443
              && b1.normalized_address == "pf.example.com");

        const auto b2 = parse_server_bundle_input("https://pf.example.com:8443#inv=pfi-abcd-1234");
        CHECK(b2.ok && b2.use_tls);
        CHECK(b2.host == "pf.example.com" && b2.port == 8443);
        CHECK(b2.normalized_address == "pf.example.com:8443");
        CHECK(b2.invite_code == "PFI-ABCD-1234");

        const auto b_loop = parse_server_bundle_input("http://127.0.0.1:36882");
        CHECK(b_loop.ok && !b_loop.use_tls && b_loop.host == "127.0.0.1" && b_loop.port == 36882
              && b_loop.normalized_address == "http://127.0.0.1:36882");

        const auto b_legacy = parse_server_bundle_input("pfk_0123456789abcdef0123456789abcdef@pf.example.com");
        CHECK(!b_legacy.ok);

        std::string canonical_email;
        CHECK(is_valid_account_email_input("  Alice.Dev+1@Gmail.COM ", canonical_email)
              && canonical_email == "alice.dev+1@gmail.com");
        CHECK(!is_valid_account_email_input("alice_no_domain", canonical_email));
        CHECK(!is_valid_account_email_input("alice@nodot", canonical_email));

        std::string canonical;
        CHECK(is_valid_account_username_input("  Alice@Example.com ", canonical) && canonical == "alice@example.com");
        CHECK(is_valid_account_username_input("  admin ", canonical) && canonical == "admin");
        CHECK(!is_valid_account_username_input("ab", canonical));
        CHECK(!is_valid_account_username_input("_alice", canonical));

        std::string code6;
        CHECK(is_valid_email_verification_code_input(" 482910 ", code6) && code6 == "482910");
        CHECK(!is_valid_email_verification_code_input("12345", code6));
        CHECK(!is_valid_email_verification_code_input("12a456", code6));

        CHECK(is_valid_account_password_input("StrongPass#2026"));
        CHECK(!is_valid_account_password_input("short7"));
        CHECK(!is_valid_account_password_input("bad\npass123"));

        CHECK(build_server_web_portal_url("pf.example.com") == "https://pf.example.com/");
        CHECK(build_server_web_portal_url("pf.example.com#inv=PFI-1234-5678") == "https://pf.example.com/");
        CHECK(build_server_web_portal_url("http://127.0.0.1:36882") == "http://127.0.0.1:36882/");
        CHECK(build_server_web_portal_url("").empty());
    }

    // 11. Shared UI state helpers (device search, input block messages, relay status, connection stage, goal round)
    {
        CHECK(device_matches_query("612970771", "AlpsPC", ""));
        CHECK(device_matches_query("612970771", "AlpsPC", "alps"));
        CHECK(device_matches_query("612970771", "AlpsPC", "612 970"));
        CHECK(device_matches_query("612 970 771", "AlpsPC", "612970"));
        CHECK(device_matches_query("905112348", "家里台式机", "台式"));
        CHECK(!device_matches_query("612970771", "AlpsPC", "macbook"));

        CHECK(format_input_block_message(false, kInputBlockElevated, 0).empty());
        CHECK(format_input_block_message(true, kInputBlockNone, 0).empty());
        CHECK(format_input_block_message(true, kInputBlockLocalUser, 4200).find("5s") != std::string::npos);
        CHECK(format_input_block_message(true, kInputBlockLocalUser, 0).find("1s") != std::string::npos);
        CHECK(format_input_block_message(true, kInputBlockViewOnly, 0).find("仅观看") != std::string::npos);
        CHECK(format_input_block_message(true, kInputBlockElevated, 0).find("UIPI") != std::string::npos);
        CHECK(format_input_block_message(true, kInputBlockDesktopInaccessible, 0).find("锁屏") != std::string::npos);
        CHECK(format_input_block_message(true, 99, 0).find("暂停") != std::string::npos);

        CHECK(compute_relay_status(false, false, false) == "unconfigured");
        CHECK(compute_relay_status(false, true, true) == "unconfigured");
        CHECK(compute_relay_status(true, false, false) == "connecting");
        CHECK(compute_relay_status(true, true, false) == "online");
        CHECK(compute_relay_status(true, true, true) == "online");
        CHECK(compute_relay_status(true, false, true) == "unavailable");

        CHECK(compute_connection_stage(false, false, false) == "idle");
        CHECK(compute_connection_stage(true, false, false) == "connecting");
        CHECK(compute_connection_stage(true, true, false) == "loading_frame");
        CHECK(compute_connection_stage(true, true, true) == "connected");

        AgentReducerOptions gopts;
        gopts.require_local_config = false;
        AgentProtocolReducer gr(gopts);
        gr.on_tunnel_message(5, R"({"available":true})", 100);
        gr.on_tunnel_message(
            1, R"({"type":"goal.updated","data":{"text":"检查渲染队列","state":"running","round":2}})", 200);
        CHECK(gr.state().goal_text == "检查渲染队列");
        CHECK(gr.state().goal_state == "running");
        CHECK(gr.state().goal_round == 2);
        auto dumped = pf::json::parse(gr.dump_state_json());
        CHECK(dumped.has_value() && dumped->get_int("goalRound", 0) == 2);
        gr.reset(false);
        CHECK(gr.state().goal_round == 2);
        CHECK(gr.state().goal_state == "paused");
        gr.clear_goal();
        CHECK(gr.state().goal_round == 0);
        CHECK(gr.state().goal_text.empty());
    }

    std::puts("client_common_test: PASS");
    return 0;
}
