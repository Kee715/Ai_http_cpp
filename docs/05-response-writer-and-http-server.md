# 从 0 学写 C++ HTTP 框架（五）：由点成面——HttpResponseWriter 与 HttpServer 的完整请求生命周期

> 这是本系列的收官篇。前 4 篇里，我们像拼乐高一样造好了每一块独立积木：
> - **第 1 篇**：`httpSyntax`、`HttpRequest`、`HttpResponse`（协议数据）
> - **第 2 篇**：`HttpContext`（TCP 字节流有限状态机）
> - **第 3 篇**：`Router`、`Middleware`、`MiddlewareChain`（路由与洋葱拦截）
> - **第 4 篇**：`TaskExecutor`、`HttpDispatcher`（有界线程池与无连接业务编排）
>
> 现在，我们装上最后两块拼图——**`HttpResponseWriter`** 和 **`HttpServer`**，把它们全部接入 Muduo 网络引擎，走完一条 HTTP 连接从建立、解析、并发处理、普通/流式响应、长连接复用到最终回收的完整生命周期！

---

## 一、先懂 Muduo 的一条黄金法则：One Loop Per Thread

在看代码之前，零基础同学只需记住 Muduo 的一个核心设计原则：**每条 TCP 连接，从生到死只归属于某一个固定的 I/O 线程（它的 `EventLoop`）**。

在本框架的 `HttpServer` 构造函数里：

```cpp
server_.setThreadNum(2);
```

这意味着进程里有：
- **1 个主线程（Acceptor Loop）**：只负责监听端口、接受新连接，并把新连接轮流分给下面两个 I/O 线程；
- **2 个 I/O 线程**：各自守着分到的连接，负责收字节、跑 `HttpContext`、发响应、管超时定时器；
- **16 个工作线程（`TaskExecutor`）**：只负责跑中间件、路由和业务逻辑。

```mermaid
flowchart LR
    Main["主 EventLoop<br/>accept 新连接"] --> IO1["I/O 线程 1<br/>管连接 A、C…"]
    Main --> IO2["I/O 线程 2<br/>管连接 B、D…"]

    IO1 -->|提交 HttpRequest| Pool["TaskExecutor<br/>16 个业务工作线程"]
    IO2 -->|提交 HttpRequest| Pool

    Pool -->|"conn->getLoop()->queueInLoop(...)"| IO1
    Pool -->|"conn->getLoop()->queueInLoop(...)"| IO2
```

**为什么必须 `queueInLoop` 回到连接所属的 I/O 线程？**
因为每条连接的 `ConnectionState`（解析器、超时定时器）和发送顺序都只在它的归属 I/O 线程里操作——**不需要给每条连接加锁**，只要工作线程算完结果，通过 `conn->getLoop()->queueInLoop(...)` 把“写数据 + 下一步状态流转”打包投递回原 I/O 线程执行，所有连接状态天然线程安全、绝不乱序！

---

## 二、跨线程回写与流式发送：`HttpResponseWriter`

对应源码：`HttpServer/include/http/HttpResponseWriter.h`、`HttpServer/src/http/HttpResponseWriter.cpp`。

`HttpResponseWriter` 就像“后厨和前厅之间的传菜窗口”，只暴露两个函数：
- `write(conn, response, keepAlive, headOnly, next)`：由**工作线程**调用，负责把普通响应或流式响应安全交回 I/O 线程发送；只有连接可复用时才调用回调 `next(conn)`。
- `sendError(conn, response)`：只在 **I/O 线程**调用（例如解析失败 400 或线程池满载 503），立刻发完错误响应并关闭连接。

### 1. 普通响应路径：工作线程序列化，I/O 线程发送

```cpp
auto data = response.serialize(keepAlive, headOnly); // 在工作线程拼好完整报文字符串
conn->getLoop()->queueInLoop([conn, keepAlive, data = std::move(data), next = std::move(next)] {
    if (!conn->connected()) return;
    conn->send(data);
    if (keepAlive) next(conn);
    else closeAfterWrite(conn);
});
```

