#pragma once

#include "http/HttpResponse.h"
#include <muduo/net/TcpConnection.h>

namespace HttpResponseWriter {
using Connection = muduo::net::TcpConnectionPtr;
using Finished = std::function<void(const Connection&)>;

// 工作线程生成报文，I/O 线程发送。只有连接可复用时才调用下一步。
void write(const Connection& conn, const HttpResponse& response, bool keepAlive, bool headOnly, Finished next);

// 只在 I/O 线程调用。
void sendError(const Connection& conn, const HttpResponse& response);
}
