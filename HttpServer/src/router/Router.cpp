#include "router/Router.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace {
// 保留空路径段，避免 /a、/a/ 和 /a//b 被误认为同一路径。
std::vector<std::string> segments(const std::string& path) {
    if (path.empty() || path.front() != '/') throw std::invalid_argument("route must start with /");
    std::vector<std::string> result;
    std::size_t start = 1;
    for (;;) {
        const auto end = path.find('/', start);//从第二个字符开始找/
        result.push_back(path.substr(start, end == std::string::npos ? end : end - start));//找路径中间的值
        if (end == std::string::npos) break;//已经到最后了，没了。
        start = end + 1;
    }
    return result;
}
bool parameter(const std::string& part) { 
    return !part.empty() && part.front() == ':'; //非空且首值为：
}
}//namespace

void Router::addRoute(const std::string& method, const std::string& path, Handler handler) {//注册路径，以及其对应的路径相应函数
    if (method.empty() || !handler) throw std::invalid_argument("invalid route handler");
    auto parts = segments(path);//获取了路径数组。
    std::set<std::string> names;
    bool dynamic = false;
    std::string canonical;
    for (const auto& part : parts) {
        canonical += '/';
        if (parameter(part)) {//如果是路径参数：
            const auto name = part.substr(1);//从1到末尾的值截取
            if (name.empty() 
                || !std::all_of(name.begin(), name.end(), [](unsigned char c) {//路径参数字符需要合规
                        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_';}) 
                || !names.insert(name).second) {//插入失败
                throw std::invalid_argument("invalid route parameter");
            }
            dynamic = true;//如果是路径参数需要使用动态路径
            canonical += ':';//动态参数的占位标记
        } 
        else {
            canonical += part;
        }
    }
    if (!dynamic) {
        if (!routes_.emplace(std::make_pair(method, path), std::move(handler)).second)
            throw std::invalid_argument("duplicate route");
        return;
    }
    for (const auto& route : dynamicRoutes_)//插入动态路径
        if (route.method == method && route.pattern == canonical) throw std::invalid_argument("duplicate dynamic route");
    dynamicRoutes_.push_back({method, std::move(canonical), std::move(parts), std::move(handler)});
}

HttpResponse Router::route(const HttpRequest& request) const {
    const auto exact = routes_.find({request.method, request.path});
    if (exact != routes_.end()) return exact->second(request);//静态路由存在，则进行路由
    
    std::vector<std::string> path;
    try { path = segments(request.path); } catch (const std::invalid_argument&) {
        return HttpResponse(404, "Not Found", R"({"error":"route not found"})");
    }
    for (const auto& route : dynamicRoutes_) {
        if (route.method != request.method || route.segments.size() != path.size()) continue;
        HttpRequest matched = request;
        bool ok = true;
        for (std::size_t i = 0; i < path.size(); ++i) {
            const auto& segment = route.segments[i];
            if (parameter(segment)) {
                if (path[i].empty()) { ok = false; break; }
                matched.pathParams[segment.substr(1)] = path[i];
            } else if (segment != path[i]) { ok = false; break; }
        }
        if (ok) return route.handler(matched);
    }
    return HttpResponse(404, "Not Found", R"({"error":"route not found"})");
}
