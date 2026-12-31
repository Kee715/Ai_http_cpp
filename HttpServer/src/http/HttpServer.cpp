#include "http/HttpServer.h"
#include "http/HttpContext.h"
#include "http/HttpResponseWriter.h"

#include <boost/any.hpp>
#include <muduo/net/InetAddress.h>
#include <muduo/net/TcpConnection.h>
#include <functional>
#include <utility>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <muduo/net/EventLoop.h>
namespace {
// 线程与队列均有上限，避免配置错误造成资源耗尽。
std::size_t configuredSize(const char* name, std::size_t fallback, std::size_t maximum) {
    const char* value = std::getenv(name);
    if (!value || !*value) return fallback;
    const std::string text(value);
    if (text.find_first_not_of("0123456789") != std::string::npos)//字符串中如果有不包含数组的字符，即为非法。
        throw std::invalid_argument(std::string("invalid ") + name);

    std::size_t number = 0;
    for (char digit : text) {
        const auto d = static_cast<std::size_t>(digit - '0');//字串转数字
        //number * 10 + d > maximum的变形，为什么不直接乘，怕数字过大，乘法器算不过来
        if (number > (maximum - d) / 10) throw std::invalid_argument(std::string("invalid ") + name);
        number = number * 10 + d;
    }
    if (number == 0 || number > maximum) throw std::invalid_argument(std::string("invalid ") + name);
    return number;
}

// 只由这条连接所属的 I/O 线程访问。
struct ConnectionState {
    HttpContext parser;
    muduo::net::TimerId timeout;
};

using Connection = muduo::net::TcpConnectionPtr;

ConnectionState* stateOf(const Connection& conn) {
    // getMutableContext() 获取 boost::any 容器的可修改指针，any_cast 取出其中的连接状态指针。
    return boost::any_cast<ConnectionState>(conn->getMutableContext());
}

void armTimeout(const Connection& conn, ConnectionState& state, double seconds) {
    auto* loop = conn->getLoop();
    loop->cancel(state.timeout);//取消之前的定时任务
    state.timeout = loop->runAfter(seconds, [weak = std::weak_ptr<muduo::net::TcpConnection>(conn)] {
        if (auto active = weak.lock()) active->forceClose();
    });
}

}//namespace

// Muduo 的 2 个 I/O 线程
//     负责连接、收发数据、解析请求
//               ↓ 提交任务
// TaskExecutor 的业务线程（数量可配置）
//     负责中间件、路由和业务处理
HttpServer::HttpServer(muduo::net::EventLoop* loop,unsigned short port)
    :idleSeconds_(configuredSize("AI_HTTP_IDLE_SECONDS", 30, 3600)),
     dispatcher_(configuredSize("AI_HTTP_WORKERS", 16, 128),configuredSize("AI_HTTP_QUEUE_LIMIT", 128, 4096))
    ,server_(loop,muduo::net::InetAddress("127.0.0.1",port),"AiHttp"){

    server_.setThreadNum(2);
    server_.setConnectionCallback(std::bind(&HttpServer::onConnection,this,std::placeholders::_1));
    server_.setMessageCallback(std::bind(&HttpServer::onMessage,this,std::placeholders::_1,std::placeholders::_2,std::placeholders::_3));
}

HttpServer::~HttpServer() {
    dispatcher_.stop();
}

void HttpServer::addRoute(const std::string& method,const std::string& path,Router::Handler handler){
    dispatcher_.addRoute(method,path,std::move(handler));
}

void HttpServer::addMiddleware(std::shared_ptr<Middleware> middleware){
    dispatcher_.addMiddleware(std::move(middleware));
}

void HttpServer::start() {
    server_.start();
}

void HttpServer::onConnection(const Connection& conn) {//在连接和断开时都会调用连接回调
    if (conn->connected()) {
        conn->setContext(ConnectionState{});
        armTimeout(conn, *stateOf(conn), idleSeconds_);
    } else if (auto* state = stateOf(conn)) {//连接断开并且是当前状态
        conn->getLoop()->cancel(state->timeout);
    }
}

void HttpServer::onMessage(const Connection& conn, muduo::net::Buffer* buffer, muduo::Timestamp) {
    if (!conn->connected()) {
        buffer->retrieveAll();
        return;
    }
    readRequest(conn, buffer);
}

void HttpServer::readRequest(const Connection& conn, muduo::net::Buffer* buffer) {
    auto* state = stateOf(conn);
    if (!state) {
        HttpResponseWriter::sendError(conn, HttpResponse(500, "Internal Server Error", R"({"error":"missing context"})"));
        return;
    }

    auto& parser = state->parser;
    const auto result = parser.parse(buffer);
    if (result == HttpContext::Result::NeedMore) {
        armTimeout(conn, *state, idleSeconds_);
        conn->startRead();
        return;
    }

    conn->getLoop()->cancel(state->timeout);
    if (result == HttpContext::Result::Error) {
        HttpResponseWriter::sendError(conn, HttpResponse(
            parser.errorStatus(), parser.errorReason(), parser.errorBody()));
        return;
    }

    // 暂停这一条连接的读取。后续请求的原始字节留在输入缓冲区。
    conn->stopRead();
    dispatch(conn, parser.request(), parser.keepAlive());
}

void HttpServer::dispatch(const Connection& conn, const HttpRequest& request, bool keepAlive) {
    const bool headOnly = request.method() == "HEAD";

    const auto reply = [this, conn, headOnly, keepAlive](const HttpResponse& response) {
        HttpResponseWriter::write(conn, response, keepAlive, headOnly, [this](const Connection& ready) { onResponseSent(ready); });
    };
    if (!dispatcher_.submit(request, reply)) {
        HttpResponseWriter::sendError(conn, HttpResponse(503, "Service Unavailable", R"({"error":"server busy"})"));
    }
}
//响应结束后的处理
void HttpServer::onResponseSent(const Connection& conn) {//next函数的实例
    auto& state = *stateOf(conn);
    // 慢客户端有待写数据时先等输出缓冲区排空，防止积压更多响应。
    if (conn->outputBuffer()->readableBytes() != 0) {
        armTimeout(conn, state, idleSeconds_);
        conn->setWriteCompleteCallback([this](const Connection& ready) {
            ready->setWriteCompleteCallback({});//写完成回调为空
            if (ready->connected()) onResponseSent(ready);
        });
        return;
    }

    state.parser = HttpContext{};
    // 已经读入的字节不会再次触发网络读事件，优先解析缓冲区中的下一条请求。
    auto* buffer = conn->inputBuffer();
    if (buffer->readableBytes() != 0) {
        readRequest(conn, buffer);
        return;
    }
    armTimeout(conn, state, idleSeconds_);
    conn->startRead();
}
