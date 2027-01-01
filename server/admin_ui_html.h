// playfast-server 内嵌极简统一网页门户（用户邮箱注册/登录/设备管理 + 管理员后台二合一单页应用，零外部 CDN 依赖）。
#pragma once

namespace pf::srv {

inline constexpr char kAdminConsoleHtml[] = R"PFHTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Playfast</title>
<style>
:root{
  --bg:#0a0a0c;--panel:#19191c;--inset:#202024;--well:#131315;--line:#303036;
  --ink:#f2f3f6;--muted:#a7a9b4;--accent:#0a84ff;--accent-h:#2492ff;
  --ok:#67da96;--warn:#ffab9b;--danger:#cf3d32;
}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--ink);font:14px/1.5 -apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC","Microsoft YaHei",sans-serif;-webkit-font-smoothing:antialiased}
a{color:var(--accent);text-decoration:none}
a:hover{text-decoration:underline}
.hidden{display:none!important}

/* Auth View */
.auth-wrap{min-height:100vh;display:flex;align-items:center;justify-content:center;padding:24px}
.auth-card{width:100%;max-width:380px;background:var(--panel);border:1px solid var(--line);border-radius:16px;padding:28px 26px}
.brand{display:flex;align-items:center;gap:10px;margin-bottom:20px}
.brand-dot{width:10px;height:10px;border-radius:50%;background:var(--accent)}
.brand-name{font-size:18px;font-weight:600;letter-spacing:.2px}
.auth-title{font-size:15px;font-weight:600;margin:0 0 16px;color:var(--ink)}
.field{margin-bottom:13px}
.field label{display:block;font-size:12px;color:var(--muted);margin-bottom:5px}
.input-row{display:flex;gap:8px;align-items:center}
input,select{width:100%;height:38px;padding:0 12px;border-radius:9px;border:1px solid var(--line);background:var(--well);color:var(--ink);font-size:13px;outline:none;transition:border-color .15s}
input:focus,select:focus{border-color:var(--accent)}
.pw-box{position:relative;width:100%}
.pw-box input{padding-right:52px}
.pw-toggle{position:absolute;right:6px;top:5px;height:28px;padding:0 8px;border:0;border-radius:6px;background:transparent;color:var(--muted);font-size:12px;cursor:pointer}
.pw-toggle:hover{color:var(--ink);background:var(--inset)}
.btn{height:38px;padding:0 15px;border-radius:9px;border:1px solid var(--line);background:var(--inset);color:var(--ink);font-size:13px;font-weight:600;cursor:pointer;white-space:nowrap;transition:background .12s,opacity .12s}
.btn:hover:not(:disabled){background:#2a2a31}
.btn:disabled{opacity:.48;cursor:not-allowed}
.btn-primary{background:var(--accent);border-color:var(--accent);color:#fff}
.btn-primary:hover:not(:disabled){background:var(--accent-h)}
.btn-danger{background:transparent;border-color:rgba(255,171,155,.4);color:var(--warn)}
.btn-danger:hover:not(:disabled){background:rgba(207,61,50,.18)}
.btn-sm{height:30px;padding:0 11px;font-size:12px;border-radius:7px}
.btn-full{width:100%;margin-top:4px}
.msg{font-size:12px;margin:10px 0 0;min-height:18px;color:var(--warn)}
.msg.ok{color:var(--ok)}
.auth-foot{margin-top:16px;padding-top:14px;border-top:1px solid var(--line);display:flex;justify-content:space-between;align-items:center;font-size:12px;color:var(--muted)}
.link-btn{background:none;border:0;padding:0;color:var(--accent);font-size:12px;cursor:pointer}
.link-btn:hover{text-decoration:underline}

/* App Shell */
.topbar{height:54px;border-bottom:1px solid var(--line);background:var(--panel);display:flex;align-items:center;justify-content:space-between;padding:0 22px}
.user-bar{display:flex;align-items:center;gap:12px;font-size:13px}
.pill{display:inline-flex;align-items:center;gap:5px;padding:2px 9px;border-radius:99px;font-size:11px;font-weight:600;background:var(--inset);color:var(--muted)}
.pill.ok{background:rgba(103,218,150,.14);color:var(--ok)}
.pill.admin{background:rgba(10,132,255,.15);color:var(--accent)}
.pill.off{background:rgba(255,171,155,.14);color:var(--warn)}
.container{max-width:1040px;margin:0 auto;padding:22px}
.tabs{display:flex;gap:6px;flex-wrap:wrap;margin-bottom:18px;padding-bottom:12px;border-bottom:1px solid var(--line)}
.tab{height:32px;padding:0 14px;border-radius:8px;border:1px solid transparent;background:transparent;color:var(--muted);font-size:13px;font-weight:600;cursor:pointer}
.tab:hover{color:var(--ink);background:var(--inset)}
.tab.active{background:var(--panel);border-color:var(--line);color:var(--ink)}
.card{background:var(--panel);border:1px solid var(--line);border-radius:14px;padding:18px 20px;margin-bottom:16px}
.card-head{display:flex;justify-content:space-between;align-items:center;gap:12px;margin-bottom:12px;flex-wrap:wrap}
.card-title{font-size:15px;font-weight:600;margin:0}
.sub{font-size:12px;color:var(--muted);margin:4px 0 0}
.addr-bar{display:flex;align-items:center;justify-content:space-between;gap:10px;background:var(--well);border:1px solid var(--line);border-radius:10px;padding:10px 14px;margin-top:10px}
.addr-code{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:14px;color:var(--ink)}
.grid-2{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:12px}
.stat-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:10px;margin-bottom:16px}
.stat{background:var(--panel);border:1px solid var(--line);border-radius:12px;padding:14px 16px}
.stat-k{font-size:12px;color:var(--muted)}
.stat-v{font-size:20px;font-weight:600;margin-top:4px}
table{width:100%;border-collapse:collapse;font-size:13px}
th,td{text-align:left;padding:10px 8px;border-bottom:1px solid var(--line)}
th{font-size:12px;font-weight:500;color:var(--muted)}
tr:last-child td{border-bottom:0}
code{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:12px;background:var(--well);padding:2px 6px;border-radius:5px}
.check-row{display:flex;align-items:center;gap:8px;margin:10px 0;font-size:13px;cursor:pointer}
.check-row input{width:16px;height:16px;margin:0}
.toast{position:fixed;bottom:20px;right:20px;background:var(--inset);border:1px solid var(--line);color:var(--ink);padding:10px 16px;border-radius:10px;font-size:13px;box-shadow:0 8px 24px rgba(0,0,0,.45);z-index:99}
</style>
</head>
<body>

<!-- 未登录：极简居中登录 / 注册卡 -->
<div id="authView" class="auth-wrap">
  <div class="auth-card">
    <div class="brand">
      <span class="brand-dot"></span>
      <span class="brand-name">Playfast</span>
    </div>
    <h2 id="authTitle" class="auth-title">登录账号</h2>

    <div class="field">
      <label id="acctLabel">邮箱</label>
      <input id="authEmail" type="text" autocomplete="username" placeholder="name@example.com">
    </div>

    <div id="codeField" class="field hidden">
      <label>邮箱验证码</label>
      <div class="input-row">
        <input id="authEmailCode" type="text" inputmode="numeric" maxlength="6" placeholder="6 位数字验证码">
        <button id="sendCodeBtn" type="button" class="btn" onclick="sendEmailCode()">获取验证码</button>
      </div>
    </div>

    <div class="field">
      <label>密码</label>
      <div class="pw-box">
        <input id="authPass" type="password" autocomplete="current-password" placeholder="至少 8 位密码">
        <button type="button" class="pw-toggle" onclick="togglePw('authPass',this)">显示</button>
      </div>
    </div>

    <div id="inviteField" class="field hidden">
      <label>邀请码</label>
      <input id="authInvite" type="text" placeholder="请输入注册邀请码">
    </div>

    <button id="authSubmitBtn" type="button" class="btn btn-primary btn-full" onclick="submitAuth()">登录</button>
    <div id="authMsg" class="msg"></div>

    <div class="auth-foot">
      <span id="switchHint">还没有账号？</span>
      <button id="switchModeBtn" type="button" class="link-btn" onclick="toggleAuthMode()">去注册</button>
    </div>
  </div>
</div>

<!-- 已登录：用户设备中心 + 管理员后台 -->
<div id="appView" class="hidden">
  <header class="topbar">
    <div class="brand" style="margin:0">
      <span class="brand-dot"></span>
      <span class="brand-name">Playfast</span>
    </div>
    <div class="user-bar">
      <span id="topUser"></span>
      <span id="topRole" class="pill admin hidden">管理员</span>
      <button type="button" class="btn btn-sm" onclick="logout()">退出登录</button>
    </div>
  </header>

  <main class="container">
    <nav id="adminTabs" class="tabs hidden">
      <button class="tab active" data-tab="my" onclick="switchTab('my')">我的设备</button>
      <button class="tab" data-tab="alldevs" onclick="switchTab('alldevs')">全服设备与连接</button>
      <button class="tab" data-tab="users" onclick="switchTab('users')">用户管理</button>
      <button class="tab" data-tab="invites" onclick="switchTab('invites')">邀请码</button>
      <button class="tab" data-tab="settings" onclick="switchTab('settings')">注册与邮件设置</button>
    </nav>

    <!-- Tab 1: 我的账号与设备（所有用户可见） -->
    <section id="tab-my">
      <div class="card">
        <h3 class="card-title">客户端连接地址</h3>
        <p class="sub">在桌面端或手机端右上角点击「登录」，填入下方服务器地址并登录同一账号，即可免配对码直连设备。</p>
        <div class="addr-bar">
          <span id="clientHostAddr" class="addr-code"></span>
          <button type="button" class="btn btn-sm" onclick="copyText(document.getElementById('clientHostAddr').textContent,'已复制服务器地址')">复制地址</button>
        </div>
      </div>

      <div class="card">
        <div class="card-head">
          <div>
            <h3 class="card-title">我的设备</h3>
            <p class="sub">在任意已安装客户端的电脑上登录此账号，设备将自动绑定并在此处显示。</p>
          </div>
        </div>
        <table>
          <thead><tr><th>设备名称</th><th>控制码</th><th>系统</th><th>状态</th><th>最近在线</th><th>操作</th></tr></thead>
          <tbody id="myDevicesBody"><tr><td colspan="6" style="color:var(--muted)">暂无已绑定设备</td></tr></tbody>
        </table>
      </div>

      <div class="card">
        <h3 class="card-title">修改密码</h3>
        <p class="sub" style="margin-bottom:14px">新密码将在本地重新加密保护名下设备的免密凭据。</p>
        <div class="grid-2">
          <div class="field" style="margin:0">
            <label>当前密码</label>
            <input id="oldPw" type="password" placeholder="输入当前密码">
          </div>
          <div class="field" style="margin:0">
            <label>新密码</label>
            <input id="newPw" type="password" placeholder="至少 8 位新密码">
          </div>
        </div>
        <div style="margin-top:12px;display:flex;align-items:center;gap:12px">
          <button type="button" class="btn" onclick="changePassword()">更新密码</button>
          <span id="pwMsg" class="msg" style="margin:0"></span>
        </div>
      </div>

      <div id="deleteAccountCard" class="card hidden">
        <h3 class="card-title" style="color:var(--danger)">注销账号</h3>
        <p class="sub" style="margin-bottom:14px">永久删除当前账号、解绑名下全部设备并立即断开所有活跃连接，此操作不可恢复。</p>
        <div style="display:flex;align-items:center;gap:10px;flex-wrap:wrap">
          <input id="delAcctPw" type="password" style="max-width:260px" placeholder="输入当前密码确认注销">
          <button type="button" class="btn btn-danger" onclick="deleteOwnAccount()">注销账号</button>
          <span id="delAcctMsg" class="msg" style="margin:0"></span>
        </div>
      </div>
    </section>

    <!-- Tab 2: 全服设备与连接（管理员） -->
    <section id="tab-alldevs" class="hidden">
      <div class="stat-grid">
        <div class="stat"><div class="stat-k">在线被控主机</div><div id="stHosts" class="stat-v">0</div></div>
        <div class="stat"><div class="stat-k">活跃中继会话</div><div id="stSlots" class="stat-v">0</div></div>
        <div class="stat"><div class="stat-k">累计中继流量</div><div id="stBytes" class="stat-v">0 MB</div></div>
        <div class="stat"><div class="stat-k">UDP 信令端口</div><div id="stUdp" class="stat-v">36881</div></div>
      </div>

      <div class="card">
        <div class="card-head">
          <h3 class="card-title">活跃中继会话</h3>
          <button type="button" class="btn btn-sm" onclick="loadAdminOverviewAndDevices()">刷新</button>
        </div>
        <table>
          <thead><tr><th>控制端账号</th><th>来源</th><th>被控控制码</th><th>归属账号</th><th>限速</th><th>操作</th></tr></thead>
          <tbody id="sessionsBody"><tr><td colspan="6" style="color:var(--muted)">当前无活跃中继会话</td></tr></tbody>
        </table>
      </div>

      <div class="card">
        <h3 class="card-title" style="margin-bottom:10px">全服已绑定设备</h3>
        <table>
          <thead><tr><th>控制码</th><th>设备名称</th><th>归属账号</th><th>系统</th><th>状态</th><th>最近 IP</th><th>操作</th></tr></thead>
          <tbody id="allDevicesBody"></tbody>
        </table>
      </div>
    </section>
)PFHTML"
R"PFHTML(

    <!-- Tab 3: 用户管理（管理员） -->
    <section id="tab-users" class="hidden">
      <div class="card">
        <h3 class="card-title" style="margin-bottom:12px">创建账号</h3>
        <div class="grid-2">
          <div class="field" style="margin:0"><label>邮箱（或账号名）</label><input id="newUserEmail" placeholder="user@example.com"></div>
          <div class="field" style="margin:0"><label>初始密码（留空随机生成）</label><input id="newUserPw" placeholder="至少 8 位"></div>
          <div class="field" style="margin:0">
            <label>角色</label>
            <select id="newUserRole"><option value="user">普通用户</option><option value="admin">管理员</option></select>
          </div>
          <div class="field" style="margin:0"><label>单会话限速 kbps（0=跟随全局）</label><input id="newUserKbps" type="number" value="0"></div>
        </div>
        <div style="margin-top:12px;display:flex;align-items:center;gap:12px">
          <button type="button" class="btn btn-primary" onclick="createUser()">创建账号</button>
          <span id="userCreateMsg" class="msg" style="margin:0"></span>
        </div>
      </div>

      <div class="card">
        <div class="card-head"><h3 class="card-title">全部用户</h3></div>
        <table>
          <thead><tr><th>ID</th><th>账号</th><th>角色</th><th>状态</th><th>设备</th><th>限速</th><th>操作</th></tr></thead>
          <tbody id="usersBody"></tbody>
        </table>
      </div>
    </section>

    <!-- Tab 4: 邀请码（管理员） -->
    <section id="tab-invites" class="hidden">
      <div class="card">
        <h3 class="card-title" style="margin-bottom:12px">生成注册邀请码</h3>
        <div class="grid-2">
          <div class="field" style="margin:0"><label>生成数量</label><input id="invCount" type="number" value="1" min="1" max="50"></div>
          <div class="field" style="margin:0"><label>单码可用次数（0=不限）</label><input id="invMaxUses" type="number" value="1" min="0"></div>
          <div class="field" style="margin:0">
            <label>有效期</label>
            <select id="invTtl">
              <option value="86400">1 天</option>
              <option value="604800" selected>7 天</option>
              <option value="2592000">30 天</option>
              <option value="0">永不过期</option>
            </select>
          </div>
          <div class="field" style="margin:0"><label>备注（可选）</label><input id="invNote" placeholder="例如：团队成员"></div>
        </div>
        <div style="margin-top:12px">
          <button type="button" class="btn btn-primary" onclick="createInvites()">生成邀请码</button>
        </div>
      </div>

      <div class="card">
        <h3 class="card-title" style="margin-bottom:10px">邀请码列表</h3>
        <table>
          <thead><tr><th>邀请码</th><th>已用 / 上限</th><th>过期时间</th><th>备注</th><th>状态</th><th>操作</th></tr></thead>
          <tbody id="invitesBody"></tbody>
        </table>
      </div>
    </section>

    <!-- Tab 5: 注册与邮件设置（管理员） -->
    <section id="tab-settings" class="hidden">
      <div class="card">
        <h3 class="card-title">注册与资源策略</h3>
        <div class="grid-2" style="margin-top:12px">
          <div class="field" style="margin:0">
            <label>新用户注册模式</label>
            <select id="polRegMode">
              <option value="invite_only">邀请码注册（需有效邀请码）</option>
              <option value="open">开放注册（无需邀请码）</option>
              <option value="closed">关闭自助注册（仅管理员后台添加）</option>
            </select>
          </div>
          <div class="field" style="margin:0">
            <label>默认单会话中继带宽上限（kbps，0=不限速）</label>
            <input id="polKbps" type="number" min="0" value="0">
          </div>
          <div class="field" style="margin:0">
            <label>单账号最大绑定设备数</label>
            <input id="polMaxDevs" type="number" min="1" value="16">
          </div>
          <div class="field" style="margin:0">
            <label>单账号最大并发远控数</label>
            <input id="polMaxSess" type="number" min="1" value="4">
          </div>
        </div>
        <label class="check-row" style="margin-top:14px">
          <input id="polEmailVerify" type="checkbox">
          <span>开启注册邮箱验证码（可选，开启前请先保存并测试下方邮件服务）</span>
        </label>
        <div style="margin-top:12px;display:flex;align-items:center;gap:12px">
          <button type="button" class="btn btn-primary" onclick="savePolicy()">保存策略</button>
          <span id="polMsg" class="msg" style="margin:0"></span>
        </div>
      </div>

      <div class="card">
        <div class="card-head">
          <div>
            <h3 class="card-title">Google 邮箱 (Gmail SMTP) 验证码服务</h3>
            <p class="sub">使用 Gmail 发信时：服务器填 smtp.gmail.com，端口 465（SSL/TLS），密码填入 Google 账号两步验证生成的 16 位「应用专用密码」。</p>
          </div>
          <button type="button" class="btn btn-sm" onclick="fillGmailPreset()">填入 Gmail 默认参数</button>
        </div>
        <div class="grid-2">
          <div class="field" style="margin:0"><label>SMTP 服务器</label><input id="smtpHost" value="smtp.gmail.com"></div>
          <div class="field" style="margin:0"><label>端口</label><input id="smtpPort" type="number" value="465"></div>
          <div class="field" style="margin:0">
            <label>加密方式</label>
            <select id="smtpSec" onchange="onSmtpSecChange()">
              <option value="smtps">SSL/TLS（端口 465，推荐）</option>
              <option value="starttls">STARTTLS（端口 587）</option>
            </select>
          </div>
          <div class="field" style="margin:0"><label>发件邮箱</label><input id="smtpSender" placeholder="yourname@gmail.com"></div>
          <div class="field" style="margin:0"><label>SMTP 登录用户名（留空默认同发件邮箱）</label><input id="smtpUser" placeholder="留空即使用发件邮箱"></div>
          <div class="field" style="margin:0">
            <label>应用专用密码</label>
            <input id="smtpPass" type="password" placeholder="16 位 Google 应用专用密码">
          </div>
        </div>
        <div style="margin-top:14px;display:flex;align-items:center;gap:10px;flex-wrap:wrap">
          <button type="button" class="btn btn-primary" onclick="saveSmtp()">保存邮件配置</button>
          <input id="smtpTestRcpt" style="width:220px" placeholder="测试收件邮箱（默认发给自己）">
          <button type="button" class="btn" onclick="testSmtp()">发送测试邮件</button>
          <span id="smtpMsg" class="msg" style="margin:0"></span>
        </div>
      </div>
    </section>
  </main>
