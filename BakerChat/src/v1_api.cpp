#include "v1_api.h"
#include "utils.h"
#include "config.h"
#include "agnes.h"
#include "models.h"
#include "json.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>
#include <sstream>
#include <mutex>
#include <random>
#include <chrono>
#include <vector>
#include <map>
#include <algorithm>
#include <stdexcept>
#include <cstdio>
#include <ctime>

#pragma comment(lib, "ws2_32.lib")

// ================================================================================
// 新版前端（chat.peilika.beer）本地 /v1 API。
// 设计要点：
//  * 会话/消息持久化到 <exe>\data\conversations.json（绝不写入 API Key）
//  * 单聊使用 SSE 流式回复；群聊同时兼容流式与前端实际的 /messages + /next 非流式协议
//  * 角色提示词沿用 <exe>\prompts\<中文名>.md + _rules.txt + _default.txt
// ================================================================================

using nlohmann::json;

// ===================== 通用工具 =====================
namespace {

constexpr int kHistoryLimit = 20;       // 每次请求带上的最近消息条数
constexpr int kMaxMembersPerTurn = 4;   // 群聊一轮里最多让几个角色发言（流式模式）

// ---------- 时间 ----------
long long now_ms() {
    using namespace std::chrono;
    return (long long)duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()).count();
}

std::string iso_time(long long ms) {
    if (ms <= 0) return "";
    time_t t = (time_t)(ms / 1000);
    struct tm tmv {};
    gmtime_s(&tmv, &t);
    char buf[32] = { 0 };
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    return std::string(buf);
}

// ---------- 随机 ID ----------
std::string gen_id(const std::string& prefix) {
    static std::mutex rng_mu;
    static std::mt19937_64 rng(
        (unsigned long long)std::chrono::steady_clock::now().time_since_epoch().count()
        ^ ((unsigned long long)GetCurrentProcessId() << 32));
    unsigned long long r = 0;
    {
        std::lock_guard<std::mutex> lk(rng_mu);
        r = rng();
    }
    char buf[32] = { 0 };
    sprintf_s(buf, "%016llx", r);
    return prefix + "-" + std::to_string(now_ms()) + "-" + buf;
}

// ---------- 角色表（slug ↔ 中文名，与前端 Rn 映射一致） ----------
struct CharEntry { const char* slug; const char* name; };
const CharEntry kChars[] = {
    { "yifeng", "伊冯" }, { "yujin", "余烬" }, { "perlica", "佩丽卡" },
    { "bieli", "别礼" }, { "kaqier", "卡契尔" }, { "camille", "卡缪" },
    { "aitela", "埃特拉" }, { "dapan", "大潘" }, { "antaer", "安塔尔" },
    { "zhuangfangyi", "庄方宜" }, { "huguang", "弧光" }, { "mifei", "弭弗" },
    { "zhouxue", "昼雪" }, { "linuo", "梨诺" }, { "tangtang", "汤汤" },
    { "jieerpeita", "洁尔佩塔" }, { "luoxi", "洛茜" }, { "langwei", "狼卫" },
    { "qiuli", "秋栗" }, { "aierdaila", "艾尔黛拉" }, { "aiweiwena", "艾维文娜" },
    { "laiwanting", "莱万汀" }, { "yingshi", "萤石" }, { "jue", "诀" },
    { "saixi", "赛希" }, { "alieshi", "阿列什" }, { "chenqianyu", "陈千语" },
    { "junwei", "骏卫" }, { "lifeng", "黎风" }, { "niefeisi", "聂菲斯" },
    { "adaxier", "阿达希尔" }, { "tifuluosi", "提弗洛斯" }, { "si", "祀" },
    { "ailisha", "艾莉莎" }, { "minghe", "明河" }, { "puqiena", "噗切娜" },
};

std::string slug_to_name(const std::string& slug) {
    for (const auto& c : kChars) {
        if (slug == c.slug) return c.name;
    }
    return "";
}

std::string name_to_slug(const std::string& name) {
    for (const auto& c : kChars) {
        if (name == c.name) return c.slug;
    }
    return "";
}

// 前端可能传 slug 也可能传中文名，统一成 slug
std::string normalize_character(const std::string& in) {
    if (in.empty()) return "";
    std::string s = name_to_slug(in);
    if (!s.empty()) return s;
    return in;   // 已是 slug 或未知角色，原样保留
}

// ---------- 数据模型 ----------
struct V1Msg {
    int seq = 0;
    std::string side;           // "user" / "assistant"
    std::string text;
    std::string speaker;        // 群聊里的角色名（中文）
    std::string client_msg_id;
    long long ts = 0;
};

struct V1Conv {
    std::string id;
    std::string title;
    std::string character_id;   // 单聊：角色 slug
    std::string mode;           // "single" / "group"
    std::string speak_mode;     // weighted / round / smart / assign
    std::string player_role;    // admin / observer / 自定义
    std::vector<std::string> members;   // 群聊成员 slug
    std::vector<V1Msg> messages;
    int next_seq = 0;           // 最后一条消息的 seq（0 表示没有消息）
    long long created_at = 0;
    long long last_active_at = 0;
};

std::mutex g_mu;                // 保护 g_convs 与持久化文件
bool g_loaded = false;
std::vector<V1Conv> g_convs;

std::string data_file_path() {
    return get_exe_dir() + "\\data\\conversations.json";
}

