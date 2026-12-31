#include "http/HttpResponseWriter.h"
#include <muduo/net/EventLoop.h>
#include <charconv>
#include <utility>

namespace HttpResponseWriter {
namespace {
void closeAfterWrite(const Connection& conn) {
    conn->inputBuffer()->retrieveAll();//清空缓冲区
    conn->shutdown();//请求关闭服务端的写方向
    conn->startRead();//让 Muduo 继续感知对端的关闭。
    conn->forceCloseWithDelay(10.0);//延迟强制关闭连接
}

void sendStream(const Connection& conn, const HttpResponse& response, bool keepAlive, Finished next) {
    auto* loop = conn->getLoop();
    //发送响应头
    loop->queueInLoop([conn, headers = response.serialize(keepAlive)] {
        if (!conn->connected()) return;
        conn->send(headers);
    });
    //如何发送一块正文
    auto writeChunk = [conn, loop](const std::string& data) {
        if (data.empty()) return;
        char size[2 * sizeof(std::size_t)];//保存正文的长度
        //起始地址，末尾地址，数据大小，转化目标进制
        const auto encoded = std::to_chars(size, size + sizeof(size), data.size(), 16);
        std::string chunk(size, encoded.ptr);//起始位置和结束位置
        chunk += "\r\n" + data + "\r\n";
        loop->queueInLoop([conn, chunk = std::move(chunk)] {
            if (conn->connected()) 
                conn->send(chunk);
        });
    };
    //定义如何结束响应流
    auto finish = [conn, loop, keepAlive, next = std::move(next)](bool completed) {
        loop->queueInLoop([conn, completed, keepAlive, next] {
            if (!conn->connected()) return;
            if (completed) conn->send("0\r\n\r\n");
            if (completed && keepAlive) next(conn);
            else closeAfterWrite(conn);
        });
    };
    //启动流式输出
    try {
        response.stream()(std::move(writeChunk), finish);
    } catch (...) {
        finish(false);
    }
}

} // namespace

void write(const Connection& conn, const HttpResponse& response, bool keepAlive, bool headOnly, Finished next) {
    //满足流式响应就流式响应
    if (response.stream() && !headOnly && response.status() >= 200 && response.status() != 204 && response.status() != 304) {
        sendStream(conn, response, keepAlive, std::move(next));
        return;
    }
    //普通响应
    auto data = response.serialize(keepAlive, headOnly);//string 
    conn->getLoop()->queueInLoop([conn, keepAlive, data = std::move(data), next = std::move(next)] {
        if (!conn->connected()) return;
        conn->send(data);
        if (keepAlive) next(conn);
        else closeAfterWrite(conn);
    });
}

void sendError(const Connection& conn, const HttpResponse& response) {
    conn->send(response.serialize(false));
    closeAfterWrite(conn);
}
} // namespace HttpResponseWriter
