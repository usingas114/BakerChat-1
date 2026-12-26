#pragma once
#include <string>
#include <functional>

// 厂商配置
struct ProviderConfig {
    std::string host;       // 例如 "api.deepseek.com"
    std::string base_path;  // 例如 "/chat/completions"
    bool secure = true;     // true = https，false = http（本地 mock/自建服务用）
    int port = 0;           // 0 = 按 scheme 取默认端口（443/80）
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

// 带采样参数的非流式调用：max_tokens<=0 表示不传，temperature<0 表示不传。
// 群聊主持人判定等轻量任务用它（max_tokens=128, temperature=0.2）。
std::string call_llm_opts(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    int max_tokens,
    double temperature,
    std::string& err_out);

// ---------- 流式调用 ----------
// 增量文本回调：每收到一段增量内容调用一次；抛异常可中止流式读取（例如客户端断开）
using StreamDelta = std::function<void(const std::string&)>;

// 流式调用 LLM（stream:true），边收边通过 on_delta 回调推送增量，返回完整回复。
// 失败时返回空串并写入 err_out；若已收到部分增量后失败，仍返回已累积的文本并在 err_out 说明原因。
std::string call_llm_stream(const std::string& messages_json,
    const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    const StreamDelta& on_delta,
    std::string& err_out);

// 测试连接
bool test_llm_key(const std::string& api_key,
    const std::string& provider,
    const std::string& base_url,
    const std::string& region,
    const std::string& model,
    std::string& err_out);

// 简单的 HTTP(S) GET（用于读取应用内公告等只读小接口）
bool http_get_text(const std::string& url, std::string& body_out, std::string& err_out);
