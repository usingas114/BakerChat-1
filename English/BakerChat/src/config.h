#pragma once
#include <string>

struct Config {
    std::string api_key;
    std::string provider;   // "openai" / "anthropic" / "gemini" / "xai" / "mistral" /
                            // "groq" / "openrouter" / "agnes" / "deepseek" / "kimi" /
                            // "siliconflow" / "dashscope" / "custom"
    std::string base_url;   // optional override of the built-in endpoint
    std::string region;     // "cn" or "com" (Agnes only)
    std::string model;      // default: first model of the provider
    std::string host_model; // optional lightweight model for group-chat arbitration
                            // (empty = vendor default model)
};

// Configuration read result: distinguishes "no file / empty file / decryption
// failed / no key / OK" so a user who did save an API key is never told that no
// key exists.
enum class ConfigStatus {
    Ok = 0,          // loaded successfully and api_key is not empty
    NoFile,          // config\settings.dat does not exist
    EmptyFile,       // file exists but is empty
    DecryptFailed,   // decryption failed / content is not a valid config
    NoKey,           // decrypted, but api_key is empty
};

const char* config_status_name(ConfigStatus s);

std::string get_config_path();
bool load_config_ex(Config& out, ConfigStatus& st);
bool load_config(Config& out);
bool save_config(const Config& c);

std::string encrypt_to_base64(const std::string& plain);
std::string decrypt_from_base64(const std::string& b64);
