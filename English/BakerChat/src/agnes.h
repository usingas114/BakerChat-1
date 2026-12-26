#pragma once
#include <string>
#include <functional>

// Wire protocol spoken by a provider. Most vendors are OpenAI Chat Completions
// compatible; Anthropic and Google Gemini need dedicated request/response and
// streaming adapters.
enum class ApiProtocol {
    OpenAI = 0,   // POST {base_path} with Authorization: Bearer <key>
    Anthropic,    // POST {base_path} with x-api-key + anthropic-version
    Gemini,       // POST {base_path}/{model}:generateContent with x-goog-api-key
};

// Resolved endpoint configuration for one provider.
struct ProviderConfig {
    std::string host;       // e.g. "api.openai.com"
    std::string base_path;  // e.g. "/v1/chat/completions" or "/v1/messages"
    bool secure = true;     // true = https, false = http (local mock / self-hosted)
    int port = 0;           // 0 = default port for the scheme (443 / 80)
    ApiProtocol protocol = ApiProtocol::OpenAI;
};

// Default config for a provider id; unknown ids fall back to OpenAI.
ProviderConfig get_provider_config(const std::string& provider, const std::string& region);

// Unified non-streaming call. messages_json is an OpenAI-style JSON array of
// {"role","content"} objects; it is converted to the provider's native shape.
std::string call_llm(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,   // user override; empty = built-in default
    const std::string& region,     // only meaningful for Agnes ("cn" / "com")
    const std::string& model,
    std::string& err_out);

// Non-streaming call with sampling options: max_tokens<=0 means omit,
// temperature<0 means omit. Used for light tasks such as the group-chat host.
std::string call_llm_opts(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    int max_tokens,
    double temperature,
    std::string& err_out);

// ---------- Streaming ----------
// Incremental text callback: called once per received delta; throwing aborts the
// stream read (e.g. the browser disconnected).
using StreamDelta = std::function<void(const std::string&)>;

// Streaming call (stream:true). Returns the full accumulated reply. On failure
// returns an empty string and fills err_out; if text was already emitted before
// the failure, returns the accumulated text and explains the cause in err_out.
std::string call_llm_stream(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    const StreamDelta& on_delta,
    std::string& err_out);

// Credential / connectivity test.
bool test_llm_key(const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out);

// Simple HTTP(S) GET for small read-only endpoints (e.g. the in-app announcement).
bool http_get_text(const std::string& url, std::string& body_out, std::string& err_out);
