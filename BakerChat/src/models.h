#pragma once
// 各厂商当前支持的模型清单：作为 /setup 页面的模型建议、默认模型，
// 以及调用前的兜底默认值的唯一来源。
// 真实可用性以厂商文档为准；页面允许手动输入任意模型 ID，
// 因此清单过期不会导致无法使用。
#include <string>
#include <vector>

inline std::vector<std::string> get_provider_models(const std::string& provider) {
    if (provider == "agnes")
        return { "agnes-2.5-flash", "agnes-2.5-pro", "agnes-2.5-pro-beta", "agnes-3.0-flash" };
    if (provider == "deepseek")
        return { "deepseek-flash", "deepseek-v4-pro" };
    if (provider == "kimi")
        return { "kimi-k3.1-pro", "kimi-k3.1-pro-highspeed", "kimi-k3" };
    if (provider == "siliconflow")
        return { "deepseek-ai/DeepSeek-V4.1-Flash", "Qwen/Qwen3.8-27B",
                 "Qwen/Qwen3.6-27B", "Qwen/Qwen3.6-35B-A3B" };
    if (provider == "dashscope")
        return { "qwen-plus", "qwen3.8-max", "qwen3.7-max", "qwen3.7-plus",
                 "qwen3.6-plus", "qwen-flash" };
    return {};
}

inline std::string default_model_for(const std::string& provider) {
    auto models = get_provider_models(provider);
    return models.empty() ? std::string() : models.front();
}

inline std::string normalize_provider(const std::string& provider) {
    const char* known[] = { "agnes", "deepseek", "kimi", "siliconflow", "dashscope", "custom" };
    for (const char* p : known) {
        if (provider == p) return provider;
    }
    return "agnes";   // 空值或未知厂商回退 Agnes
}