std::string dump_json(const json& j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

// ---------- JSON 取值小工具 ----------
bool parse_body(const std::string& body, json& out) {
    if (body.empty()) { out = json::object(); return true; }
    try {
        json j = json::parse(body);
        if (!j.is_object()) return false;
        out = std::move(j);
        return true;
    }
    catch (...) {
        return false;
    }
}

std::string jstr(const json& j, const char* key, const std::string& def = "") {
    if (j.contains(key) && j[key].is_string()) return j[key].get<std::string>();
    return def;
}

long long jint64(const json& j, const char* key, long long def = 0) {
    if (j.contains(key) && j[key].is_number()) return j[key].get<long long>();
    return def;
}

bool jbool(const json& j, const char* key, bool def = false) {
    if (j.contains(key) && j[key].is_boolean()) return j[key].get<bool>();
    return def;
}

std::vector<std::string> jstrarr(const json& j, const char* key) {
    std::vector<std::string> out;
    if (!j.contains(key) || !j[key].is_array()) return out;
    for (const auto& v : j[key]) {
        if (v.is_string()) {
            std::string s = v.get<std::string>();
            if (!s.empty()) out.push_back(s);
        }
    }
    return out;
}

void ensure_loaded_locked() {
    if (g_loaded) return;
    g_loaded = true;

    const std::string path = data_file_path();
    std::string text = read_file(path);
    if (text.empty()) return;

    try {
        json j = json::parse(text);
        if (!j.contains("conversations") || !j["conversations"].is_array()) return;
        for (const auto& cj : j["conversations"]) {
            if (!cj.is_object()) continue;
            V1Conv c;
            c.id = jstr(cj, "id");
            if (c.id.empty()) continue;
            c.title = jstr(cj, "title");
            c.character_id = jstr(cj, "character_id");
            c.mode = jstr(cj, "mode", "single");
            c.speak_mode = jstr(cj, "speak_mode", "weighted");
            c.player_role = jstr(cj, "player_role", "admin");
            c.created_at = jint64(cj, "created_at", 0);
            c.last_active_at = jint64(cj, "last_active_at", c.created_at);
            if (cj.contains("members") && cj["members"].is_array()) {
                for (const auto& m : cj["members"]) {
                    if (m.is_string()) c.members.push_back(m.get<std::string>());
                }
            }
            if (cj.contains("messages") && cj["messages"].is_array()) {
                for (const auto& mj : cj["messages"]) {
                    if (!mj.is_object()) continue;
                    V1Msg m;
                    m.seq = (int)jint64(mj, "seq", 0);
                    m.side = jstr(mj, "side", "user");
                    m.text = jstr(mj, "text");
                    m.speaker = jstr(mj, "speaker");
                    m.client_msg_id = jstr(mj, "client_msg_id");
                    m.ts = jint64(mj, "ts", 0);
                    if (m.seq > 0) c.messages.push_back(std::move(m));
                }
                std::sort(c.messages.begin(), c.messages.end(),
                    [](const V1Msg& a, const V1Msg& b) { return a.seq < b.seq; });
            }
            // next_seq：空会话为 0；否则 = 最新消息 seq + 1（前端用 next_seq-1 算消息条数）
            c.next_seq = c.messages.empty() ? 0 : c.messages.back().seq + 1;
            g_convs.push_back(std::move(c));
        }
        std::cout << "[v1] 已加载 " << g_convs.size() << " 个本地会话: " << path << std::endl;
    }
    catch (const std::exception& e) {
        std::cout << "[v1] ⚠️ 会话文件解析失败，按空数据继续: " << e.what() << std::endl;
        g_convs.clear();
    }
}

void save_locked() {
    json root;
    root["version"] = 1;
    json arr = json::array();
    for (const auto& c : g_convs) {
        json cj;
        cj["id"] = c.id;
        cj["title"] = c.title;
        cj["character_id"] = c.character_id;
        cj["mode"] = c.mode;
        cj["speak_mode"] = c.speak_mode;
        cj["player_role"] = c.player_role;
        cj["members"] = c.members;
        cj["next_seq"] = c.next_seq;
        cj["created_at"] = c.created_at;
        cj["last_active_at"] = c.last_active_at;
        json msgs = json::array();
        for (const auto& m : c.messages) {
            json mj;
            mj["seq"] = m.seq;
            mj["side"] = m.side;
            mj["text"] = m.text;
            mj["speaker"] = m.speaker;
            mj["client_msg_id"] = m.client_msg_id;
            mj["ts"] = m.ts;
            msgs.push_back(std::move(mj));
        }
        cj["messages"] = std::move(msgs);
        arr.push_back(std::move(cj));
    }
    root["conversations"] = std::move(arr);
    write_file(data_file_path(), dump_json(root));
}

V1Conv* find_conv_locked(const std::string& id) {
    for (auto& c : g_convs) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

int add_msg_locked(V1Conv& c, const std::string& side, const std::string& text,
    const std::string& speaker, const std::string& client_msg_id) {
    V1Msg m;
    m.seq = (c.next_seq <= 0) ? 1 : c.next_seq;
    c.next_seq = m.seq + 1;
    m.side = side;
    m.text = text;
    m.speaker = speaker;
    m.client_msg_id = client_msg_id;
    m.ts = now_ms();
    const int seq = m.seq;
    c.messages.push_back(std::move(m));
    c.last_active_at = c.messages.back().ts;
    return seq;
}

// 幂等检查：找到 client_msg_id 对应的用户消息以及其后的 assistant 回复
bool find_duplicate_locked(const V1Conv& c, const std::string& cid,
    int& user_seq, bool& has_reply, std::string& reply) {
    if (cid.empty()) return false;
    for (size_t i = 0; i < c.messages.size(); ++i) {
        if (c.messages[i].side != "user" || c.messages[i].client_msg_id != cid) continue;
        user_seq = c.messages[i].seq;
        has_reply = false;
        reply.clear();
        for (size_t k = i + 1; k < c.messages.size(); ++k) {
            if (c.messages[k].side == "assistant") {
                has_reply = true;
                reply = c.messages[k].text;
                break;
            }
        }
        return true;
    }
    return false;
}

// 玩家扮演某个成员时（player_role = 角色中文名），该角色不参与 AI 候选
int replies_in_turn(const V1Conv& c);

std::string player_role_slug(const V1Conv& c) {
    if (c.player_role.empty() || c.player_role == "admin" || c.player_role == "observer") {
        return "";
    }
    return normalize_character(c.player_role);
}

std::vector<std::string> ai_candidates(const V1Conv& c) {
    std::vector<std::string> out;
    const std::string player = player_role_slug(c);
    for (const auto& m : c.members) {
        if (!player.empty() && m == player) continue;
        out.push_back(m);
    }
    if (out.empty()) out = c.members;   // 全员都被玩家扮演时退回全部
    return out;
}

// 群聊：按候选成员顺序轮转选择下一位发言者。
// 优先级：assign_speaker（指定）> mentions（@ 点名）> 轮转。
std::string choose_speaker(const V1Conv& c, const std::string& assign_speaker,
    const std::vector<std::string>& mentions = {}) {
    std::vector<std::string> cands = ai_candidates(c);
    if (cands.empty()) return "";
    if (!assign_speaker.empty()) {
        std::string want = normalize_character(assign_speaker);
        for (const auto& m : cands) {
            if (m == want) return m;
        }
    }
    for (const auto& raw : mentions) {
        std::string want = normalize_character(raw);
        for (const auto& m : cands) {
            if (m == want) return m;
        }
    }
    int reply_count = replies_in_turn(c);
    return cands[(size_t)reply_count % cands.size()];
}

// 当前这一轮（最后一条 user 消息之后）已经由几个角色发言
int replies_in_turn(const V1Conv& c) {
    int n = 0;
    for (auto it = c.messages.rbegin(); it != c.messages.rend(); ++it) {
        if (it->side == "assistant") n++;
        else if (it->side == "user") break;
    }
    return n;
}

// ---------- JSON 输出 ----------
json msg_json(const V1Msg& m) {
    json j;
    j["seq"] = m.seq;
    j["side"] = m.side;
    j["text"] = m.text;
    j["speaker"] = m.speaker;
    j["attachment_url"] = nullptr;
    return j;
}

json conv_json(const V1Conv& c) {
    json j;
    j["id"] = c.id;
    j["title"] = c.title;
    j["mode"] = c.mode;
    j["character_id"] = (c.mode == "group") ? "" : c.character_id;
    j["next_seq"] = c.next_seq;
    j["created_at"] = iso_time(c.created_at);
    j["last_active_at"] = iso_time(c.last_active_at);
    json members = json::array();
    if (c.mode == "group") {
        for (const auto& slug : c.members) {
            std::string n = slug_to_name(slug);
            members.push_back(n.empty() ? slug : n);
        }
        j["speak_mode"] = c.speak_mode;
        j["player_role"] = c.player_role;
    }
    else {
        std::string n = slug_to_name(c.character_id);
        if (!n.empty()) j["character_name"] = n;
    }
    j["members"] = std::move(members);
    return j;
}

// ===================== HTTP 发送 =====================
const char* status_text(int status) {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default:  return "OK";
    }
}

bool sock_send(SOCKET s, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n = send(s, data + off, (int)std::min<size_t>(len - off, 256 * 1024), 0);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

bool sock_send(SOCKET s, const std::string& data) {
    return sock_send(s, data.data(), data.size());
}

const char* kCorsHeaders =
    "Access-Control-Allow-Origin: *\r\n"
    "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
    "Access-Control-Allow-Headers: Content-Type, Authorization\r\n";

void send_response(SOCKET s, int status, const std::string& content_type,
    const std::string& body) {
    std::ostringstream head;
    head << "HTTP/1.1 " << status << " " << status_text(status) << "\r\n";
    head << "Content-Type: " << content_type << "\r\n";
    head << "Content-Length: " << body.size() << "\r\n";
    head << kCorsHeaders;
    head << "Cache-Control: no-store\r\n";
    head << "Connection: close\r\n\r\n";
    std::string h = head.str();
    sock_send(s, h.data(), h.size());
    sock_send(s, body);
}

void send_json(SOCKET s, int status, const json& j) {
    send_response(s, status, "application/json; charset=utf-8", dump_json(j));
}

void send_error(SOCKET s, int status, const std::string& code,
    const std::string& message, const json& details = json::object()) {
    json e;
    e["error"]["code"] = code;
    e["error"]["message"] = message;
    e["error"]["details"] = details;
    send_json(s, status, e);
}

// ---------- SSE ----------
bool sse_headers(SOCKET s) {
    std::string h =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream; charset=utf-8\r\n"
        "Cache-Control: no-cache, no-store\r\n"
        "X-Accel-Buffering: no\r\n";
    h += kCorsHeaders;
    h += "Connection: close\r\n\r\n";
    return sock_send(s, h);
}

bool sse_event(SOCKET s, const std::string& event, const json& data) {
    std::string payload = dump_json(data);
    std::string out;
    out.reserve(64 + payload.size());
    out += "event: ";
    out += event;
    out += "\ndata: ";
    out += payload;
    out += "\n\n";
    return sock_send(s, out);
}

void set_nodelay(SOCKET s) {
    int yes = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&yes, sizeof(yes));
}

// ---------- 请求解析 ----------
struct PathInfo {
    std::string path;
    std::vector<std::string> segs;
    std::map<std::string, std::string> query;
};

std::string url_decode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(in[i + 1]), lo = hex(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out += (in[i] == '+') ? ' ' : in[i];
    }
    return out;
}