</div>

<div id="toast" class="toast hidden"></div>

<script>
let authMode = 'login';
let pubInfo = { registration_mode: 'invite_only', email_verification_enabled: false };
let sessionToken = sessionStorage.getItem('pf_token') || '';
let e2eeKeyHex = sessionStorage.getItem('pf_e2ee') || '';
let currentUser = null;
let myDevicesCache = [];
let codeCooldown = 0;
let codeTimer = null;

function toast(text) {
  const el = document.getElementById('toast');
  el.textContent = text;
  el.classList.remove('hidden');
  clearTimeout(el._t);
  el._t = setTimeout(() => el.classList.add('hidden'), 2400);
}

function copyText(text, okMsg) {
  if (!text) return;
  if (navigator.clipboard && navigator.clipboard.writeText) {
    navigator.clipboard.writeText(text).then(() => toast(okMsg || '已复制'));
  } else {
    const ta = document.createElement('textarea');
    ta.value = text; document.body.appendChild(ta); ta.select();
    document.execCommand('copy'); document.body.removeChild(ta);
    toast(okMsg || '已复制');
  }
}

function togglePw(id, btn) {
  const inp = document.getElementById(id);
  const show = inp.type === 'password';
  inp.type = show ? 'text' : 'password';
  btn.textContent = show ? '隐藏' : '显示';
}

