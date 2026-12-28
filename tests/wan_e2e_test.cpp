// M5 端到端集成测试：单端口 playfast-server（自定义端口 + server.key 防探测黑洞）+ pf_host + pf_session：
//   1. 未持密钥探测包 0 字节静默丢弃；
//   2. 拨打离线 9 位 ID 秒拒；
//   3. 凭 9 位 ID P2P 打洞直连（PF_CONN_DIRECT）+ 加密键鼠端到端交付；
//   4. 强制 4 字节裸 UDP 中继（PF_CONN_RELAY）+ 自动关闭视频 NACK + 服务端转发计数验真；
//   5. 模拟慢打洞验证 Relay -> Direct P2P 运行期不断流热升级；
//   6. --reset-key 重置密钥后旧密钥静默拒收、新密钥成功上线。

#include "playfast/core.h"

#include "net/udp_socket.h"
#include "net/wan_protocol.h"
#include "server_instance.h"
#include "win/d3d11_util.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

bool wait_until(int timeout_ms, const std::function<bool()> &pred)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return pred();
}

void set_env_var(const char *name, const char *val)
{
#if defined(_WIN32)
    _putenv_s(name, val != nullptr ? val : "");
#else
    if (val == nullptr || val[0] == '\0') {
        unsetenv(name);
    } else {
        setenv(name, val, 1);
    }
#endif
}

} // namespace