PathInfo parse_path(const std::string& raw) {
    PathInfo pi;
    std::string p = raw;
    auto q = p.find('?');
    if (q != std::string::npos) {
        std::string qs = p.substr(q + 1);
        p = p.substr(0, q);
        size_t start = 0;
        while (start <= qs.size()) {
            size_t amp = qs.find('&', start);
            std::string pair = (amp == std::string::npos)
                ? qs.substr(start) : qs.substr(start, amp - start);
            if (!pair.empty()) {
                auto eq = pair.find('=');
                std::string k = url_decode(eq == std::string::npos ? pair : pair.substr(0, eq));
                std::string v = url_decode(eq == std::string::npos ? "" : pair.substr(eq + 1));
                pi.query[k] = v;
            }
            if (amp == std::string::npos) break;
            start = amp + 1;
        }
    }
    pi.path = p;
    size_t i = 0;
    while (i < p.size()) {
        while (i < p.size() && p[i] == '/') i++;
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        if (j > i) pi.segs.push_back(url_decode(p.substr(i, j - i)));
        i = j;
    }
    return pi;
}

// ===================== LLM 提示词 =====================
std::string load_system_prompt(const std::string& base, const std::string& character,
    bool is_group) {
    std::string sys;
    if (!character.empty()) {
        sys = read_file(base + "\\prompts\\" + character + ".md");
    }
    if (sys.empty()) {
        sys = read_file(base + "\\prompts\\_default.txt");
    }
    if (sys.empty()) {
        sys = "你是一个专业的助手。请严格遵守：\n1. 回答简洁明了\n2. 用中文回答";
    }
    std::string rules = read_file(base + "\\prompts\\_rules.txt");
    if (!rules.empty()) {
        sys += "\n\n";
        sys += rules;
    }
    if (is_group) {
        sys += "\n\n[系统特别提示：你现在处于一个多人群聊中。群里有多个角色和用户（User）。\n"
            "1. 请注意查看历史记录，分辨是哪个角色在说话。\n"
            "2. 你的回复请自然地参与讨论，不要长篇大论，像发微信一样简短。\n"
            "3. 请直接输出你的回复内容，不要说“（" + character + "）：”这种前缀，前端会自动加上你的名字。]";
    }
    return sys;
}

