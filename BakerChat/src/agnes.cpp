#include "agnes.h"
#include "models.h"
#include "json.hpp"
#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cstdlib>
#include <functional>

#pragma comment(lib, "winhttp.lib")

static std::wstring u2w(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// 用于 model 字段等短字符串
static std::string json_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:   out += c;
        }
    }
    return out;
}

// 把 base_url 拆成 host + path。
// 输入形如 "https://api.deepseek.com" 或 "https://api.moonshot.cn/v1"
// 也支持 "http://127.0.0.1:9999/v1" 这种本地/自建 OpenAI 兼容服务。
// 未提供 base_url 时直接使用厂商内置的 host + base_path；
// 提供了 base_url 但没写具体路径时，使用该厂商的默认路径。
static ProviderConfig parse_base_url(const std::string& base_url, const ProviderConfig& def) {
    ProviderConfig cfg = def;
    if (base_url.empty()) {
        if (cfg.base_path.empty()) cfg.base_path = "/v1/chat/completions";
        return cfg;
    }

    std::string u = base_url;
    // 解析协议：默认 https，http:// 时走明文 80 端口
    cfg.secure = true;
    if (u.rfind("http://", 0) == 0) {
        cfg.secure = false;
        u = u.substr(7);
    }
    else if (u.rfind("https://", 0) == 0) {
        u = u.substr(8);
    }
    else {
        auto scheme = u.find("://");
        if (scheme != std::string::npos) u = u.substr(scheme + 3);
    }

    // 去掉尾部斜杠
    while (!u.empty() && u.back() == '/') u.pop_back();

    // 拆 host[:port] 与 path
    auto slash = u.find('/');
    std::string hostport = (slash == std::string::npos) ? u : u.substr(0, slash);
    std::string path = (slash == std::string::npos) ? "" : u.substr(slash);

    // 解析显式端口（如 127.0.0.1:9999）
    cfg.port = 0;
    auto colon = hostport.rfind(':');
    if (colon != std::string::npos && colon + 1 < hostport.size()) {
        bool digits = true;
        for (size_t i = colon + 1; i < hostport.size(); ++i) {
            if (hostport[i] < '0' || hostport[i] > '9') { digits = false; break; }
        }
        if (digits) {
            cfg.port = std::atoi(hostport.c_str() + colon + 1);
            hostport = hostport.substr(0, colon);
        }
    }
    cfg.host = hostport;

    std::string fallback_path = def.base_path.empty() ? "/v1/chat/completions" : def.base_path;
    if (path.empty()) {
        cfg.base_path = fallback_path;
    }
    else {
        // 如果用户已经写完整路径，直接用；否则补 /chat/completions
        if (path.find("/chat/completions") != std::string::npos) {
            cfg.base_path = path;
        }
        else {
            cfg.base_path = path + "/chat/completions";
        }
    }
    return cfg;
}

ProviderConfig get_provider_config(const std::string& provider, const std::string& region) {
    // 各厂商 OpenAI 兼容端点的默认 host / path
    if (provider == "deepseek")         return { "api.deepseek.com", "/v1/chat/completions" };
    if (provider == "kimi")             return { "api.moonshot.cn", "/v1/chat/completions" };
    if (provider == "siliconflow")      return { "api.siliconflow.cn", "/v1/chat/completions" };
    if (provider == "dashscope")        return { "dashscope.aliyuncs.com", "/compatible-mode/v1/chat/completions" };
    if (provider == "custom")           return { "", "/v1/chat/completions" }; // 完全靠 base_url
    // 默认 Agnes
    std::string host = (region == "com") ? "api.agnes-ai.com" : "api.agnes-ai.cn";
    return { host, "/v1/chat/completions" };
}

