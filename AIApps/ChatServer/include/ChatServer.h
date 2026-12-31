#pragma once

#include "auth/AuthHandler.h"
#include "chat/ChatHandler.h"
#include "http/HttpServer.h"
#include <muduo/net/TimerId.h>
#include <string>

class ChatServer {
public:
    ChatServer(muduo::net::EventLoop* loop, unsigned short port);

    ~ChatServer();
    void start();

private:
    // 两类成员函数指针。聊天处理函数还需要已验证的用户名。
    using AuthAction = HttpResponse (AuthHandler::*)(const HttpRequest&);
//                      返回值类型   所属类的成员函数指针   参数类型
    using ChatAction = HttpResponse (ChatHandler::*)(const HttpRequest&, const std::string&);

    void addFileRoute(const std::string& path, const std::string& fileName, const std::string& contentType);
    void addAuthRoute(const std::string& method, const std::string& path, AuthAction action);
    void addChatRoute(const std::string& method, const std::string& path, ChatAction action);

    // 检查登录状态，成功后执行指定聊天处理函数。
    HttpResponse guarded(const HttpRequest& request, ChatAction action);

    muduo::net::EventLoop* loop_;
    muduo::net::TimerId cleanupTimer_;
    AuthHandler authHandler_;
    ChatHandler chatHandler_;
    HttpServer httpServer_;
};