function esc(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

function bytesToHex(buf) {
  const arr = new Uint8Array(buf);
  let s = '';
  for (let i = 0; i < arr.length; i++) s += arr[i].toString(16).padStart(2, '0');
  return s;
}

function hexToBytes(hex) {
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(hex.substr(i * 2, 2), 16);
  return out;
}

async function deriveAccountKeys(canonicalUser, password) {
  const enc = new TextEncoder();
  const baseKey = await crypto.subtle.importKey('raw', enc.encode(password), 'PBKDF2', false, ['deriveBits']);
  const masterBits = await crypto.subtle.deriveBits(
    { name: 'PBKDF2', salt: enc.encode('pf-acct-master-v1:' + canonicalUser), iterations: 100000, hash: 'SHA-256' },
    baseKey, 256
  );
  const hmacKey = await crypto.subtle.importKey('raw', masterBits, { name: 'HMAC', hash: 'SHA-256' }, false, ['sign']);
  const loginBuf = await crypto.subtle.sign('HMAC', hmacKey, enc.encode('pf-auth-login-v1'));
  const e2eeBuf = await crypto.subtle.sign('HMAC', hmacKey, enc.encode('pf-e2ee-seal-v1'));
  return { loginVerifierHex: bytesToHex(loginBuf), e2eeKeyHex: bytesToHex(e2eeBuf) };
}

async function reSealDeviceSecret(oldKeyHex, newKeyHex, deviceId, certFpHex, sealHex) {
  if (!oldKeyHex || !sealHex || sealHex.length < 72) return null;
  const raw = hexToBytes(sealHex);
  const iv = raw.slice(0, 12);
  const ctAndTag = raw.slice(12);
  const aad = new TextEncoder().encode('pf-owner-seal-v1:' + deviceId + ':' + certFpHex.toLowerCase());
  const oldKey = await crypto.subtle.importKey('raw', hexToBytes(oldKeyHex), 'AES-GCM', false, ['decrypt']);
  const pt = await crypto.subtle.decrypt({ name: 'AES-GCM', iv, additionalData: aad, tagLength: 128 }, oldKey, ctAndTag);
  const newIv = crypto.getRandomValues(new Uint8Array(12));
  const newKey = await crypto.subtle.importKey('raw', hexToBytes(newKeyHex), 'AES-GCM', false, ['encrypt']);
  const newCt = new Uint8Array(await crypto.subtle.encrypt({ name: 'AES-GCM', iv: newIv, additionalData: aad, tagLength: 128 }, newKey, pt));
  const merged = new Uint8Array(12 + newCt.length);
  merged.set(newIv, 0);
  merged.set(newCt, 12);
  return bytesToHex(merged);
}

async function api(path, opts = {}) {
  const headers = { 'Accept': 'application/json' };
  if (opts.body) headers['Content-Type'] = 'application/json';
  if (sessionToken) headers['Authorization'] = 'Bearer ' + sessionToken;
  const res = await fetch(path, { method: opts.method || 'GET', headers, body: opts.body ? JSON.stringify(opts.body) : undefined });
  const data = await res.json().catch(() => ({}));
  if (!res.ok || data.ok === false) {
    const err = new Error(data.message || ('请求失败 (' + res.status + ')'));
    err.code = data.error || '';
    err.data = data;
    throw err;
  }
  return data;
}
)PFHTML"
R"PFHTML(