std::string character_prompt(const std::string& base, const std::string& slug, bool group) {
    std::string name = slug_to_name(slug);
    if (name.empty()) name = slug;   // 未知角色尝试用 slug 当文件名，找不到会走默认提示词
    return load_system_prompt(base, name, group);
}

// 每条消息请求里与“怎么说话”相关的开关
struct GenOptions {
    bool immersive = true;      // 沉浸式：不写括号动作/神态
    bool think = false;
    bool time_enabled = false;
    std::string local_time;
};

GenOptions options_from_request(const json& req, bool group) {
    GenOptions o;
    // 群聊里角色可以有括号动作（前端气泡支持），单聊按用户设置
    o.immersive = group ? false : jbool(req, "immersive", true);
    o.think = jbool(req, "think", false);
    o.time_enabled = jbool(req, "time_enabled", false);
    o.local_time = jstr(req, "local_time");
    return o;
}

// 后端模式下前端不发角色卡/历史，系统提示词与风格规则必须由后端补齐
std::string style_rules(const GenOptions& o) {
    std::string r;
    if (o.immersive) {
        r += "\n\n[沉浸式对话规则（最高优先级）]\n"
            "只输出角色要说的台词本身。禁止任何括号内的动作、神态、情景、内心描写，"
            "禁止用 *星号* 写旁白，不要替用户说话，也不要加“（角色名）：”这类前缀。";
    }
    else {
        r += "\n\n[回复风格规则（强制）]\n"
            "台词是主体，动作与神态可以写在括号里，但不要整条只有描写。"
            "不要复述对方或自己刚说过的话，不要写成电报体短句，不要在段尾升华，"
            "不要堆砌“空气安静了一瞬”之类的套话。";
    }
    if (o.time_enabled && !o.local_time.empty()) {
        r += "\n\n[时间感知]\n用户的本地时间是：" + o.local_time
            + "。回答时可以自然参考这个时间，但不要机械报时。";
    }
    return r;
}

// 把会话历史拼成 OpenAI chat messages；assistant 消息在群聊里带上 [名字] 前缀
std::string run_llm(const Config& cfg, const V1Conv& conv, const std::string& system_prompt,
    const GenOptions& opt, const StreamDelta& on_delta, std::string& err_out) {
    json msgs = json::array();
    msgs.push_back(json{ {"role", "system"}, {"content", system_prompt + style_rules(opt)} });

    size_t start = conv.messages.size() > (size_t)kHistoryLimit
        ? conv.messages.size() - (size_t)kHistoryLimit : 0;
    for (size_t i = start; i < conv.messages.size(); ++i) {
        const V1Msg& m = conv.messages[i];
        if (m.side != "user" && m.side != "assistant") continue;
        std::string content = m.text;
        if (m.side == "assistant" && conv.mode == "group" && !m.speaker.empty()) {
            content = "[" + m.speaker + "]：" + content;
        }
        msgs.push_back(json{ {"role", m.side == "assistant" ? "assistant" : "user"},
                             {"content", content} });
    }
    if (msgs.size() == 1) {
        msgs.push_back(json{ {"role", "user"}, {"content", "（请继续）"} });
    }
    return call_llm_stream(dump_json(msgs), cfg.api_key, cfg.provider, cfg.base_url,
        cfg.region, cfg.model, on_delta, err_out);
}

bool load_ready_config(Config& cfg) {
    if (!load_config(cfg)) return false;
    return !cfg.api_key.empty();
}

const std::string kNoApiKeyMsg =
    "尚未配置 API Key，请访问 http://127.0.0.1:8000/setup 配置后再试";

// ===================== 各接口实现 =====================

void handle_characters(SOCKET s) {
    json items = json::array();
    for (const auto& c : kChars) {
        json it;
        it["id"] = c.slug;
        it["name"] = c.name;
        it["avatar"] = nullptr;
        it["active_weight"] = 50;
        items.push_back(std::move(it));
    }
    json out;
    out["items"] = std::move(items);
    send_json(s, 200, out);
}

void handle_models(SOCKET s) {
    Config cfg;
    load_config(cfg);   // 没配置也返回清单，前端仅用于展示
    std::vector<std::string> models = get_provider_models(cfg.provider);
    if (!cfg.model.empty()) {
        if (std::find(models.begin(), models.end(), cfg.model) == models.end()) {
            models.insert(models.begin(), cfg.model);
        }
    }
    if (models.empty()) models.push_back("local-model");

    json items = json::array();
    for (const auto& m : models) {
        json it;
        it["id"] = m;
        it["name"] = m;
        items.push_back(std::move(it));
    }
    json out;
    out["items"] = std::move(items);
    out["default"] = models.front();
    send_json(s, 200, out);
}

void handle_conversations_list(SOCKET s) {
    json out;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ensure_loaded_locked();
        std::vector<const V1Conv*> sorted;
        sorted.reserve(g_convs.size());
        for (const auto& c : g_convs) sorted.push_back(&c);
        std::sort(sorted.begin(), sorted.end(), [](const V1Conv* a, const V1Conv* b) {
            return a->last_active_at > b->last_active_at;
            });
        json items = json::array();
        for (const auto* c : sorted) items.push_back(conv_json(*c));
        out["items"] = std::move(items);
    }
    send_json(s, 200, out);
}

void handle_conversations_create(SOCKET s, const std::string& body) {
    json req;
    if (!parse_body(body, req)) {
        send_error(s, 400, "bad_request", "请求体不是合法 JSON");
        return;
    }

    V1Conv c;
    c.id = gen_id("conv");
    c.mode = (jstr(req, "mode", "single") == "group") ? "group" : "single";
    c.title = jstr(req, "title");
    c.created_at = now_ms();
    c.last_active_at = c.created_at;

    if (c.mode == "group") {
        std::vector<std::string> raw = jstrarr(req, "members");
        for (const auto& m : raw) {
            std::string slug = normalize_character(m);
            if (slug.empty()) continue;
            if (std::find(c.members.begin(), c.members.end(), slug) == c.members.end()) {
                c.members.push_back(slug);
            }
        }
        c.speak_mode = jstr(req, "speak_mode", "weighted");
        if (c.speak_mode != "round" && c.speak_mode != "smart"
            && c.speak_mode != "assign" && c.speak_mode != "weighted") {
            c.speak_mode = "weighted";
        }
        c.player_role = jstr(req, "player_role", "admin");
        if (c.title.empty()) {
            for (size_t i = 0; i < c.members.size(); ++i) {
                if (i) c.title += "、";
                std::string n = slug_to_name(c.members[i]);
                c.title += n.empty() ? c.members[i] : n;
            }
            if (c.title.empty()) c.title = "群聊";
        }
        std::cout << "[v1] 新建群聊 " << c.id << " members=" << c.members.size() << std::endl;
    }
    else {
        c.character_id = normalize_character(jstr(req, "character_id",
            jstr(req, "character")));
        if (c.title.empty()) {
            std::string n = slug_to_name(c.character_id);
            c.title = n.empty() ? c.character_id : n;
        }
        std::cout << "[v1] 新建单聊 " << c.id << " character=" << c.character_id << std::endl;
    }

    json out;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ensure_loaded_locked();
        g_convs.push_back(c);
        save_locked();
        out = conv_json(g_convs.back());
    }
    send_json(s, 200, out);
}