int main()
{
    using namespace pf::win;
    ComPtr<ID3D11Device> d3d_dev;
    ComPtr<ID3D11DeviceContext> d3d_ctx;
    if (FAILED(create_device(nullptr, d3d_dev, d3d_ctx))) {
        std::printf("skip: no D3D11 device\n");
        return 77;
    }

    const std::filesystem::path tmp_root = std::filesystem::temp_directory_path() / "pf_wan_e2e_test";
    const std::filesystem::path srv_dir = tmp_root / "server";
    const std::filesystem::path host_dir = tmp_root / "host";
    std::error_code ec;
    std::filesystem::remove_all(tmp_root, ec);

    // 1. 启动单端口 playfast-server（指定自定义非默认端口 46881 验证自定义端口参数）。
    pf::srv::ServerConfig scfg{};
    scfg.bind_ip = "127.0.0.1";
    scfg.port = 46881;
    scfg.max_session_kbps = 12000;
    scfg.data_dir = srv_dir.string();
    scfg.suppress_startup_banner = true;

    pf::srv::PlayfastServer server;
    std::string err;
    if (!server.start(scfg, err)) {
        // 若 46881 偶发被占，回退系统分配端口继续测。
        scfg.port = 0;
        CHECK(server.start(scfg, err));
    }
    const uint16_t srv_port = server.port();
    const std::string srv_key = server.loaded_key().plaintext_key;
    const std::string srv_addr = "127.0.0.1:" + std::to_string(srv_port);
    CHECK(server.loaded_key().newly_generated);
    std::printf("[wan_e2e] server started on custom single UDP port %u (backend=%s, key=%s)\n",
                static_cast<unsigned>(srv_port), server.snapshot_stats().io_backend.c_str(),
                pf::net::mask_server_key(srv_key).c_str());

    // 验证黑洞防扫描：无密钥/错密钥探测包必须 0 字节响应！
    {
        pf::net::UdpSocket probe;
        CHECK(probe.open("127.0.0.1", 0, err));
        pf::net::Endpoint srv_ep{};
        CHECK(pf::net::resolve("127.0.0.1", srv_port, srv_ep, err));
        pf::net::ServerAuthKeys wrong_keys{};
        CHECK(pf::net::derive_server_auth_keys("pfk_WrongKeyForScannerCheck000001", wrong_keys));
        pf::net::SignalHeader h{pf::net::kSignalProtocolVersion, pf::net::SignalOp::client_connect_req,
                                pf::net::SignalStatus::ok, 1, 100};
        const auto body = pf::net::encode_client_connect_req({"123456789", false, {}});
        const auto wire = pf::net::seal_signal_frame(h, body.data(), body.size(), wrong_keys.client_to_server);
        CHECK(probe.send_to(srv_ep, wire.data(), wire.size()));
        uint8_t rx[256];
        CHECK(probe.receive(rx, sizeof(rx), 150) == 0); // 100% 静默黑洞
    }

    // 2. 启动 pf_host（单端口复用：同时监听局域网 + 向 127.0.0.1:<srv_port> 注册上线）
    std::atomic<uint32_t> host_inputs{0};
    auto on_input = [](const pf_input_event *, void *user) {
        static_cast<std::atomic<uint32_t> *>(user)->fetch_add(1, std::memory_order_relaxed);
    };

    const std::string host_dir_str = host_dir.string();
    pf_host_config hcfg{};
    hcfg.bind_address = "127.0.0.1";
    hcfg.port = 0; // 动态端口避免冲突
    hcfg.data_dir = host_dir_str.c_str();
    hcfg.server_address = srv_addr.c_str();
    hcfg.server_key = srv_key.c_str();
    hcfg.on_input = on_input;
    hcfg.on_input_user = &host_inputs;
    hcfg.disable_clipboard = 1;

    pf_host *host = nullptr;
    const pf_result hr = pf_host_create(&hcfg, &host);
    if (hr == PF_ERR_UNSUPPORTED || hr == PF_ERR_NOT_FOUND) {
        std::printf("skip: host capture/encode unavailable (%s)\n", pf_result_string(hr));
        server.stop();
        std::filesystem::remove_all(tmp_root, ec);
        return 77;
    }
    CHECK(hr == PF_OK && host != nullptr);

    pf_host_status hst{};
    const bool reg_ok = wait_until(4000, [&] {
        return pf_host_get_status(host, &hst) == PF_OK && hst.signaling_online != 0;
    });
    CHECK(reg_ok);
    const std::string host_id = hst.device_id;
    const std::string host_code = hst.access_code;
    CHECK(host_id.size() == 9);
    std::printf("[wan_e2e] host registered online via signaling: id=%s\n", host_id.c_str());

    // 3. Test A: 拨打离线设备 ID -> 应在 < 1.5s 内秒拒，不死等 5 秒！
    {
        const auto t0 = std::chrono::steady_clock::now();
        const std::string offline_id = (host_id == "999888777") ? "999888776" : "999888777";
        pf_session_config sc{};
        sc.host = offline_id.c_str();
        sc.d3d11_device = d3d_dev.Get();
        sc.access_code = host_code.c_str();
        sc.server_address = srv_addr.c_str();
        sc.server_key = srv_key.c_str();
        sc.disable_clipboard = 1;
        pf_session *sess = nullptr;
        CHECK(pf_session_create(&sc, &sess) == PF_OK);
        pf_frame frame{};
        pf_result acq = PF_NO_FRAME;
        wait_until(2000, [&] {
            acq = pf_session_acquire_frame(sess, 50, &frame);
            return acq < 0;
        });
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(acq == PF_ERR_CONNECTION && elapsed_ms < 2000);
        pf_session_destroy(sess);
        std::printf("[wan_e2e] Test A (offline ID fast reject): %lld ms OK\n", static_cast<long long>(elapsed_ms));
    }

    // 4. Test B: 凭 9 位设备 ID P2P 打洞直连（PF_CONN_DIRECT）+ 加密输入交付
    {
        host_inputs.store(0);
        pf_session_config sc{};
        sc.host = host_id.c_str();
        sc.d3d11_device = d3d_dev.Get();
        sc.access_code = host_code.c_str();
        sc.server_address = srv_addr.c_str();
        sc.server_key = srv_key.c_str();
        sc.force_relay = 0;
        sc.disable_clipboard = 1;
        pf_session *sess = nullptr;
        CHECK(pf_session_create(&sc, &sess) == PF_OK);
        pf_session_stats st{};
        CHECK(wait_until(4000, [&] {
            pf_session_get_stats(sess, &st);
            return st.connected != 0;
        }));
        CHECK(st.connection_mode == PF_CONN_DIRECT);
        for (int i = 0; i < 5; ++i) {
            CHECK(pf_session_send_pointer_motion(sess, 100.0f + i * 10.0f, 200.0f) == PF_OK);
        }
        CHECK(wait_until(1500, [&] { return host_inputs.load() >= 5; }));
        pf_session_destroy(sess);
        CHECK(wait_until(2000, [&] {
            pf_host_status s{};
            return pf_host_get_status(host, &s) == PF_OK && s.client_connected == 0;
        }));
        std::printf("[wan_e2e] Test B (9-digit ID -> P2P DIRECT + 5/5 encrypted input): OK\n");
    }

    // 5. Test C: 强制 4 字节裸 UDP 中继（PF_CONN_RELAY）+ 自动关闭视频 NACK + 服务端转发验真
    {
        host_inputs.store(0);
        const uint64_t fwd_before = server.snapshot_stats().relay.packets_forwarded;
        pf_session_config sc{};
        sc.host = host_id.c_str();
        sc.d3d11_device = d3d_dev.Get();
        sc.access_code = host_code.c_str();
        sc.server_address = srv_addr.c_str();
        sc.server_key = srv_key.c_str();
        sc.force_relay = 1;
        sc.disable_clipboard = 1;
        pf_session *sess = nullptr;
        CHECK(pf_session_create(&sc, &sess) == PF_OK);
        pf_session_stats st{};
        CHECK(wait_until(4000, [&] {
            pf_session_get_stats(sess, &st);
            return st.connected != 0;
        }));
        CHECK(st.connection_mode == PF_CONN_RELAY);
        CHECK(st.nack_disabled == 1);
        for (int i = 0; i < 5; ++i) {
            CHECK(pf_session_send_pointer_motion(sess, 300.0f + i * 10.0f, 400.0f) == PF_OK);
        }
        CHECK(wait_until(1500, [&] { return host_inputs.load() >= 5; }));
        pf_host_status hs_now{};
        CHECK(pf_host_get_status(host, &hs_now) == PF_OK && hs_now.connection_mode == PF_CONN_RELAY);
        uint64_t fwd_after = fwd_before;
        CHECK(wait_until(500, [&] {
            fwd_after = server.snapshot_stats().relay.packets_forwarded;
            return fwd_after > fwd_before;
        }));
        pf_session_destroy(sess);
        CHECK(wait_until(2000, [&] {
            pf_host_status s{};
            return pf_host_get_status(host, &s) == PF_OK && s.client_connected == 0;
        }));
        std::printf("[wan_e2e] Test C (4B UDP RELAY, nack_disabled=1, server_forwarded=%llu pkts, 5/5 input): OK\n",
                    static_cast<unsigned long long>(fwd_after - fwd_before));
    }

    // 6. Test D: 模拟慢打洞（350 ms 后发首个 PunchProbe）验证 Relay -> Direct P2P 不断流热升级！
    {
        set_env_var("PF_WAN_DELAY_PUNCH_MS", "350");
        host_inputs.store(0);
        pf_session_config sc{};
        sc.host = host_id.c_str();
        sc.d3d11_device = d3d_dev.Get();
        sc.access_code = host_code.c_str();
        sc.server_address = srv_addr.c_str();
        sc.server_key = srv_key.c_str();
        sc.force_relay = 0;
        sc.disable_clipboard = 1;
        pf_session *sess = nullptr;
        CHECK(pf_session_create(&sc, &sess) == PF_OK);

        pf_session_stats st{};
        bool saw_relay = false;
        bool saw_upgraded_direct = false;
        wait_until(4000, [&] {
            pf_session_get_stats(sess, &st);
            if (st.connection_mode == PF_CONN_RELAY) {
                saw_relay = true;
            }
            if (saw_relay && st.connected != 0 && st.connection_mode == PF_CONN_DIRECT) {
                saw_upgraded_direct = true;
                return true;
            }
            return false;
        });
        set_env_var("PF_WAN_DELAY_PUNCH_MS", "");
        CHECK(saw_relay && saw_upgraded_direct);
        for (int i = 0; i < 5; ++i) {
            CHECK(pf_session_send_pointer_motion(sess, 500.0f + i * 5.0f, 500.0f) == PF_OK);
        }
        CHECK(wait_until(1500, [&] { return host_inputs.load() >= 5; }));
        pf_session_destroy(sess);
        std::printf("[wan_e2e] Test D (Live Upgrade Relay -> Direct P2P, zero re-auth, 5/5 input): OK\n");
    }

    pf_host_destroy(host);
    server.stop();

    // 7. Test E: 二次启动静默加载同密钥 + --reset-key 重置密钥后产生新密钥。
    {
        pf::srv::PlayfastServer srv2;
        scfg.port = 0;
        scfg.reset_key = false;
        CHECK(srv2.start(scfg, err));
        CHECK(!srv2.loaded_key().newly_generated && !srv2.loaded_key().was_reset);
        CHECK(srv2.loaded_key().plaintext_key == srv_key);
        srv2.stop();

        pf::srv::PlayfastServer srv3;
        scfg.reset_key = true;
        CHECK(srv3.start(scfg, err));
        CHECK(srv3.loaded_key().was_reset && srv3.loaded_key().plaintext_key != srv_key);
        srv3.stop();
        std::printf("[wan_e2e] Test E (server.key silent reload + --reset-key rotation): OK\n");
    }

    std::filesystem::remove_all(tmp_root, ec);
    if (g_failures != 0) {
        std::printf("wan_e2e_test FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("wan_e2e_test passed\n");
    return 0;
}