// 通用 HTTP(S) POST，返回 true 表示 200 OK，响应体在 response_out。
// 按 cfg.secure / cfg.port 选择 80/443 与是否走 TLS。
static bool http_post(const ProviderConfig& cfg,
    const std::string& body,
    const std::wstring& auth,
    std::string& response_out,
    std::string& err_out,
    int recv_timeout_ms = 0)
{
    response_out.clear();

    std::wstring host = u2w(cfg.host);
    std::wstring path = u2w(cfg.base_path);
    const INTERNET_PORT port = (INTERNET_PORT)(cfg.port > 0
        ? cfg.port
        : (cfg.secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT));
    const DWORD request_flags = cfg.secure ? WINHTTP_FLAG_SECURE : 0;

    HINTERNET hSession = WinHttpOpen(L"BakerChat/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err_out = "WinHttpOpen 失败"; return false; }
    if (recv_timeout_ms > 0) {
        // 解析/连接/发送/接收（毫秒）：主持人判定等轻量调用设短一点，失败就回退
        WinHttpSetTimeouts(hSession, 8000, 8000, 10000, recv_timeout_ms);
    }

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpConnect 失败";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", path.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        request_flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        err_out = "WinHttpOpenRequest 失败";
        return false;
    }

    std::wstring headers = L"Content-Type: application/json\r\n";
    if (!auth.empty()) { headers += auth; headers += L"\r\n"; }

    BOOL ok = WinHttpSendRequest(hRequest,
        headers.c_str(), (DWORD)-1L,
        (LPVOID)body.data(), (DWORD)body.size(),
        (DWORD)body.size(), 0);
    if (!ok) {
        err_out = "WinHttpSendRequest 失败 err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return false;
    }

    ok = WinHttpReceiveResponse(hRequest, nullptr);
    if (!ok) {
        err_out = "WinHttpReceiveResponse 失败";
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);

    DWORD avail = 0;
    do {
        avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) break;
        if (avail == 0) break;
        std::vector<char> buf(avail);
        DWORD read = 0;
        WinHttpReadData(hRequest, buf.data(), avail, &read);
        response_out.append(buf.data(), read);
    } while (avail > 0);

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (status != 200) {
        err_out = "HTTP " + std::to_string(status);
        if (!response_out.empty() && response_out.size() > 300)
            response_out = response_out.substr(0, 300);
        return false;
    }
    return true;
}

