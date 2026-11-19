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
        const auto end = path.find('/', start);
        result.push_back(path.substr(start, end == std::string::npos ? end : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return result;
}
bool parameter(const std::string& part) { return !part.empty() && part.front() == ':'; }
}

void Router::addRoute(const std::string& method, const std::string& path, Handler handler) {
    if (method.empty() || !handler) throw std::invalid_argument("invalid route handler");
    auto parts = segments(path);
    std::set<std::string> names;
    bool dynamic = false;
    std::string canonical;
    for (const auto& part : parts) {
        canonical += '/';
        if (parameter(part)) {
            const auto name = part.substr(1);
            if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '_';
            }) || !names.insert(name).second) throw std::invalid_argument("invalid route parameter");
            dynamic = true;
            canonical += ':';
        } else canonical += part;
    }
    if (!dynamic) {
        if (!routes_.emplace(std::make_pair(method, path), std::move(handler)).second)
            throw std::invalid_argument("duplicate route");
        return;
    }
    for (const auto& route : dynamicRoutes_)
        if (route.method == method && route.pattern == canonical) throw std::invalid_argument("duplicate dynamic route");
    dynamicRoutes_.push_back({method, std::move(canonical), std::move(parts), std::move(handler)});
}

HttpResponse Router::route(const HttpRequest& request) const {
    const auto exact = routes_.find({request.method, request.path});
    if (exact != routes_.end()) return exact->second(request);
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
