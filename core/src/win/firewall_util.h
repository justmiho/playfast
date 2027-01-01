#pragma once

// Windows Defender Firewall 入站规则管理辅助（纯 Win32 COM INetFwPolicy2，零弹窗、零 Qt/外部依赖）。
// 供安装器、卸载器、PlayfastService（含携带版一键授权）以及提权态携带版主控端共用：
//   - 为指定 playfast.exe 路径写入/更新 UDP 全配置文件入站放行规则（覆盖默认 36880 与自定义端口）；
//   - 自动清理同路径下由 Windows 防火墙弹窗误生成的冲突 Inbound Block 规则；
//   - 无管理员权限时静默返回 false，不报错、不阻塞启动。

#if defined(_WIN32)

#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <netfw.h>
#  include <oleauto.h>

#  include <algorithm>
#  include <cwctype>
#  include <string>
#  include <vector>

namespace pf::win {

namespace detail {

inline constexpr wchar_t kPlayfastFirewallRuleName[] = L"Playfast Remote Desktop (UDP-In)";
inline constexpr wchar_t kPlayfastFirewallRuleDesc[] =
    L"Allow inbound UDP traffic for Playfast low-latency remote desktop P2P and LAN direct connections.";
inline constexpr wchar_t kPlayfastFirewallGrouping[] = L"Playfast";

struct ScopedBstr {
    BSTR value = nullptr;
    ScopedBstr() = default;
    explicit ScopedBstr(const wchar_t *s) : value(s != nullptr ? SysAllocString(s) : nullptr) {}
    explicit ScopedBstr(const std::wstring &s) : value(SysAllocStringLen(s.c_str(), static_cast<UINT>(s.size()))) {}
    ~ScopedBstr()
    {
        if (value != nullptr) {
            SysFreeString(value);
        }
    }
    ScopedBstr(const ScopedBstr &) = delete;
    ScopedBstr &operator=(const ScopedBstr &) = delete;
    BSTR *put()
    {
        if (value != nullptr) {
            SysFreeString(value);
            value = nullptr;
        }
        return &value;
    }
};

struct ScopedFwCom {
    bool should_uninit = false;
    bool ok = false;
    ScopedFwCom()
    {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(hr)) {
            should_uninit = true;
            ok = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            // 调用线程已按 MTA 初始化 COM，仍可安全创建 INetFwPolicy2。
            ok = true;
        }
    }
    ~ScopedFwCom()
    {
        if (should_uninit) {
            CoUninitialize();
        }
    }
    ScopedFwCom(const ScopedFwCom &) = delete;
    ScopedFwCom &operator=(const ScopedFwCom &) = delete;
};

inline std::wstring normalize_fw_path(const std::wstring &raw)
{
    std::wstring s = raw;
    while (!s.empty() && (s.front() == L' ' || s.front() == L'"')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'"')) {
        s.pop_back();
    }
    if (s.rfind(L"\\\\?\\", 0) == 0) {
        s.erase(0, 4);
    }
    for (wchar_t &ch : s) {
        if (ch == L'/') {
            ch = L'\\';
        } else {
            ch = static_cast<wchar_t>(std::towlower(ch));
        }
    }
    return s;
}

inline std::wstring expand_env_path(const std::wstring &raw)
{
    if (raw.find(L'%') == std::wstring::npos) {
        return raw;
    }
    const DWORD needed = ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0);
    if (needed == 0 || needed > 32768) {
        return raw;
    }
    std::wstring out(needed, L'\0');
    const DWORD written = ExpandEnvironmentStringsW(raw.c_str(), out.data(), needed);
    if (written == 0 || written > needed) {
        return raw;
    }
    while (!out.empty() && out.back() == L'\0') {
        out.pop_back();
    }
    return out;
}

inline bool fw_paths_equal(const std::wstring &a, const std::wstring &b)
{
    const std::wstring na = normalize_fw_path(expand_env_path(a));
    const std::wstring nb = normalize_fw_path(expand_env_path(b));
    return !na.empty() && na == nb;
}

