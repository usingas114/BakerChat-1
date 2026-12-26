#include "http_server.h"
#include "utils.h"
#include "config.h"
#include "agnes.h"
#include "models.h"
#include "v1_api.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>
#include <sstream>
#include <map>
#include <algorithm>

#pragma comment(lib, "ws2_32.lib")

static void log_http(const std::string& s) {
    std::cout << "[HTTP] " << s << std::endl;
}

// ===================== URL 解码 =====================
static std::string url_decode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '%' && i + 2 < in.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
                };
            int hi = hex(in[i + 1]);
            int lo = hex(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        if (in[i] == '+') out += ' ';
        else out += in[i];
    }
    return out;
}

// ===================== JSON 工具 =====================
static std::string json_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if ((unsigned char)c < 0x20) {
                char buf[8];
                sprintf_s(buf, "\\u%04x", c);
                out += buf;
            }
            else out += c;
        }
    }
    return out;
}

// 从 JSON 里抠字符串字段
static std::string json_get_str(const std::string& j, const std::string& key) {
    std::string pat = "\"" + key + "\":\"";
    auto p = j.find(pat);
    if (p == std::string::npos) {
        pat = "\"" + key + "\": \"";
        p = j.find(pat);
        if (p == std::string::npos) return "";
    }
    p += pat.size();
    std::string out;
    for (size_t i = p; i < j.size(); i++) {
        char c = j[i];
        if (c == '\\' && i + 1 < j.size()) {
            char n = j[i + 1];
            if (n == 'n') { out += '\n'; i++; continue; }
            if (n == 't') { out += '\t'; i++; continue; }
            if (n == 'r') { out += '\r'; i++; continue; }
            if (n == '"') { out += '"'; i++; continue; }
            if (n == '\\') { out += '\\'; i++; continue; }
            out += n; i++; continue;
        }
        if (c == '"') break;
        out += c;
    }
    return out;
}

// 把各厂商的模型清单序列化成 JSON，供 /setup 页面填充模型建议
static std::string build_models_json() {
    static const char* providers[] = {
        "agnes", "deepseek", "kimi", "siliconflow", "dashscope", "custom"
    };
    std::ostringstream o;
    o << "{";
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); i++) {
        const std::string p = providers[i];
        auto models = get_provider_models(p);
        if (i) o << ",";
        o << "\"" << p << "\":{\"default\":\"" << json_escape(default_model_for(p))
          << "\",\"models\":[";
        for (size_t k = 0; k < models.size(); k++) {
            if (k) o << ",";
            o << "\"" << json_escape(models[k]) << "\"";
        }
        o << "]}";
    }
    o << "}";
    return o.str();
}

// ===================== 一次性体验（作者 Key，每设备一次） =====================
static std::string read_machine_guid() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0,
        KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return "";
    wchar_t buf[128] = { 0 };
    DWORD size = sizeof(buf);
    DWORD type = 0;
    LONG rc = RegQueryValueExW(key, L"MachineGuid", nullptr, &type, (LPBYTE)buf, &size);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string out(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, &out[0], n, nullptr, nullptr);
    return out;
}

static std::string extract_json_array(const std::string& body, const std::string& key) {
    auto p = body.find("\"" + key + "\"");
    if (p == std::string::npos) return "";
    auto s = body.find('[', p);
    if (s == std::string::npos) return "";
    int depth = 0;
    size_t i = s;
    for (; i < body.size(); i++) {
        if (body[i] == '[') depth++;
        else if (body[i] == ']') {
            depth--;
            if (depth == 0) { i++; break; }
        }
    }
    if (depth != 0) return "";
    return body.substr(s, i - s);
}