void handle_conversation_get(SOCKET s, const std::string& conv_id) {
    bool found = false;
    json out;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ensure_loaded_locked();
        V1Conv* c = find_conv_locked(conv_id);
        if (c) {
            out = conv_json(*c);
            found = true;
        }
    }
    if (!found) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }
    send_json(s, 200, out);
}

void handle_conversation_delete(SOCKET s, const std::string& conv_id) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ensure_loaded_locked();
        auto it = std::remove_if(g_convs.begin(), g_convs.end(),
            [&](const V1Conv& c) { return c.id == conv_id; });
        if (it != g_convs.end()) {
            g_convs.erase(it, g_convs.end());
            save_locked();
        }
    }
    send_json(s, 200, json{ {"ok", true} });
}

void handle_messages_get(SOCKET s, const std::string& conv_id, const PathInfo& pi) {
    int after_seq = 0, limit = 50;
    auto it1 = pi.query.find("after_seq");
    if (it1 != pi.query.end()) {
        try { after_seq = std::stoi(it1->second); } catch (...) {}
    }
    auto it2 = pi.query.find("limit");
    if (it2 != pi.query.end()) {
        try { limit = std::stoi(it2->second); } catch (...) {}
    }
    if (limit < 1) limit = 1;
    if (limit > 500) limit = 500;
    if (after_seq < 0) after_seq = 0;

    bool found = false;
    json out;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ensure_loaded_locked();
        V1Conv* c = find_conv_locked(conv_id);
        if (c) {
            json items = json::array();
            int next_after = after_seq;
            int count = 0;
            for (const auto& m : c->messages) {
                if (m.seq <= after_seq) continue;
                if (count >= limit) break;
                items.push_back(msg_json(m));
                next_after = m.seq;
                count++;
            }
            out["items"] = std::move(items);
            out["next_after_seq"] = next_after;
            found = true;
        }
    }
    if (!found) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }
    send_json(s, 200, out);
}

// 从锁里复制一份会话快照，供耗时的 LLM 调用使用
bool snapshot_conversation(const std::string& conv_id, V1Conv& out) {
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    V1Conv* c = find_conv_locked(conv_id);
    if (!c) return false;
    out = *c;
    return true;
}

// 在同一个锁内完成“幂等检查 + 存入用户消息”，避免并发重复写入。
// regenerate=true 时命中重复不返回 duplicate，而是删掉旧 assistant 回复后重新生成。
// 返回 0=可以继续生成（user_seq 有效），1=重复消息，2=会话不存在。
int add_user_message_dedup(const std::string& conv_id, const std::string& text,
    const std::string& speaker, const std::string& client_msg_id,
    bool regenerate, int& user_seq, bool& has_reply, std::string& duplicate_reply) {
    user_seq = 0;
    has_reply = false;
    duplicate_reply.clear();
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    V1Conv* c = find_conv_locked(conv_id);
    if (!c) return 2;
    if (find_duplicate_locked(*c, client_msg_id, user_seq, has_reply, duplicate_reply)) {
        if (!regenerate) return 1;
        // 重新生成：覆盖该用户消息之后的 assistant 回复
        c->messages.erase(std::remove_if(c->messages.begin(), c->messages.end(),
            [&](const V1Msg& m) { return m.seq > user_seq && m.side == "assistant"; }),
            c->messages.end());
        c->next_seq = c->messages.empty() ? 0 : c->messages.back().seq + 1;
        c->last_active_at = now_ms();
        save_locked();
        return 0;
    }
    if (!text.empty()) {
        user_seq = add_msg_locked(*c, "user", text, speaker, client_msg_id);
        save_locked();
    }
    return 0;
}

int store_assistant_message(const std::string& conv_id, const std::string& text,
    const std::string& speaker) {
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    V1Conv* c = find_conv_locked(conv_id);
    if (!c || text.empty()) return 0;
    int seq = add_msg_locked(*c, "assistant", text, speaker, "");
    save_locked();
    return seq;
}