// ---------- 解析 content ----------
static std::string extract_content(const std::string& resp) {
    auto pos = resp.find("\"content\"");
    if (pos == std::string::npos) return "";
    pos = resp.find('"', pos + 9);
    if (pos == std::string::npos) return "";
    pos++;

    std::string out;
    for (size_t i = pos; i < resp.size(); i++) {
        char c = resp[i];
        if (c == '\\' && i + 1 < resp.size()) {
            char n = resp[i + 1];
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

// ---------- 统一调用（非流式） ----------
std::string call_llm_opts(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    int max_tokens,
    double temperature,
    std::string& err_out)
{
    err_out.clear();
    if (api_key.empty()) { err_out = "密钥为空"; return ""; }

    ProviderConfig def = get_provider_config(provider, region);
    ProviderConfig cfg = parse_base_url(base_url, def);
    if (cfg.host.empty()) { err_out = "base_url 为空且无内置默认"; return ""; }

    std::string use_model = model;
    if (use_model.empty()) use_model = default_model_for(provider);
    if (use_model.empty()) { err_out = "未配置模型"; return ""; }

    std::wstring auth = L"Authorization: Bearer " + u2w(api_key);

    std::string body = "{\"model\":\"" + json_escape(use_model)
        + "\",\"messages\":" + messages_json + ",\"stream\":false";
    if (max_tokens > 0) {
        body += ",\"max_tokens\":" + std::to_string(max_tokens);
    }
    if (temperature >= 0.0) {
        char tbuf[32] = { 0 };
        sprintf_s(tbuf, "%.2f", temperature);
        body += ",\"temperature\":";
        body += tbuf;
    }
    body += "}";

    std::string resp;
    // 主持人判定等轻量调用：max_tokens 较小时用更短的接收超时，失败尽快回退
    int recv_timeout = (max_tokens > 0 && max_tokens <= 512) ? 25000 : 0;
    if (!http_post(cfg, body, auth, resp, err_out, recv_timeout)) {
        return "";
    }

    std::string content = extract_content(resp);
    if (content.empty()) {
        err_out = "响应无 content";
        return "";
    }
    return content;
}

std::string call_llm(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out)
{
    // 角色回复不额外限制 max_tokens / temperature
    return call_llm_opts(messages_json, api_key, provider, base_url, region, model,
        -1, -1.0, err_out);
}

// ===================== 流式调用（SSE） =====================
// 逐块读取 WinHTTP 响应，把 `data: {...}` 行里的 choices[0].delta.content
// 通过 on_delta 回调推给调用方；返回累积出的完整文本。
std::string call_llm_stream(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    const StreamDelta& on_delta,
    std::string& err_out)
{
    err_out.clear();
    if (api_key.empty()) { err_out = "密钥为空"; return ""; }

    ProviderConfig def = get_provider_config(provider, region);
    ProviderConfig cfg = parse_base_url(base_url, def);
    if (cfg.host.empty()) { err_out = "base_url 为空且无内置默认"; return ""; }

    std::string use_model = model;
    if (use_model.empty()) use_model = default_model_for(provider);
    if (use_model.empty()) { err_out = "未配置模型"; return ""; }

    std::wstring whost = u2w(cfg.host);
    std::wstring wpath = u2w(cfg.base_path);
    const INTERNET_PORT port = (INTERNET_PORT)(cfg.port > 0
        ? cfg.port
        : (cfg.secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT));
    const DWORD request_flags = cfg.secure ? WINHTTP_FLAG_SECURE : 0;
    std::wstring auth = L"Authorization: Bearer " + u2w(api_key);

    std::string body = "{\"model\":\"" + json_escape(use_model)
        + "\",\"messages\":" + messages_json + ",\"stream\":true}";

    HINTERNET hSession = WinHttpOpen(L"BakerChat/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err_out = "WinHttpOpen 失败"; return ""; }
    // 流式回复可能较长，放宽接收超时（毫秒）：解析/连接/发送/接收
    WinHttpSetTimeouts(hSession, 30000, 30000, 60000, 300000);

    HINTERNET hConnect = WinHttpConnect(hSession, whost.c_str(), port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpConnect 失败";
        return "";
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", wpath.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        request_flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        err_out = "WinHttpOpenRequest 失败";
        return "";
    }

    std::wstring headers = L"Content-Type: application/json\r\nAccept: text/event-stream\r\n";
    if (!auth.empty()) { headers += auth; headers += L"\r\n"; }

    BOOL ok = WinHttpSendRequest(hRequest,
        headers.c_str(), (DWORD)-1L,
        (LPVOID)body.data(), (DWORD)body.size(),
        (DWORD)body.size(), 0);
    if (!ok) {
        err_out = "WinHttpSendRequest 失败 err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return "";
    }
    ok = WinHttpReceiveResponse(hRequest, nullptr);
    if (!ok) {
        err_out = "WinHttpReceiveResponse 失败 err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return "";
    }

    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);

    // 读取错误响应体，方便提示用户（如 401 密钥无效）
    auto read_remain = [&](size_t max_len) -> std::string {
        std::string out;
        while (out.size() < max_len) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
            std::vector<char> buf(avail);
            DWORD read = 0;
            if (!WinHttpReadData(hRequest, buf.data(), avail, &read) || read == 0) break;
            out.append(buf.data(), read);
        }
        if (out.size() > max_len) out = out.substr(0, max_len);
        return out;
    };

    if (status != 200) {
        std::string errbody = read_remain(400);
        err_out = "HTTP " + std::to_string(status);
        if (!errbody.empty()) err_out += " " + errbody;
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return "";
    }

    // 判断是不是 SSE：不是的话按一次性 JSON 解析
    bool is_sse = true;
    {
        wchar_t ctbuf[256] = { 0 };
        DWORD ctlen = sizeof(ctbuf);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_TYPE,
            WINHTTP_HEADER_NAME_BY_INDEX, ctbuf, &ctlen, WINHTTP_NO_HEADER_INDEX)) {
            if (!wcsstr(ctbuf, L"text/event-stream")) is_sse = false;
        }
        else {
            is_sse = false;   // 拿不到类型时保守按整体 JSON 处理
        }
    }

    std::string acc;       // 累积文本
    std::string pending;   // 尚未凑齐一行的 SSE 数据
    std::string raw_all;   // 非 SSE 时的完整响应
    bool aborted = false;  // 回调抛异常 = 客户端断开
    bool done = false;     // 收到 [DONE]

    auto emit = [&](const std::string& piece) {
        if (piece.empty()) return;
        acc += piece;
        if (on_delta) on_delta(piece);
    };

    auto handle_sse_line = [&](std::string line) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 5 || line.compare(0, 5, "data:") != 0) return;
        std::string payload = line.substr(5);
        while (!payload.empty() && payload.front() == ' ') payload.erase(0, 1);
        if (payload.empty()) return;
        if (payload == "[DONE]") { done = true; return; }
        try {
            auto j = nlohmann::json::parse(payload);
            if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty())
                return;
            const auto& c = j["choices"][0];
            std::string piece;
            if (c.contains("delta") && c["delta"].is_object()
                && c["delta"].contains("content") && c["delta"]["content"].is_string()) {
                piece = c["delta"]["content"].get<std::string>();
            }
            else if (c.contains("message") && c["message"].is_object()
                && c["message"].contains("content") && c["message"]["content"].is_string()) {
                piece = c["message"]["content"].get<std::string>();
            }
            emit(piece);
        }
        catch (...) { /* 忽略无法解析的行（注释/心跳等） */ }
    };

    while (!aborted && !done) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
            if (acc.empty()) err_out = "流式读取失败 err=" + std::to_string(GetLastError());
            break;
        }
        if (avail == 0) break;   // 流结束

        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, buf.data(), avail, &read) || read == 0) {
            if (acc.empty()) err_out = "流式读取失败 err=" + std::to_string(GetLastError());
            break;
        }

        if (!is_sse) {
            raw_all.append(buf.data(), read);
            continue;
        }

        pending.append(buf.data(), read);
        try {
            size_t pos;
            while ((pos = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, pos);
                pending.erase(0, pos + 1);
                handle_sse_line(line);
                if (done) break;
            }
        }
        catch (...) {
            aborted = true;   // 客户端已断开，停止继续生成
        }
    }

    if (is_sse && !aborted && !done && !pending.empty()) {
        try { handle_sse_line(pending); }
        catch (...) { aborted = true; }
    }

    // 非 SSE 兜底：解析整体 JSON 里的 message.content
    if (!is_sse && !raw_all.empty() && acc.empty()) {
        try {
            auto j = nlohmann::json::parse(raw_all);
            if (j.contains("choices") && j["choices"].is_array() && !j["choices"].empty()) {
                const auto& c = j["choices"][0];
                if (c.contains("message") && c["message"].is_object()
                    && c["message"].contains("content") && c["message"]["content"].is_string()) {
                    emit(c["message"]["content"].get<std::string>());
                }
            }
        }
        catch (...) { /* 下方统一报错 */ }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (aborted) {
        err_out = "客户端断开";
        return acc;
    }
    if (acc.empty() && err_out.empty()) {
        err_out = "响应无 content";
    }
    return acc;
}

