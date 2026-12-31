#pragma once

#include "concurrency/TaskExecutor.h"
#include "middleware/MiddlewareChain.h"
#include "router/Router.h"
#include <utility>

// 只负责在工作线程上运行中间件、路由和响应回调，不持有连接状态。
class HttpDispatcher {
public:
    using Reply = std::function<void(const HttpResponse&)>;

    HttpDispatcher(std::size_t workers, std::size_t limit) : executor_(workers, limit) {}
    
    void addRoute(const std::string& method, const std::string& path, Router::Handler handler);
    void addMiddleware(std::shared_ptr<Middleware> middleware);
    bool submit(HttpRequest request, Reply reply);
    bool trySubmitTask(std::function<void()> task) { return executor_.trySubmit(std::move(task)); }
    void stop() { executor_.stop(); }

private:
    HttpResponse handle(const HttpRequest& request) const;

    Router router_;
    MiddlewareChain middlewareChain_;
    TaskExecutor executor_;
};
