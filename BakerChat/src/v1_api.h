#pragma once
#include <string>
#include <map>

// Handles local APIs under /v1 (used by the newer frontend).
// Returns true when the request has been fully handled by this module (the
// response has already been written to the socket; the caller must not send
// anything else). Returns false when the path is not a /v1 route, in which case
// the caller falls back to the original route table.
bool v1_handle(unsigned long long socket_fd,
    const std::string& method,
    const std::string& raw_path,
    const std::map<std::string, std::string>& headers,
    const std::string& body);
