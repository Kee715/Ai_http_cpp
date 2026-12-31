#include "http/HttpDispatcher.h"
#include <utility>

void HttpDispatcher::addRoute(const std::string& method, const std::string& path, Router::Handler handler) {
    router_.addRoute(method, path, std::move(handler));
}

void HttpDispatcher::addMiddleware(std::shared_ptr<Middleware> middleware) {
    middlewareChain_.add(std::move(middleware));
}

HttpResponse HttpDispatcher::handle(const HttpRequest& request) const {
    try {
        return middlewareChain_.process(request, [this](const HttpRequest& req) {
            return router_.route(req);
        });
    } catch (...) {
        return HttpResponse(500, "Internal Server Error", R"({"error":"request failed"})");
    }
}

bool HttpDispatcher::submit(HttpRequest request, Reply reply) {
    return executor_.trySubmit([this, request = std::move(request), reply = std::move(reply)] {
        reply(handle(request));
    });
}
