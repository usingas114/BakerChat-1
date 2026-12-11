#pragma once
// Supported model catalog for every provider: used by the /setup page as model
// suggestions and default values, and as the last-resort fallback before a call.
// Real availability is decided by each vendor; the setup page accepts any model
// ID typed by the user, so a stale catalog never blocks usage.
#include <string>
#include <vector>

inline std::vector<std::string> get_provider_models(const std::string& provider) {
    if (provider == "openai")
        return { "gpt-6.2-astra", "gpt-6.2-sol", "gpt-6.1-terra", "gpt-6-luna" };
    if (provider == "anthropic")
        return { "claude-sonnet-5.5", "claude-opus-5.5", "claude-haiku-5.5", "claude-fable-5.2" };
    if (provider == "gemini")
        return { "gemini-3.8-flash", "gemini-3.8-pro", "gemini-3-flash-preview" };
    if (provider == "xai")
        return { "grok-4.7", "grok-4.6", "grok-4.5", "grok-4.3" };
    if (provider == "mistral")
        return { "mistral-medium-2505", "mistral-small-latest", "codestral-latest" };
    if (provider == "groq")
        return { "llama-3.3-70b-versatile", "openai/gpt-oss-120b", "qwen/qwen3-32b" };
    if (provider == "openrouter")
        return { "openai/gpt-6.2-astra", "anthropic/claude-opus-5.5",
                 "google/gemini-3.8-flash", "x-ai/grok-4.7",
                 "deepseek/deepseek-v4-pro", "meta-llama/llama-3.3-70b-instruct" };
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
    static const char* known[] = {
        "openai", "anthropic", "gemini", "xai", "mistral", "groq", "openrouter",
        "agnes", "deepseek", "kimi", "siliconflow", "dashscope", "custom"
    };
    for (const char* p : known) {
        if (provider == p) return provider;
    }
    return "openai";   // empty or unknown provider falls back to OpenAI
}