细节很讲究：字符串拼接（`serialize`）留在工作线程做，不占用宝贵的 I/O 线程 CPU；投递回 I/O 线程后先检查 `conn->connected()`（防止业务处理期间客户端早就断开了），再发出去。

### 2. 流式响应路径：从 0 看懂 `Transfer-Encoding: chunked`

当 `response.stream()` 存在、不是 `HEAD` 请求、且状态码允许带正文（`>= 200 && != 204 && != 304`）时，`write()` 会走 `sendStream()`。

HTTP/1.1 的分块传输编码（Chunked Encoding）规则非常简单：
- 先发带 `Transfer-Encoding: chunked\r\n` 的响应头和空行；
- 之后每来一块数据，前面拼上**这块字节数的十六进制表示** + `\r\n`，再跟上数据 + `\r\n`；
  例如发送 5 字节 `"hello"`，实际发到网络上的是：`5\r\nhello\r\n`；发送 16 字节则是 `10\r\n<16字节>\r\n`；
- 全部发完后，发送一块长度为 0 的结束块：`0\r\n\r\n`。

`sendStream()` 把这套协议封装成两个极简回调 `writeChunk` 和 `finish`，交给业务层（第 1 篇的 `StreamBody`）去调用：

```mermaid
sequenceDiagram
    participant Biz as 业务层 / 异步生成协程<br/>（如 AI 聊天流）
    participant Writer as HttpResponseWriter::sendStream
    participant IO as 连接所属的 Muduo I/O 线程
    participant Client as 客户端

    Writer->>IO: 1. queueInLoop：发送响应头<br/>（含 Transfer-Encoding: chunked）
    IO->>Client: HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n

    Writer->>Biz: 2. 调用 response.stream()(writeChunk, finish)

    loop AI 每生成一段文本
        Biz->>Writer: writeChunk(data)
        Note over Writer: std::to_chars(..., 16) 转十六进制<br/>拼成 "{hex}\r\n{data}\r\n"
        Writer->>IO: queueInLoop：发送该 chunk
        IO->>Client: {hex}\r\n{data}\r\n
    end

    alt 正常结束：finish(true)
        Biz->>Writer: finish(true)
        Writer->>IO: queueInLoop：发送 "0\r\n\r\n"
        IO->>Client: 0\r\n\r\n（客户端确认完整结束）
        Note over IO: 若 keepAlive，调用 next(conn) 复用连接；<br/>否则 closeAfterWrite(conn)
    else 中途异常：finish(false) 或抛出异常
        Biz->>Writer: finish(false)
        Writer->>IO: queueInLoop：不发 0 块！直接 closeAfterWrite(conn)
        Note over Client: 连接在未收到 0\r\n\r\n 前断开，<br/>客户端明确知道流被意外中断
    end
```

留意 `finish(false)` 的严谨之处：**流式输出中途出错时，绝不发送 `0\r\n\r\n` 结束块，也绝不复用连接**。这样浏览器或 Qt 客户端就能准确区分“回答正常说完了”和“说到一半断掉了”。

### 3. 优雅关闭的 4 行代码：`closeAfterWrite()`

什么时候不能直接 `forceClose()`？——当你刚刚 `conn->send(response)` 把 `400 Bad Request` 或 `Connection: close` 响应塞进发送缓冲区时！如果立刻强行关闭连接，内核可能还没把响应发出去，客户端只能收到一个冷冰冰的 `Connection reset by peer`。

看 `closeAfterWrite()` 的 4 行教科书级写法：

```cpp
void closeAfterWrite(const Connection& conn) {
    conn->inputBuffer()->retrieveAll(); // 1. 丢弃后续未读输入，不再解析新请求
    conn->shutdown();                   // 2. 半关闭：只关闭写方向（等缓冲区数据发完再发 TCP FIN）
    conn->startRead();                  // 3. 恢复读监听，让 Muduo 感知客户端收到 FIN 后发回的 EOF
    conn->forceCloseWithDelay(10.0);    // 4. 10 秒兜底：如果客户端赖着不关连接，强行回收文件描述符！
}
```

