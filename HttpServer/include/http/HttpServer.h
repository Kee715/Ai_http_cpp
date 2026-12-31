#pragma once

#include "http/HttpDispatcher.h"
#include <muduo/net/TcpServer.h>
#include <functional>
#include <utility>

class HttpServer {
public:
    HttpServer(muduo::net::EventLoop* loop, unsigned short port);
    ~HttpServer();

    void addRoute(const std::string& method, const std::string& path, Router::Handler handler);
    void addMiddleware(std::shared_ptr<Middleware> middleware);
    void start();
    // 让定时任务复用工作线程，队列已满或停止时返回 false。
    bool trySubmitTask(std::function<void()> task) { return dispatcher_.trySubmitTask(std::move(task)); }
    void stopWorkers() { dispatcher_.stop(); }

private:
    using Connection = muduo::net::TcpConnectionPtr;

    void onConnection(const Connection& conn);
    void onMessage(const Connection& conn, muduo::net::Buffer* buffer, muduo::Timestamp receiveTime);
    void readRequest(const Connection& conn, muduo::net::Buffer* buffer);
    void dispatch(const Connection& conn, const HttpRequest& request, bool keepAlive);
    void onResponseSent(const Connection& conn);

    const std::size_t idleSeconds_;
    HttpDispatcher dispatcher_;
    muduo::net::TcpServer server_;
};
