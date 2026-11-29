#include "agnes.h"
#include "models.h"
#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <cstdio>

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
// 未提供 base_url 时直接使用厂商内置的 host + base_path；
// 提供了 base_url 但没写具体路径时，使用该厂商的默认路径。
static ProviderConfig parse_base_url(const std::string& base_url, const ProviderConfig& def) {
    ProviderConfig cfg = def;
    if (base_url.empty()) {
        if (cfg.base_path.empty()) cfg.base_path = "/v1/chat/completions";
        return cfg;
    }

    std::string u = base_url;
    // 去掉协议前缀
    auto scheme = u.find("://");
    if (scheme != std::string::npos) u = u.substr(scheme + 3);

    // 去掉尾部斜杠
    while (!u.empty() && u.back() == '/') u.pop_back();

    std::string fallback_path = def.base_path.empty() ? "/v1/chat/completions" : def.base_path;
    auto slash = u.find('/');
    if (slash == std::string::npos) {
        cfg.host = u;
        cfg.base_path = fallback_path;
    }
    else {
        cfg.host = u.substr(0, slash);
        std::string path = u.substr(slash);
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

// 通用 HTTPS POST，返回 true 表示 200 OK，响应体在 response_out
static bool https_post(const std::wstring& host,
    const std::wstring& path,
    const std::string& body,
    const std::wstring& auth,
    std::string& response_out,
    std::string& err_out)
{
    response_out.clear();

    HINTERNET hSession = WinHttpOpen(L"BakerChat/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err_out = "WinHttpOpen 失败"; return false; }

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(),
        INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpConnect 失败";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", path.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);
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

// ---------- 统一调用 ----------
std::string call_llm(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out)
{
    if (api_key.empty()) { err_out = "密钥为空"; return ""; }

    ProviderConfig def = get_provider_config(provider, region);
    ProviderConfig cfg = parse_base_url(base_url, def);
    if (cfg.host.empty()) { err_out = "base_url 为空且无内置默认"; return ""; }

    std::string use_model = model;
    if (use_model.empty()) use_model = default_model_for(provider);
    if (use_model.empty()) { err_out = "未配置模型"; return ""; }

    std::wstring whost = u2w(cfg.host);
    std::wstring wpath = u2w(cfg.base_path);
    std::wstring auth = L"Authorization: Bearer " + u2w(api_key);

    std::string body = "{\"model\":\"" + json_escape(use_model)
        + "\",\"messages\":" + messages_json + ",\"stream\":false}";

    std::string resp;
    if (!https_post(whost, wpath, body, auth, resp, err_out)) {
        return "";
    }

    std::string content = extract_content(resp);
    if (content.empty()) {
        err_out = "响应无 content";
        return "";
    }
    return content;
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