static std::string handle_trial(const std::string& body) {
    const std::string base = get_exe_dir();
    const std::string tcfg = read_file(base + "\\config\\trial.json");
    const std::string key = tcfg.empty() ? "" : json_get_str(tcfg, "api_key");
    if (key.empty()) return "{\"ok\":false,\"error\":\"体验功能暂未开放\"}";

    // 每设备一次：Windows MachineGuid + config\trial-used.dat
    const std::string guid = read_machine_guid();
    const std::string mark = base + "\\config\\trial-used.dat";
    const std::string token = guid.empty() ? std::string("used") : guid;
    std::string used = read_file(mark);
    while (!used.empty() && (used.back() == '\n' || used.back() == '\r')) used.pop_back();
    if (used == token) return "{\"ok\":false,\"error\":\"本设备已使用过体验功能\"}";

    const std::string character = json_get_str(body, "character");
    if (character.empty() || character.find("..") != std::string::npos
        || character.find('\\') != std::string::npos
        || character.find('/') != std::string::npos)
        return "{\"ok\":false,\"error\":\"角色无效\"}";

    std::string history = extract_json_array(body, "messages");
    if (history.empty()) history = "[]";

    std::string system = read_file(base + "\\prompts\\" + character + ".md");
    if (system.empty()) system = "你是一个专业的助手。请用中文回答。";
    system += "\n\n[体验模式] 这是用户的一次性免费体验对话，不保存任何历史记录。"
        "请直接用角色口吻回复，纯文本，不要使用 Markdown。";

    std::string messages = "[{\"role\":\"system\",\"content\":\"" + json_escape(system) + "\"}";
    if (history.size() > 2) messages += "," + history.substr(1, history.size() - 2);
    messages += "]";

    std::string provider = json_get_str(tcfg, "provider");
    if (provider.empty()) provider = "agnes";
    std::string base_url = json_get_str(tcfg, "base_url");
    std::string region = json_get_str(tcfg, "region");
    if (region.empty()) region = "cn";
    std::string model = json_get_str(tcfg, "model");
    if (model.empty()) model = "agnes-2.5-flash";

    std::string err;
    std::string reply = call_llm(messages, key, provider, base_url, region, model, err);
    if (!err.empty()) return "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
    if (reply.empty()) return "{\"ok\":false,\"error\":\"没有收到回复\"}";

    write_file(mark, token);
    return "{\"ok\":true,\"reply\":\"" + json_escape(reply) + "\"}";
}

// ===================== 构造器 =====================
HttpServer::HttpServer(int port, const std::string& web_root)
    : port_(port), web_root_(web_root) {
}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_http("WSAStartup 失败");
        return false;
    }

    SOCKET fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        log_http("socket() 失败");
        return false;
    }
    listen_fd_ = (unsigned long long)fd;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (char*)&opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port_);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(fd, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        log_http("bind 失败：端口 " + std::to_string(port_) + " 可能被占用");
        closesocket(fd);
        listen_fd_ = ~0ull;
        return false;
    }
    if (listen(fd, SOMAXCONN) == SOCKET_ERROR) {
        log_http("listen 失败");
        closesocket(fd);
        listen_fd_ = ~0ull;
        return false;
    }

    running_ = true;
    std::thread([this]() { accept_loop(); }).detach();
    log_http("已启动 http://127.0.0.1:" + std::to_string(port_) + "  (根目录: " + web_root_ + ")");
    return true;
}

void HttpServer::stop() {
    running_ = false;
    if (listen_fd_ != ~0ull) {
        closesocket((SOCKET)listen_fd_);
        listen_fd_ = ~0ull;
    }
}

void HttpServer::accept_loop() {
    while (running_) {
        sockaddr_in cli{};
        int len = sizeof(cli);
        SOCKET c = accept((SOCKET)listen_fd_, (sockaddr*)&cli, &len);
        if (c == INVALID_SOCKET) {
            if (!running_) break;
            continue;
        }
        std::thread([this, c]() { handle_client((unsigned long long)c); }).detach();
    }
}

// ===================== HTTP 读行 =====================
static std::string read_line(SOCKET s) {
    std::string line;
    char c;
    while (true) {
        int n = recv(s, &c, 1, 0);
        if (n <= 0) break;
        if (c == '\n') break;
        if (c != '\r') line += c;
    }
    return line;
}

