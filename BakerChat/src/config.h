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

std::string get_config_path();
bool load_config(Config& out);
bool save_config(const Config& c);

std::string encrypt_to_base64(const std::string& plain);
std::string decrypt_from_base64(const std::string& b64);