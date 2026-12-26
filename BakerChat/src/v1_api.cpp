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
#include <functional>
#include <set>
#include <cctype>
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

constexpr int kHistoryLimit = 20;            // 角色回复带的最近消息条数（不要加大）
constexpr int kMaxAiRepliesPerTurn = 6;      // 群聊一轮 AI 发言上限（防前端 200 次 /next 烧 token）
constexpr int kHostWindow = 12;              // 主持人只看最近 12 条消息
constexpr int kHostMsgChars = 120;           // 主持人视角每条消息截断 120 字
constexpr int kHostMaxTokens = 192;          // 主持人 max_tokens（128 时中文 JSON 容易被截断）
constexpr double kHostTemperature = 0.2;     // 主持人 temperature
constexpr size_t kHostPromptLimit = 1450;    // 主持人 system 目标上限（字）
constexpr size_t kHostPromptHardLimit = 1500;
constexpr size_t kMaxImportConversations = 200;   // 单次 imports 会话上限
constexpr size_t kMaxImportMessages = 50000;      // 单次 imports 消息上限
constexpr int kDataVersion = 2;                   // conversations.json schema 版本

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
    { "mimino", "米米诺" }, { "xiaoke", "小刻" }, { "endministrator", "管理员" },
    { "ailisha", "艾莉莎" }, { "minghe", "明河" }, { "puqiena", "噗切娜" },
    { "masachika", "久世政近" }, { "tatsuya", "剑崎统也" }, { "yuki", "周防有希" },
    { "ayano", "君嶋绫乃" }, { "chisaki", "更科茅咲" }, { "maria", "玛利亚" },
    { "claude", "Claude娘" }, { "gpt", "GPT娘" }, { "deepseek", "大肥鱼" },
    { "gemini", "Gemini娘" }, { "kimi", "Kimi娘" }, { "qwen", "通义千问娘" },
    { "qianxuesen", "钱学森" }, { "dengjiaxian", "邓稼先" }, { "yuanlongping", "袁隆平" },
    { "tuyaoyou", "屠呦呦" }, { "lisiguang", "李四光" }, { "huangxuhua", "黄旭华" },
    { "hualuogeng", "华罗庚" }, { "houdebang", "侯德榜" }, { "wangxuan", "王选" },
    { "alaikeliusi", "阿莱克琉斯" },
    { "zhukezhen", "竺可桢" }, { "maoyisheng", "茅以升" }, { "chenjingrun", "陈景润" },
    { "yumin", "于敏" }, { "nanrendong", "南仁东" }, { "huangdanian", "黄大年" },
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
    std::vector<std::string> member_names;  // 可选缓存：成员中文名（响应/迁移用）
    std::string import_key;             // /imports 幂等去重键（不对外）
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

std::string data_dir_path() {
    return get_exe_dir() + "\\data";
}

std::string data_backup_path() {
    return data_dir_path() + "\\conversations.v1.bak.json";
}

// ---------- UTF-8 工具 ----------
// 按码点截断，避免把中文切成半个字节；返回长度不超过 max_chars 个字符。
std::string utf8_truncate(const std::string& s, size_t max_chars,
    const std::string& suffix = "…") {
    size_t count = 0, i = 0;
    while (i < s.size() && count < max_chars) {
        unsigned char c = (unsigned char)s[i];
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) len = s.size() - i;
        i += len;
        count++;
    }
    if (i >= s.size()) return s;
    return s.substr(0, i) + suffix;
}

size_t utf8_length(const std::string& s) {
    size_t count = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) len = 1;
        i += len;
        count++;
    }
    return count;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

std::string trim_ws(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    return s.substr(a, b - a);
}