// ---------- 非流式发消息 ----------
void handle_messages_post(SOCKET s, const std::string& conv_id, const std::string& body) {
    json req;
    if (!parse_body(body, req)) {
        send_error(s, 400, "bad_request", "请求体不是合法 JSON");
        return;
    }
    const std::string cid = jstr(req, "client_msg_id");
    const std::string text = jstr(req, "text");
    const std::string speaker = jstr(req, "speaker");
    const std::string assign_speaker = jstr(req, "assign_speaker");
    const std::vector<std::string> mentions = jstrarr(req, "mentions");
    const bool regenerate = jbool(req, "regenerate", false);
    const bool generate = jbool(req, "generate", true);

    V1Conv conv;
    if (!snapshot_conversation(conv_id, conv)) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }

    // 幂等：相同 client_msg_id 直接复用已有回复
    int user_seq = 0;
    bool has_reply = false;
    std::string duplicate_reply;
    int add_ret = add_user_message_dedup(conv_id, text, speaker, cid, regenerate,
        user_seq, has_reply, duplicate_reply);
    if (add_ret == 2) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }
    if (add_ret == 1) {
        json out;
        out["duplicate"] = true;
        out["seq"] = user_seq;
        out["reply"] = duplicate_reply;
        out["usage"] = json::object();
        out["silent"] = !has_reply;
        out["speaker"] = "";
        send_json(s, 200, out);
        return;
    }

    if (!generate) {
        json out;
        out["reply"] = "";
        out["usage"] = json::object();
        out["seq"] = user_seq;
        out["duplicate"] = false;
        out["silent"] = true;
        out["speaker"] = "";
        send_json(s, 200, out);
        return;
    }

    // 重新取快照：历史里必须包含刚写入的用户消息（regenerate 时旧回复已被移除）
    if (!snapshot_conversation(conv_id, conv)) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }

    Config cfg;
    if (!load_ready_config(cfg)) {
        send_error(s, 502, "no_api_key", kNoApiKeyMsg);
        return;
    }

    const std::string base = get_exe_dir();
    const GenOptions opt = options_from_request(req, conv.mode == "group");
    std::string reply, err, speaker_name;
    if (conv.mode == "group" && !conv.members.empty()) {
        std::string slug = choose_speaker(conv, assign_speaker, mentions);
        if (slug.empty()) {
            json out;
            out["reply"] = "";
            out["usage"] = json::object();
            out["seq"] = user_seq;
            out["duplicate"] = false;
            out["silent"] = true;
            out["speaker"] = "";
            send_json(s, 200, out);
            return;
        }
        speaker_name = slug_to_name(slug);
        if (speaker_name.empty()) speaker_name = slug;
        reply = run_llm(cfg, conv, character_prompt(base, slug, true), opt, nullptr, err);
    }
    else {
        reply = run_llm(cfg, conv, character_prompt(base, conv.character_id, false), opt, nullptr, err);
    }

    if (!err.empty()) {
        send_error(s, 502, "llm_error", err);
        return;
    }
    if (reply.empty()) {
        // 上游返回空内容：200 + 空 reply，前端会提示"回复内容为空"并允许重新生成
        json out;
        out["reply"] = "";
        out["usage"] = json::object();
        out["seq"] = user_seq;
        out["duplicate"] = false;
        out["silent"] = false;
        out["speaker"] = speaker_name;
        send_json(s, 200, out);
        return;
    }

    int reply_seq = store_assistant_message(conv_id, reply, speaker_name);
    json out;
    out["reply"] = reply;
    out["usage"] = json::object();
    out["seq"] = reply_seq;
    out["duplicate"] = false;
    out["silent"] = false;
    out["speaker"] = speaker_name;
    send_json(s, 200, out);
}

// ---------- SSE 流式发消息 ----------
void stream_one_member(SOCKET s, const Config& cfg, const std::string& conv_id,
    const std::string& slug, const GenOptions& opt, bool need_separator, int& last_seq) {
    V1Conv snap;
    if (!snapshot_conversation(conv_id, snap)) return;

    if (need_separator) {
        if (!sse_event(s, "delta", json{ {"text","\n\n"} })) throw std::runtime_error("client disconnected");
    }
    const std::string base = get_exe_dir();
    std::string err;
    auto on_delta = [&](const std::string& piece) {
        if (piece.empty()) return;
        if (!sse_event(s, "delta", json{ {"text", piece} })) {
            throw std::runtime_error("client disconnected");
        }
    };
    std::string reply = run_llm(cfg, snap, character_prompt(base, slug, snap.mode == "group"),
        opt, on_delta, err);
    if (err == "客户端断开") {
        throw std::runtime_error("client disconnected");
    }
    if (!err.empty()) {
        sse_event(s, "error", json{ {"code","llm_error"}, {"message", err} });
        throw std::runtime_error("llm error");
    }
    if (reply.empty()) return;   // 空回复：不落库，交给前端"回复内容为空"提示
    std::string speaker_name;
    if (snap.mode == "group") {
        speaker_name = slug_to_name(slug);
        if (speaker_name.empty()) speaker_name = slug;
    }
    last_seq = store_assistant_message(conv_id, reply, speaker_name);
}

void handle_messages_stream(SOCKET s, const std::string& conv_id, const std::string& body) {
    json req;
    if (!parse_body(body, req)) {
        send_error(s, 400, "bad_request", "请求体不是合法 JSON");
        return;
    }
    const std::string cid = jstr(req, "client_msg_id");
    const std::string text = jstr(req, "text");
    const std::string speaker = jstr(req, "speaker");
    const std::string assign_speaker = jstr(req, "assign_speaker");
    const bool regenerate = jbool(req, "regenerate", false);
    const bool generate = jbool(req, "generate", true);

    V1Conv conv;
    if (!snapshot_conversation(conv_id, conv)) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }

    Config cfg;
    const bool cfg_ok = load_ready_config(cfg);
    if (generate && !cfg_ok) {
        set_nodelay(s);
        sse_headers(s);
        sse_event(s, "error", json{ {"code","no_api_key"}, {"message", kNoApiKeyMsg} });
        return;
    }

    // 幂等 + 写入用户消息；重复提交返回 409，并在 details.seq 里给出用户消息 seq
    int user_seq = 0;
    bool has_reply = false;
    std::string duplicate_reply;
    int add_ret = add_user_message_dedup(conv_id, text, speaker, cid, regenerate,
        user_seq, has_reply, duplicate_reply);
    if (add_ret == 2) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }
    if (add_ret == 1) {
        json details;
        details["seq"] = user_seq;
        if (has_reply) details["reply"] = duplicate_reply;
        send_error(s, 409, "duplicate", "这条消息已提交过", details);
        return;
    }

    set_nodelay(s);
    sse_headers(s);

    const GenOptions opt = options_from_request(req, conv.mode == "group");
    int last_seq = user_seq;
    try {
        if (!generate) {
            // 只存消息、不生成（群聊话题写入等场景）
            sse_event(s, "done", json{ {"reply_seq", last_seq} });
            return;
        }
        if (conv.mode == "group" && !conv.members.empty()) {
            std::vector<std::string> cands = ai_candidates(conv);
            size_t count = std::min<size_t>(cands.size(), (size_t)kMaxMembersPerTurn);
            bool first = true;
            for (size_t i = 0; i < count; ++i) {
                stream_one_member(s, cfg, conv_id, cands[i], opt, !first, last_seq);
                first = false;
            }
        }
        else {
            V1Conv snap;
            if (!snapshot_conversation(conv_id, snap)) {
                sse_event(s, "error", json{ {"code","no_conversation"}, {"message","会话不存在"} });
                return;
            }
            auto on_delta = [&](const std::string& piece) {
                if (piece.empty()) return;
                if (!sse_event(s, "delta", json{ {"text", piece} })) {
                    throw std::runtime_error("client disconnected");
                }
            };
            std::string err;
            std::string reply = run_llm(cfg, snap, character_prompt(get_exe_dir(),
                snap.character_id, false), opt, on_delta, err);
            if (err == "客户端断开") return;
            if (!err.empty()) {
                sse_event(s, "error", json{ {"code","llm_error"}, {"message", err} });
                return;
            }
            if (!reply.empty()) last_seq = store_assistant_message(conv_id, reply, "");
        }
        sse_event(s, "done", json{ {"reply_seq", last_seq} });
    }
    catch (const std::exception& e) {
        if (std::string(e.what()) != "client disconnected") {
            std::cout << "[v1] 流式处理中断: " << e.what() << std::endl;
        }
    }
}

