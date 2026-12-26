#include "http_server.h"
#include "utils.h"
#include "config.h"
#include "agnes.h"
#include "models.h"
#include "v1_api.h"
#include "setup_page.h"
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

// ===================== URL decoding =====================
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

// ===================== JSON helpers =====================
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

// Extract a string field from a flat JSON object.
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

// Serialize every provider's model catalog for the setup page.
static std::string build_models_json() {
    static const char* providers[] = {
        "openai", "anthropic", "gemini", "xai", "mistral", "groq", "openrouter",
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

// ===================== constructor =====================
HttpServer::HttpServer(int port, const std::string& web_root)
    : port_(port), web_root_(web_root) {
}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_http("WSAStartup failed");
        return false;
    }

    SOCKET fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        log_http("socket() failed");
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
        log_http("bind failed: port " + std::to_string(port_) + " may already be in use");
        closesocket(fd);
        listen_fd_ = ~0ull;
        return false;
    }
    if (listen(fd, SOMAXCONN) == SOCKET_ERROR) {
        log_http("listen failed");
        closesocket(fd);
        listen_fd_ = ~0ull;
        return false;
    }

    running_ = true;
    std::thread([this]() { accept_loop(); }).detach();
    log_http("Listening on http://127.0.0.1:" + std::to_string(port_)
        + "  (web root: " + web_root_ + ")");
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

// ===================== HTTP line reader =====================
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

// ===================== request handling =====================
void HttpServer::handle_client(unsigned long long fd) {
    SOCKET s = (SOCKET)fd;

    // 1) request line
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

    // 4) routing
    // /v1 - modern frontend API (streaming handlers write and close the socket themselves)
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
        std::string host_model = json_get_str(body, "host_model");   // optional host model

        provider = normalize_provider(provider);
        if (region.empty()) region = "cn";
        if (model.empty())  model = default_model_for(provider);   // provider default

        // Allow changing only the model / provider without retyping the key:
        // an empty key field means "reuse the saved key".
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
            + (reused_key ? ", reusing the saved key" : "") + ")");

        if (key.empty()) {
            resp_body = std::string("{\"ok\":false,\"error\":\"API key is empty")
                + " (settings.dat: " + config_status_name(prev_st) + ")\"}";
        }
        else if (model.empty()) {
            resp_body = "{\"ok\":false,\"error\":\"Please fill in a model name\"}";
        }
        else {
            // Skip the network round-trip when only saving unchanged settings.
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
                    log_http(std::string("Configuration saved") + (reused_key ? " (reused key)" : ""));
                }
                else {
                    resp_body = "{\"ok\":false,\"error\":\"Failed to write the file (read-back verification failed; check folder permissions or antivirus)\"}";
                }
            }
            else {
                resp_body = "{\"ok\":false,\"error\":\"" + json_escape(err) + "\"}";
                log_http("Verification failed: " + err);
            }
        }
    }
    // ---------- /chat (POST, legacy route) ----------
    else if (method == "POST" && path == "/chat") {
        content_type = "application/json; charset=utf-8";
        if (chat_handler_) {
            try {
                resp_body = chat_handler_(body);
            }
            catch (const std::exception& e) {
                status = 500;
                resp_body = std::string("{\"reply\":\"Server error: ")
                    + json_escape(e.what()) + "\",\"mood\":null}";
            }
        }
        else {
            resp_body = "{\"reply\":\"(chat handler is not set)\",\"mood\":null}";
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
    // ---------- /setup/config (GET): non-sensitive config echo for form prefill ----------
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
            // Tell the frontend whether the file is missing or corrupted, so the
            // user does not keep retyping a key that was already saved.
            resp_body = std::string("{\"ok\":false,\"has_key\":false,\"status\":\"")
                + config_status_name(st) + "\"}";
        }
    }
    // ---------- static files (GET) ----------
    else if (method == "GET") {
        std::string file_path = path;
        if (file_path == "/" || file_path.empty()) file_path = "/index.html";

        auto q = file_path.find('?');
        if (q != std::string::npos) file_path = file_path.substr(0, q);

        std::string decoded = url_decode(file_path);

        // Directory traversal guard.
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
    // ---------- anything else ----------
    else {
        status = 405;
        resp_body = "Method Not Allowed";
        content_type = "text/plain";
    }

    // 5) build the response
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
    resp << "Content-Language: en\r\n";
    resp << "Access-Control-Allow-Origin: *\r\n";
    resp << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";
    resp << "Access-Control-Allow-Headers: Content-Type, Authorization\r\n";
    resp << "Connection: close\r\n\r\n";
    resp << resp_body;

    std::string out = resp.str();
    send(s, out.data(), (int)out.size(), 0);
    closesocket(s);
}
