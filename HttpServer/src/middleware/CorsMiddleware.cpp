#include "middleware/CorsMiddleware.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

CorsMiddleware::CorsMiddleware(std::string allowOrigin)
    : allowOrigin_(std::move(allowOrigin)) {
    if (allowOrigin_ == "*" || allowOrigin_.find_first_of("\r\n") != std::string::npos) {
        throw std::invalid_argument("invalid CORS origin");
    }
}

/* OPTIONS /chat/stream HTTP/1.1
Host: localhost:8080
Origin: http://localhost:5173
Access-Control-Request-Method: POST
Access-Control-Request-Headers: Content-Type */
bool CorsMiddleware::before(const HttpRequest& request, HttpResponse& response) {
    if (request.method() != "OPTIONS") return true;

    const auto& origin = request.header("Origin");
    const auto& method = request.header("Access-Control-Request-Method");
    if (origin.empty() || method.empty()) return true;

    // HTTP 层已经拆分并规范化头名称，这里只决定允许哪些名称。
    const auto& names = request.requestedHeaderNames();
    const bool headersAllowed = names && std::all_of(names->begin(), names->end(),//非空且
        [](const std::string& name) { return name == "content-type"; });

    const bool methodAllowed = method == "GET" || method == "POST" || method == "DELETE";
    
    if (origin != allowOrigin_ || !methodAllowed || !headersAllowed) {
        response = HttpResponse(403, "Forbidden", R"({"error":"CORS preflight denied"})");
        return false;
    }

    response = HttpResponse(204, "No Content", "");
    response.addHeader("Access-Control-Allow-Methods", "GET, POST, DELETE");
    response.addHeader("Access-Control-Allow-Headers", "Content-Type");
    // 预检已处理，跳过业务路由。
    return false;
}

void CorsMiddleware::after(const HttpRequest& request, HttpResponse& response) {
    if (allowOrigin_.empty()) return;

    response.addHeader("Vary", "Origin");
    if (request.header("Origin") == allowOrigin_) {
        response.addHeader("Access-Control-Allow-Origin", allowOrigin_);
        response.addHeader("Access-Control-Allow-Credentials", "true");
    }
}