这 4 行环环相扣：
- 第 2 步 `shutdown()` 保证客户端一定能完整收到最后一个响应；
- 第 3 步 `startRead()` 非常关键——因为前面收到请求时调用过 `stopRead()`，如果不恢复读事件，服务端就感知不到对端关闭了连接；
- 第 4 步 `forceCloseWithDelay(10.0)` 防止恶意客户端“只读不关”，避免服务器的文件描述符（FD）被耗光。

---

## 三、总控集成：`HttpServer` 串起完整请求生命周期

对应源码：`HttpServer/include/http/HttpServer.h`、`HttpServer/src/http/HttpServer.cpp`。

### 1. 每条连接的私有口袋：`ConnectionState` 与空闲超时

当客户端连上来时，`onConnection()` 会给这条连接挂上一个专属状态结构：

```cpp
struct ConnectionState {
    HttpContext parser;          // 本连接当前正在使用的 HTTP 状态机
    muduo::net::TimerId timeout; // 本连接的空闲超时定时器句柄
};
```

通过 Muduo 的 `conn->setContext(ConnectionState{})` 存入连接内部。因为只有该连接所属的 I/O 线程会访问它，全程**零锁开销**。

再看超时定时器 `armTimeout()`：

```cpp
void armTimeout(const Connection& conn, ConnectionState& state, double seconds) {
    auto* loop = conn->getLoop();
    loop->cancel(state.timeout); // 先取消旧定时器
    state.timeout = loop->runAfter(seconds, [weak = std::weak_ptr<muduo::net::TcpConnection>(conn)] {
        if (auto active = weak.lock()) active->forceClose();
    });
}
```

这里有两个好习惯值得初学者直接抄作业：
1. **用 `std::weak_ptr` 捕获 `conn`**，而不是 `shared_ptr`——这样定时器不会强行拽住已经断开的连接不让它释放，触发时 `weak.lock()` 成功才关闭。
2. **定时器只在“等输入”和“等慢客户端排空输出”时启动**。一旦解析出完整请求，进入业务处理和流式生成前就会 `cancel(state.timeout)`，所以 AI 生成耗时 30 秒以上时绝不会被空闲超时误杀！

此外，启动参数（`AI_HTTP_IDLE_SECONDS`、`AI_HTTP_WORKERS`、`AI_HTTP_QUEUE_LIMIT`）通过 `configuredSize()` 读取，里面还特意写了 `number > (maximum - d) / 10` 来防十进制累加乘法溢出，避免配置错误把系统资源打爆。

### 2. 全景图：一条 HTTP 请求从进来到出去的完整一生

把前 4 篇加上本篇全部拼起来，就是下面这张完整的生命周期全景图：

```mermaid
flowchart TD
    Connect["1. 客户端建立 TCP 连接<br/>onConnection: 绑定 ConnectionState + 启动空闲超时"] --> ReadEv["2. 收到网络字节<br/>onMessage → readRequest"]

    ReadEv --> Parse{"3. HttpContext::parse(buffer)<br/>（第 2 篇）"}
    Parse -->|NeedMore| WaitMore["重设空闲超时 + startRead()<br/>等待后续字节"]
    Parse -->|Error| SendErr["取消超时 → sendError(400/411/413/431)<br/>优雅关闭连接"]
    Parse -->|Complete| StopR["4. 取消超时 + conn->stopRead()<br/>暂停读入，后续粘包留在 inputBuffer"]

    StopR --> Submit{"5. HttpDispatcher::submit()<br/>投入 TaskExecutor 队列（第 4 篇）"}
    Submit -->|false 队列满| Send503["sendError(503 Service Unavailable)<br/>优雅关闭连接"]
    Submit -->|true 入队成功| Worker["6. 工作线程取出任务：<br/>MiddlewareChain → Router → Handler（第 3 篇）"]

    Worker --> Reply["7. HttpResponseWriter::write()<br/>普通报文或 Chunked 流式回写 I/O 线程"]

    Reply -->|不可复用或流中途异常| Close["closeAfterWrite()<br/>清空输入 → shutdown → startRead → 10s 强关"]
    Reply -->|可复用且正常结束| Sent["8. onResponseSent(conn)"]

    Sent --> Drain{"outputBuffer 还有待写数据？<br/>（慢客户端保护）"}
    Drain -->|是| WaitDrain["重设超时 + 注册 WriteCompleteCallback<br/>等缓冲区排空后再回调 onResponseSent"]
    Drain -->|否| Reset["9. 重置解析器：<br/>state.parser = HttpContext{}"]

    Reset --> Leftover{"inputBuffer 里已有下一条粘包数据？"}
    Leftover -->|是| ReadEv
    Leftover -->|否| Idle["重设空闲超时 + conn->startRead()<br/>复用这条 TCP 连接等待下一条请求！"]
```

