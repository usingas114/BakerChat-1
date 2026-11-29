#pragma once
#include <string>

// 厂商配置
struct ProviderConfig {
    std::string host;       // 例如 "api.deepseek.com"
    std::string base_path;  // 例如 "/chat/completions"
};

// 根据厂商标识返回默认配置；provider 为空或未知时回退到 Agnes
ProviderConfig get_provider_config(const std::string& provider, const std::string& region);

// 统一调用接口
std::string call_llm(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,   // 用户自定义覆盖，空则用内置默认
    const std::string& region,     // 仅 Agnes 用得上（"cn" / "com"）
    const std::string& model,
    std::string& err_out);

// 测试连接
bool test_llm_key(const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out);
