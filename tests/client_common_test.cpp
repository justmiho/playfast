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

        AgentSettingsData cfg;
        cfg.dialect = "gemini_live";
        cfg.capture_max_edge = 100;
        cfg.capture_jpeg_quality = 999;
        cfg.max_steps_per_task = 240;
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
        CHECK(pj->find("playfast")->get_int("click_hold_ms") == 50);
        CHECK(pj->find("playfast")->get_bool("remote_esc_stop") == true);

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

        const std::string home_qml = read_utf8_file(repo_root / "app" / "HomePage.qml");
        CHECK(!home_qml.empty());
        const std::string home_qml_lower = to_lower_str(home_qml);
        const auto *tokens = contract->find("tokens");
        CHECK(tokens != nullptr && tokens->is_object());
        const auto *dark_tokens = tokens->find("dark");
        const auto *light_tokens = tokens->find("light");
        CHECK(dark_tokens != nullptr && light_tokens != nullptr);
        const char *shared_keys[] = {"panel",   "inset",   "well",       "line",      "ink",      "muted",
                                     "success", "caution", "warning",    "dangerFill","dangerInk"};
        for (const char *key : shared_keys) {
            const std::string dhex = to_lower_str(dark_tokens->get_string(key));
            const std::string lhex = to_lower_str(light_tokens->get_string(key));
            CHECK(!dhex.empty() && home_qml_lower.find(dhex) != std::string::npos);
            CHECK(!lhex.empty() && home_qml_lower.find(lhex) != std::string::npos);
        }

        const auto *core_terms = contract->find("core_terms");
        CHECK(core_terms != nullptr && core_terms->is_array());
        for (const auto &term_val : core_terms->as_array()) {
            const std::string term = term_val.as_string();
            CHECK(!term.empty() && home_qml.find(term) != std::string::npos);
        }

        const std::string settings_qml = read_utf8_file(repo_root / "app" / "SettingsPage.qml");
        CHECK(!settings_qml.empty());
        const auto *tabs = contract->find("settings_tabs");
        CHECK(tabs != nullptr && tabs->is_array());
        for (const auto &tab_val : tabs->as_array()) {
            const std::string id = tab_val.get_string("id");
            const std::string needle = "id: \"" + id + "\"";
            CHECK(!id.empty() && settings_qml.find(needle) != std::string::npos);
        }

        const std::string toolbar_qml = read_utf8_file(repo_root / "app" / "RemoteToolbar.qml");
        CHECK(!toolbar_qml.empty());
        const std::string good_expr = "latencyMs < " + std::to_string(thresholds->get_int("latency_good_below_ms"));
        const std::string warn_expr = "latencyMs < " + std::to_string(thresholds->get_int("latency_warn_below_ms"));
        CHECK(toolbar_qml.find(good_expr) != std::string::npos);
        CHECK(toolbar_qml.find(warn_expr) != std::string::npos);
    }
#endif

    std::puts("client_common_test: PASS");
    return 0;
}