### 3. 读懂这张图里最硬核的 3 个工程细节

很多初学者把 HTTP 解析和路由写完就以为大功告成了，其实下面这 3 个藏在 `HttpServer.cpp` 里的细节，才决定了服务器在高并发和异常客户端下能不能稳如泰山：

#### 细节 ①：为什么解析出完整请求后要立刻 `conn->stopRead()`？
```cpp
// 暂停这一条连接的读取。后续请求的原始字节留在输入缓冲区。
conn->stopRead();
dispatch(conn, parser.request(), parser.keepAlive());
```
HTTP/1.1 规定同一条连接上的响应必须**严格按请求顺序返回**。如果当前这条请求还没处理完，又继续从 socket 读入第 2、第 3 条请求并发扔进线程池，不仅可能导致第 2 条响应抢先发到第 1 条前面，还可能被恶意客户端靠单条连接疯狂塞请求打爆内存。
调一次 `stopRead()`，把单条连接上的请求自然串行化（与此同时，其他几百条连接依然在自由并发！），干净又安全。

#### 细节 ②：慢客户端背压 —— `onResponseSent()` 里的输出缓冲区排空
```cpp
if (conn->outputBuffer()->readableBytes() != 0) {
    armTimeout(conn, state, idleSeconds_);
    conn->setWriteCompleteCallback([this](const Connection& ready) {
        ready->setWriteCompleteCallback({});
        if (ready->connected()) onResponseSent(ready);
    });
    return;
}
```
如果对端网络极差，刚才发出去的 50 KB 响应还积压在 Muduo 的 `outputBuffer` 里没发完，此时立刻读下一条请求继续往里塞数据，服务器内存就会被慢客户端越撑越大。
所以 `onResponseSent` 会先检查 `outputBuffer`：只要还有积压，就先等 `WriteCompleteCallback` 通知“全部发空了”，再继续处理下一条请求；同时挂上 `armTimeout`，如果慢客户端彻底卡死不收数据，超时自动断开。

#### 细节 ③：Keep-Alive 复用的“两连击”：重置解析器 + 优先消费残留缓冲区
```cpp
state.parser = HttpContext{};
// 已经读入的字节不会再次触发网络读事件，优先解析缓冲区中的下一条请求。
auto* buffer = conn->inputBuffer();
if (buffer->readableBytes() != 0) {
    readRequest(conn, buffer);
    return;
}
armTimeout(conn, state, idleSeconds_);
conn->startRead();
```
- **第一步 `state.parser = HttpContext{}`**：直接回答了第 2 篇思考题 2！旧的 `HttpContext` 停在 `State::Complete`，必须重置为一个崭新的 `State::RequestLine` 实例，才能解析下一条请求。
- **第二步检查 `inputBuffer()->readableBytes() != 0`**：非常容易踩坑！假设客户端一口气发了两条管线化请求（`GET /health...\r\n\r\nGET /health...\r\n\r\n`），第一次读 socket 时已经把两条全读进 Muduo 的 `inputBuffer` 里了。处理完第一条后，操作系统内核 socket 里已经没有新字节了，**epoll 不会再触发读事件**！如果不主动检查 `inputBuffer` 并再调一次 `readRequest`，第二条请求就会永远死等直到超时！

---

## 四、用回归测试亲眼见证这套机制

项目专门写了一个非常硬核的端到端连接生命周期测试 `tests/connection_lifecycle_test.py`。它会把服务器进程的文件描述符上限故意压低到 `128`，然后连续轰炸 6 个极端场景：

