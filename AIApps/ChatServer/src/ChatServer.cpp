#include "ChatServer.h"
#include "StaticFileHandler.h"
#include "middleware/RequestLogMiddleware.h"
#include "middleware/CorsMiddleware.h"

#include <cstdlib>
#include <memory>
#include <mutex>

ChatServer::ChatServer(
    muduo::net::EventLoop* loop,
    unsigned short port
)
    :httpServer_(loop,port){
    
    httpServer_.addMiddleware(std::make_shared<RequestLogMiddleware>());//每一次请求都要经过它
    
    const char* corsOrigin =std::getenv("CORS_ALLOWED_ORIGIN");

    httpServer_.addMiddleware(std::make_shared<CorsMiddleware>(corsOrigin ? corsOrigin : ""));//不配置，默认不启动跨域

    const std::string resources = CHAT_RESOURCE_DIR;

            const StaticFileHandler page(
                resources + "/index.html",
                "text/html; charset=utf-8"
            );

            const StaticFileHandler stylesheet(
                resources + "/style.css",
                "text/css; charset=utf-8"
            );
    httpServer_.addRoute(
        "GET",
        "/",
        [page](const HttpRequest& request) {
            return page.handle(request);
        }         
    );

    httpServer_.addRoute(
    "GET",
    "/style.css",
    [stylesheet](const HttpRequest& request) {
        return stylesheet.handle(request);
    }
);
    const StaticFileHandler markdown(resources + "/markdown-it.js", "text/javascript; charset=utf-8");
    httpServer_.addRoute("GET", "/markdown-it.js", [markdown](const HttpRequest& request) {
        return markdown.handle(request);
    });
    auto addChatRoute = [this](const char* method, const char* path, ChatAction action) {
        httpServer_.addRoute(method, path, [this, action](const HttpRequest& request) {
            return guarded(request, action);
        });
    };
    addChatRoute("GET", "/model/settings", &ChatHandler::getModelSettings);
    addChatRoute("GET", "/model/custom", &ChatHandler::getCustomModel);
    addChatRoute("POST", "/model/custom", &ChatHandler::setCustomModel);
    addChatRoute("POST", "/model/custom/clear", &ChatHandler::clearCustomModel);
    addChatRoute("POST", "/model/models", &ChatHandler::discoverModels);

    addChatRoute("POST", "/chat/sessions", &ChatHandler::createSession);
    addChatRoute("GET", "/chat/sessions", &ChatHandler::listSessions);
    addChatRoute("DELETE", "/chat/sessions/:sessionId", &ChatHandler::remove);
    addChatRoute("GET", "/chat/sessions/:sessionId/history", &ChatHandler::history);
    addChatRoute("DELETE", "/chat/sessions/:sessionId/history", &ChatHandler::clear);
    addChatRoute("POST", "/chat/stream", &ChatHandler::stream);

    // 注册用户。
    httpServer_.addRoute(
        "POST",
        "/register",
        [this](const HttpRequest& request) {
            std::lock_guard<std::mutex> lock(authMutex_);
            return authHandler_.registerUser(request);
        }
    );

    // 登录。
    httpServer_.addRoute(
        "POST",
        "/login",
        [this](const HttpRequest& request) {
            std::lock_guard<std::mutex> lock(authMutex_);
            return authHandler_.login(request);
        }
    );

    // 退出登录。
    httpServer_.addRoute(
        "POST",
        "/logout",
        [this](const HttpRequest& request) {
            std::lock_guard<std::mutex> lock(authMutex_);
            return authHandler_.logout(request);
        }
    );

    // 查询当前登录身份。
    httpServer_.addRoute(
        "GET",
        "/auth/me",
        [this](const HttpRequest& request) {
            std::lock_guard<std::mutex> lock(authMutex_);
            return authHandler_.me(request);
        }
    );

    // 注册健康检查接口。没有请求正文，默认是get请求
    httpServer_.addRoute(
        "GET",
        "/health",
        [](const HttpRequest&) {
            return HttpResponse(
                200,
                "OK",
                R"({"status":"ok"})"
            );
        }
    );
}

void ChatServer::start(){
    httpServer_.start();
}

HttpResponse ChatServer::guarded(
    const HttpRequest& request,
    ChatAction action
){
    std::string username;
    {
        std::lock_guard<std::mutex> lock(authMutex_);
        if(!authHandler_.authenticatedUser(request,username)){
            return HttpResponse{
                401,
                "Unauthorized",
                R"({"error":"unauthorized"})"
            };
        }
    }
    try {
        return (chatHandler_.*action)(request, username);
    } catch (const ChatStorageError&) {
        return HttpResponse(
            503,
            "Service Unavailable",
            R"({"error":"chat storage unavailable"})"
        );
    }
}