function syncAuthFormUI() {
  const isReg = authMode === 'register';
  document.getElementById('authTitle').textContent = isReg ? '注册账号' : '登录账号';
  document.getElementById('acctLabel').textContent = '邮箱';
  document.getElementById('authEmail').placeholder = 'name@example.com';
  document.getElementById('authSubmitBtn').textContent = isReg ? '注册' : '登录';
  document.getElementById('codeField').classList.toggle('hidden', !(isReg && pubInfo.email_verification_enabled));
  document.getElementById('inviteField').classList.toggle('hidden', !(isReg && pubInfo.registration_mode === 'invite_only'));
  const closed = pubInfo.registration_mode === 'closed';
  document.getElementById('switchHint').textContent = isReg ? '已有账号？' : (closed ? '' : '还没有账号？');
  const swBtn = document.getElementById('switchModeBtn');
  swBtn.textContent = isReg ? '返回登录' : '去注册';
  swBtn.classList.toggle('hidden', !isReg && closed);
  document.getElementById('authMsg').textContent = '';
}

function toggleAuthMode() {
  authMode = (authMode === 'login') ? 'register' : 'login';
  syncAuthFormUI();
}

function startCooldown(sec) {
  codeCooldown = sec || 60;
  const btn = document.getElementById('sendCodeBtn');
  clearInterval(codeTimer);
  const tick = () => {
    if (codeCooldown <= 0) {
      clearInterval(codeTimer);
      btn.disabled = false;
      btn.textContent = '获取验证码';
    } else {
      btn.disabled = true;
      btn.textContent = codeCooldown + 's';
      codeCooldown--;
    }
  };
  tick();
  codeTimer = setInterval(tick, 1000);
}