// ---------- 继续生成 ----------
void handle_continue(SOCKET s, const std::string& conv_id, const std::string& body) {
    json req;
    if (!parse_body(body, req)) {
        send_error(s, 400, "bad_request", "请求体不是合法 JSON");
        return;
    }
    V1Conv conv;
    if (!snapshot_conversation(conv_id, conv)) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }
    Config cfg;
    if (!load_ready_config(cfg)) {
        send_error(s, 502, "no_api_key", kNoApiKeyMsg);
        return;
    }

    const std::string base = get_exe_dir();
    const GenOptions opt = options_from_request(req, conv.mode == "group");
    std::string reply, err, speaker_name;
    if (conv.mode == "group" && !conv.members.empty()) {
        std::string slug = choose_speaker(conv, "");
        speaker_name = slug_to_name(slug);
        if (speaker_name.empty()) speaker_name = slug;
        reply = run_llm(cfg, conv, character_prompt(base, slug, true), opt, nullptr, err);
    }
    else {
        reply = run_llm(cfg, conv, character_prompt(base, conv.character_id, false), opt, nullptr, err);
    }
    if (!err.empty()) {
        send_error(s, 502, "llm_error", err);
        return;
    }

    int seq = store_assistant_message(conv_id, reply, speaker_name);
    json out;
    out["reply"] = reply;
    out["usage"] = json::object();
    out["seq"] = seq;
    out["speaker"] = speaker_name;
    send_json(s, 200, out);
}

// ---------- 群聊下一段发言（前端 /next 协议） ----------
void handle_next(SOCKET s, const std::string& conv_id, const std::string& body) {
    json req;
    if (!parse_body(body, req)) {
        send_error(s, 400, "bad_request", "请求体不是合法 JSON");
        return;
    }
    const std::string speaker_hint = jstr(req, "speaker");

    V1Conv conv;
    if (!snapshot_conversation(conv_id, conv)) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }

    const std::vector<std::string> cands = ai_candidates(conv);
    const int done_replies = replies_in_turn(conv);
    // round 模式目标：本轮内每个候选成员各说一句（最多 4 句）
    const int target = (int)std::min<size_t>(cands.size(), (size_t)kMaxMembersPerTurn);
    const bool enough = done_replies >= target;
    if (cands.empty() || enough) {
        json out;
        out["reply"] = "";
        out["speaker"] = "";
        out["done"] = true;
        out["stop_reason"] = "END";
        out["usage"] = json::object();
        send_json(s, 200, out);
        return;
    }

    Config cfg;
    if (!load_ready_config(cfg)) {
        send_error(s, 502, "no_api_key", kNoApiKeyMsg);
        return;
    }
    std::string slug = choose_speaker(conv, speaker_hint);
    std::string speaker_name = slug_to_name(slug);
    if (speaker_name.empty()) speaker_name = slug;
    const GenOptions opt = options_from_request(req, true);
    std::string err;
    std::string reply = run_llm(cfg, conv, character_prompt(get_exe_dir(), slug, true), opt, nullptr, err);
    if (!err.empty()) {
        send_error(s, 502, "llm_error", err);
        return;
    }
    if (reply.empty()) {
        json out;
        out["reply"] = "";
        out["speaker"] = speaker_name;
        out["done"] = true;
        out["stop_reason"] = "END";
        out["usage"] = json::object();
        send_json(s, 200, out);
        return;
    }
    int seq = store_assistant_message(conv_id, reply, speaker_name);
    const bool done = (done_replies + 1 >= target);
    json out;
    out["reply"] = reply;
    out["speaker"] = speaker_name;
    out["done"] = done;
    out["stop_reason"] = done ? "END" : "";
    out["seq"] = seq;
    out["usage"] = json::object();
    send_json(s, 200, out);
}

void handle_suggestions(SOCKET s) {
    // 本地版不做推荐问题：返回空列表，前端会隐藏按钮
    send_json(s, 200, json{ {"suggestions", json::array()} });
}

void handle_owner_data(SOCKET s) {
    int convs = 0, msgs = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ensure_loaded_locked();
        convs = (int)g_convs.size();
        for (const auto& c : g_convs) msgs += (int)c.messages.size();
    }
    json out;
    out["conversations"] = convs;
    out["messages"] = msgs;
    send_json(s, 200, out);
}

void handle_memories_get(SOCKET s) {
    json out;
    out["mode"] = "on";
    out["items"] = json::array();
    out["total"] = 0;
    out["limit"] = 40;
    send_json(s, 200, out);
}

void handle_memories_settings_get(SOCKET s) {
    send_json(s, 200, json{ {"mode","on"} });
}

void handle_memories_settings_put(SOCKET s, const std::string& body) {
    json req;
    parse_body(body, req);
    std::string mode = jstr(req, "mode", "on");
    send_json(s, 200, json{ {"mode", mode == "off" ? "off" : "on"} });
}

