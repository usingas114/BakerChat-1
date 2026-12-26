#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include "http_server.h"
#include "utils.h"
#include "config.h"
#include "agnes.h"
#include "characters.h"

#pragma comment(lib, "advapi32.lib")

// ---------- JSON escaping ----------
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

// ---------- extract a string field from JSON ----------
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

// ---------- extract the "history" array from JSON ----------
static std::string json_get_history(const std::string& body) {
    auto hpos = body.find("\"history\":");
    if (hpos == std::string::npos) return "";
    auto arr_start = body.find('[', hpos);
    if (arr_start == std::string::npos) return "";
    int depth = 0;
    size_t i = arr_start;
    for (; i < body.size(); i++) {
        if (body[i] == '[') depth++;
        else if (body[i] == ']') {
            depth--;
            if (depth == 0) { i++; break; }
        }
    }
    return body.substr(arr_start, i - arr_start);
}

// Resolve a character slug / display name to the prompt file stem.
static std::string prompt_file_for(const std::string& character) {
    if (character.empty()) return "";
    std::string file = char_file_for_name(character);
    if (!file.empty()) return file;
    return char_file_for_slug(character);   // already a slug, or a custom file stem
}

// ---------- load the character prompt ----------
static std::string load_character_prompt(const std::string& base,
    const std::string& character,
    bool is_group = false) {
    std::string system_prompt;

    // 1) prompts\<stem>.md
    if (!character.empty()) {
        std::string file = prompt_file_for(character);
        std::string cf = read_file(base + "\\prompts\\" + file + ".md");
        if (!cf.empty()) {
            system_prompt = cf;
            std::cout << "[Prompt] Loaded character: " << file << ".md ("
                << cf.size() << " bytes)" << std::endl;
        }
        else {
            std::cout << "[Prompt] Missing " << file << ".md" << std::endl;
        }
    }

    // 2) fallback: prompts\_default.txt
    if (system_prompt.empty()) {
        std::string def_file = base + "\\prompts\\_default.txt";
        std::string df = read_file(def_file);
        if (!df.empty()) {
            system_prompt = df;
            std::cout << "[Prompt] Using default _default.txt ("
                << df.size() << " bytes)" << std::endl;
        }
    }

    // 3) last resort: built-in default
    if (system_prompt.empty()) {
        system_prompt = "You are a helpful assistant. Follow these rules:\n"
            "1. Answer concisely and clearly\n"
            "2. Always answer in English";
        std::cout << "[Prompt] Using the built-in default prompt" << std::endl;
    }

    // 4) append shared rules _rules.txt
    std::string rules_file = base + "\\prompts\\_rules.txt";
    std::string rf = read_file(rules_file);
    if (!rf.empty()) {
        system_prompt += "\n\n";
        system_prompt += rf;
        std::cout << "[Prompt] Appended _rules.txt (" << rf.size() << " bytes)" << std::endl;
    }

    // 5) group-chat instructions
    if (is_group) {
        system_prompt += "\n\n[System note: you are in a multi-character group chat. "
            "Several characters and the user are present.\n"
            "1. Read the history carefully and tell which character is speaking.\n"
            "2. Reply the way you would in a chat app: natural, concise, no essays.\n"
            "3. Output only your reply. Do not prefix it with \"(Name):\" — "
            "the frontend adds your name automatically.]";
        std::cout << "[Prompt] Injected group-chat rules" << std::endl;
    }

    return system_prompt;
}

// ---------- open the browser with normal user privileges ----------
// When the app runs as administrator, ShellExecute would also elevate the
// browser, and an already-running Edge/Chrome instance refuses to accept a
// request from an elevated one ("Microsoft Edge is not responding... existing
// instance is running with elevated privileges"). Starting the shell through
// the explorer token keeps the browser at the logged-in user's privilege level.
static bool is_process_elevated() {
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    bool elevated = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)
        && elevation.TokenIsElevated != 0;
    CloseHandle(token);
    return elevated;
}

static std::wstring u8_to_w(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// Some tokens must be explicitly enabled before CreateProcessWithTokenW works.
static bool enable_privilege(const wchar_t* name) {
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(),
        TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
    LUID luid{};
    if (!LookupPrivilegeValueW(NULL, name, &luid)) { CloseHandle(token); return false; }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), NULL, NULL);
    DWORD err = GetLastError();
    CloseHandle(token);
    return ok && err == ERROR_SUCCESS;
}