1. **长连接高频复用**：同一个 TCP socket 连续发 120 次 `GET /health`，最后发 `Connection: close` 正常关闭；
2. **短连接 FD 回收**：连续建立并关闭 625 次短连接（远超 128 的 FD 上限！），验证没有一个 socket 泄漏；
3. **管线化 + 客户端半关闭**：一口气发 2 条粘在一起的请求并立刻 `shutdown(SHUT_WR)`，验证两条 `200 OK` 都能完整收到；
4. **分段正文粘包续读**：第一条完整 + 第二条只发一半正文，先收完第一条响应，再补齐第二条正文并紧跟一条错误报文，验证严格按序返回 `200` → `404` → `400`；
5. **格式错误响应**：发送 `BAD\r\n\r\n`，收到 `400 Bad Request` 并正常关闭；
6. **流氓客户端超时回收**：客户端收到响应后故意不关闭 socket，验证 10 秒后服务端自动强制回收 FD。

如果已经编译了服务端且 8080 端口空闲，你可以直接跑一遍：

```bash
python3 tests/connection_lifecycle_test.py --server ./build/ai_http_server --port 8080
```

---

## 五、全系列复盘：从点到面的完整知识树

恭喜你读完了整个系列！把 5 篇文章放在一起回头看，你会发现整个 `HttpServer/` 框架其实只有 **10 个职责纯粹的类**，层层相扣：

| 层次 | 篇章 | 核心类 | 一句话定位 |
| :--- | :---: | :--- | :--- |
| **点 · 协议数据** | 第 1 篇 | `httpSyntax` | 零拷贝 `trim`、ASCII `lower`、`token` 字符校验 |
| **点 · 协议数据** | 第 1 篇 | `HttpRequest` | 私有构造 + 友元写入的只读请求模型（Query、Header、Cookie） |
| **点 · 协议数据** | 第 1 篇 | `HttpResponse` | 防注入响应构造器，支持普通报文与流式回调抽象 |
| **点 · 状态机** | 第 2 篇 | `HttpContext` | TCP 字节流上的增量状态机，搞定拆包、粘包与长度防线 |
| **线 · 业务组件** | 第 3 篇 | `Router` | 静态优先 + `:param` 动态路径分发与结构查重 |
| **线 · 业务组件** | 第 3 篇 | `Middleware` / `MiddlewareChain` | 洋葱模型：正向 `before`（可短路）+ 逆序 `after`（含日志与 CORS） |
| **线 · 并发编排** | 第 4 篇 | `TaskExecutor` | 有界队列业务线程池：非阻塞背压 + 优雅停机 |
| **线 · 并发编排** | 第 4 篇 | `HttpDispatcher` | 不持有连接状态的业务引擎：串联线程池、中间件、路由与 500 兜底 |
| **面 · 网络集成** | 第 5 篇 | `HttpResponseWriter` | 跨线程 `queueInLoop` 发送、Chunked 分块编码与 4 步优雅关闭 |
| **面 · 网络集成** | 第 5 篇 | `HttpServer` | Muduo 双 I/O 线程总控：连接上下文、超时、`stopRead`、慢客户端排空与 Keep-Alive 复用 |

### 下一步怎么继续读这个项目？

现在你已经彻底打通了 `HttpServer/` 框架层。当你再打开业务入口 `AIApps/ChatServer/src/ChatServer.cpp` 时，会发现一切变得无比亲切：
- `ChatServer` 只是持有一个 `HttpServer`，往里面 `addMiddleware(...)` 和 `addRoute(...)`；
- 普通接口（注册、登录、会话列表）直接返回普通 `HttpResponse`；
- 聊天流式接口 `POST /chat/stream`（`ChatHandler::stream`）则是往 `HttpResponse` 里塞了一个 `setStream(...)` 回调，把生成任务交给了基于 C++20 协程的 `GenerationQueue`，每当大模型吐出一个字，就调一次 `writeChunk`，顺着你刚学完的 `HttpResponseWriter` 实时推送到网页和 Qt 桌面端！

从“一个字符串工具函数”到“能承载 AI 实时流式对话的异步 HTTP 服务器”，你已经完整走过一遍由点到面的架构设计之路。祝学习顺利！