async function sendEmailCode() {
  const msg = document.getElementById('authMsg');
  msg.className = 'msg';
  const email = document.getElementById('authEmail').value.trim().toLowerCase();
  const inv = document.getElementById('authInvite').value.trim();
  if (!email.includes('@')) { msg.textContent = '请输入有效的邮箱地址'; return; }
  const btn = document.getElementById('sendCodeBtn');
  btn.disabled = true; btn.textContent = '发送中…';
  try {
    const res = await api('/api/v1/auth/send-code', { method: 'POST', body: { email, invite_code: inv } });
    msg.className = 'msg ok';
    msg.textContent = '验证码已发送至邮箱，5 分钟内有效';
    startCooldown(res.cooldown_sec || 60);
  } catch (e) {
    msg.className = 'msg';
    msg.textContent = e.message;
    if (e.code === 'rate_limited' && e.data && e.data.cooldown_sec) startCooldown(e.data.cooldown_sec);
    else { btn.disabled = false; btn.textContent = '获取验证码'; }
  }
}

async function submitAuth() {
  const msg = document.getElementById('authMsg');
  msg.className = 'msg';
  msg.textContent = '';
  const isReg = authMode === 'register';
  const acct = document.getElementById('authEmail').value.trim().toLowerCase();
  const pw = document.getElementById('authPass').value;
  const inv = document.getElementById('authInvite').value.trim();
  const code = document.getElementById('authEmailCode').value.trim();

  if (isReg && !acct.includes('@')) { msg.textContent = '请输入有效的邮箱地址'; return; }
  if (!acct || acct.length < 3) { msg.textContent = '请输入邮箱账号'; return; }
  if (!pw || pw.length < 8) { msg.textContent = '密码长度至少为 8 位'; return; }
  if (isReg && pubInfo.email_verification_enabled && code.length !== 6) { msg.textContent = '请输入 6 位邮箱验证码'; return; }
  if (isReg && pubInfo.registration_mode === 'invite_only' && !inv) { msg.textContent = '请输入注册邀请码'; return; }

  const btn = document.getElementById('authSubmitBtn');
  btn.disabled = true;
  try {
    const keys = await deriveAccountKeys(acct, pw);
    const data = await api(isReg ? '/api/v1/auth/register' : '/api/v1/auth/login', {
      method: 'POST',
      body: { username: acct, login_verifier_hex: keys.loginVerifierHex, invite_code: inv, email_code: code }
    });
    sessionToken = data.session_token;
    e2eeKeyHex = keys.e2eeKeyHex;
    sessionStorage.setItem('pf_token', sessionToken);
    sessionStorage.setItem('pf_e2ee', e2eeKeyHex);
    document.getElementById('authPass').value = '';
    await enterApp();
  } catch (e) {
    msg.textContent = e.message;
  } finally {
    btn.disabled = false;
  }
}

async function logout() {
  try { await api('/api/v1/auth/logout', { method: 'POST', body: {} }); } catch (_) {}
  sessionToken = ''; e2eeKeyHex = ''; currentUser = null;
  sessionStorage.removeItem('pf_token');
  sessionStorage.removeItem('pf_e2ee');
  document.getElementById('appView').classList.add('hidden');
  document.getElementById('authView').classList.remove('hidden');
  await loadPublicInfo();
}

function fmtTime(sec) {
  if (!sec) return '-';
  return new Date(sec * 1000).toLocaleString();
}