// 把 UTF-8 路径转成宽字符并移动/重命名文件
bool move_file_utf8(const std::string& from, const std::string& to) {
    auto u2w = [](const std::string& s) -> std::wstring {
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        if (n <= 0) return L"";
        std::wstring w(n - 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
        return w;
    };
    std::wstring wf = u2w(from), wt = u2w(to);
    if (wf.empty() || wt.empty()) return false;
    return MoveFileExW(wf.c_str(), wt.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

std::string local_timestamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[32] = { 0 };
    sprintf_s(buf, "%04d%02d%02d-%02d%02d%02d",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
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

// ---------- schema 归一化 ----------
std::string normalize_side(const std::string& raw) {
    std::string s = lower_ascii(trim_ws(raw));
    if (s == "assistant" || s == "other") return "assistant";
    return "user";   // mine / user / 缺失 / 未知
}

std::string normalize_member_slug(const std::string& raw) {
    std::string s = trim_ws(raw);
    if (s.empty()) return "";
    std::string slug = name_to_slug(s);
    if (!slug.empty()) return slug;
    return s;   // 已是 slug 或未知角色：原样保留，不丢数据
}

// 解析并归一化单个会话；dirty=true 表示字段形状需要迁移/重写。
bool parse_conv_json(const json& cj, V1Conv& c, bool& dirty) {
    if (!cj.is_object()) return false;

    c.id = trim_ws(jstr(cj, "id"));
    if (c.id.empty()) { c.id = gen_id("conv"); dirty = true; }
    c.title = jstr(cj, "title");
    // 单聊 character_id：中文名归一成 slug（前端按 slug 绑定角色）；未知名字原样保留
    const std::string raw_character_id = jstr(cj, "character_id");
    c.character_id = raw_character_id;
    if (!raw_character_id.empty()) {
        const std::string slug = name_to_slug(raw_character_id);
        if (!slug.empty()) {
            c.character_id = slug;
            if (slug != raw_character_id) dirty = true;
        }
    }
    c.speak_mode = jstr(cj, "speak_mode", "weighted");
    c.player_role = jstr(cj, "player_role", "admin");
    c.import_key = jstr(cj, "import_key");
    c.created_at = jint64(cj, "created_at", 0);
    c.last_active_at = jint64(cj, "last_active_at", c.created_at);

    std::string mode = jstr(cj, "mode");
    if (mode == "group") c.mode = "group";
    else if (mode == "single") c.mode = "single";
    else { c.mode.clear(); dirty = true; }

    // members：可能混入中文名，也可能缺失
    std::set<std::string> seen;
    if (cj.contains("members")) {
        if (cj["members"].is_array()) {
            for (const auto& m : cj["members"]) {
                if (!m.is_string()) { dirty = true; continue; }
                std::string raw = m.get<std::string>();
                std::string slug = normalize_member_slug(raw);
                if (slug.empty()) { dirty = true; continue; }
                if (slug != raw) dirty = true;
                if (seen.insert(slug).second) c.members.push_back(slug);
            }
        }
        else {
            dirty = true;
        }
    }
    if (cj.contains("member_names") && cj["member_names"].is_array()) {
        for (const auto& n : cj["member_names"]) {
            if (n.is_string()) c.member_names.push_back(n.get<std::string>());
        }
        if (!c.members.empty() && c.member_names.size() != c.members.size()) dirty = true;
    }
    if (c.members.empty() && !c.member_names.empty()) {
        for (const auto& n : c.member_names) {
            std::string slug = normalize_member_slug(n);
            if (!slug.empty() && seen.insert(slug).second) c.members.push_back(slug);
        }
        dirty = true;
    }
    if (c.member_names.empty()) {
        for (const auto& slug : c.members) {
            std::string n = slug_to_name(slug);
            c.member_names.push_back(n.empty() ? slug : n);
        }
    }

    // messages：side 归一、缺 seq/ts 补齐，绝不丢消息
    const long long base_ts = c.created_at > 0 ? c.created_at : now_ms();
    int running_seq = 0;
    int index = 0;
    if (cj.contains("messages")) {
        if (cj["messages"].is_array()) {
            for (const auto& mj : cj["messages"]) {
                if (!mj.is_object()) { dirty = true; continue; }
                V1Msg m;
                int seq = (int)jint64(mj, "seq", 0);
                if (seq > running_seq) running_seq = seq;
                else { running_seq += 1; seq = running_seq; dirty = true; }
                m.seq = seq;

                std::string raw_side = jstr(mj, "side");
                std::string norm = lower_ascii(trim_ws(raw_side));
                if (norm != "user" && norm != "assistant" && norm != "mine" && norm != "other") dirty = true;
                if (norm == "mine" || norm == "other") dirty = true;
                m.side = normalize_side(raw_side);

                m.text = jstr(mj, "text");
                m.speaker = jstr(mj, "speaker");
                m.client_msg_id = jstr(mj, "client_msg_id");
                m.ts = jint64(mj, "ts", 0);
                if (m.ts <= 0) { m.ts = base_ts + (long long)index * 1000; dirty = true; }
                c.messages.push_back(std::move(m));
                index++;
            }
        }
        else {
            dirty = true;
        }
    }

    // 推断缺失的 mode / title
    if (c.mode.empty()) {
        c.mode = (c.members.size() >= 2) ? "group" : "single";
        dirty = true;
    }
    if (c.mode == "single" && c.members.size() >= 2) { c.mode = "group"; dirty = true; }
    if (c.title.empty()) {
        if (c.mode == "group") {
            for (size_t i = 0; i < c.member_names.size(); ++i) {
                if (i) c.title += "、";
                c.title += c.member_names[i];
            }
        }
        else {
            std::string n = slug_to_name(c.character_id);
            c.title = n.empty() ? c.character_id : n;
        }
        if (c.title.empty()) c.title = "会话";
        dirty = true;
    }

    c.next_seq = c.messages.empty() ? 0 : c.messages.back().seq + 1;
    if (c.last_active_at <= 0) {
        c.last_active_at = c.messages.empty() ? base_ts : c.messages.back().ts;
    }
    if (c.created_at <= 0) c.created_at = base_ts;
    return true;
}

void save_locked();   // 迁移/修复后写回 v2

void ensure_loaded_locked() {
    if (g_loaded) return;
    g_loaded = true;

    const std::string path = data_file_path();
    std::string text = read_file(path);
    if (text.empty()) return;

    json root;
    bool parsed = false;
    try {
        root = json::parse(text);
        parsed = true;
    }
    catch (...) {
        parsed = false;
    }

    json arr = json::array();
    std::string root_key;
    int version = 0;
    if (parsed) {
        if (root.is_array()) {
            arr = root;
            root_key = "array";
        }
        else if (root.is_object()) {
            version = (int)jint64(root, "version", 0);
            for (const char* key : { "conversations", "items", "data" }) {
                if (root.contains(key) && root[key].is_array()) {
                    arr = root[key];
                    root_key = key;
                    break;
                }
            }
        }
    }

    if (root_key.empty()) {
        // 文件损坏：重命名留档，以空库启动（不静默覆盖）
        const std::string corrupt = data_dir_path() + "\\conversations.corrupt-"
            + local_timestamp() + ".json";
        bool moved = move_file_utf8(path, corrupt);
        std::cout << "[v1] ❌ 会话文件损坏（"
            << (parsed ? "根结构无法识别" : "JSON 解析失败")
            << "），已重命名为: " << corrupt
            << (moved ? "" : "（重命名失败，请手工检查）") << std::endl;
        return;
    }

    bool dirty = false;
    try {
        for (const auto& cj : arr) {
            V1Conv c;
            bool d = false;
            if (parse_conv_json(cj, c, d)) {
                if (d) dirty = true;
                g_convs.push_back(std::move(c));
            }
            else {
                dirty = true;   // 非法条目：整体标记迁移，但保留已解析数据
            }
        }
    }
    catch (const std::exception& e) {
        std::cout << "[v1] ⚠️ 加载会话时出现异常（已保留已解析部分）: " << e.what() << std::endl;
        dirty = true;
    }

    size_t total_msgs = 0;
    for (const auto& c : g_convs) total_msgs += c.messages.size();

    const bool need_migrate = dirty || !parsed || root_key != "conversations"
        || version < kDataVersion;
    if (!need_migrate) {
        std::cout << "[v1] 已加载 " << g_convs.size() << " 个会话 / "
            << total_msgs << " 条消息（schema v" << version << "）" << std::endl;
        return;
    }

    // 迁移前先备份 v1 原文件（备份已存在则不覆盖）
    if (read_file(data_backup_path()).empty()) {
        write_file(data_backup_path(), text);
    }
    save_locked();
    std::cout << "[v1] 已完成 schema 迁移 → v" << kDataVersion << "（"
        << g_convs.size() << " 个会话 / " << total_msgs << " 条消息），备份: "
        << data_backup_path() << std::endl;
}

// 写盘前留一份快照：12 个滚动槽位（每 5 分钟一个），约保留最近 1 小时。
// 目的：误删目录 / 写坏文件 / 进程崩溃时，数据仍可找回。
void snapshot_before_save_locked() {
    const std::string path = data_file_path();
    std::string prev = read_file(path);
    if (prev.empty()) return;
    const long long secs = (long long)std::time(nullptr);
    const int slot = (int)((secs / 300) % 12);
    char name[64] = { 0 };
    sprintf_s(name, "\\backups\\conversations-%02d.json", slot);
    write_file(data_dir_path() + name, prev);
}

void save_locked() {
    snapshot_before_save_locked();
    json root;
    root["version"] = kDataVersion;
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
        cj["member_names"] = c.member_names;
        if (!c.import_key.empty()) cj["import_key"] = c.import_key;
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
    return out;   // 全员都被玩家扮演时返回空：/next 直接 done（stop_reason=END）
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
    json member_names = json::array();
    if (c.mode == "group") {
        for (const auto& slug : c.members) {
            std::string n = slug_to_name(slug);
            members.push_back(n.empty() ? slug : n);
        }
        for (const auto& n : c.member_names) member_names.push_back(n);
        if (member_names.empty()) member_names = members;
        j["speak_mode"] = c.speak_mode;
        j["player_role"] = c.player_role;
    }
    else {
        std::string n = slug_to_name(c.character_id);
        if (!n.empty()) j["character_name"] = n;
    }
    j["members"] = std::move(members);
    j["member_names"] = std::move(member_names);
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
            "3. 请直接输出你的回复内容，不要说“（" + character + "）：”这种前缀，前端会自动加上你的名字。\n"
            "4. 你只能看到本群聊内的记录，看不到与其它角色的私聊，也不要假装知道其它会话的内容。]";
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
    ConfigStatus st = ConfigStatus::NoFile;
    if (!load_config_ex(cfg, st)) return false;
    return !cfg.api_key.empty();
}

// 带上具体原因（没文件 / 文件坏了 / 没 Key），方便用户判断是"没配"还是"配了但丢了"
std::string no_key_message() {
    Config tmp;
    ConfigStatus st = ConfigStatus::NoFile;
    load_config_ex(tmp, st);
    return std::string("尚未配置有效的 API Key（settings.dat: ")
        + config_status_name(st) + "），请访问 http://127.0.0.1:8000/setup 配置后再试";
}

// ===================== 群聊主持人（轻量 LLM 判定，省 token） =====================

// 主持人模型：cfg.host_model → 厂商默认模型 → cfg.model（custom 厂商 default_model_for 为空）
std::string host_model_for(const Config& cfg) {
    if (!cfg.host_model.empty()) return cfg.host_model;
    std::string m = default_model_for(cfg.provider);
    if (!m.empty()) return m;
    return cfg.model;
}

// ---------- 主持人提示词用的一句话简介（_bios.json 或从 md 首句派生，内存缓存） ----------
std::mutex g_bios_mu;
std::map<std::string, std::string> g_bios;
bool g_bios_file_loaded = false;

std::string derive_bio_from_md(const std::string& md, const std::string& name) {
    std::istringstream iss(md);
    std::string line;
    bool in_intro = false;
    std::vector<std::string> candidates;
    while (std::getline(iss, line)) {
        std::string t = trim_ws(line);
        if (t.empty()) continue;
        if (t.rfind("##", 0) == 0) {
            if (t.find("页面起始介绍") != std::string::npos) in_intro = true;
            continue;
        }
        if (t[0] == '#') continue;
        bool quote_line = (t[0] == '>');
        if (quote_line) t = trim_ws(t.substr(1));
        // 去掉引号/加粗/列表符号
        while (!t.empty() && (t[0] == '-' || t[0] == '*' || t[0] == '>' || t[0] == ' ')) t.erase(0, 1);
        while (!t.empty()) {
            char c = t.front();
            if (c == '"' || c == '\'' || (unsigned char)c == 0xE2) {   // “ 等 UTF-8 引号另处理
                if (c == '"' || c == '\'') { t.erase(0, 1); continue; }
            }
            break;
        }
        static const char* lead_marks[] = { "“", "「", "『", "*" };
        for (const char* mk : lead_marks) {
            size_t n = strlen(mk);
            if (t.size() >= n && t.compare(0, n, mk) == 0) t = t.substr(n);
        }
        static const char* tail_marks[] = { "”", "」", "』", "*" };
        for (const char* mk : tail_marks) {
            size_t n = strlen(mk);
            if (t.size() >= n && t.compare(t.size() - n, n, mk) == 0) {
                t = t.substr(0, t.size() - n);
            }
        }
        t = trim_ws(t);
        if (utf8_length(t) < 6) continue;
        if (!quote_line && !in_intro) continue;
        candidates.push_back(t);
        if (candidates.size() >= 4) break;
    }
    std::string text = candidates.empty() ? "" : candidates.front();
    if (text.empty()) return name + "是终末地的干员。";
    // 取第一句（中文/英文句号）
    size_t cut = text.size();
    for (const char* term : { "。", "！", "？", "!", "?", "\n" }) {
        size_t p = text.find(term);
        if (p != std::string::npos && p + strlen(term) < cut) cut = p + strlen(term);
    }
    std::string sentence = trim_ws(text.substr(0, cut));
    if (sentence.empty()) sentence = text;
    return utf8_truncate(sentence, 50);
}

std::string bio_for(const std::string& name) {
    {
        std::lock_guard<std::mutex> lk(g_bios_mu);
        if (!g_bios_file_loaded) {
            g_bios_file_loaded = true;
            std::string txt = read_file(get_exe_dir() + "\\prompts\\_bios.json");
            if (!txt.empty()) {
                try {
                    json j = json::parse(txt);
                    if (j.is_object()) {
                        for (auto it = j.begin(); it != j.end(); ++it) {
                            if (it.value().is_string()) {
                                g_bios[it.key()] = trim_ws(it.value().get<std::string>());
                            }
                        }
                    }
                }
                catch (...) { /* 损坏的 _bios.json 忽略，走 md 派生 */ }
            }
        }
        auto it = g_bios.find(name);
        if (it != g_bios.end()) return it->second;
    }
    std::string md = read_file(get_exe_dir() + "\\prompts\\" + name + ".md");
    std::string bio = derive_bio_from_md(md, name);
    std::lock_guard<std::mutex> lk(g_bios_mu);
    auto it = g_bios.find(name);
    if (it != g_bios.end()) return it->second;
    g_bios[name] = bio;
    return bio;
}

// ---------- 主持人 system prompt（<1500 字，只有名字+简介+最近窗口） ----------
std::string build_host_system(const V1Conv& conv, const std::vector<std::string>& cands) {
    std::string member_plain;
    std::string member_lines;
    std::set<std::string> added;
    const int limit = (int)std::min<size_t>(cands.size(), 12);
    for (int i = 0; i < limit; ++i) {
        std::string name = slug_to_name(cands[i]);
        if (name.empty()) name = cands[i];
        if (!added.insert(name).second) continue;
        if (!member_plain.empty()) member_plain += "、";
        member_plain += name;
        member_lines += "- " + name + "：" + utf8_truncate(bio_for(name), 40) + "\n";
    }
    const std::string base =
        "你是群聊主持人，只负责从候选成员中选出下一位发言者。\n"
        "【候选成员】\n成员列表：" + member_plain + "\n" + member_lines;
    const std::string footer =
        "\n【要求】\n"
        "1. 只能从候选成员里选一位；也可以输出 END 表示本轮结束。\n"
        "2. 只输出严格 JSON，不要解释、不要 Markdown：\n"
        "{\"next\":\"角色中文名或END\",\"reason\":\"一句话\",\"search\":false}\n";

    // 最近窗口（最多 12 条，每条最多 120 字；超预算时逐级压缩）
    struct HistLine { std::string who; std::string text; };
    std::vector<HistLine> raw;
    for (size_t i = conv.messages.size(); i-- > 0 && (int)raw.size() < kHostWindow;) {
        const V1Msg& m = conv.messages[i];
        HistLine h;
        if (m.side == "assistant") {
            h.who = m.speaker.empty() ? std::string("角色") : m.speaker;
        }
        else {
            h.who = "用户";
        }
        h.text = m.text;
        raw.push_back(h);
    }
    std::reverse(raw.begin(), raw.end());

    auto compose = [&](int n, int per_chars) -> std::string {
        std::string s = base;
        if (n > 0) {
            s += "【最近消息】\n";
            const size_t start = raw.size() - (size_t)n;
            for (size_t i = start; i < raw.size(); ++i) {
                s += raw[i].who + "：" + utf8_truncate(raw[i].text, (size_t)per_chars) + "\n";
            }
        }
        s += footer;
        return s;
    };

    for (int per = kHostMsgChars; per >= 20; per -= 20) {
        std::string s = compose((int)raw.size(), per);
        if (utf8_length(s) <= kHostPromptLimit) return s;
    }
    for (int n = (int)raw.size() - 1; n >= 0; --n) {
        std::string s = compose(n, 20);
        if (utf8_length(s) <= kHostPromptLimit) return s;
    }
    std::string s = compose(0, 20);
    if (utf8_length(s) > kHostPromptHardLimit) s = utf8_truncate(s, kHostPromptHardLimit, "");
    return s;
}

// ---------- 主持人 JSON 防呆解析 ----------
struct HostDecision {
    enum Kind { Invalid, Next, End } kind = Invalid;
    std::string slug;
    std::string reason;
};

std::string json_string_field(const json& j, const char* key) {
    if (j.contains(key) && j[key].is_string()) return j[key].get<std::string>();
    return "";
}

// 去掉首尾的引号 / 反引号 / 中英文标点：模型常返回「"佩丽卡"。」「佩丽卡。」这类值
std::string strip_wrapping(std::string s) {
    s = trim_ws(s);
    static const char* kAscii = "\"'`,.:;!? ";
    while (!s.empty() && strchr(kAscii, s.front())) s.erase(0, 1);
    while (!s.empty() && strchr(kAscii, s.back())) s.pop_back();
    static const char* kCjk[] = { "。","，","：","；","！","？","“","”","‘","’","（","）","【","】","、","…" };
    bool changed = true;
    while (changed && !s.empty()) {
        changed = false;
        for (const char* p : kCjk) {
            const size_t n = strlen(p);
            if (s.size() >= n && s.compare(0, n, p) == 0) { s.erase(0, n); changed = true; }
            if (s.size() >= n && s.compare(s.size() - n, n, p) == 0) { s.erase(s.size() - n); changed = true; }
        }
    }
    return s;
}

HostDecision parse_host_decision(const std::string& raw, const std::vector<std::string>& cands) {
    HostDecision d;
    std::string s = trim_ws(raw);
    if (s.empty()) return d;

    // 去掉 ```json ... ``` 围栏
    auto fence = s.find("```");
    if (fence != std::string::npos) {
        size_t start = fence + 3;
        std::string lang = lower_ascii(trim_ws(s.substr(start, std::min<size_t>(4, s.size() - start))));
        if (lang == "json") start += 4;
        auto end = s.find("```", start);
        s = (end == std::string::npos) ? s.substr(start) : s.substr(start, end - start);
    }

    // 取第一个 { 到最后一个 }
    auto lb = s.find('{');
    auto rb = s.rfind('}');
    // 没有 JSON 时：模型可能只回了一个名字，直接按名字匹配
    auto try_bare = [&]() -> HostDecision {
        HostDecision b;
        std::string bare = strip_wrapping(s);
        if (bare.empty() || bare.size() > 24) return b;
        const std::string lower_bare = lower_ascii(bare);
        if (lower_bare == "end" || bare == "结束" || bare == "本轮结束") {
            b.kind = HostDecision::End;
            return b;
        }
        for (const auto& cand : cands) {
            std::string name = slug_to_name(cand);
            if ((!name.empty() && bare == name) || bare == cand) {
                b.kind = HostDecision::Next;
                b.slug = cand;
                return b;
            }
        }
        return b;
    };
    if (lb == std::string::npos || rb == std::string::npos || rb < lb) return try_bare();
    std::string payload = s.substr(lb, rb - lb + 1);

    json j;
    try {
        j = json::parse(payload);
    }
    catch (...) {
        return d;
    }
    if (!j.is_object()) return d;

    std::string val;
    for (const char* key : { "next", "speaker", "name", "role" }) {
        val = strip_wrapping(json_string_field(j, key));
        if (!val.empty()) break;
    }
    if (val.empty()) return try_bare();

    const std::string lower = lower_ascii(val);
    if (lower == "end" || val == "结束" || val == "本轮结束" || val == "无" || val == "none") {
        d.kind = HostDecision::End;
        return d;
    }
    // 1) 精确匹配中文名 / slug
    for (const auto& cand : cands) {
        std::string name = slug_to_name(cand);
        if ((!name.empty() && val == name) || val == cand) {
            d.kind = HostDecision::Next;
            d.slug = cand;
            return d;
        }
    }
    // 2) 唯一子串匹配（如 "余烬（铁誓军）"）
    std::string found;
    int count = 0;
    for (const auto& cand : cands) {
        std::string name = slug_to_name(cand);
        if (name.empty()) name = cand;
        if (name.find(val) != std::string::npos || val.find(name) != std::string::npos) {
            found = cand;
            count++;
        }
    }
    if (count == 1) {
        d.kind = HostDecision::Next;
        d.slug = found;
        return d;
    }

    // 3) 兜底：整段文本就是一个名字
    return try_bare();
}

// ---------- 主持人调用 ----------
HostDecision call_host_judge(const Config& cfg, const V1Conv& conv,
    const std::vector<std::string>& cands, std::string& err_out) {
    err_out.clear();
    const std::string model = host_model_for(cfg);
    if (model.empty()) {
        err_out = "未配置主持人模型";
        return HostDecision();
    }
    json msgs = json::array();
    msgs.push_back(json{ {"role", "system"}, {"content", build_host_system(conv, cands)} });
    msgs.push_back(json{ {"role", "user"}, {"content", "请判断下一位发言者，只输出 JSON。"} });
    std::string raw = call_llm_opts(dump_json(msgs), cfg.api_key, cfg.provider,
        cfg.base_url, cfg.region, model, kHostMaxTokens, kHostTemperature, err_out);
    if (!err_out.empty()) return HostDecision();
    HostDecision d = parse_host_decision(raw, cands);
    if (d.kind == HostDecision::Invalid) {
        err_out = "主持人返回无效判定";
        // 打出原始返回，便于判断是模型不听话还是解析没覆盖到
        std::string shown = raw.size() > 200 ? raw.substr(0, 200) + "…" : raw;
        std::cout << "[v1] 主持人原始返回(" << raw.size() << "B): " << shown << std::endl;
    }
    return d;
}

// ---------- 每轮主持人熔断（只在内存里，不落盘） ----------
std::mutex g_host_mu;
std::map<std::string, long long> g_host_failed_turn;   // conv_id → 本轮 user 消息 seq

long long current_turn_seq(const V1Conv& c) {
    for (auto it = c.messages.rbegin(); it != c.messages.rend(); ++it) {
        if (it->side == "user") return it->seq;
    }
    return 0;
}

bool host_circuit_open(const std::string& conv_id, long long turn) {
    std::lock_guard<std::mutex> lk(g_host_mu);
    auto it = g_host_failed_turn.find(conv_id);
    if (it == g_host_failed_turn.end()) return false;
    if (it->second != turn) {
        g_host_failed_turn.erase(it);   // 新的一轮，复位熔断
        return false;
    }
    return true;
}

void host_mark_failed(const std::string& conv_id, long long turn) {
    std::lock_guard<std::mutex> lk(g_host_mu);
    g_host_failed_turn[conv_id] = turn;
}

// ---------- 轮转回退（跳过上一位发言者） ----------
std::string rotate_speaker(const V1Conv& c, const std::vector<std::string>& cands) {
    if (cands.empty()) return "";
    if (cands.size() == 1) return cands[0];
    std::string last;
    for (auto it = c.messages.rbegin(); it != c.messages.rend(); ++it) {
        if (it->side != "assistant" || it->speaker.empty()) continue;
        last = normalize_character(it->speaker);
        break;
    }
    if (last.empty()) return cands.front();
    auto pos = std::find(cands.begin(), cands.end(), last);
    if (pos == cands.end()) return cands.front();
    const size_t idx = (size_t)(pos - cands.begin());
    return cands[(idx + 1) % cands.size()];
}

// ===================== multipart / imports 解析 =====================
struct MultipartPart {
    std::string name;
    std::string filename;
    std::string content;
};

std::vector<MultipartPart> parse_multipart(const std::string& content_type,
    const std::string& body) {
    std::vector<MultipartPart> parts;
    const std::string ct_lower = lower_ascii(content_type);
    auto bpos = ct_lower.find("boundary=");
    if (bpos == std::string::npos) return parts;
    std::string boundary = trim_ws(content_type.substr(bpos + 9));
    if (!boundary.empty() && boundary.front() == '"') {
        auto e = boundary.find('"', 1);
        boundary = boundary.substr(1, e == std::string::npos ? std::string::npos : e - 1);
    }
    if (boundary.empty()) return parts;

    const std::string delim = "--" + boundary;
    size_t cursor = body.find(delim);
    while (cursor != std::string::npos) {
        size_t p = cursor + delim.size();
        if (p + 2 <= body.size() && body.compare(p, 2, "--") == 0) break;   // 结束 boundary
        if (p + 2 <= body.size() && body.compare(p, 2, "\r\n") == 0) p += 2;
        else if (p < body.size() && body[p] == '\n') p += 1;

        size_t hdr_end = body.find("\r\n\r\n", p);
        size_t sep_len = 4;
        if (hdr_end == std::string::npos) {
            hdr_end = body.find("\n\n", p);
            sep_len = 2;
        }
        if (hdr_end == std::string::npos) break;
        const size_t content_start = hdr_end + sep_len;
        size_t next = body.find("\r\n" + delim, content_start);
        const size_t content_end = (next == std::string::npos) ? body.size() : next;

        MultipartPart part;
        part.content = body.substr(content_start, content_end - content_start);
        std::string hdr = body.substr(p, hdr_end - p);
        std::string hdr_l = lower_ascii(hdr);
        auto np = hdr_l.find("name=\"");
        if (np != std::string::npos) {
            auto e = hdr.find('"', np + 6);
            if (e != std::string::npos) part.name = hdr.substr(np + 6, e - (np + 6));
        }
        auto fp = hdr_l.find("filename=\"");
        if (fp != std::string::npos) {
            auto e = hdr.find('"', fp + 10);
            if (e != std::string::npos) part.filename = hdr.substr(fp + 10, e - (fp + 10));
        }
        parts.push_back(std::move(part));
        cursor = (next == std::string::npos) ? std::string::npos : next + 2;
    }
    return parts;
}

std::string header_value(const std::map<std::string, std::string>& headers,
    const std::string& key) {
    auto it = headers.find(lower_ascii(key));
    return it == headers.end() ? "" : it->second;
}

struct ImportMsg {
    std::string side;      // user / assistant
    std::string text;
    std::string speaker;
};

struct ImportedConv {
    std::string kind;      // single / group
    std::string name;      // 角色名 / 群名
    std::string slug;      // 单聊角色 slug
    std::vector<std::string> member_slugs;
    std::vector<std::string> member_names;
    std::vector<ImportMsg> messages;
};

void collect_import_convs(const json& pkg, std::vector<ImportedConv>& out) {
    if (!pkg.is_object() || !pkg.contains("cards") || !pkg["cards"].is_array()) return;
    for (const auto& card : pkg["cards"]) {
        if (!card.is_object()) continue;

        std::vector<std::string> member_names;
        std::vector<std::string> member_slugs;
        if (card.contains("members") && card["members"].is_array()) {
            for (const auto& m : card["members"]) {
                if (!m.is_string()) continue;
                std::string raw = trim_ws(m.get<std::string>());
                if (raw.empty()) continue;
                std::string slug = normalize_member_slug(raw);
                if (!slug.empty() && std::find(member_slugs.begin(), member_slugs.end(), slug)
                    == member_slugs.end()) {
                    member_slugs.push_back(slug);
                    std::string n = slug_to_name(slug);
                    member_names.push_back(n.empty() ? raw : n);
                }
            }
        }
        const bool group = member_slugs.size() >= 2;

        if (!card.contains("conversations") || !card["conversations"].is_array()) continue;
        for (const auto& cv : card["conversations"]) {
            if (!cv.is_object()) continue;
            ImportedConv ic;
            ic.kind = group ? "group" : "single";
            std::string cname = trim_ws(jstr(cv, "name"));
            ic.name = cname;
            if (group) {
                ic.member_slugs = member_slugs;
                ic.member_names = member_names;
                if (ic.name.empty()) {
                    for (size_t i = 0; i < member_names.size(); ++i) {
                        if (i) ic.name += "、";
                        ic.name += member_names[i];
                    }
                }
            }
            else {
                ic.slug = normalize_member_slug(cname);
                if (ic.slug.empty()) ic.slug = cname;
                if (ic.slug.empty()) continue;
            }
            if (!cv.contains("messages") || !cv["messages"].is_array()) continue;
            for (const auto& mj : cv["messages"]) {
                if (!mj.is_object()) continue;
                ImportMsg im;
                im.side = normalize_side(jstr(mj, "side"));
                im.text = jstr(mj, "text");
                im.speaker = jstr(mj, "speaker");
                if (im.speaker.empty()) im.speaker = jstr(mj, "speakerName");
                if (im.text.empty() && !jstr(mj, "image").empty()) im.text = "[图片]";
                if (im.text.empty()) continue;
                ic.messages.push_back(std::move(im));
            }
            // 保留没有消息的会话：后续按"是否已存在"计入 matched，
            // 前端把 conversations==0 当作播种失败会反复重建会话
            out.push_back(std::move(ic));
        }
    }
}

std::string import_key_for(const ImportedConv& ic) {
    std::string base = ic.kind + "|";
    if (ic.kind == "group") {
        std::vector<std::string> sorted = ic.member_slugs;
        std::sort(sorted.begin(), sorted.end());
        for (const auto& s : sorted) base += s + ",";
        base += "|" + ic.name;
    }
    else {
        base += ic.slug;
    }
    base += "|" + std::to_string(ic.messages.size());
    if (!ic.messages.empty()) {
        base += "|" + ic.messages.front().text + "|" + ic.messages.back().text;
    }
    std::hash<std::string> hasher;
    char buf[32] = { 0 };
    sprintf_s(buf, "%016llx", (unsigned long long)hasher(base));
    return buf;
}

// 已导入过的 key 存在 data/imports.json，跨会话/重启保持幂等
std::set<std::string> g_import_keys;
bool g_import_keys_loaded = false;

void ensure_import_keys_locked() {
    if (g_import_keys_loaded) return;
    g_import_keys_loaded = true;
    std::string txt = read_file(data_dir_path() + "\\imports.json");
    if (txt.empty()) return;
    try {
        json j = json::parse(txt);
        if (j.is_object() && j.contains("keys") && j["keys"].is_array()) {
            for (const auto& k : j["keys"]) {
                if (k.is_string()) g_import_keys.insert(k.get<std::string>());
            }
        }
    }
    catch (...) { /* 损坏忽略 */ }
}

void save_import_keys_locked() {
    json j;
    j["keys"] = json::array();
    for (const auto& k : g_import_keys) j["keys"].push_back(k);
    write_file(data_dir_path() + "\\imports.json", dump_json(j));
}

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
                std::string n = slug_to_name(slug);
                c.member_names.push_back(n.empty() ? slug : n);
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
        send_error(s, 502, "no_api_key", no_key_message());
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
// 生成一位角色的回复并写入 SSE delta。返回累计的完整回复（空串表示上游空回复/断开）。
std::string stream_one_member(SOCKET s, const Config& cfg, const std::string& conv_id,
    const std::string& slug, const GenOptions& opt, int& last_seq) {
    V1Conv snap;
    if (!snapshot_conversation(conv_id, snap)) return "";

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
    if (reply.empty()) return "";   // 空回复：不落库，交给前端"回复内容为空"提示
    std::string speaker_name;
    if (snap.mode == "group") {
        speaker_name = slug_to_name(slug);
        if (speaker_name.empty()) speaker_name = slug;
    }
    last_seq = store_assistant_message(conv_id, reply, speaker_name);
    return reply;
}

void send_stream_done(SOCKET s, const std::string& reply, const std::string& speaker,
    int seq, bool done, bool silent, const std::string& stop_reason = "") {
    json out;
    out["reply"] = reply;
    out["speaker"] = speaker;
    out["done"] = done;
    out["silent"] = silent;
    out["seq"] = seq;
    out["reply_seq"] = seq;
    out["stop_reason"] = stop_reason;
    out["usage"] = json::object();
    sse_event(s, "done", out);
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
    const std::vector<std::string> mentions = jstrarr(req, "mentions");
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
        sse_event(s, "error", json{ {"code","no_api_key"}, {"message", no_key_message()} });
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

    // 重新取快照（历史里应包含刚写入的用户消息）
    if (!snapshot_conversation(conv_id, conv)) {
        send_stream_done(s, "", "", user_seq, true, true, "END");
        return;
    }
    const GenOptions opt = options_from_request(req, conv.mode == "group");
    int last_seq = user_seq;
    try {
        if (!generate) {
            // 只存消息、不生成（群聊话题写入等场景）
            send_stream_done(s, "", "", last_seq, true, true, "END");
            return;
        }
        if (conv.mode == "group" && !conv.members.empty()) {
            // 新版前端每次请求只生成一位角色，再由前端循环调用 /next:stream；
            // 一轮总发言数由后端上限控制，done=true 时前端停止本轮。
            std::vector<std::string> cands = ai_candidates(conv);
            if (cands.empty()) {
                send_stream_done(s, "", "", last_seq, true, true, "END");
                return;
            }
            std::string slug = choose_speaker(conv, assign_speaker, mentions);
            if (slug.empty()) {
                send_stream_done(s, "", "", last_seq, true, true, "END");
                return;
            }
            std::string speaker_name = slug_to_name(slug);
            if (speaker_name.empty()) speaker_name = slug;
            std::string reply = stream_one_member(s, cfg, conv_id, slug, opt, last_seq);
            V1Conv after;
            int replies = 0;
            if (snapshot_conversation(conv_id, after)) replies = replies_in_turn(after);
            const int target = (int)std::min<size_t>(cands.size(), (size_t)kMaxAiRepliesPerTurn);
            const bool done = (replies >= target) || reply.empty();
            send_stream_done(s, reply, reply.empty() ? "" : speaker_name, last_seq, done,
                reply.empty(), done ? "END" : "");
        }
        else {
            auto on_delta = [&](const std::string& piece) {
                if (piece.empty()) return;
                if (!sse_event(s, "delta", json{ {"text", piece} })) {
                    throw std::runtime_error("client disconnected");
                }
            };
            std::string err;
            std::string reply = run_llm(cfg, conv, character_prompt(get_exe_dir(),
                conv.character_id, false), opt, on_delta, err);
            if (err == "客户端断开") return;
            if (!err.empty()) {
                sse_event(s, "error", json{ {"code","llm_error"}, {"message", err} });
                return;
            }
            if (!reply.empty()) last_seq = store_assistant_message(conv_id, reply, "");
            send_stream_done(s, reply, "", last_seq, true, reply.empty(), "END");
        }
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
        send_error(s, 502, "no_api_key", no_key_message());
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
void send_next_end(SOCKET s, const std::string& host_mode) {
    json out;
    out["reply"] = "";
    out["speaker"] = "";
    out["done"] = true;
    out["stop_reason"] = "END";
    out["usage"] = json::object();
    out["host_mode"] = host_mode;   // 调试字段，前端忽略
    send_json(s, 200, out);
}

void handle_next(SOCKET s, const std::string& conv_id, const std::string& body) {
    json req;
    if (!parse_body(body, req)) {
        send_error(s, 400, "bad_request", "请求体不是合法 JSON");
        return;
    }
    const std::string speaker_hint = jstr(req, "speaker");
    const std::string assign_hint = jstr(req, "assign_speaker");
    const std::vector<std::string> mentions = jstrarr(req, "mentions");

    V1Conv conv;
    if (!snapshot_conversation(conv_id, conv)) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }

    const std::vector<std::string> cands = ai_candidates(conv);
    if (cands.empty()) {
        send_next_end(s, "no_candidates");
        return;
    }
    const int done_replies = replies_in_turn(conv);
    const int target = (int)std::min<size_t>(cands.size(), (size_t)kMaxAiRepliesPerTurn);
    if (done_replies >= target) {
        send_next_end(s, "cap");
        return;
    }

    // 把请求里的名字/slug 解析成候选 slug
    auto find_cand = [&](const std::string& raw) -> std::string {
        const std::string t = trim_ws(raw);
        if (t.empty()) return "";
        const std::string want = normalize_character(t);
        for (const auto& c : cands) if (c == want) return c;
        for (const auto& c : cands) {
            std::string n = slug_to_name(c);
            if (!n.empty() && n == t) return c;
        }
        return "";
    };

    // ---- 省 token 的多层回退：assign → mentions → 单候选，均不调主持人 ----
    std::string chosen;
    std::string host_mode;
    std::string v = find_cand(assign_hint);
    if (v.empty()) v = find_cand(speaker_hint);   // assign 模式前端把 speaker 传成 slug
    if (!v.empty()) {
        chosen = v;
        host_mode = "assign";
    }
    if (chosen.empty()) {
        for (const auto& m : mentions) {
            v = find_cand(m);
            if (!v.empty()) { chosen = v; host_mode = "mentions"; break; }
        }
    }
    if (chosen.empty() && cands.size() == 1) {
        chosen = cands[0];
        host_mode = "single";
    }

    Config cfg;
    if (!load_ready_config(cfg)) {
        send_error(s, 502, "no_api_key", no_key_message());
        return;
    }

    // ---- 主持人判定（仅 smart / weighted / 未指定模式；round 保持顺序轮转） ----
    if (chosen.empty()) {
        const long long turn = current_turn_seq(conv);
        const bool use_host = (conv.speak_mode == "smart" || conv.speak_mode == "weighted"
            || conv.speak_mode.empty());
        if (use_host) {
            if (host_circuit_open(conv.id, turn)) {
                chosen = rotate_speaker(conv, cands);
                host_mode = "rotate_circuit";
            }
            else {
                std::string host_err;
                HostDecision d = call_host_judge(cfg, conv, cands, host_err);
                if (d.kind == HostDecision::Next && !d.slug.empty()) {
                    chosen = d.slug;
                    host_mode = "llm";
                }
                else if (d.kind == HostDecision::End) {
                    send_next_end(s, "llm_end");
                    return;
                }
                else {
                    std::cout << "[v1] 主持人判定失败，回退轮转: " << host_err << std::endl;
                    host_mark_failed(conv.id, turn);   // 本轮后续 /next 直接轮转
                    chosen = rotate_speaker(conv, cands);
                    host_mode = "rotate_fallback";
                }
            }
        }
        else {
            chosen = rotate_speaker(conv, cands);
            host_mode = "rotate";
        }
        if (chosen.empty()) {
            send_next_end(s, "rotate_empty");
            return;
        }
    }

    // ---- 生成该角色回复 ----
    std::string speaker_name = slug_to_name(chosen);
    if (speaker_name.empty()) speaker_name = chosen;
    const GenOptions opt = options_from_request(req, true);
    std::string err;
    std::string reply = run_llm(cfg, conv, character_prompt(get_exe_dir(), chosen, true),
        opt, nullptr, err);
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
        out["host_mode"] = host_mode + "_empty";
        send_json(s, 200, out);
        return;
    }

    const int seq = store_assistant_message(conv_id, reply, speaker_name);
    const bool done = (done_replies + 1 >= target);
    json out;
    out["reply"] = reply;
    out["speaker"] = speaker_name;
    out["done"] = done;
    out["stop_reason"] = done ? "END" : "";
    out["seq"] = seq;
    out["usage"] = json::object();
    out["host_mode"] = host_mode;
    send_json(s, 200, out);
}

// ---------- 群聊下一位发言（SSE 版：/next:stream） ----------
void handle_next_stream(SOCKET s, const std::string& conv_id, const std::string& body) {
    json req;
    if (!parse_body(body, req)) {
        send_error(s, 400, "bad_request", "请求体不是合法 JSON");
        return;
    }
    const std::string speaker_hint = jstr(req, "speaker");
    const std::string assign_hint = jstr(req, "assign_speaker");
    const std::vector<std::string> mentions = jstrarr(req, "mentions");

    V1Conv conv;
    if (!snapshot_conversation(conv_id, conv)) {
        send_error(s, 404, "no_conversation", "会话不存在");
        return;
    }
    const std::vector<std::string> cands = ai_candidates(conv);
    if (cands.empty()) {
        send_next_end(s, "no_candidates");
        return;
    }
    const int done_replies = replies_in_turn(conv);
    const int target = (int)std::min<size_t>(cands.size(), (size_t)kMaxAiRepliesPerTurn);
    if (done_replies >= target) {
        send_next_end(s, "cap");
        return;
    }

    auto find_cand = [&](const std::string& raw) -> std::string {
        const std::string t = trim_ws(raw);
        if (t.empty()) return "";
        const std::string want = normalize_character(t);
        for (const auto& c : cands) if (c == want) return c;
        for (const auto& c : cands) {
            std::string n = slug_to_name(c);
            if (!n.empty() && n == t) return c;
        }
        return "";
    };

    std::string chosen;
    std::string host_mode;
    std::string v = find_cand(assign_hint);
    if (v.empty()) v = find_cand(speaker_hint);
    if (!v.empty()) {
        chosen = v;
        host_mode = "assign";
    }
    if (chosen.empty()) {
        for (const auto& m : mentions) {
            v = find_cand(m);
            if (!v.empty()) { chosen = v; host_mode = "mentions"; break; }
        }
    }
    if (chosen.empty() && cands.size() == 1) {
        chosen = cands[0];
        host_mode = "single";
    }

    Config cfg;
    if (!load_ready_config(cfg)) {
        send_error(s, 502, "no_api_key", no_key_message());
        return;
    }

    if (chosen.empty()) {
        const long long turn = current_turn_seq(conv);
        const bool use_host = (conv.speak_mode == "smart" || conv.speak_mode == "weighted"
            || conv.speak_mode.empty());
        if (use_host) {
            if (host_circuit_open(conv.id, turn)) {
                chosen = rotate_speaker(conv, cands);
                host_mode = "rotate_circuit";
            }
            else {
                std::string host_err;
                HostDecision d = call_host_judge(cfg, conv, cands, host_err);
                if (d.kind == HostDecision::Next && !d.slug.empty()) {
                    chosen = d.slug;
                    host_mode = "llm";
                }
                else if (d.kind == HostDecision::End) {
                    send_next_end(s, "llm_end");
                    return;
                }
                else {
                    std::cout << "[v1] 主持人判定失败，回退轮转: " << host_err << std::endl;
                    host_mark_failed(conv.id, turn);
                    chosen = rotate_speaker(conv, cands);
                    host_mode = "rotate_fallback";
                }
            }
        }
        else {
            chosen = rotate_speaker(conv, cands);
            host_mode = "rotate";
        }
        if (chosen.empty()) {
            send_next_end(s, "rotate_empty");
            return;
        }
    }

    std::string speaker_name = slug_to_name(chosen);
    if (speaker_name.empty()) speaker_name = chosen;
    const GenOptions opt = options_from_request(req, true);

    set_nodelay(s);
    sse_headers(s);
    int last_seq = 0;
    std::string reply;
    try {
        reply = stream_one_member(s, cfg, conv_id, chosen, opt, last_seq);
    }
    catch (const std::exception& e) {
        if (std::string(e.what()) != "client disconnected") {
            std::cout << "[v1] /next:stream 中断: " << e.what() << std::endl;
        }
        return;
    }
    const bool empty = reply.empty();
    const bool done = (done_replies + 1 >= target) || empty;
    send_stream_done(s, reply, empty ? "" : speaker_name, last_seq, done, empty,
        done ? "END" : "");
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

// ---------- /v1/imports 真实导入（multipart） ----------
void handle_imports_post(SOCKET s, const std::map<std::string, std::string>& headers,
    const std::string& body) {
    const std::string ct = header_value(headers, "content-type");
    if (lower_ascii(ct).find("multipart/form-data") == std::string::npos) {
        send_error(s, 400, "bad_request", "imports 需要 multipart/form-data");
        return;
    }
    const std::vector<MultipartPart> parts = parse_multipart(ct, body);
    std::string file_content;
    for (const auto& p : parts) {
        if (p.name == "file" || (!p.filename.empty() && p.name.empty())) {
            file_content = p.content;
            break;
        }
    }
    if (file_content.empty()) {
        send_error(s, 400, "bad_import", "multipart 里缺少 file 字段");
        return;
    }

    json pkg;
    try {
        pkg = json::parse(file_content);
    }
    catch (...) {
        send_error(s, 400, "bad_import", "导入文件不是合法 JSON");
        return;
    }

    std::vector<ImportedConv> imported;
    collect_import_convs(pkg, imported);
    if (imported.empty()) {
        send_json(s, 200, json{ {"ok", true}, {"conversations", 0},
            {"imported", 0}, {"matched", 0}, {"duplicate", false},
            {"messages", 0}, {"truncated", false} });
        return;
    }

    size_t imported_convs = 0;
    size_t matched_convs = 0;   // 命中的既有会话（重复导入 / 空消息）
    size_t imported_msgs = 0;
    bool truncated = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ensure_loaded_locked();
        ensure_import_keys_locked();

        const size_t conv_budget = std::min(imported.size(), kMaxImportConversations);
        if (imported.size() > conv_budget) truncated = true;

        // 按身份找已有会话（群：成员集合一致；单聊：角色 slug 一致）
        auto find_target = [&](const ImportedConv& ic) -> V1Conv* {
            if (ic.kind == "group") {
                std::set<std::string> want(ic.member_slugs.begin(), ic.member_slugs.end());
                V1Conv* fallback = nullptr;
                for (auto& c : g_convs) {
                    if (c.mode != "group" || c.members.size() != ic.member_slugs.size()) continue;
                    bool same = true;
                    for (const auto& m : c.members) {
                        if (!want.count(m)) { same = false; break; }
                    }
                    if (!same) continue;
                    if (c.title == ic.name) return &c;
                    if (!fallback) fallback = &c;
                }
                return fallback;
            }
            for (auto& c : g_convs) {
                if (c.mode == "single" && c.character_id == ic.slug) return &c;
            }
            return nullptr;
        };

        for (size_t i = 0; i < conv_budget; ++i) {
            if (imported_msgs >= kMaxImportMessages) { truncated = true; break; }
            const ImportedConv& ic = imported[i];
            const std::string key = import_key_for(ic);
            V1Conv* target = find_target(ic);

            // 已经导入过：返回"已存在"而不是 0。
            // 前端把 conversations==0 视为播种失败，会重新建会话，导致群聊被反复创建。
            if (g_import_keys.count(key)) { matched_convs++; continue; }

            // 没有消息的会话：后端已有同身份会话就算命中，避免前端反复重试
            if (ic.messages.empty()) {
                if (target) matched_convs++;
                continue;
            }

            bool created_now = false;
            if (!target) {
                V1Conv nc;
                nc.id = gen_id("conv");
                nc.mode = ic.kind;
                nc.created_at = nc.last_active_at = now_ms();
                if (ic.kind == "group") {
                    nc.members = ic.member_slugs;
                    nc.member_names = ic.member_names;
                    nc.title = ic.name.empty() ? "群聊" : ic.name;
                    nc.speak_mode = "weighted";
                    nc.player_role = "admin";
                }
                else {
                    nc.character_id = ic.slug;
                    std::string n = slug_to_name(ic.slug);
                    nc.title = ic.name.empty() ? (n.empty() ? ic.slug : n) : ic.name;
                }
                g_convs.push_back(std::move(nc));
                target = &g_convs.back();
                created_now = true;
            }

            const size_t remaining = kMaxImportMessages - imported_msgs;
            size_t added = 0;
            for (const auto& m : ic.messages) {
                if (added >= remaining) { truncated = true; break; }
                std::string speaker = m.speaker;
                if (target->mode == "group" && speaker.empty() && m.side == "assistant") {
                    speaker = ic.name;
                }
                add_msg_locked(*target, m.side, m.text, speaker, "");
                added++;
                imported_msgs++;
            }
            if (added == 0) {
                if (created_now) g_convs.pop_back();   // 空会话不落库
                continue;
            }
            g_import_keys.insert(key);
            imported_convs++;

            // 群聊播种成功后，清掉同成员的空壳群（前端播种前会先建一个临时群）
            if (target->mode == "group" && !target->members.empty()) {
                const std::string keep_id = target->id;
                const size_t keep_n = target->members.size();
                const std::set<std::string> keep_members(target->members.begin(), target->members.end());
                const long long now = now_ms();
                for (auto it = g_convs.begin(); it != g_convs.end(); ) {
                    if (it->id == keep_id || it->mode != "group" || !it->messages.empty()
                        || it->members.size() != keep_n) { ++it; continue; }
                    bool same = true;
                    for (const auto& m : it->members) {
                        if (!keep_members.count(m)) { same = false; break; }
                    }
                    if (same && (now - it->created_at) < 10LL * 60 * 1000) it = g_convs.erase(it);
                    else ++it;
                }
            }
        }

        save_locked();
        save_import_keys_locked();
    }

    std::cout << "[v1] imports 完成: 新建会话 " << imported_convs
        << " / 命中已有 " << matched_convs
        << " / 消息 " << imported_msgs << (truncated ? "（已截断）" : "") << std::endl;
    json out;
    out["ok"] = true;
    // conversations 是"本次涉及的会话数"（新建 + 已存在）。
    // 前端只要 >0 就认为播种成功；返回 0 会让它以为失败并反复重建会话。
    out["conversations"] = (int)(imported_convs + matched_convs);
    out["imported"] = (int)imported_convs;
    out["matched"] = (int)matched_convs;
    out["duplicate"] = (imported_convs == 0 && matched_convs > 0);
    out["messages"] = (int)imported_msgs;
    out["truncated"] = truncated;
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
    const std::map<std::string, std::string>& headers, const std::string& body) {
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

    // /v1/announcement：转发上游公告；取不到时返回禁用，避免前端一直报错
    if (n == 2 && seg[1] == "announcement" && method == "GET") {
        static std::mutex ann_mu;
        static json ann_cache;
        static long long ann_cached_at = 0;
        long long now = now_ms();
        {
            std::lock_guard<std::mutex> lk(ann_mu);
            if (!ann_cache.is_null() && (now - ann_cached_at) < 10LL * 60 * 1000) {
                send_json(s, 200, ann_cache);
                return true;
            }
        }
        json out;
        out["enabled"] = false;
        out["revision"] = 1;
        out["title"] = "";
        out["body"] = "";
        out["align"] = "left";
        out["updatedAt"] = "";
        std::string up_body, up_err;
        if (http_get_text("https://chat.peilika.beer/v1/announcement", up_body, up_err)) {
            try {
                json up = json::parse(up_body);
                if (up.is_object() && up.contains("enabled") && up.contains("revision")
                    && up.contains("title") && up.contains("body")) {
                    out = std::move(up);
                }
            }
            catch (...) { /* 上游返回异常，继续用禁用公告 */ }
        }
        {
            std::lock_guard<std::mutex> lk(ann_mu);
            ann_cache = out;
            ann_cached_at = now_ms();
        }
        send_json(s, 200, out);
        return true;
    }

    // /v1/client-version：仅原生客户端使用，本地版返回当前版本
    if (n == 2 && seg[1] == "client-version" && method == "GET") {
        send_json(s, 200, json{ {"version", "1.1.4"}, {"revision", 1} });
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
        out["version"] = "1.1.4";
        out["server_time"] = iso_time(now_ms());
        out["capabilities"] = std::move(caps);
        send_json(s, 200, out);
        return true;
    }

    // /v1/list-preferences 与 /v1/custom-history：账号云同步接口，本地版不支持，返回空
    if (n == 2 && seg[1] == "list-preferences" && method == "POST") {
        send_json(s, 200, json{ {"items", json::array()} });
        return true;
    }
    if (n == 2 && seg[1] == "custom-history") {
        if (method == "GET") send_json(s, 200, json{ {"items", json::array()} });
        else send_json(s, 200, json{ {"stored", true} });
        return true;
    }

    // /v1/embeddings：本地版不提供内置向量服务
    if (n == 2 && seg[1] == "embeddings" && method == "POST") {
        send_error(s, 501, "not_implemented", "本地版不支持内置向量服务");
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
            if (action == "next:stream" && method == "POST") {
                handle_next_stream(s, id, body);
                return true;
            }
            if (action == "suggestions" && method == "POST") {
                handle_suggestions(s);
                return true;
            }
        }
        // /v1/conversations/{id}/memory/backup 与 /memory/tasks(/{kind}/retry)
        if (n >= 5 && seg[3] == "memory") {
            const std::string& sub = seg[4];
            if (sub == "backup" && method == "GET") {
                send_json(s, 200, json{ {"version", 1}, {"memory", nullptr} });
                return true;
            }
            if (sub == "tasks") {
                if (method == "GET") {
                    send_json(s, 200, json{ {"pending", 0}, {"tasks", json::array()} });
                }
                else {
                    send_json(s, 200, json{ {"ok", true} });
                }
                return true;
            }
            send_json(s, 200, json{ {"ok", true} });
            return true;
        }
    }

    // /v1/suggestions：全局推荐（兼容旧调用）
    if (n == 2 && seg[1] == "suggestions" && method == "POST") {
        handle_suggestions(s);
        return true;
    }

    // /v1/imports：解析 multipart 里的 baker-history.json，合并进本地会话
    if (n == 2 && seg[1] == "imports") {
        if (method == "POST") {
            handle_imports_post(s, headers, body);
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
    PathInfo pi = parse_path(raw_path);
    if (pi.segs.empty() || pi.segs[0] != "v1") return false;

    SOCKET s = (SOCKET)socket_fd;
    try {
        return v1_dispatch(s, method, pi, headers, body);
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
