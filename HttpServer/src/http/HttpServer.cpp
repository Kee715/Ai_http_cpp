#include "http/HttpServer.h"
#include "http/HttpContext.h"

#include <boost/any.hpp>
#include <muduo/net/InetAddress.h>
#include <muduo/net/TcpConnection.h>
#include <functional>
#include <utility>
#include <exception>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <charconv>
#include <muduo/net/EventLoop.h>
namespace {
// 线程与队列均有上限，避免配置错误造成资源耗尽。
std::size_t configuredSize(const char* name, std::size_t fallback, std::size_t maximum) {
    const char* value = std::getenv(name);
    if (!value || !*value) return fallback;
    const std::string text(value);
    if (text.find_first_not_of("0123456789") != std::string::npos)
        throw std::invalid_argument(std::string("invalid ") + name);
    std::size_t number = 0;
    for (char digit : text) {
        const auto d = static_cast<std::size_t>(digit - '0');
        if (number > (maximum - d) / 10) throw std::invalid_argument(std::string("invalid ") + name);
        number = number * 10 + d;
    }
    if (number == 0 || number > maximum) throw std::invalid_argument(std::string("invalid ") + name);
    return number;
}
}

// Muduo 的 2 个 I/O 线程
//     负责连接、收发数据、解析请求
//               ↓ 提交任务
// TaskExecutor 的业务线程（数量可配置）
//     负责中间件、路由和业务处理
HttpServer::HttpServer(
    muduo::net::EventLoop* loop,
    unsigned short port
):executor_(configuredSize("AI_HTTP_WORKERS", 16, 128),
           configuredSize("AI_HTTP_QUEUE_LIMIT", 128, 4096))
 ,server_(
    loop,
    muduo::net::InetAddress("127.0.0.1",port),
    "AiHttp"
){
     server_.setThreadNum(2);
     server_.setConnectionCallback(
        std::bind(
            &HttpServer::onConnection,
            this,
            std::placeholders::_1
        )
    );

    server_.setMessageCallback(
        std::bind(
            &HttpServer::onMessage,
            this,
            std::placeholders::_1,
            std::placeholders::_2,
            std::placeholders::_3
        )
    );
}

HttpServer::~HttpServer() {
    executor_.stop();
}

void HttpServer::addRoute(
    const std::string& method,
    const std::string& path,
    Router::Handler handler
){
    router_.addRoute(
        method,
        path,
        std::move(handler)
    );
}

void HttpServer::addMiddleware(std::shared_ptr<Middleware> middleware){
    middlewareChain_.add(std::move(middleware));
}

void HttpServer::start() {
    server_.start();
}

void HttpServer::onConnection(
    const muduo::net::TcpConnectionPtr& conn
) {
    if (conn->connected()) {
        conn->setContext(HttpContext{});
    }
}

void HttpServer::onMessage(
    const muduo::net::TcpConnectionPtr& conn,
    muduo::net::Buffer* buffer,
    muduo::Timestamp
) {
    if (!conn->connected()) {
        // 响应关闭阶段忽略额外数据，避免输入缓冲区持续增长。
        buffer->retrieveAll();
        return;
    }

    auto* context = boost::any_cast<HttpContext>(
        conn->getMutableContext()
    );

    if (!context) {
        sendResponse(
            conn,
            HttpResponse(
                500,
                "Internal Server Error",
                R"({"error":"missing context"})"
            )
        );

        return;
    }

    if (context->handled()) {
        // 响应之后可能收到客户端的额外数据；不要把它当成第二个请求。
        buffer->retrieveAll();
        return;
    }

    const auto result = context->parse(buffer);

    if (result == HttpContext::Result::NeedMore) {
        return;
    }

    if (result == HttpContext::Result::Error) {
        context->markHandled();
        buffer->retrieveAll();
        sendResponse(
            conn,
            HttpResponse(
                context->errorStatus(),
                context->errorReason(),
                context->errorBody()
            )
        );

        return;
    }

    // 请求解析完成后交给路由器。
    //const HttpResponse response = router_.route(context->request());
     // 当前框架仍然是一个连接处理一个请求。
    // 先标记，确保连接恢复读取后不会重复执行同一请求。
    context->markHandled();
    buffer->retrieveAll();
    // 业务处理期间暂停读取，响应后重新监听对端关闭。
    conn->stopRead();

    // 请求属于连接上的 HttpContext。
    // 工作线程异步执行，所以这里复制一份。
    const HttpRequest request = context->request();

    const bool accepted = executor_.trySubmit(//提交任务
        [this, conn, request] {
            HttpResponse response(
                500,
                "Internal Server Error",
                R"({"error":"request failed"})"
            );

            try {
                response = middlewareChain_.process(//中间件处理+路由
                    request,
                    [this](const HttpRequest& req) {
                        return router_.route(req);
                    }
                );
            } catch (...) {
                // 保留默认的 500 响应。
            }

            if (response.stream()) {
                sendStream(conn, response);
                return;
            }
            const std::string data = response.serialize();

            // 回到连接所属的 I/O 线程发送响应。
            conn->getLoop()->queueInLoop(
                [conn, data] {
                    if (conn->connected()) {
                        conn->send(data);
                        conn->shutdown();
                        // shutdown 只关闭写方向，仍需接收对端 FIN 以释放 socket。
                        conn->startRead();
                        // 对端迟迟不关闭时，避免连接永久占用描述符。
                        conn->forceCloseWithDelay(10.0);
                    }
                }
            );
        }
    );

    if (!accepted) {
        // 等待队列已满或执行器正在停止。
        sendResponse(
            conn,
            HttpResponse(
                503,
                "Service Unavailable",
                R"({"error":"server busy"})"
            )
        );
    }
    
}

void HttpServer::sendStream(const muduo::net::TcpConnectionPtr& conn, const HttpResponse& response) {
    auto* loop = conn->getLoop();
    loop->queueInLoop([conn, headers = response.serialize()] {
        if (!conn->connected()) return;
        conn->send(headers);
        conn->startRead();
    });
    bool completed = false;
    try {
        response.stream()([conn, loop](const std::string& data) {
            if (data.empty()) return;
            char size[2 * sizeof(std::size_t)];
            const auto encoded = std::to_chars(size, size + sizeof(size), data.size(), 16);
            std::string chunk(size, encoded.ptr);
            chunk += "\r\n" + data + "\r\n";
            loop->queueInLoop([conn, chunk = std::move(chunk)] {
                if (conn->connected()) conn->send(chunk);
            });
        });
        completed = true;
    } catch (...) {
    }
    loop->queueInLoop([conn, completed] {
        if (!conn->connected()) return;
        if (completed) conn->send("0\r\n\r\n");
        conn->shutdown();
        conn->forceCloseWithDelay(10.0);
    });
}

void HttpServer::sendResponse(
    const muduo::net::TcpConnectionPtr& conn,
    const HttpResponse& response
) {
    conn->send(response.serialize());

    // 本批仍然是一条连接只处理一次请求。
    conn->shutdown();
    conn->startRead();
    conn->forceCloseWithDelay(10.0);
}