function switchTab(name) {
  document.querySelectorAll('#adminTabs .tab').forEach(b => b.classList.toggle('active', b.dataset.tab === name));
  ['my', 'alldevs', 'users', 'invites', 'settings'].forEach(t => {
    document.getElementById('tab-' + t).classList.toggle('hidden', t !== name);
  });
  if (name === 'my') loadMyDevices();
  else if (name === 'alldevs') loadAdminOverviewAndDevices();
  else if (name === 'users') loadUsers();
  else if (name === 'invites') loadInvites();
  else if (name === 'settings') loadAdminSettings();
}

async function loadMyDevices() {
  const data = await api('/api/v1/devices/mine');
  myDevicesCache = data.devices || [];
  const tb = document.getElementById('myDevicesBody');
  if (!myDevicesCache.length) {
    tb.innerHTML = '<tr><td colspan="6" style="color:var(--muted)">暂无已绑定设备</td></tr>';
    return;
  }
  tb.innerHTML = myDevicesCache.map(d => `
    <tr>
      <td>${esc(d.host_name || '未命名设备')}</td>
      <td><code>${esc(d.device_id)}</code></td>
      <td>${esc(d.os_platform || '-')}</td>
      <td><span class="pill ${d.online ? 'ok' : ''}">${d.online ? (d.busy ? '远控中' : '在线') : '离线'}</span></td>
      <td>${fmtTime(d.last_seen_epoch_sec)}</td>
      <td><button class="btn btn-sm btn-danger" onclick="unbindDevice('${esc(d.device_id)}',false)">解绑</button></td>
    </tr>`).join('');
}

async function unbindDevice(id, isAdminView) {
  if (!confirm('确认解绑设备 ' + id + ' 吗？')) return;
  await api('/api/v1/devices/unbind', { method: 'POST', body: { device_id: id } });
  toast('已解绑设备');
  if (isAdminView) loadAdminOverviewAndDevices(); else loadMyDevices();
}

async function changePassword() {
  const msg = document.getElementById('pwMsg');
  msg.className = 'msg';
  const oldPw = document.getElementById('oldPw').value;
  const newPw = document.getElementById('newPw').value;
  if (!oldPw || newPw.length < 8) { msg.textContent = '请输入当前密码与至少 8 位新密码'; return; }
  try {
    const oldKeys = await deriveAccountKeys(currentUser.username, oldPw);
    const newKeys = await deriveAccountKeys(currentUser.username, newPw);
    const reSealed = {};
    for (const d of myDevicesCache) {
      if (d.owner_e2ee_seal) {
        try {
          const s = await reSealDeviceSecret(oldKeys.e2eeKeyHex, newKeys.e2eeKeyHex, d.device_id, d.cert_fp_hex, d.owner_e2ee_seal);
          if (s) reSealed[d.device_id] = s;
        } catch (_) {}
      }
    }
    await api('/api/v1/auth/change-password', {
      method: 'POST',
      body: { old_login_verifier_hex: oldKeys.loginVerifierHex, new_login_verifier_hex: newKeys.loginVerifierHex, re_sealed_devices: reSealed }
    });
    e2eeKeyHex = newKeys.e2eeKeyHex;
    sessionStorage.setItem('pf_e2ee', e2eeKeyHex);
    document.getElementById('oldPw').value = '';
    document.getElementById('newPw').value = '';
    msg.className = 'msg ok';
    msg.textContent = '密码已更新';
  } catch (e) {
    msg.textContent = e.message;
  }
}

async function deleteOwnAccount() {
  const msg = document.getElementById('delAcctMsg');
  msg.className = 'msg';
  msg.textContent = '';
  const pw = document.getElementById('delAcctPw').value;
  if (!pw) { msg.textContent = '请输入当前密码'; return; }
  if (!confirm('确认永久注销账号 ' + currentUser.username + ' 吗？名下全部已绑定设备将立即解绑且不可恢复。')) return;
  try {
    const keys = await deriveAccountKeys(currentUser.username, pw);
    await api('/api/v1/auth/delete-account', {
      method: 'POST',
      body: { login_verifier_hex: keys.loginVerifierHex }
    });
    document.getElementById('delAcctPw').value = '';
    sessionToken = ''; e2eeKeyHex = ''; currentUser = null;
    sessionStorage.removeItem('pf_token');
    sessionStorage.removeItem('pf_e2ee');
    document.getElementById('appView').classList.add('hidden');
    document.getElementById('authView').classList.remove('hidden');
    toast('账号已注销');
    await loadPublicInfo();
  } catch (e) {
    msg.textContent = e.message;
  }
}

async function loadAdminOverviewAndDevices() {
  const [ov, sess, devs] = await Promise.all([
    api('/api/v1/admin/overview'),
    api('/api/v1/admin/sessions'),
    api('/api/v1/admin/devices')
  ]);
  document.getElementById('stHosts').textContent = ov.hosts_online || 0;
  document.getElementById('stSlots').textContent = ov.relay_slots_active || 0;
  document.getElementById('stBytes').textContent = ((ov.relay_bytes_forwarded || 0) / 1048576).toFixed(1) + ' MB';
  document.getElementById('stUdp').textContent = ov.udp_port || 36881;

  const sb = document.getElementById('sessionsBody');
  const sl = sess.sessions || [];
  sb.innerHTML = sl.length ? sl.map(s => `
    <tr>
      <td>${esc(s.controller_username)}</td>
      <td><code>${esc(s.client_endpoint)}</code></td>
      <td><code>${esc(s.host_device_id)}</code></td>
      <td>${esc(s.host_owner_username || '-')}</td>
      <td>${s.max_kbps ? (s.max_kbps + ' kbps') : '不限'}</td>
      <td><button class="btn btn-sm btn-danger" onclick="kickSession(${s.offer_id})">断开</button></td>
    </tr>`).join('') : '<tr><td colspan="6" style="color:var(--muted)">当前无活跃中继会话</td></tr>';

  const db = document.getElementById('allDevicesBody');
  const dl = devs.devices || [];
  db.innerHTML = dl.length ? dl.map(d => `
    <tr>
      <td><code>${esc(d.device_id)}</code></td>
      <td>${esc(d.host_name)}</td>
      <td>${esc(d.owner_username)}</td>
      <td>${esc(d.os_platform)}</td>
      <td><span class="pill ${d.online ? 'ok' : ''}">${d.online ? '在线' : '离线'}</span></td>
      <td><code>${esc(d.last_ip || '-')}</code></td>
      <td><button class="btn btn-sm btn-danger" onclick="unbindDevice('${esc(d.device_id)}',true)">解绑</button></td>
    </tr>`).join('') : '<tr><td colspan="7" style="color:var(--muted)">暂无设备</td></tr>';
}