// ---------- 测试 Key ----------
bool test_llm_key(const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out)
{
    if (api_key.empty()) { err_out = "密钥为空"; return false; }

    // 直接验证用户实际要用的模型，避免“测试模型”与真实模型不一致
    std::string test_model = model;
    if (test_model.empty()) test_model = default_model_for(provider);
    if (test_model.empty()) { err_out = "请填写模型名称"; return false; }

    std::string messages = "[{\"role\":\"user\",\"content\":\"hi\"}]";
    std::string resp = call_llm(messages, api_key, provider, base_url, region, test_model, err_out);
    return !resp.empty();
}

// ---------- 只读 HTTP(S) GET ----------
bool http_get_text(const std::string& url, std::string& body_out, std::string& err_out)
{
    body_out.clear();
    err_out.clear();

    std::string u = url;
    bool secure = true;
    if (u.rfind("https://", 0) == 0) u = u.substr(8);
    else if (u.rfind("http://", 0) == 0) { secure = false; u = u.substr(7); }
    else { err_out = "仅支持 http/https 地址"; return false; }

    std::string hostport = u;
    std::string path = "/";
    auto slash = u.find('/');
    if (slash != std::string::npos) {
        hostport = u.substr(0, slash);
        path = u.substr(slash);
    }
    int port = secure ? 443 : 80;
    auto colon = hostport.rfind(':');
    if (colon != std::string::npos && colon + 1 < hostport.size()) {
        bool digits = true;
        for (size_t i = colon + 1; i < hostport.size(); ++i) {
            if (hostport[i] < '0' || hostport[i] > '9') { digits = false; break; }
        }
        if (digits) {
            port = std::atoi(hostport.c_str() + colon + 1);
            hostport = hostport.substr(0, colon);
        }
    }

    HINTERNET hSession = WinHttpOpen(L"BakerChat/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err_out = "WinHttpOpen 失败"; return false; }
    WinHttpSetTimeouts(hSession, 2500, 2500, 3000, 3000);

    HINTERNET hConnect = WinHttpConnect(hSession, u2w(hostport).c_str(),
        (INTERNET_PORT)port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpConnect 失败";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", u2w(path).c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        secure ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpOpenRequest 失败";
        return false;
    }

    BOOL ok = WinHttpSendRequest(hRequest,
        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!ok) {
        err_out = "WinHttpSendRequest 失败 err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }
    ok = WinHttpReceiveResponse(hRequest, nullptr);
    if (!ok) {
        err_out = "WinHttpReceiveResponse 失败";
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);

    DWORD avail = 0;
    do {
        avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) break;
        if (avail == 0) break;
        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, buf.data(), avail, &read) || read == 0) break;
        body_out.append(buf.data(), read);
    } while (avail > 0);

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (status != 200) {
        err_out = "HTTP " + std::to_string(status);
        body_out.clear();
        return false;
    }
    return true;
}
