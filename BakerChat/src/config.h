#pragma once
#include <string>

struct Config {
    std::string api_key;
    std::string provider;   // "agnes" / "deepseek" / "kimi" / "siliconflow" / "dashscope" / "custom"
    std::string base_url;   // 可选，覆盖内置默认
    std::string region;     // "cn" 或 "com"（仅 Agnes 用）
    std::string model;      // 默认 "agnes-2.5-flash"
    std::string host_model; // 可选：群聊主持人判定用的轻量模型（不填按厂商默认模型）
};

// 配置读取结果：把"没有文件 / 文件为空 / 解密失败 / 没有 key / 正常"区分开，
// 避免把它们都当成"未配置"，导致用户明明存过 Key 却被告知不存在。
enum class ConfigStatus {
    Ok = 0,          // 读取成功且 api_key 非空
    NoFile,          // config\settings.dat 不存在
    EmptyFile,       // 文件存在但内容为空
    DecryptFailed,   // 解密失败 / 内容不是合法配置（写了一半、被篡改、编码损坏）
    NoKey,           // 能解密，但 api_key 为空
};

const char* config_status_name(ConfigStatus s);

std::string get_config_path();
bool load_config_ex(Config& out, ConfigStatus& st);
bool load_config(Config& out);
bool save_config(const Config& c);

std::string encrypt_to_base64(const std::string& plain);
std::string decrypt_from_base64(const std::string& b64);