async function kickSession(offerId) {
  await api('/api/v1/admin/sessions/kick', { method: 'POST', body: { offer_id: offerId } });
  toast('已断开该中继会话');
  loadAdminOverviewAndDevices();
}
)PFHTML"
R"PFHTML(

async function loadUsers() {
  const data = await api('/api/v1/admin/users');
  const tb = document.getElementById('usersBody');
  tb.innerHTML = (data.users || []).map(u => `
    <tr>
      <td>${u.user_id}</td>
      <td>${esc(u.username)}</td>
      <td><span class="pill ${u.role === 'admin' ? 'admin' : ''}">${u.role === 'admin' ? '管理员' : '用户'}</span></td>
      <td><span class="pill ${u.enabled ? 'ok' : 'off'}">${u.enabled ? '启用' : '禁用'}</span></td>
      <td>${u.online_device_count} / ${u.enrolled_device_count}</td>
      <td>${u.max_session_kbps ? (u.max_session_kbps + ' kbps') : '默认'}</td>
      <td style="display:flex;gap:6px">
        ${u.user_id !== currentUser.user_id ? `<button class="btn btn-sm" onclick="toggleUser(${u.user_id},${!u.enabled})">${u.enabled ? '禁用' : '启用'}</button>` : ''}
        <button class="btn btn-sm" onclick="promptResetUserPw(${u.user_id},'${esc(u.username)}')">重置密码</button>
        ${(u.user_id !== currentUser.user_id && u.username !== 'admin') ? `<button class="btn btn-sm btn-danger" onclick="deleteUser(${u.user_id},'${esc(u.username)}')">删除</button>` : ''}
      </td>
    </tr>`).join('');
}

async function createUser() {
  const msg = document.getElementById('userCreateMsg');
  msg.className = 'msg';
  try {
    const res = await api('/api/v1/admin/users', {
      method: 'POST',
      body: {
        username: document.getElementById('newUserEmail').value.trim(),
        password: document.getElementById('newUserPw').value,
        role: document.getElementById('newUserRole').value,
        max_session_kbps: parseInt(document.getElementById('newUserKbps').value || '0', 10)
      }
    });
    document.getElementById('newUserEmail').value = '';
    document.getElementById('newUserPw').value = '';
    msg.className = 'msg ok';
    msg.textContent = res.generated_password ? ('已创建，初始密码：' + res.generated_password) : '账号已创建';
    loadUsers();
  } catch (e) { msg.textContent = e.message; }
}

async function toggleUser(uid, enabled) {
  await api('/api/v1/admin/users/update', { method: 'POST', body: { user_id: uid, enabled } });
  loadUsers();
}

async function promptResetUserPw(uid, name) {
  const pw = prompt('输入账号 ' + name + ' 的新密码（至少 8 位）：');
  if (!pw) return;
  try {
    await api('/api/v1/admin/users/update', { method: 'POST', body: { user_id: uid, reset_password: pw } });
    toast('已重置密码');
  } catch (e) { alert(e.message); }
}

async function deleteUser(uid, name) {
  if (!confirm('确认删除用户 ' + name + ' 吗？该账号名下所有已绑定设备与连接将立即清理。')) return;
  try {
    await api('/api/v1/admin/users/delete', { method: 'POST', body: { user_id: uid } });
    toast('已删除用户 ' + name);
    loadUsers();
  } catch (e) { alert(e.message); }
}

async function loadInvites() {
  const data = await api('/api/v1/admin/invites');
  const tb = document.getElementById('invitesBody');
  const list = data.invites || [];
  tb.innerHTML = list.length ? list.map(i => `<tr>
      <td><code>${esc(i.code)}</code></td>
      <td>${i.used_count} / ${i.max_uses || '不限'}</td>
      <td>${i.expires_at_epoch_sec ? fmtTime(i.expires_at_epoch_sec) : '永不'}</td>
      <td>${esc(i.note || '-')}</td>
      <td><span class="pill ${i.revoked ? 'off' : 'ok'}">${i.revoked ? '已作废' : '有效'}</span></td>
      <td style="display:flex;gap:6px">
        ${!i.revoked ? `<button class="btn btn-sm" onclick="copyText('${esc(i.code)}','已复制邀请码')">复制邀请码</button>
        <button class="btn btn-sm btn-danger" onclick="revokeInvite('${esc(i.code)}')">作废</button>`
        : `<button class="btn btn-sm btn-danger" onclick="deleteInvite('${esc(i.code)}')">删除</button>`}
      </td>
    </tr>`).join('') : '<tr><td colspan="6" style="color:var(--muted)">暂无邀请码</td></tr>';
}

async function createInvites() {
  await api('/api/v1/admin/invites', {
    method: 'POST',
    body: {
      count: parseInt(document.getElementById('invCount').value || '1', 10),
      max_uses: parseInt(document.getElementById('invMaxUses').value || '1', 10),
      valid_seconds: parseInt(document.getElementById('invTtl').value || '604800', 10),
      note: document.getElementById('invNote').value.trim()
    }
  });
  toast('已生成邀请码');
  loadInvites();
}

async function revokeInvite(code) {
  await api('/api/v1/admin/invites/revoke', { method: 'POST', body: { code } });
  loadInvites();
}

