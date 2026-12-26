#include "agnes.h"
#include "models.h"
#include "json.hpp"

#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <algorithm>

#pragma comment(lib, "winhttp.lib")

using nlohmann::json;

namespace {

// ---------- string helpers ----------
std::wstring u2w(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::string wchar_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

// ---------- message conversion ----------
// One chat turn after stripping the system prompt and normalizing the shape.
struct Turn {
    std::string role;   // "user" / "assistant"
    std::string text;
};

// Content may be a plain string or an array of content parts.
std::string content_to_text(const json& c) {
    if (c.is_string()) return c.get<std::string>();
    if (c.is_array()) {
        std::string out;
        for (const auto& part : c) {
            std::string piece;
            if (part.is_string()) piece = part.get<std::string>();
            else if (part.is_object() && part.contains("text") && part["text"].is_string())
                piece = part["text"].get<std::string>();
            if (piece.empty()) continue;
            if (!out.empty()) out += "\n";
            out += piece;
        }
        return out;
    }
    return "";
}

// Split OpenAI-style messages JSON into (system text, user/assistant turns).
bool split_messages(const std::string& messages_json, std::string& system_out,
    std::vector<Turn>& turns) {
    try {
        json j = json::parse(messages_json);
        if (!j.is_array()) return false;
        for (const auto& m : j) {
            if (!m.is_object()) continue;
            std::string role = m.value("role", "");
            std::string text = m.contains("content") ? content_to_text(m["content"]) : "";
            if (role == "system") {
                if (!system_out.empty()) system_out += "\n\n";
                system_out += text;
            }
            else if (role == "assistant" || role == "user") {
                turns.push_back({ role, text });
            }
        }
        return true;
    }
    catch (...) {
        return false;
    }
}

void merge_consecutive(std::vector<Turn>& turns) {
    std::vector<Turn> merged;
    for (auto& t : turns) {
        if (!merged.empty() && merged.back().role == t.role) {
            if (!merged.back().text.empty() && !t.text.empty()) merged.back().text += "\n\n";
            merged.back().text += t.text;
        }
        else {
            merged.push_back(t);
        }
    }
    turns.swap(merged);
}

// ---------- endpoint parsing ----------
// Split a user supplied base_url into host / port / path.
// Accepts "https://api.x.com", "https://api.x.com/v1", "http://127.0.0.1:9999/v1".
ProviderConfig parse_base_url(const std::string& base_url, const ProviderConfig& def) {
    ProviderConfig cfg = def;
    if (base_url.empty()) {
        if (cfg.base_path.empty()) cfg.base_path = "/v1/chat/completions";
        return cfg;
    }

    std::string u = base_url;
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

    while (!u.empty() && u.back() == '/') u.pop_back();

    auto slash = u.find('/');
    std::string hostport = (slash == std::string::npos) ? u : u.substr(0, slash);
    std::string path = (slash == std::string::npos) ? "" : u.substr(slash);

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

    const std::string def_path = def.base_path.empty() ? "/v1/chat/completions" : def.base_path;
    if (cfg.protocol == ApiProtocol::OpenAI) {
        if (path.empty()) {
            cfg.base_path = def_path;
        }
        else if (path.find("/chat/completions") != std::string::npos) {
            cfg.base_path = path;
        }
        else {
            cfg.base_path = path + "/chat/completions";
        }
    }
    else if (cfg.protocol == ApiProtocol::Anthropic) {
        if (path.empty()) cfg.base_path = def_path;
        else if (path.size() >= 9 && path.compare(path.size() - 9, 9, "/messages") == 0) cfg.base_path = path;
        else cfg.base_path = path + "/messages";
    }
    else {   // Gemini: a custom endpoint is expected to point at a ".../models" base
        if (path.empty()) cfg.base_path = def_path;
        else if (path.find("/models") != std::string::npos) cfg.base_path = path;
        else cfg.base_path = path + "/models";
    }
    return cfg;
}

// ---------- HTTP POST ----------
bool http_post(const ProviderConfig& cfg, const std::string& path_utf8,
    const std::wstring& extra_headers, const std::string& body,
    std::string& response_out, std::string& err_out, int recv_timeout_ms = 0)
{
    response_out.clear();

    std::wstring host = u2w(cfg.host);
    std::wstring path = u2w(path_utf8);
    const INTERNET_PORT port = (INTERNET_PORT)(cfg.port > 0
        ? cfg.port
        : (cfg.secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT));
    const DWORD request_flags = cfg.secure ? WINHTTP_FLAG_SECURE : 0;

    HINTERNET hSession = WinHttpOpen(L"BakerChat/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err_out = "WinHttpOpen failed"; return false; }
    if (recv_timeout_ms > 0) {
        WinHttpSetTimeouts(hSession, 8000, 8000, 10000, recv_timeout_ms);
    }

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpConnect failed";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", path.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, request_flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        err_out = "WinHttpOpenRequest failed";
        return false;
    }

    std::wstring headers = L"Content-Type: application/json\r\n";
    headers += extra_headers;

    BOOL ok = WinHttpSendRequest(hRequest,
        headers.c_str(), (DWORD)-1L,
        (LPVOID)body.data(), (DWORD)body.size(),
        (DWORD)body.size(), 0);
    if (!ok) {
        err_out = "WinHttpSendRequest failed err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return false;
    }

    ok = WinHttpReceiveResponse(hRequest, nullptr);
    if (!ok) {
        err_out = "WinHttpReceiveResponse failed";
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
        if (!response_out.empty()) {
            if (response_out.size() > 400) response_out = response_out.substr(0, 400);
            err_out += " " + response_out;
        }
        return false;
    }
    return true;
}

// ---------- request building ----------
struct RequestParts {
    std::string path;
    std::wstring headers;
    std::string body;
};

// Remove a leading "models/" prefix from a Gemini model id.
std::string strip_models_prefix(const std::string& model) {
    const std::string prefix = "models/";
    if (model.rfind(prefix, 0) == 0) return model.substr(prefix.size());
    return model;
}

bool build_request(const ProviderConfig& cfg, const std::string& api_key,
    const std::string& model, const std::string& messages_json, bool stream,
    int max_tokens, double temperature, RequestParts& rp, std::string& err)
{
    try {
        json input = json::parse(messages_json);
        if (!input.is_array()) { err = "Messages payload is not a JSON array"; return false; }

        if (cfg.protocol == ApiProtocol::OpenAI) {
            json body;
            body["model"] = model;
            body["messages"] = input;
            body["stream"] = stream;
            if (max_tokens > 0) body["max_tokens"] = max_tokens;
            if (temperature >= 0.0) body["temperature"] = temperature;
            rp.body = body.dump();
            rp.path = cfg.base_path;
            rp.headers = L"Authorization: Bearer " + u2w(api_key) + L"\r\n";
            if (stream) rp.headers += L"Accept: text/event-stream\r\n";
            return true;
        }

        std::string system_text;
        std::vector<Turn> turns;
        if (!split_messages(messages_json, system_text, turns)) {
            err = "Messages payload is not valid JSON";
            return false;
        }
        merge_consecutive(turns);
        for (auto& t : turns) {
            if (t.text.empty()) t.text = "(continue)";
        }

        if (cfg.protocol == ApiProtocol::Anthropic) {
            json body;
            body["model"] = model;
            // Anthropic requires max_tokens; use a generous default for roleplay replies.
            body["max_tokens"] = (max_tokens > 0) ? max_tokens : 8192;
            if (!system_text.empty()) body["system"] = system_text;

            std::vector<Turn> msgs = turns;
            if (msgs.empty() || msgs.front().role != "user") {
                msgs.insert(msgs.begin(), Turn{ "user", "(continue)" });
            }
            json arr = json::array();
            for (const auto& t : msgs) {
                arr.push_back(json{ {"role", t.role}, {"content", t.text} });
            }
            body["messages"] = arr;
            body["stream"] = stream;
            if (temperature >= 0.0) body["temperature"] = temperature;

            rp.body = body.dump();
            rp.path = cfg.base_path;
            rp.headers = L"x-api-key: " + u2w(api_key) + L"\r\n";
            rp.headers += L"anthropic-version: 2023-06-01\r\n";
            if (stream) rp.headers += L"Accept: text/event-stream\r\n";
            return true;
        }

        // ---------- Gemini ----------
        json contents = json::array();
        for (const auto& t : turns) {
            json c;
            c["role"] = (t.role == "assistant") ? "model" : "user";
            c["parts"] = json::array({ json{ {"text", t.text} } });
            contents.push_back(c);
        }
        if (contents.empty()) {
            contents.push_back(json{ {"role", "user"},
                {"parts", json::array({ json{ {"text", "(continue)"} } })} });
        }
        json body;
        if (!system_text.empty()) {
            body["systemInstruction"] = json{
                {"parts", json::array({ json{ {"text", system_text} } })}
            };
        }
        body["contents"] = contents;
        json gen;
        gen["candidateCount"] = 1;
        if (max_tokens > 0) gen["maxOutputTokens"] = max_tokens;
        if (temperature >= 0.0) gen["temperature"] = temperature;
        body["generationConfig"] = gen;
        rp.body = body.dump();

        std::string m = strip_models_prefix(model);
        std::string endpoint = stream ? ":streamGenerateContent?alt=sse" : ":generateContent";
        std::string base = cfg.base_path;
        while (!base.empty() && base.back() == '/') base.pop_back();
        rp.path = base + "/" + m + endpoint;
        rp.headers = L"x-goog-api-key: " + u2w(api_key) + L"\r\n";
        if (stream) rp.headers += L"Accept: text/event-stream\r\n";
        return true;
    }
    catch (...) {
        err = "Failed to build the provider request body";
        return false;
    }
}

// ---------- response parsing (non-streaming) ----------
std::string error_message_of(const json& j) {
    if (!j.contains("error")) return "";
    const auto& e = j["error"];
    if (e.is_string()) return e.get<std::string>();
    if (e.is_object()) {
        if (e.contains("message") && e["message"].is_string())
            return e["message"].get<std::string>();
        return e.dump();
    }
    return "";
}

bool parse_openai_response(const std::string& resp, std::string& content, std::string& err) {
    try {
        json j = json::parse(resp);
        std::string e = error_message_of(j);
        if (!e.empty()) { err = e; return false; }
        if (j.contains("choices") && j["choices"].is_array() && !j["choices"].empty()) {
            const auto& c = j["choices"][0];
            if (c.contains("message") && c["message"].is_object()
                && c["message"].contains("content")) {
                content = content_to_text(c["message"]["content"]);
            }
            if (content.empty() && c.contains("text")) content = content_to_text(c["text"]);
        }
    }
    catch (...) {
        err = "Failed to parse the provider response";
        return false;
    }
    if (content.empty()) { err = "Response has no content"; return false; }
    return true;
}

bool parse_anthropic_response(const std::string& resp, std::string& content, std::string& err) {
    try {
        json j = json::parse(resp);
        std::string e = error_message_of(j);
        if (!e.empty()) { err = e; return false; }
        if (j.contains("content") && j["content"].is_array()) {
            for (const auto& part : j["content"]) {
                if (part.is_object() && part.value("type", "") == "text"
                    && part.contains("text") && part["text"].is_string()) {
                    content += part["text"].get<std::string>();
                }
            }
        }
        if (content.empty() && j.value("stop_reason", "") == "refusal") {
            err = "The model refused to answer";
            return false;
        }
    }
    catch (...) {
        err = "Failed to parse the provider response";
        return false;
    }
    if (content.empty()) { err = "Response has no content"; return false; }
    return true;
}

bool parse_gemini_response(const std::string& resp, std::string& content, std::string& err) {
    try {
        json j = json::parse(resp);
        std::string e = error_message_of(j);
        if (!e.empty()) { err = e; return false; }
        if (j.contains("promptFeedback") && j["promptFeedback"].is_object()
            && j["promptFeedback"].contains("blockReason")
            && j["promptFeedback"]["blockReason"].is_string()) {
            err = "Request blocked by the Gemini safety filter: "
                + j["promptFeedback"]["blockReason"].get<std::string>();
            return false;
        }
        if (j.contains("candidates") && j["candidates"].is_array() && !j["candidates"].empty()) {
            const auto& cand = j["candidates"][0];
            if (cand.contains("content") && cand["content"].is_object()
                && cand["content"].contains("parts") && cand["content"]["parts"].is_array()) {
                for (const auto& part : cand["content"]["parts"]) {
                    if (!part.is_object()) continue;
                    if (part.contains("thought") && part["thought"].is_boolean()
                        && part["thought"].get<bool>()) continue;
                    if (part.contains("text") && part["text"].is_string())
                        content += part["text"].get<std::string>();
                }
            }
        }
    }
    catch (...) {
        err = "Failed to parse the provider response";
        return false;
    }
    if (content.empty()) { err = "Response has no content"; return false; }
    return true;
}

} // namespace

// ---------- provider defaults ----------
ProviderConfig get_provider_config(const std::string& provider, const std::string& region) {
    if (provider == "openai")
        return { "api.openai.com", "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "anthropic")
        return { "api.anthropic.com", "/v1/messages", true, 0, ApiProtocol::Anthropic };
    if (provider == "gemini")
        return { "generativelanguage.googleapis.com", "/v1beta/models", true, 0, ApiProtocol::Gemini };
    if (provider == "xai")
        return { "api.x.ai", "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "mistral")
        return { "api.mistral.ai", "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "groq")
        return { "api.groq.com", "/openai/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "openrouter")
        return { "openrouter.ai", "/api/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "deepseek")
        return { "api.deepseek.com", "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "kimi")
        return { "api.moonshot.cn", "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "siliconflow")
        return { "api.siliconflow.cn", "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "dashscope")
        return { "dashscope.aliyuncs.com", "/compatible-mode/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    if (provider == "custom")
        return { "", "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
    // Default / unknown provider: Agnes (.cn, or .com international region)
    std::string host = (region == "com") ? "api.agnes-ai.com" : "api.agnes-ai.cn";
    return { host, "/v1/chat/completions", true, 0, ApiProtocol::OpenAI };
}

// ---------- unified non-streaming call ----------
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
    if (api_key.empty()) { err_out = "API key is empty"; return ""; }

    ProviderConfig def = get_provider_config(provider, region);
    ProviderConfig cfg = parse_base_url(base_url, def);
    if (cfg.host.empty()) { err_out = "base_url is empty and no built-in default exists"; return ""; }

    std::string use_model = model;
    if (use_model.empty()) use_model = default_model_for(provider);
    if (use_model.empty()) { err_out = "No model configured"; return ""; }

    RequestParts rp;
    if (!build_request(cfg, api_key, use_model, messages_json, false,
        max_tokens, temperature, rp, err_out)) {
        return "";
    }

    // Lightweight calls (host arbitration) use a shorter receive timeout so we
    // fall back quickly when the provider is slow.
    int recv_timeout = (max_tokens > 0 && max_tokens <= 512) ? 25000 : 0;
    std::string resp;
    if (!http_post(cfg, rp.path, rp.headers, rp.body, resp, err_out, recv_timeout)) {
        return "";
    }

    std::string content;
    bool ok = false;
    if (cfg.protocol == ApiProtocol::Anthropic) ok = parse_anthropic_response(resp, content, err_out);
    else if (cfg.protocol == ApiProtocol::Gemini) ok = parse_gemini_response(resp, content, err_out);
    else ok = parse_openai_response(resp, content, err_out);
    return ok ? content : "";
}

std::string call_llm(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out)
{
    // Character replies are not limited by max_tokens / temperature here.
    return call_llm_opts(messages_json, api_key, provider, base_url, region, model,
        -1, -1.0, err_out);
}

// ---------- streaming (SSE) ----------
// Reads the response incrementally and pushes each text delta through on_delta.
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
    if (api_key.empty()) { err_out = "API key is empty"; return ""; }

    ProviderConfig def = get_provider_config(provider, region);
    ProviderConfig cfg = parse_base_url(base_url, def);
    if (cfg.host.empty()) { err_out = "base_url is empty and no built-in default exists"; return ""; }

    std::string use_model = model;
    if (use_model.empty()) use_model = default_model_for(provider);
    if (use_model.empty()) { err_out = "No model configured"; return ""; }

    RequestParts rp;
    if (!build_request(cfg, api_key, use_model, messages_json, true, -1, -1.0, rp, err_out)) {
        return "";
    }

    std::wstring whost = u2w(cfg.host);
    std::wstring wpath = u2w(rp.path);
    const INTERNET_PORT port = (INTERNET_PORT)(cfg.port > 0
        ? cfg.port
        : (cfg.secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT));
    const DWORD request_flags = cfg.secure ? WINHTTP_FLAG_SECURE : 0;

    HINTERNET hSession = WinHttpOpen(L"BakerChat/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err_out = "WinHttpOpen failed"; return ""; }
    // Streaming replies can be long: generous receive timeout.
    WinHttpSetTimeouts(hSession, 30000, 30000, 60000, 300000);

    HINTERNET hConnect = WinHttpConnect(hSession, whost.c_str(), port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpConnect failed";
        return "";
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", wpath.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, request_flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        err_out = "WinHttpOpenRequest failed";
        return "";
    }

    std::wstring headers = L"Content-Type: application/json\r\n";
    headers += rp.headers;

    BOOL ok = WinHttpSendRequest(hRequest,
        headers.c_str(), (DWORD)-1L,
        (LPVOID)rp.body.data(), (DWORD)rp.body.size(),
        (DWORD)rp.body.size(), 0);
    if (!ok) {
        err_out = "WinHttpSendRequest failed err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return "";
    }
    ok = WinHttpReceiveResponse(hRequest, nullptr);
    if (!ok) {
        err_out = "WinHttpReceiveResponse failed err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
        return "";
    }

    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);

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

    // Detect SSE; otherwise buffer the whole JSON and parse it at the end.
    bool is_sse = true;
    {
        wchar_t ctbuf[256] = { 0 };
        DWORD ctlen = sizeof(ctbuf);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_TYPE,
            WINHTTP_HEADER_NAME_BY_INDEX, ctbuf, &ctlen, WINHTTP_NO_HEADER_INDEX)) {
            if (!wcsstr(ctbuf, L"text/event-stream")) is_sse = false;
        }
        else {
            is_sse = false;
        }
    }

    std::string acc;
    std::string pending;
    std::string raw_all;
    bool aborted = false;
    bool done = false;

    auto emit = [&](const std::string& piece) {
        if (piece.empty()) return;
        acc += piece;
        if (on_delta) on_delta(piece);
    };

    auto handle_payload = [&](const std::string& payload) {
        if (payload.empty() || payload == "[DONE]") {
            if (payload == "[DONE]") done = true;
            return;
        }
        json j;
        try {
            j = json::parse(payload);
        }
        catch (...) {
            return;   // ignore comments / pings / unparsable lines
        }

        if (cfg.protocol == ApiProtocol::OpenAI) {
            std::string e = error_message_of(j);
            if (!e.empty()) { err_out = e; done = true; return; }
            if (j.contains("choices") && j["choices"].is_array() && !j["choices"].empty()) {
                const auto& c = j["choices"][0];
                if (c.contains("delta") && c["delta"].is_object()
                    && c["delta"].contains("content") && c["delta"]["content"].is_string()) {
                    emit(c["delta"]["content"].get<std::string>());
                }
                else if (c.contains("message") && c["message"].is_object()
                    && c["message"].contains("content") && c["message"]["content"].is_string()) {
                    emit(c["message"]["content"].get<std::string>());
                }
            }
            return;
        }

        if (cfg.protocol == ApiProtocol::Anthropic) {
            std::string type = j.value("type", "");
            if (type == "content_block_delta") {
                if (j.contains("delta") && j["delta"].is_object()
                    && j["delta"].contains("text") && j["delta"]["text"].is_string()) {
                    emit(j["delta"]["text"].get<std::string>());
                }
            }
            else if (type == "message_stop") {
                done = true;
            }
            else if (type == "error") {
                err_out = error_message_of(j);
                if (err_out.empty()) err_out = "Anthropic stream error";
                done = true;
            }
            return;
        }

        // Gemini
        std::string e = error_message_of(j);
        if (!e.empty()) { err_out = e; done = true; return; }
        if (j.contains("promptFeedback") && j["promptFeedback"].is_object()
            && j["promptFeedback"].contains("blockReason")) {
            err_out = "Request blocked by the Gemini safety filter";
            done = true;
            return;
        }
        if (j.contains("candidates") && j["candidates"].is_array() && !j["candidates"].empty()) {
            const auto& cand = j["candidates"][0];
            if (cand.contains("content") && cand["content"].is_object()
                && cand["content"].contains("parts") && cand["content"]["parts"].is_array()) {
                for (const auto& part : cand["content"]["parts"]) {
                    if (!part.is_object()) continue;
                    if (part.contains("thought") && part["thought"].is_boolean()
                        && part["thought"].get<bool>()) continue;
                    if (part.contains("text") && part["text"].is_string())
                        emit(part["text"].get<std::string>());
                }
            }
            if (cand.contains("finishReason") && cand["finishReason"].is_string()) done = true;
        }
    };

    auto handle_sse_line = [&](std::string line) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 5 || line.compare(0, 5, "data:") != 0) return;
        std::string payload = line.substr(5);
        while (!payload.empty() && payload.front() == ' ') payload.erase(0, 1);
        handle_payload(payload);
    };

    while (!aborted && !done) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
            if (acc.empty()) err_out = "Stream read failed err=" + std::to_string(GetLastError());
            break;
        }
        if (avail == 0) break;

        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, buf.data(), avail, &read) || read == 0) {
            if (acc.empty()) err_out = "Stream read failed err=" + std::to_string(GetLastError());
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
            aborted = true;   // the callback threw: client disconnected
        }
    }

    if (is_sse && !aborted && !done && !pending.empty()) {
        try { handle_sse_line(pending); }
        catch (...) { aborted = true; }
    }

    // Non-SSE fallback: parse the buffered JSON as one complete response.
    if (!is_sse && !raw_all.empty() && acc.empty()) {
        std::string content;
        std::string perr;
        bool ok2 = false;
        if (cfg.protocol == ApiProtocol::Anthropic) ok2 = parse_anthropic_response(raw_all, content, perr);
        else if (cfg.protocol == ApiProtocol::Gemini) ok2 = parse_gemini_response(raw_all, content, perr);
        else ok2 = parse_openai_response(raw_all, content, perr);
        if (ok2) {
            try { emit(content); }
            catch (...) { aborted = true; }
        }
        else if (err_out.empty()) {
            err_out = perr;
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (aborted) {
        err_out = "client disconnected";
        return acc;
    }
    if (acc.empty() && err_out.empty()) err_out = "Response has no content";
    return acc;
}

// ---------- credential test ----------
bool test_llm_key(const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out)
{
    if (api_key.empty()) { err_out = "API key is empty"; return false; }

    // Validate the exact model the user is going to use.
    std::string test_model = model;
    if (test_model.empty()) test_model = default_model_for(provider);
    if (test_model.empty()) { err_out = "Please fill in a model name"; return false; }

    std::string messages = "[{\"role\":\"user\",\"content\":\"hi\"}]";
    std::string resp = call_llm(messages, api_key, provider, base_url, region, test_model, err_out);
    return !resp.empty();
}

// ---------- read-only HTTP(S) GET ----------
bool http_get_text(const std::string& url, std::string& body_out, std::string& err_out)
{
    body_out.clear();
    err_out.clear();

    std::string u = url;
    bool secure = true;
    if (u.rfind("https://", 0) == 0) u = u.substr(8);
    else if (u.rfind("http://", 0) == 0) { secure = false; u = u.substr(7); }
    else { err_out = "Only http/https URLs are supported"; return false; }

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
    if (!hSession) { err_out = "WinHttpOpen failed"; return false; }
    WinHttpSetTimeouts(hSession, 2500, 2500, 3000, 3000);

    HINTERNET hConnect = WinHttpConnect(hSession, u2w(hostport).c_str(),
        (INTERNET_PORT)port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpConnect failed";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", u2w(path).c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        secure ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        err_out = "WinHttpOpenRequest failed";
        return false;
    }

    BOOL ok = WinHttpSendRequest(hRequest,
        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!ok) {
        err_out = "WinHttpSendRequest failed err=" + std::to_string(GetLastError());
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }
    ok = WinHttpReceiveResponse(hRequest, nullptr);
    if (!ok) {
        err_out = "WinHttpReceiveResponse failed";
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