// 清理与同一 playfast.exe 路径冲突的 Windows 自动生成 Inbound Block 规则（例如用户曾在防火墙弹窗中仅勾专用网）。
inline void remove_conflicting_block_rules_for_exe(INetFwRules *rules, const std::wstring &exe_path)
{
    if (rules == nullptr || exe_path.empty()) {
        return;
    }
    IUnknown *unk_enum = nullptr;
    if (FAILED(rules->get__NewEnum(&unk_enum)) || unk_enum == nullptr) {
        return;
    }
    IEnumVARIANT *ev = nullptr;
    const HRESULT qhr = unk_enum->QueryInterface(IID_PPV_ARGS(&ev));
    unk_enum->Release();
    if (FAILED(qhr) || ev == nullptr) {
        return;
    }

    std::vector<std::wstring> to_remove;
    VARIANT var{};
    VariantInit(&var);
    ULONG fetched = 0;
    while (ev->Next(1, &var, &fetched) == S_OK && fetched == 1) {
        if (var.vt == VT_DISPATCH && var.pdispVal != nullptr) {
            INetFwRule *rule = nullptr;
            if (SUCCEEDED(var.pdispVal->QueryInterface(IID_PPV_ARGS(&rule))) && rule != nullptr) {
                NET_FW_RULE_DIRECTION dir = NET_FW_RULE_DIR_OUT;
                NET_FW_ACTION act = NET_FW_ACTION_ALLOW;
                VARIANT_BOOL enabled = VARIANT_FALSE;
                ScopedBstr app_name;
                ScopedBstr rule_name;
                if (SUCCEEDED(rule->get_Direction(&dir)) && dir == NET_FW_RULE_DIR_IN
                    && SUCCEEDED(rule->get_Action(&act)) && act == NET_FW_ACTION_BLOCK
                    && SUCCEEDED(rule->get_Enabled(&enabled)) && enabled == VARIANT_TRUE
                    && SUCCEEDED(rule->get_ApplicationName(app_name.put())) && app_name.value != nullptr
                    && fw_paths_equal(app_name.value, exe_path)
                    && SUCCEEDED(rule->get_Name(rule_name.put())) && rule_name.value != nullptr) {
                    to_remove.emplace_back(rule_name.value);
                }
                rule->Release();
            }
        }
        VariantClear(&var);
        fetched = 0;
    }
    ev->Release();

    for (const std::wstring &name : to_remove) {
        ScopedBstr bname(name);
        if (bname.value != nullptr) {
            rules->Remove(bname.value);
        }
    }
}

} // namespace detail

inline bool ensure_playfast_firewall_rules(const std::wstring &exe_path)
{
    if (exe_path.empty()) {
        return false;
    }
    detail::ScopedFwCom com;
    if (!com.ok) {
        return false;
    }

    INetFwPolicy2 *policy = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&policy)))
        || policy == nullptr) {
        return false;
    }

    INetFwRules *rules = nullptr;
    if (FAILED(policy->get_Rules(&rules)) || rules == nullptr) {
        policy->Release();
        return false;
    }

    // 先移除旧的同名规则，再按当前安装/携带路径重新写入，避免残留失效路径。
    detail::ScopedBstr rule_name(detail::kPlayfastFirewallRuleName);
    if (rule_name.value != nullptr) {
        rules->Remove(rule_name.value);
    }

    INetFwRule *rule = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(__uuidof(NetFwRule), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rule)))
        && rule != nullptr) {
        detail::ScopedBstr desc(detail::kPlayfastFirewallRuleDesc);
        detail::ScopedBstr app(exe_path);
        detail::ScopedBstr group(detail::kPlayfastFirewallGrouping);

        HRESULT hr = S_OK;
        hr = SUCCEEDED(hr) ? rule->put_Name(rule_name.value) : hr;
        hr = SUCCEEDED(hr) ? rule->put_Description(desc.value) : hr;
        hr = SUCCEEDED(hr) ? rule->put_ApplicationName(app.value) : hr;
        hr = SUCCEEDED(hr) ? rule->put_Grouping(group.value) : hr;
        hr = SUCCEEDED(hr) ? rule->put_Protocol(NET_FW_IP_PROTOCOL_UDP) : hr;
        hr = SUCCEEDED(hr) ? rule->put_Direction(NET_FW_RULE_DIR_IN) : hr;
        hr = SUCCEEDED(hr) ? rule->put_Profiles(NET_FW_PROFILE2_ALL) : hr;
        hr = SUCCEEDED(hr) ? rule->put_Action(NET_FW_ACTION_ALLOW) : hr;
        hr = SUCCEEDED(hr) ? rule->put_Enabled(VARIANT_TRUE) : hr;
        if (SUCCEEDED(hr) && SUCCEEDED(rules->Add(rule))) {
            ok = true;
            detail::remove_conflicting_block_rules_for_exe(rules, exe_path);
        }
        rule->Release();
    }

    rules->Release();
    policy->Release();
    return ok;
}

inline void remove_playfast_firewall_rules(const std::wstring &exe_path_filter = {})
{
    detail::ScopedFwCom com;
    if (!com.ok) {
        return;
    }

    INetFwPolicy2 *policy = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&policy)))
        || policy == nullptr) {
        return;
    }

    INetFwRules *rules = nullptr;
    if (FAILED(policy->get_Rules(&rules)) || rules == nullptr) {
        policy->Release();
        return;
    }

    detail::ScopedBstr rule_name(detail::kPlayfastFirewallRuleName);
    if (rule_name.value != nullptr) {
        bool should_remove = exe_path_filter.empty();
        if (!should_remove) {
            INetFwRule *existing = nullptr;
            if (SUCCEEDED(rules->Item(rule_name.value, &existing)) && existing != nullptr) {
                detail::ScopedBstr app_name;
                if (SUCCEEDED(existing->get_ApplicationName(app_name.put())) && app_name.value != nullptr) {
                    should_remove = detail::fw_paths_equal(app_name.value, exe_path_filter);
                } else {
                    should_remove = true;
                }
                existing->Release();
            }
        }
        if (should_remove) {
            rules->Remove(rule_name.value);
        }
    }

    rules->Release();
    policy->Release();
}

} // namespace pf::win

#endif // defined(_WIN32)