async function deleteInvite(code) {
  await api('/api/v1/admin/invites/delete', { method: 'POST', body: { code } });
  toast('已删除邀请码');
  loadInvites();
}

function fillGmailPreset() {
  document.getElementById('smtpHost').value = 'smtp.gmail.com';
  document.getElementById('smtpPort').value = '465';
  document.getElementById('smtpSec').value = 'smtps';
}

function onSmtpSecChange() {
  const sec = document.getElementById('smtpSec').value;
  const p = document.getElementById('smtpPort');
  if (sec === 'smtps' && p.value === '587') p.value = '465';
  if (sec === 'starttls' && p.value === '465') p.value = '587';
}

async function loadAdminSettings() {
  const ov = await api('/api/v1/admin/overview');
  const p = ov.policy || {};
  document.getElementById('polRegMode').value = p.registration_mode || 'invite_only';
  document.getElementById('polEmailVerify').checked = !!p.email_verification_enabled;
  document.getElementById('polKbps').value = p.default_max_session_kbps != null ? p.default_max_session_kbps : 0;
  document.getElementById('polMaxDevs').value = p.default_max_devices_per_user || 16;
  document.getElementById('polMaxSess').value = p.default_max_concurrent_sessions || 4;

  const s = ov.smtp || {};
  document.getElementById('smtpHost').value = s.host || 'smtp.gmail.com';
  document.getElementById('smtpPort').value = s.port || 465;
  document.getElementById('smtpSec').value = s.security === 'starttls' ? 'starttls' : 'smtps';
  document.getElementById('smtpSender').value = s.sender_email || '';
  document.getElementById('smtpUser').value = s.username || '';
  const pwInput = document.getElementById('smtpPass');
  pwInput.value = '';
  pwInput.placeholder = s.has_password ? '已保存密码（留空保持不变）' : '16 位 Google 应用专用密码';
}

async function savePolicy() {
  const msg = document.getElementById('polMsg');
  msg.className = 'msg';
  try {
    await api('/api/v1/admin/policy', {
      method: 'POST',
      body: {
        registration_mode: document.getElementById('polRegMode').value,
        email_verification_enabled: document.getElementById('polEmailVerify').checked,
        default_max_session_kbps: parseInt(document.getElementById('polKbps').value || '0', 10),
        default_max_devices_per_user: parseInt(document.getElementById('polMaxDevs').value || '16', 10),
        default_max_concurrent_sessions: parseInt(document.getElementById('polMaxSess').value || '4', 10)
      }
    });
    msg.className = 'msg ok';
    msg.textContent = '策略已保存';
  } catch (e) { msg.textContent = e.message; }
}

async function saveSmtp() {
  const msg = document.getElementById('smtpMsg');
  msg.className = 'msg';
  try {
    const pw = document.getElementById('smtpPass').value;
    const res = await api('/api/v1/admin/smtp', {
      method: 'POST',
      body: {
        host: document.getElementById('smtpHost').value.trim(),
        port: parseInt(document.getElementById('smtpPort').value || '465', 10),
        security: document.getElementById('smtpSec').value,
        sender_email: document.getElementById('smtpSender').value.trim(),
        username: document.getElementById('smtpUser').value.trim(),
        app_password: pw,
        keep_existing_password: pw.length === 0
      }
    });
    document.getElementById('smtpPass').value = '';
    if (res.smtp && res.smtp.has_password) {
      document.getElementById('smtpPass').placeholder = '已保存密码（留空保持不变）';
    }
    msg.className = 'msg ok';
    msg.textContent = '邮件配置已保存';
  } catch (e) { msg.textContent = e.message; }
}

async function testSmtp() {
  const msg = document.getElementById('smtpMsg');
  msg.className = 'msg';
  msg.textContent = '正在发送测试邮件…';
  try {
    await api('/api/v1/admin/smtp/test', {
      method: 'POST',
      body: {
        host: document.getElementById('smtpHost').value.trim(),
        port: parseInt(document.getElementById('smtpPort').value || '465', 10),
        security: document.getElementById('smtpSec').value,
        sender_email: document.getElementById('smtpSender').value.trim(),
        username: document.getElementById('smtpUser').value.trim(),
        app_password: document.getElementById('smtpPass').value,
        recipient_email: document.getElementById('smtpTestRcpt').value.trim()
      }
    });
    msg.className = 'msg ok';
    msg.textContent = '测试邮件发送成功，请查收收件箱';
  } catch (e) {
    msg.className = 'msg';
    msg.textContent = e.message;
  }
}

async function enterApp() {
  const me = await api('/api/v1/auth/me');
  currentUser = me.user;
  document.getElementById('authView').classList.add('hidden');
  document.getElementById('appView').classList.remove('hidden');
  document.getElementById('topUser').textContent = currentUser.username;
  document.getElementById('clientHostAddr').textContent = window.location.host;
  const isAdmin = currentUser.role === 'admin';
  document.getElementById('topRole').classList.toggle('hidden', !isAdmin);
  document.getElementById('adminTabs').classList.toggle('hidden', !isAdmin);
  document.getElementById('deleteAccountCard').classList.toggle('hidden', isAdmin);
  switchTab('my');
}

async function loadPublicInfo() {
  try {
    pubInfo = await api('/api/v1/public/info');
  } catch (_) {}
  const hashParams = new URLSearchParams((location.hash || '').replace(/^#/, ''));
  const qParams = new URLSearchParams(location.search || '');
  const inv = hashParams.get('inv') || qParams.get('inv') || '';
  if (inv && pubInfo.registration_mode !== 'closed') {
    document.getElementById('authInvite').value = inv.toUpperCase();
    authMode = 'register';
  }
  syncAuthFormUI();
}

document.getElementById('authPass').addEventListener('keydown', e => { if (e.key === 'Enter') submitAuth(); });

(async () => {
  await loadPublicInfo();
  if (sessionToken) {
    try { await enterApp(); }
    catch (_) { sessionToken = ''; sessionStorage.removeItem('pf_token'); }
  }
})();
</script>
</body>
</html>
)PFHTML";

} // namespace pf::srv