// ===================== /setup 页面 HTML =====================
static const char* SETUP_HTML = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<title>BakerChat 首次配置</title>
<style>
  *{box-sizing:border-box}
  body{background:#141413;color:#e8e8e8;font-family:"HarmonyOS Sans SC",system-ui,-apple-system,sans-serif;
       display:flex;justify-content:center;align-items:center;min-height:100vh;margin:0;padding:24px}
  .box{background:#1c1c1e;padding:40px;border-radius:14px;width:480px;max-width:100%;
       box-shadow:0 8px 40px rgba(0,0,0,.5);border:1px solid #2a2a2c}
  h1{font-size:22px;margin:0 0 8px;color:#f7ff48;letter-spacing:.5px}
  .sub{font-size:13px;color:#888;margin-bottom:28px}
  label{display:block;margin:18px 0 8px;font-size:13px;color:#aaa;letter-spacing:.3px}
  input,select{width:100%;padding:11px 14px;
    background:#0d0d0e;border:1px solid #333;border-radius:8px;color:#eee;font-size:14px;
    font-family:inherit;transition:border-color .15s}
  input:focus,select:focus{outline:none;border-color:#f7ff48}
  button{margin-top:24px;width:100%;padding:13px;background:#f7ff48;border:none;
    border-radius:8px;font-size:15px;font-weight:600;cursor:pointer;color:#111;font-family:inherit;
    transition:background .15s}
  button:hover:not(:disabled){background:#e6ee3c}
  button:disabled{background:#444;cursor:wait;color:#888}
  #msg{margin-top:14px;font-size:13px;min-height:22px;line-height:1.5}
  .ok{color:#4ade80} .err{color:#f87171} .info{color:#fbbf24}
  .hint{margin-top:20px;font-size:12px;color:#666;line-height:1.7;
        padding-top:16px;border-top:1px solid #2a2a2c}
  .hint a{color:#f7ff48;text-decoration:none}
  .hint a:hover{text-decoration:underline}
  .field-hint{margin-top:6px;font-size:12px;color:#777;line-height:1.5}
  .hidden{display:none}
</style>
</head>
<body>
<div class="box">
  <h1>//BAKER/</h1>
  <div class="sub">首次使用配置 · 本地加密存储</div>

  <label>服务商</label>
  <select id="provider" onchange="onProviderChange()">
    <option value="agnes">Agnes（默认）</option>
    <option value="deepseek">DeepSeek</option>
    <option value="kimi">Kimi (Moonshot)</option>
    <option value="siliconflow">硅基流动</option>
    <option value="dashscope">通义千问（DashScope）</option>
    <option value="custom">自定义（OpenAI 兼容）</option>
  </select>

  <label id="regionLabel">服务区</label>
  <select id="region">
    <option value="cn">.cn 国区（api.agnes-ai.cn）</option>
    <option value="com">.com 国际区（api.agnes-ai.com）</option>
  </select>

  <label id="baseUrlLabel" class="hidden">Base URL</label>
  <input id="base_url" type="text" class="hidden"
         placeholder="https://api.example.com/v1" autocomplete="off" spellcheck="false">

  <label>API 密钥</label>
  <input id="key" type="password" placeholder="sk-...（已保存过可留空，沿用原 Key）" autocomplete="off" spellcheck="false">

  <label>模型</label>
  <input id="model" type="text" list="modelList" placeholder="模型 ID"
         autocomplete="off" spellcheck="false">
  <datalist id="modelList"></datalist>

  <label>主持人模型（可选）</label>
  <input id="host_model" type="text" placeholder="留空则自动使用服务商最便宜的模型"
         autocomplete="off" spellcheck="false">
  <div class="field-hint">群聊选人用这个模型，留空则用服务商最便宜档，可显著省 token。</div>

  <button id="btn" onclick="save()">验证并保存</button>
  <div id="msg"></div>

  <div class="hint" style="border-top:1px solid #2a2a2c;padding-top:16px;margin-top:18px">
    <b style="color:#e8e8e8">还没有密钥？</b><br>
    可以先<span style="color:#f7ff48">体验一次对话</span>（任意角色、可多轮、不保存历史；每台电脑限一次）。
    <div style="margin-top:10px">
      <button id="trialToggle" type="button" onclick="toggleTrial()"
              style="width:auto;margin:0;padding:8px 14px;font-size:13px">先体验一次</button>
    </div>
    <div id="trialBox" class="hidden" style="margin-top:10px">
      <select id="trialChar"
              style="width:100%;padding:8px;background:#0d0d0e;color:#eee;border:1px solid #333;border-radius:6px"></select>
      <div id="trialLog"
           style="margin-top:8px;max-height:180px;overflow:auto;font-size:13px;line-height:1.5;white-space:pre-wrap"></div>
      <div style="display:flex;gap:8px;margin-top:8px">
        <input id="trialMsg" placeholder="和 TA 说点什么…"
               style="flex:1;padding:8px;background:#0d0d0e;color:#eee;border:1px solid #333;border-radius:6px">
        <button id="trialSend" type="button" onclick="trialSend()"
                style="width:auto;margin:0;padding:8px 14px;font-size:13px">发送</button>
      </div>
      <div id="trialTip" class="sub" style="margin-top:6px"></div>
    </div>
  </div>

  <div class="hint">
    密钥将加密保存在 <code>config/settings.dat</code>，不会上传到任何服务器。<br>
    <span id="hintText">获取密钥：<a href="https://api.agnes-ai.cn/" target="_blank">api.agnes-ai.cn</a></span>
  </div>
</div>
<script>
// 每个服务商的提示文案
const HINTS = {
  agnes:       '获取密钥：<a href="https://api.agnes-ai.cn/" target="_blank">api.agnes-ai.cn</a>',
  deepseek:    '获取密钥：<a href="https://platform.deepseek.com/" target="_blank">platform.deepseek.com</a>',
  kimi:        '获取密钥：<a href="https://platform.kimi.com/" target="_blank">platform.kimi.com</a>',
  siliconflow: '获取密钥：<a href="https://cloud.siliconflow.cn/" target="_blank">cloud.siliconflow.cn</a>',
  dashscope:   '获取密钥：<a href="https://bailian.console.aliyun.com/" target="_blank">阿里云百炼控制台</a>',
  custom:      '任意兼容 OpenAI Chat Completions 的端点，Base URL 填到 <code>/v1</code> 这一层。'
};

// 模型清单由后端 /setup/models 提供，与调用侧共用同一份数据
let CATALOG = {};

function catalogOf(p) {
  return CATALOG[p] || { default: '', models: [] };
}

function onProviderChange() {
  const p = document.getElementById('provider').value;
  const isAgnes = (p === 'agnes');
  const isCustom = (p === 'custom');

  // 服务区只对 Agnes 有效
  document.getElementById('regionLabel').classList.toggle('hidden', !isAgnes);
  document.getElementById('region').classList.toggle('hidden', !isAgnes);

  // Base URL 只对自定义模式显示
  document.getElementById('baseUrlLabel').classList.toggle('hidden', !isCustom);
  document.getElementById('base_url').classList.toggle('hidden', !isCustom);

  // 用该厂商支持的模型填充建议列表，并给出默认模型
  const info = catalogOf(p);
  const list = document.getElementById('modelList');
  list.innerHTML = '';
  (info.models || []).forEach(m => {
    const o = document.createElement('option');
    o.value = m;
    list.appendChild(o);
  });

  const input = document.getElementById('model');
  input.value = info.default || '';
  input.placeholder = isCustom ? '填写厂商支持的模型 ID' : '模型 ID';

  // 提示文案
  document.getElementById('hintText').innerHTML = HINTS[p] || '';
}

async function loadCatalog() {
  try {
    const r = await fetch('/setup/models', { cache: 'no-store' });
    if (r.ok) CATALOG = await r.json();
  } catch (e) {
    console.warn('[Setup] 模型列表加载失败，可手动填写模型 ID', e);
  }
  onProviderChange();
}

async function save() {
  const key = document.getElementById('key').value.trim();
  const provider = document.getElementById('provider').value;
  const region = document.getElementById('region').value;
  const base_url = document.getElementById('base_url').value.trim();
  const model = document.getElementById('model').value.trim();
  const host_model = document.getElementById('host_model').value.trim();
  const msg = document.getElementById('msg');
  const btn = document.getElementById('btn');

  // 允许留空：后端会沿用已保存的 Key（改模型/服务商时不必重输）
  if (provider === 'custom' && !base_url) {
    msg.className = 'err'; msg.textContent = '❌ 自定义模式必须填写 Base URL'; return;
  }
  if (provider === 'custom' && !model) {
    msg.className = 'err'; msg.textContent = '❌ 自定义模式必须填写模型 ID'; return;
  }

  btn.disabled = true;
  btn.textContent = '正在验证…';
  msg.className = 'info';
  msg.textContent = '正在连接 ' + provider + ' 服务器…';

  try {
    const r = await fetch('/setup/save', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        api_key: key,
        provider: provider,
        base_url: base_url,
        region: region,
        model: model,
        host_model: host_model
      })
    });
    const j = await r.json();
    if (j.ok) {
      msg.className = 'ok';
      msg.textContent = '✅ 保存成功，正在跳转…';
      setTimeout(() => location.href = '/', 1000);
    } else {
      msg.className = 'err';
      msg.textContent = '❌ ' + (j.error || '验证失败');
      btn.disabled = false;
      btn.textContent = '验证并保存';
    }
  } catch (e) {
    msg.className = 'err';
    msg.textContent = '❌ 网络错误: ' + e.message;
    btn.disabled = false;
    btn.textContent = '验证并保存';
  }
}

// 已有配置时回填表单（不包含 API Key，密钥不回显）
async function loadCurrentConfig() {
  try {
    const r = await fetch('/setup/config', { cache: 'no-store' });
    if (!r.ok) return;
    const c = await r.json();
    const msg = document.getElementById('msg');
    if (!c || !c.ok) {
      // 明确区分"没配置"和"配置坏了"，避免用户以为 Key 没保存上而反复重填
      const WHY = {
        no_file: '尚未检测到配置文件，请填写后保存。',
        empty_file: '配置文件存在但为空（上次写入可能被拦截），请重新填写保存。',
        decrypt_failed: '配置文件损坏或无法解密，请重新填写保存（会覆盖旧文件）。',
        no_key: '配置文件缺少 API Key，请补填后保存。'
      };
      if (msg) {
        msg.className = 'info';
        msg.textContent = 'ℹ️ ' + (WHY[c && c.status] || '尚未配置。');
      }
      return;
    }
    if (c.provider) document.getElementById('provider').value = c.provider;
    if (c.region) document.getElementById('region').value = c.region;
    onProviderChange();   // 依据服务商刷新模型候选与显隐
    if (c.base_url) document.getElementById('base_url').value = c.base_url;
    if (c.model) document.getElementById('model').value = c.model;
    if (c.host_model) document.getElementById('host_model').value = c.host_model;
    if (msg) {
      msg.className = 'ok';
      msg.textContent = '✅ 已检测到已保存的配置（Key 已隐藏；只改模型可留空密钥直接保存）';
    }
  } catch (e) {
    console.warn('[Setup] 当前配置读取失败，按默认表单显示', e);
  }
}

// 页面初始化
(async function init() {
  await loadCatalog();
  await loadCurrentConfig();
})();

// ---- 先体验一次（一次性，不保存历史）----
let trialHistory = [];
let trialCharsLoaded = false;
async function toggleTrial() {
  const box = document.getElementById('trialBox');
  box.classList.toggle('hidden');
  if (box.classList.contains('hidden') || trialCharsLoaded) return;
  trialCharsLoaded = true;
  try {
    const r = await fetch('/v1/characters', { cache: 'no-store' });
    const j = await r.json();
    const sel = document.getElementById('trialChar');
    (j.items || []).forEach(function (x) {
      const o = document.createElement('option');
      o.value = x.name || x.id;
      o.textContent = x.name || x.id;
      sel.appendChild(o);
    });
  } catch (e) { trialCharsLoaded = false; }
}
async function trialSend() {
  const input = document.getElementById('trialMsg');
  const msg = (input.value || '').trim();
  if (!msg) return;
  const log = document.getElementById('trialLog');
  const tip = document.getElementById('trialTip');
  const btn = document.getElementById('trialSend');
  const sel = document.getElementById('trialChar');
  const name = sel.value;
  tip.textContent = '';
  input.value = '';
  log.textContent += '你：' + msg + '\n';
  trialHistory.push({ role: 'user', content: msg });
  btn.disabled = true;
  try {
    const r = await fetch('/setup/trial', {
      method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ character: name, messages: trialHistory })
    });
    const j = await r.json();
    if (j && j.ok) {
      log.textContent += name + '：' + j.reply + '\n\n';
      trialHistory.push({ role: 'assistant', content: j.reply });
      log.scrollTop = log.scrollHeight;
    } else {
      trialHistory.pop();
      tip.textContent = '⚠️ ' + ((j && j.error) || '体验失败');
    }
  } catch (e) {
    trialHistory.pop();
    tip.textContent = '⚠️ 网络错误';
  }
  btn.disabled = false;
}
document.getElementById('trialMsg').addEventListener('keydown', function (e) {
  if (e.key === 'Enter') trialSend();
});
</script>
</body>
</html>)HTML";

// ===================== 请求处理 =====================
void HttpServer::handle_client(unsigned long long fd) {
    SOCKET s = (SOCKET)fd;

    // 1) 请求行
    std::string req_line = read_line(s);
    if (req_line.empty()) { closesocket(s); return; }

    std::istringstream iss(req_line);
    std::string method, path, version;
    iss >> method >> path >> version;

    // 2) headers
    std::map<std::string, std::string> headers;
    while (true) {
        std::string line = read_line(s);
        if (line.empty()) break;
        auto p = line.find(':');
        if (p == std::string::npos) continue;
        std::string key = line.substr(0, p);
        std::string val = line.substr(p + 1);
        while (!val.empty() && val[0] == ' ') val.erase(0, 1);
        std::transform(key.begin(), key.end(), key.begin(), ::tolower);
        headers[key] = val;
    }

    // 3) body
    std::string body;
    auto it = headers.find("content-length");
    if (it != headers.end()) {
        int n = std::atoi(it->second.c_str());
        if (n > 0) {
            body.resize(n);
            int got = 0;
            while (got < n) {
                int r = recv(s, &body[got], n - got, 0);
                if (r <= 0) break;
                got += r;
            }
        }
    }

    // 4) 路由
    // ---------- /v1 新版前端 API（流式响应会自行写完并关闭 socket） ----------
    if (v1_handle((unsigned long long)s, method, path, headers, body)) {
        closesocket(s);
        return;
    }

    std::string resp_body;
    std::string content_type;
    int status = 200;

    // ---------- /setup/save (POST) ----------
    if (method == "POST" && path == "/setup/save") {
        content_type = "application/json; charset=utf-8";

        std::string key = json_get_str(body, "api_key");
        std::string provider = json_get_str(body, "provider");
        std::string base_url = json_get_str(body, "base_url");
        std::string region = json_get_str(body, "region");
        std::string model = json_get_str(body, "model");
        std::string host_model = json_get_str(body, "host_model");   // 可选：群聊主持人模型

        provider = normalize_provider(provider);
        if (region.empty()) region = "cn";
        if (model.empty())  model = default_model_for(provider);   // 按所选厂商补默认模型

        // 允许只改模型/服务商而不重新输入 Key：表单留空时沿用已保存的 Key
        Config prev;
        ConfigStatus prev_st = ConfigStatus::NoFile;
        bool has_prev = load_config_ex(prev, prev_st);
        bool reused_key = false;
        if (key.empty() && has_prev) {
            key = prev.api_key;
            reused_key = true;
        }
        if (host_model.empty() && has_prev) host_model = prev.host_model;

        log_http("POST /setup/save  (provider=" + provider + ", model=" + model
            + (reused_key ? ", 沿用已保存的 Key" : "") + ")");

        if (key.empty()) {
            resp_body = std::string("{\"ok\":false,\"error\":\"尚未填写 API Key")
                + "（settings.dat: " + config_status_name(prev_st) + "）\"}";
        }
        else if (model.empty()) {
            resp_body = "{\"ok\":false,\"error\":\"请填写模型名称\"}";
        }
        else {
            // 沿用旧 Key 且其它参数没变时跳过联网验证，避免每次改设置都多打一次 API
            bool unchanged = reused_key && has_prev
                && prev.provider == provider && prev.base_url == base_url
                && prev.model == model && prev.region == region;
            std::string err;
            bool verified = unchanged ? true : test_llm_key(key, provider, base_url, region, model, err);
            if (verified) {
                Config c;
                c.api_key = key;
                c.provider = provider;
                c.base_url = base_url;
                c.region = region;
                c.model = model;
                c.host_model = host_model;
                if (save_config(c)) {
                    resp_body = "{\"ok\":true}";
                    log_http(std::string("✅ 配置已保存") + (reused_key ? "（沿用原 Key）" : ""));
                }
                else {
                    resp_body = "{\"ok\":false,\"error\":\"写入文件失败（写后校验未通过，请检查目录权限或杀软拦截）\"}";
                }
            }
            else {
                resp_body = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
                log_http("❌ 验证失败: " + err);
            }
        }
    }
    // ---------- /setup/trial (POST)：一次性免费体验 ----------
    else if (method == "POST" && path == "/setup/trial") {
        content_type = "application/json; charset=utf-8";
        resp_body = handle_trial(body);
    }
    // ---------- /chat (POST) ----------
    else if (method == "POST" && path == "/chat") {
        content_type = "application/json; charset=utf-8";
        if (chat_handler_) {
            try {
                resp_body = chat_handler_(body);
            }
            catch (const std::exception& e) {
                status = 500;
                resp_body = std::string("{\"reply\":\"服务器错误: ")
                    + json_escape(e.what()) + "\",\"mood\":null}";
            }
        }
        else {
            resp_body = "{\"reply\":\"(chat handler 未设置)\",\"mood\":null}";
        }
    }
    // ---------- /setup (GET) ----------
    else if (method == "GET" && path == "/setup") {
        resp_body = SETUP_HTML;
        content_type = "text/html; charset=utf-8";
    }
    // ---------- /setup/models (GET) ----------
    else if (method == "GET" && path == "/setup/models") {
        resp_body = build_models_json();
        content_type = "application/json; charset=utf-8";
    }
    // ---------- /setup/config (GET)：回显非敏感配置，供配置页回填 ----------
    else if (method == "GET" && path == "/setup/config") {
        content_type = "application/json; charset=utf-8";
        Config cfg;
        ConfigStatus st = ConfigStatus::NoFile;
        if (load_config_ex(cfg, st)) {
            resp_body = "{\"ok\":true,\"status\":\"ok\",\"has_key\":true,\"provider\":\"" + json_escape(cfg.provider)
                + "\",\"region\":\"" + json_escape(cfg.region)
                + "\",\"base_url\":\"" + json_escape(cfg.base_url)
                + "\",\"model\":\"" + json_escape(cfg.model)
                + "\",\"host_model\":\"" + json_escape(cfg.host_model) + "\"}";
        }
        else {
            // 明确告诉前端是"没有文件"还是"文件坏了"，避免用户反复填 Key
            resp_body = std::string("{\"ok\":false,\"has_key\":false,\"status\":\"")
                + config_status_name(st) + "\"}";
        }
    }
    // ---------- 静态文件 (GET) ----------
    else if (method == "GET") {
        std::string file_path = path;
        if (file_path == "/" || file_path.empty()) file_path = "/index.html";

        auto q = file_path.find('?');
        if (q != std::string::npos) file_path = file_path.substr(0, q);

        std::string decoded = url_decode(file_path);

        // 防目录穿越
        if (decoded.find("..") != std::string::npos) {
            status = 403;
            resp_body = "Forbidden";
            content_type = "text/plain";
        }
        else {
            std::string full = web_root_ + decoded;
            std::replace(full.begin(), full.end(), '/', '\\');
            resp_body = read_file(full);
            if (resp_body.empty()) {
                status = 404;
                resp_body = "Not Found: " + decoded;
                content_type = "text/plain; charset=utf-8";
            }
            else {
                content_type = mime_type(decoded);
            }
        }
    }
    // ---------- OPTIONS ----------
    else if (method == "OPTIONS") {
        status = 204;
    }
    // ---------- 其他 ----------
    else {
        status = 405;
        resp_body = "Method Not Allowed";
        content_type = "text/plain";
    }

    // 5) 组装响应
    std::ostringstream resp;
    resp << "HTTP/1.1 " << status << " ";
    switch (status) {
    case 200: resp << "OK"; break;
    case 204: resp << "No Content"; break;
    case 400: resp << "Bad Request"; break;
    case 403: resp << "Forbidden"; break;
    case 404: resp << "Not Found"; break;
    case 405: resp << "Method Not Allowed"; break;
    case 500: resp << "Internal Server Error"; break;
    default:  resp << "OK";
    }
    resp << "\r\n";

    if (!content_type.empty())
        resp << "Content-Type: " << content_type << "\r\n";
    resp << "Content-Length: " << resp_body.size() << "\r\n";
    resp << "Access-Control-Allow-Origin: *\r\n";
    resp << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";
    resp << "Access-Control-Allow-Headers: Content-Type, Authorization\r\n";
    resp << "Connection: close\r\n\r\n";
    resp << resp_body;

    std::string out = resp.str();
    send(s, out.data(), (int)out.size(), 0);
    closesocket(s);
}
