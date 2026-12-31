#include "ChatServer.h"
#include "StaticFileHandler.h"
#include "middleware/RequestLogMiddleware.h"
#include "middleware/CorsMiddleware.h"
#include <muduo/net/EventLoop.h>

#include <cstdlib>
#include <memory>

ChatServer::ChatServer(muduo::net::EventLoop* loop, unsigned short port)
    : loop_(loop), httpServer_(loop, port) {
    httpServer_.addMiddleware(std::make_shared<RequestLogMiddleware>());
    const char* corsOrigin = std::getenv("CORS_ALLOWED_ORIGIN");
    httpServer_.addMiddleware(std::make_shared<CorsMiddleware>(corsOrigin ? corsOrigin : ""));

    // 静态资源
    addFileRoute("/", "index.html", "text/html; charset=utf-8");
    addFileRoute("/style.css", "style.css", "text/css; charset=utf-8");
    addFileRoute("/markdown-it.js", "markdown-it.js", "text/javascript; charset=utf-8");
    // 只提供前端实际使用的模块，不把请求路径直接映射到文件系统。
    for (const char* name : {"app", "api", "auth", "chat", "conversation",
                             "message", "session", "settings", "stream", "ui"}) {
        const std::string file = std::string("js/") + name + ".js";
        addFileRoute("/" + file, file, "text/javascript; charset=utf-8");
    }

    // 用户认证
    addAuthRoute("POST", "/register", &AuthHandler::registerUser);
    addAuthRoute("POST", "/login", &AuthHandler::login);
    addAuthRoute("POST", "/logout", &AuthHandler::logout);
    addAuthRoute("GET", "/auth/me", &AuthHandler::me);

    // 模型配置和聊天路由统一通过 guarded 验证登录状态。
    addChatRoute("GET", "/model/settings", &ChatHandler::getModelSettings);
    addChatRoute("GET", "/model/custom", &ChatHandler::getCustomModel);
    addChatRoute("POST", "/model/custom", &ChatHandler::setCustomModel);
    addChatRoute("POST", "/model/custom/clear", &ChatHandler::clearCustomModel);
    addChatRoute("POST", "/model/models", &ChatHandler::discoverModels);

    addChatRoute("POST", "/chat/sessions", &ChatHandler::createSession);
    addChatRoute("GET", "/chat/sessions", &ChatHandler::listSessions);
    addChatRoute("DELETE", "/chat/sessions/:sessionId", &ChatHandler::remove);
    addChatRoute("GET", "/chat/sessions/:sessionId/history", &ChatHandler::history);
    addChatRoute("POST", "/chat/stream", &ChatHandler::stream);

    // 健康检查
    httpServer_.addRoute("GET", "/health", [](const HttpRequest&) {
        return HttpResponse(200, "OK", R"({"status":"ok"})");
    });

    // 队列已满时等下一轮清理。每次认证仍会独立判断是否过期。
    cleanupTimer_ = loop_->runEvery(60.0, [this] {
        httpServer_.trySubmitTask([this] { authHandler_.removeExpiredSessions(); });
    });
}

void ChatServer::addFileRoute(const std::string& path, const std::string& fileName, const std::string& contentType) {
    const StaticFileHandler file(std::string(CHAT_RESOURCE_DIR) + "/" + fileName, contentType);
    httpServer_.addRoute("GET", path, [file](const HttpRequest& request) {
        return file.handle(request);
    });
}

void ChatServer::addAuthRoute(const std::string& method, const std::string& path, AuthAction action) {
    httpServer_.addRoute(method, path, [this, action](const HttpRequest& request) {
        return (authHandler_.*action)(request);
    });
}

void ChatServer::addChatRoute(const std::string& method, const std::string& path, ChatAction action) {
    httpServer_.addRoute(method, path, [this, action](const HttpRequest& request) {
        return guarded(request, action);
    });
}

void ChatServer::start() {
    httpServer_.start();
}

HttpResponse ChatServer::guarded(const HttpRequest& request, ChatAction action) {
    std::string username;
    if (!authHandler_.authenticatedUser(request, username)) {
        return HttpResponse(401, "Unauthorized", R"({"error":"unauthorized"})");
    }
    try {
        auto response = (chatHandler_.*action)(request, username);
        // 列表、历史、配置和模型发现都可能由客户端自动刷新。
        const bool userActivity = action == &ChatHandler::stream ||
                                  action == &ChatHandler::createSession ||
                                  action == &ChatHandler::remove ||
                                  action == &ChatHandler::setCustomModel ||
                                  action == &ChatHandler::clearCustomModel;
        if (userActivity && response.status() >= 200 && response.status() < 300) {
            authHandler_.renewSession(request, response);
        }
        return response;
    } catch (const ChatStorageError&) {
        return HttpResponse(
            503,
            "Service Unavailable",
            R"({"error":"chat storage unavailable"})"
        );
    }
}

ChatServer::~ChatServer() {
    loop_->cancel(cleanupTimer_);
    // 先停止提交新生成任务，在连接和事件循环销毁前等待已有任务结束。
    httpServer_.stopWorkers();
    chatHandler_.drain();
}