// ===================== 路由分发 =====================
bool v1_dispatch(SOCKET s, const std::string& method, const PathInfo& pi,
    const std::string& body) {
    const auto& seg = pi.segs;
    const size_t n = seg.size();

    if (method == "OPTIONS") {
        std::string h = "HTTP/1.1 204 No Content\r\n";
        h += kCorsHeaders;
        h += "Content-Length: 0\r\nConnection: close\r\n\r\n";
        sock_send(s, h);
        return true;
    }

    // /v1/auth/*
    if (n >= 2 && seg[1] == "auth") {
        std::string sub = (n >= 3) ? seg[2] : "";
        if (method == "POST" && sub == "device") {
            json out;
            out["token"] = "local-device-token";
            out["device_id"] = "local-device";
            send_json(s, 200, out);
            return true;
        }
        if (method == "GET" && sub == "me") {
            send_json(s, 200, json{ {"kind","guest"}, {"user", nullptr}, {"devices", json::array()} });
            return true;
        }
        if (method == "POST" && sub == "logout") {
            send_json(s, 200, json{ {"ok", true} });
            return true;
        }
        if (method == "GET" && sub == "owner-data") {
            handle_owner_data(s);
            return true;
        }
        if (method == "POST" && (sub == "login" || sub == "register" || sub == "password")) {
            send_error(s, 501, "account_not_supported", "本地版不支持账号系统，直接使用访客模式即可");
            return true;
        }
    }

    // /v1/characters
    if (n == 2 && seg[1] == "characters" && method == "GET") {
        handle_characters(s);
        return true;
    }
    // /v1/characters/{slug}/weight
    if (n == 4 && seg[1] == "characters" && seg[3] == "weight" && method == "PUT") {
        json req;
        parse_body(body, req);
        int active = (int)jint64(req, "active", 50);
        active = std::max(1, std::min(100, active));
        send_json(s, 200, json{ {"ok", true}, {"active", active} });
        return true;
    }

    // /v1/models
    if (n == 2 && seg[1] == "models" && method == "GET") {
        handle_models(s);
        return true;
    }

    // /v1/meta
    if (n == 2 && seg[1] == "meta" && method == "GET") {
        json caps;
        caps["web_search"] = false;
        caps["memories"] = false;
        caps["groups"] = true;
        caps["streaming"] = true;
        json out;
        out["api"] = "v1";
        out["product"] = "BakerChat Local";
        out["version"] = "1.0.0";
        out["capabilities"] = std::move(caps);
        send_json(s, 200, out);
        return true;
    }

    // /v1/memories*
    if (n >= 2 && seg[1] == "memories") {
        if (n >= 3 && seg[2] == "settings") {
            if (method == "GET") handle_memories_settings_get(s);
            else if (method == "PUT") handle_memories_settings_put(s, body);
            else send_error(s, 405, "method_not_allowed", "不支持的方法");
            return true;
        }
        if (method == "GET") {
            handle_memories_get(s);
            return true;
        }
        if (method == "DELETE") {
            send_json(s, 200, json{ {"ok", true} });
            return true;
        }
        send_json(s, 200, json{ {"ok", true} });
        return true;
    }

    // /v1/conversations...
    if (n >= 2 && seg[1] == "conversations") {
        if (n == 2) {
            if (method == "GET") { handle_conversations_list(s); return true; }
            if (method == "POST") { handle_conversations_create(s, body); return true; }
        }
        if (n == 3) {
            if (method == "GET") { handle_conversation_get(s, seg[2]); return true; }
            if (method == "DELETE") { handle_conversation_delete(s, seg[2]); return true; }
            if (method == "PATCH" || method == "PUT") {
                send_json(s, 200, json{ {"ok", true} });
                return true;
            }
        }
        if (n == 4) {
            const std::string& id = seg[2];
            const std::string& action = seg[3];
            if (action == "messages:stream" && method == "POST") {
                handle_messages_stream(s, id, body);
                return true;
            }
            if (action == "messages") {
                if (method == "GET") { handle_messages_get(s, id, pi); return true; }
                if (method == "POST") { handle_messages_post(s, id, body); return true; }
            }
            if (action == "continue" && method == "POST") {
                handle_continue(s, id, body);
                return true;
            }
            if (action == "next" && method == "POST") {
                handle_next(s, id, body);
                return true;
            }
            if (action == "suggestions" && method == "POST") {
                handle_suggestions(s);
                return true;
            }
        }
    }

    // /v1/suggestions：全局推荐（兼容旧调用）
    if (n == 2 && seg[1] == "suggestions" && method == "POST") {
        handle_suggestions(s);
        return true;
    }

    // /v1/imports：本地版不做服务端历史导入，返回 0 条让前端继续（前端会退化为新建空会话）
    if (n == 2 && seg[1] == "imports") {
        if (method == "POST") {
            send_json(s, 200, json{ {"ok", true}, {"id", "stub"},
                {"conversations", 0}, {"messages", 0} });
        }
        else if (method == "GET") {
            send_json(s, 200, json{ {"items", json::array()} });
        }
        else {
            send_error(s, 405, "method_not_allowed", "不支持的方法");
        }
        return true;
    }

    // /v1/uploads*：取件码功能本地版不支持
    if (n == 2 && seg[1] == "uploads" && method == "POST") {
        send_error(s, 501, "not_implemented", "本地版不支持云端取件码");
        return true;
    }
    if (n == 3 && seg[1] == "uploads" && method == "GET") {
        send_error(s, 404, "bad_claim_code", "取件码无效或已过期");
        return true;
    }
    if (n == 3 && seg[1] == "uploads" && seg[2] == "claim" && method == "POST") {
        send_error(s, 501, "not_implemented", "本地版不支持云端取件码");
        return true;
    }

    // /v1/data/clear：本地版不清理服务端数据，直接返回成功
    if (n == 3 && seg[1] == "data" && seg[2] == "clear" && method == "POST") {
        send_json(s, 200, json{ {"ok", true} });
        return true;
    }

    // /v1/attachments：本地不做真实图片存储，返回一个占位 id
    if (n == 2 && seg[1] == "attachments" && method == "POST") {
        send_json(s, 200, json{ {"id", gen_id("att")}, {"url", ""} });
        return true;
    }

    // /v1/images*（SPEC 中无此接口，保留为宽容空实现）
    if (n >= 2 && seg[1] == "images") {
        if (method == "GET") {
            send_json(s, 200, json{ {"items", json::array()} });
        }
        else {
            send_json(s, 200, json{ {"ok", true}, {"id", gen_id("img")} });
        }
        return true;
    }

    // 未知 /v1 路由
    send_error(s, 404, "not_found", "接口不存在: " + pi.path);
    return true;
}

} // namespace

// ===================== 对外入口 =====================
bool v1_handle(unsigned long long socket_fd, const std::string& method,
    const std::string& raw_path, const std::map<std::string, std::string>& headers,
    const std::string& body) {
    (void)headers;
    PathInfo pi = parse_path(raw_path);
    if (pi.segs.empty() || pi.segs[0] != "v1") return false;

    SOCKET s = (SOCKET)socket_fd;
    try {
        return v1_dispatch(s, method, pi, body);
    }
    catch (const std::exception& e) {
        std::cout << "[v1] ❌ 处理异常: " << e.what() << std::endl;
        send_error(s, 500, "internal_error", e.what());
        return true;
    }
    catch (...) {
        std::cout << "[v1] ❌ 未知异常" << std::endl;
        send_error(s, 500, "internal_error", "服务器内部错误");
        return true;
    }
}
