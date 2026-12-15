#pragma once

#include "http/HttpRequest.h"
#include "http/HttpResponse.h"

#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

// 支持精确路由和 /users/:id 形式的路径参数。
class Router {
public:
    using Handler = std::function<HttpResponse(const HttpRequest&)>;//处理函数的别名

    // 动态参数按路径段匹配；静态路由优先于动态路由。
    void addRoute(const std::string& method, const std::string& path, Handler handler);
    HttpResponse route(const HttpRequest& request) const;

private:
    struct DynamicRoute {
        std::string method;
        std::string pattern;//含参数占位符的string数组
        std::vector<std::string> segments;
        Handler handler;
    };
    
    std::map<std::pair<std::string, std::string>, Handler> routes_;

    std::vector<DynamicRoute> dynamicRoutes_;
};
