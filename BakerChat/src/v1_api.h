#pragma once
#include <string>
#include <map>

// 处理 /v1 开头的本地 API（新版前端使用）。
// 返回 true 表示该请求已由本模块处理完毕（响应已直接写入 socket，
// 调用方不要再发任何数据）；返回 false 表示不是 /v1 路由，交回原路由表。
bool v1_handle(unsigned long long socket_fd,
    const std::string& method,
    const std::string& raw_path,
    const std::map<std::string, std::string>& headers,
    const std::string& body);