// Start the browser with the desktop shell user's token.
static bool launch_as_shell_user(const std::string& url) {
    HWND shell = GetShellWindow();
    if (!shell) { std::cout << "[Main]   Failed to get the shell window" << std::endl; return false; }
    DWORD pid = 0;
    GetWindowThreadProcessId(shell, &pid);
    if (!pid) { std::cout << "[Main]   Failed to get the shell process" << std::endl; return false; }

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) {
        std::cout << "[Main]   Failed to open the shell process err=" << GetLastError() << std::endl;
        return false;
    }
    HANDLE tok = NULL;
    BOOL ok = OpenProcessToken(proc, TOKEN_DUPLICATE | TOKEN_QUERY, &tok);
    CloseHandle(proc);
    if (!ok) {
        std::cout << "[Main]   Failed to read the shell token err=" << GetLastError() << std::endl;
        return false;
    }

    HANDLE dup = NULL;
    ok = DuplicateTokenEx(tok, MAXIMUM_ALLOWED, NULL, SecurityImpersonation, TokenPrimary, &dup);
    CloseHandle(tok);
    if (!ok) {
        std::cout << "[Main]   Failed to duplicate the token err=" << GetLastError() << std::endl;
        return false;
    }

    std::wstring cmd = L"cmd.exe /c start \"\" \"" + u8_to_w(url) + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = (LPWSTR)L"winsta0\\default";
    PROCESS_INFORMATION pi{};
    enable_privilege(SE_IMPERSONATE_NAME);      // required by CreateProcessWithTokenW
    ok = CreateProcessWithTokenW(dup, LOGON_WITH_PROFILE, NULL, &cmd[0], 0, NULL, NULL, &si, &pi);
    DWORD err = GetLastError();
    if (!ok) {
        std::cout << "[Main]   CreateProcessWithTokenW failed err=" << err
            << ", trying CreateProcessAsUser" << std::endl;
        enable_privilege(SE_ASSIGNPRIMARYTOKEN_NAME);
        enable_privilege(SE_INCREASE_QUOTA_NAME);
        ok = CreateProcessAsUserW(dup, NULL, &cmd[0], NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        err = GetLastError();
        if (!ok) {
            std::cout << "[Main]   CreateProcessAsUser failed err=" << err << std::endl;
            CloseHandle(dup);
            return false;
        }
    }
    CloseHandle(dup);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static void copy_to_clipboard(const std::string& text) {
    if (!OpenClipboard(NULL)) return;
    EmptyClipboard();
    std::wstring w = u8_to_w(text);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (mem) {
        void* p = GlobalLock(mem);
        if (p) {
            memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        }
        else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

static void open_browser(const char* url) {
    std::cout << "[Main] Opening: " << url << std::endl;

    if (!is_process_elevated()) {
        if ((INT_PTR)ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL) > 32) return;
        std::cout << "[Main] WARNING: could not open the browser automatically. "
            "Please visit the address above manually." << std::endl;
        return;
    }

    std::cout << "[Main] Administrator privileges detected; trying to open the browser "
        "as the logged-in user..." << std::endl;
    if (launch_as_shell_user(url)) {
        std::cout << "[Main] Browser opened with the logged-in user's privileges" << std::endl;
        return;
    }

    // Fallback when the token approach is unavailable: open directly (Edge may
    // prompt about the elevated instance) and copy the URL as a safety net.
    copy_to_clipboard(url);
    if ((INT_PTR)ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL) > 32) {
        std::cout << "[Main] Tried to open directly (if the browser mentions elevated "
            "privileges, click Yes)" << std::endl;
    }
    else {
        std::cout << "[Main] WARNING: could not open the browser; the address was copied "
            "to the clipboard, please paste it manually" << std::endl;
    }
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    std::cout << "===== BakerChat (local edition, English) =====" << std::endl;

    std::string base = get_exe_dir();
    std::string web_root = base + "\\web";
    std::cout << "[Main] exe directory: " << base << std::endl;
    std::cout << "[Main] web directory: " << web_root << std::endl;

    Config startup_cfg;
    ConfigStatus startup_status = ConfigStatus::NoFile;
    bool has_cfg_at_start = load_config_ex(startup_cfg, startup_status);
    if (has_cfg_at_start) {
        std::cout << "[Main] Loaded config (provider " << startup_cfg.provider
            << ", model " << startup_cfg.model
            << ", key length " << startup_cfg.api_key.size() << ")" << std::endl;
    }
    else {
        // Distinguish "no file" from "file exists but unreadable", so the user is
        // not sent back to the setup page over and over for a key they did save.
        switch (startup_status) {
        case ConfigStatus::NoFile:
            std::cout << "[Main] Not configured: config\\settings.dat was not found; "
                "the setup page will be opened" << std::endl;
            break;
        case ConfigStatus::EmptyFile:
            std::cout << "[Main] Config problem: settings.dat exists but is empty; "
                "the setup page will be opened" << std::endl;
            break;
        case ConfigStatus::DecryptFailed:
            std::cout << "[Main] Config problem: settings.dat cannot be decrypted "
                "(corrupted or from an older version); the setup page will be opened "
                "(the old file is kept)" << std::endl;
            break;
        case ConfigStatus::NoKey:
            std::cout << "[Main] Config problem: settings.dat is readable but has no "
                "api_key; the setup page will be opened" << std::endl;
            break;
        default:
            std::cout << "[Main] API key not configured; the setup page will be opened" << std::endl;
            break;
        }
    }

    HttpServer server(8000, web_root);

    server.set_chat_handler([&](const std::string& body) -> std::string {
        std::cout << "[Chat] Received: " << body.substr(0, 200) << std::endl;

        Config cfg;
        ConfigStatus st = ConfigStatus::NoFile;
        bool has_cfg = load_config_ex(cfg, st);
        if (!has_cfg || cfg.api_key.empty()) {
            std::string why = config_status_name(st);
            return "{\"reply\":\"API key is not configured (settings.dat: " + why
                + "). Open http://127.0.0.1:8000/setup to configure it.\",\"mood\":null}";
        }

        std::string user_msg = json_get_str(body, "message");
        if (user_msg.empty()) user_msg = json_get_str(body, "content");

        std::string character = json_get_str(body, "character");
        std::cout << "[Chat] Character: " << (character.empty() ? "(unspecified)" : character) << std::endl;

        bool is_group = body.find("\"is_group\":true") != std::string::npos;
        if (is_group) {
            std::cout << "[Chat] Group chat mode is active" << std::endl;
        }

        std::string system_prompt = load_character_prompt(base, character, is_group);

        std::string messages = "[";
        messages += "{\"role\":\"system\",\"content\":\"" + json_escape(system_prompt) + "\"}";

        std::string history_arr = json_get_history(body);
        if (!history_arr.empty() && history_arr != "[]" && history_arr.size() > 2) {
            std::string inner = history_arr.substr(1, history_arr.size() - 2);
            while (!inner.empty() && (inner.front() == ' ' || inner.front() == '\n')) inner.erase(0, 1);
            while (!inner.empty() && (inner.back() == ' ' || inner.back() == '\n')) inner.pop_back();
            if (!inner.empty()) {
                messages += ",";
                messages += inner;
            }
        }

        // Append the current user input at the end.
        messages += ",{\"role\":\"user\",\"content\":\"" + json_escape(user_msg) + "\"}]";

        std::string err;
        // Unified call across every supported provider / protocol.
        std::string reply = call_llm(messages, cfg.api_key, cfg.provider,
            cfg.base_url, cfg.region, cfg.model, err);

        if (!err.empty()) {
            std::cout << "[Chat] API error: " << err << std::endl;
            return "{\"reply\":\"Error: " + json_escape(err) + "\",\"mood\":null}";
        }

        std::cout << "[Chat] Reply: " << reply.substr(0, 120) << std::endl;

        return "{\"reply\":\"" + json_escape(reply) + "\",\"mood\":null}";
        });

    if (!server.start()) {
        std::cerr << "[Main] Failed to start the HTTP server" << std::endl;
        system("pause");
        return 1;
    }

    Sleep(300);
    const char* url = has_cfg_at_start ? "http://127.0.0.1:8000/" : "http://127.0.0.1:8000/setup";
    // Automation hook: with BAKER_HEADLESS=1 no browser is opened and the process
    // stays alive until it is killed.
    bool headless = GetEnvironmentVariableA("BAKER_HEADLESS", nullptr, 0) > 0;
    if (headless) {
        std::cout << "\n[Main] headless mode: server is running (kill the process to exit)" << std::endl;
        while (true) Sleep(1000);
    }
    else {
        open_browser(url);
        std::cout << "\nBrowser opened. Press Enter to exit...\n" << std::endl;
        std::cin.get();
    }
    server.stop();
    return 0;
}
