# 从 0 学写 C++ HTTP 框架（二）：用有限状态机啃下 TCP 字节流——HttpContext 详解

> 上一篇我们造好了两个纯数据“信封”：`HttpRequest` 和 `HttpResponse`。
> 但现实中，网络并不会每次都乖乖把一整条 HTTP 请求一次性交给你。这一篇我们沿着架构图往上走一层，看 **`HttpContext`** 如何用**有限状态机（FSM）**把杂乱无章的 TCP 字节流，一点点精准解析成合法的 `HttpRequest`。

---

## 本篇在整体架构中的位置

```mermaid
flowchart LR
    TCP["TCP 字节流<br/>（Muduo Buffer）"] --> Ctx["【本篇】HttpContext<br/>有限状态机增量解析"]
    Ctx -->|NeedMore| Wait["保留进度，等下一次数据"]
    Ctx -->|Error| Err["记录错误码 400/411/413/431"]
    Ctx -->|Complete| Req["产出一个完整只读的 HttpRequest"]
    Req --> Next["交给路由与中间件（第 3 篇）"]
```

---

## 一、从 0 理解：为什么不能“一次把请求读完”？

很多刚学网络编程的同学会以为：客户端调用一次 `send()` 发一条 HTTP 请求，服务端调用一次 `recv()` 就能刚好收到这一整条请求。

**在 TCP 里，这是完全错误的。**
TCP 是**面向字节流**的协议，它把数据看作水管里流淌的水，而不是一封封分好的信件。服务端从内核缓冲区读到的数据，经常会出现下面两种情况：

```mermaid
flowchart TB
    subgraph S1["情况 A：拆包（半包）—— 一条请求被切碎成多次到达"]
        A1["第 1 次收到：<br/>POST /chat HTTP/1.1\\r\\nContent-Len"] --> A2["第 2 次收到：<br/>gth: 5\\r\\n\\r\\nHe"] --> A3["第 3 次收到：<br/>llo"]
    end

    subgraph S2["情况 B：粘包 —— 两条请求黏在同一次读取里"]
        B1["一次收到：<br/>GET /a HTTP/1.1\\r\\n\\r\\nGET /b HTTP/1.1\\r\\n\\r\\n"]
    end
```

这就带来了一个核心问题：
- **拆包时**：解析到一半发现数据不够，不能直接报错，也不能把刚才解析完的请求行扔掉重来——必须**记住当前解析到了哪一步**，等下一次字节到来时接着往下走。
- **粘包时**：第一条请求的正文结束后，绝对不能多读后面第二条请求的哪怕 1 个字节——必须把剩余字节**完好留在缓冲区**，留给下一轮解析。

解决这两个问题的经典武器，就是**有限状态机（Finite State Machine）**，而在本项目里，承载这个状态机的类就是 `HttpContext`。

---

## 二、先看全貌：HttpContext 的状态机长什么样？

对应源码：`HttpServer/include/http/HttpContext.h`、`HttpServer/src/http/HttpContext.cpp`。

每条 TCP 连接都会拥有一个独立的 `HttpContext` 实例。它内部用枚举 `State` 记住**自己解析到了哪一关**，对外用枚举 `Result` 告诉调用者**这一轮解析的结果**：

- **内部进度 `State`**：`RequestLine`（等请求行）→ `Headers`（等请求头）→ `Body`（等正文）→ `Complete`（完成）或 `Error`（出错）
- **对外返回值 `Result`**：
  - `NeedMore`：数据还没收齐，别急，下次收到数据再调我；
  - `Complete`：一条完整请求出炉了，可以调用 `request()` 拿走；
  - `Error`：格式非法或超出限制，通过 `errorStatus()` / `errorReason()` / `errorBody()` 拿到错误响应发给客户端。

完整状态转移图如下：

```mermaid
stateDiagram-v2
    [*] --> RequestLine: 新建 HttpContext

    RequestLine --> RequestLine: 没找到 \r\n 且未超 8192B<br/>(返回 NeedMore)
    RequestLine --> Headers: 读到完整请求行且格式合法
    RequestLine --> Error: 超长(431) 或 请求行非法(400)

    Headers --> Headers: 读到合法请求头行<br/>继续读下一行
    Headers --> Headers: 没找到 \r\n 且未超 8192B<br/>(返回 NeedMore)
    Headers --> Body: 读到空行 \r\n<br/>(且 POST 带有 Content-Length)
    Headers --> Error: 超长(431) / 头非法(400) /<br/>Body超限(413) / POST缺长度(411)

    Body --> Body: readableBytes() < contentLength_<br/>(不消费，返回 NeedMore)
    Body --> Complete: 收齐 contentLength_ 字节<br/>精确消费后写入 body_

    Complete --> [*]
    Error --> [*]
```

你会发现，`HttpContext` 的成员变量刚好就是维持这张图所需的全部上下文：

```cpp
State state_ = State::RequestLine; // 当前解析进度
bool keepAlive_ = true;            // HTTP/1.1 默认长连接
HttpRequest request_;              // 正在逐步填充的请求对象

std::size_t headerBytes_ = 0;      // 请求行 + 请求头累计已读字节数（防超长）
std::size_t contentLength_ = 0;    // 正文应该有多少字节
bool hasContentLength_ = false;    // 是否出现过 Content-Length（防重复）

int errorStatus_ = 0;              // 失败时的 HTTP 状态码
std::string errorReason_;          // 失败原因短语
std::string errorBody_;            // 失败 JSON 正文
```

---

## 三、认识输入缓冲区：Muduo `Buffer` 是怎么配合状态机的？

`HttpContext::parse(muduo::net::Buffer* buffer)` 接收一个 Muduo 的 `Buffer` 指针。如果你没用过 Muduo，可以把它理解成一个带“读指针”和“写指针”的动态字节数组：

```text
+------------------+--------------------------+------------------+
|  已消费（可回收）  |    可读数据 readableBytes  |    空闲可写空间    |
+------------------+--------------------------+------------------+
                   ^                          ^
                 peek()                    写指针
```

`HttpContext` 只用到了它的 5 个极其直观的方法：
1. `buffer->peek()`：返回当前**未读数据的首地址**（只看不拿）。
2. `buffer->readableBytes()`：当前一共有多少字节还没读。
3. `buffer->findCRLF()`：在可读区间里找第一个 `\r\n` 的位置，找不到返回 `nullptr`。
4. `buffer->retrieve(n)`：把读指针往后移 `n` 字节，表示“这 `n` 字节我已经消费掉了”。
5. `buffer->retrieveAsString(n)`：取出 `n` 字节做成 `std::string`，同时把读指针往后移 `n` 字节。

**核心纪律**：只有确定一段数据**完整**了（找到 `\r\n`，或凑够了 `contentLength_` 字节），才调用 `retrieve` 把它消费掉；只要数据还差 1 个字节，就坚决不移动读指针，直接返回 `NeedMore`。

---

## 四、逐段拆解 `parse()` 的三大核心步骤

`HttpContext::parse()` 内部是一个 `while (true)` 循环——只要缓冲区里还有足够的数据，它就会一口气连续推进状态（比如从 `RequestLine` 一路跑到 `Complete`），直到缺数据、出错或完成为止。

### 第 1 步：解析请求行（`parseRequestLine`）

收到以 `\r\n` 结尾的第一行（例如 `POST /chat/stream?lang=zh HTTP/1.1`），函数按两个空格把它切成三段：`method`、`target`、`version`：

```cpp
if (!httpSyntax::isToken(method) || version != "HTTP/1.1" ||
    target.empty() || target.front() != '/') {
    return false;
}
for (unsigned char c : target) {
    if (c <= 0x20 || c == 0x7f || c == '#') return false;
}
const auto mark = target.find('?');
request_.method_ = method;
request_.version_ = version;
request_.path_ = target.substr(0, mark);
return mark == std::string_view::npos || request_.storeQuery(target.substr(mark + 1));
```

这里有几个初学者值得记住的协议细节：
- **只接受 `HTTP/1.1`**，且请求路径必须以 `/` 开头（origin-form）；
- **`target` 中不能包含空白、控制字符或 `#`**：空格说明请求行里多余了空格，`#` 是浏览器本地锚点（fragment），按规范不会发给服务端；
- 发现 `?` 就把前后拆成 `path_` 和 `query_`，并调用我们在第 1 篇学过的 `request_.storeQuery(...)` 完成解码；如果 Query 里有 `%zz` 或 `%00` 等非法编码，`storeQuery` 返回 `false`，整条请求直接判 `400 Bad Request`。

### 第 2 步：解析请求头（`parseHeader`）

切到 `State::Headers` 后，每读到一行非空文本就送进 `parseHeader`：

1. **格式检查与规范化**
   - 必须包含冒号 `:`；
   - 冒号左边的字段名必须是合法的 `isToken`（注意：`Content-Length : 0` 冒号前多了一个空格，会因为空格不在 token 字符集里被直接判 400！这是 RFC 7230 严格禁止的）；
   - 字段名转小写，字段值用 `httpSyntax::trim` 去掉首尾空格和 `\t`；
   - 检查字段值里有没有控制字符（`< 0x20` 且不是 `\t`，或 `0x7f`），防止注入。

2. **重点照顾 3 个影响协议语义的请求头**

   | 请求头 | 处理逻辑 | 为什么这样设计？ |
   | :--- | :--- | :--- |
   | `connection` | 按逗号拆分各项，去掉首尾空白并转小写，只要出现 `"close"` 就置 `keepAlive_ = false` | HTTP/1.1 默认保持长连接；即便客户端发多个选项如 `Connection: keep-alive, close`，只要包含 `close` 就必须关闭连接 |
   | `transfer-encoding` | 直接返回 `false`（400） | 当前框架只支持 `Content-Length` 定长请求体，不支持客户端分块上传；明确拒绝而不是默默忽略，可以避免安全隐患 |
   | `content-length` | 拒绝重复出现；只允许纯数字；用 `std::from_chars` 转整数；若溢出或超过 `maxBody`（65536）直接调用 `fail(413, ...)` | 两个不同的 `Content-Length` 是 HTTP 请求走私攻击的常见手段，所以重复头直接 400；超长纯数字（如 `999999999999999999999`）不会导致 `stoi` 崩溃，而是体面地返回 `413 Payload Too Large` |

3. **遇到空行 `line.empty()`**
   - 空行标志着所有请求头都读完了。
   - 这里有一条专门的保护：`if (request_.method() == "POST" && !hasContentLength_)` → 返回 **`411 Length Required`**（要求 POST 请求显式声明正文长度）。
   - 否则切到 `State::Body`（对于没有正文的 `GET` 请求，`contentLength_` 默认是 `0`，下一轮循环会立刻满足 `readableBytes() >= 0` 并转成 `Complete`！）。

### 第 3 步：读取请求体（`State::Body`）

代码干净得只有短短几行：

```cpp
if (state_ == State::Body) {
    // 正文尚未收齐时，不消费已有数据。
    if (buffer->readableBytes() < contentLength_) {
        return Result::NeedMore;
    }

    request_.body_ = buffer->retrieveAsString(contentLength_);
    state_ = State::Complete;
    continue;
}
```

正是这 6 行代码，同时优雅解决了**拆包**和**粘包**：
- **拆包**：假设声明了 `Content-Length: 5`，但现在缓冲区里只有 2 字节，直接返回 `NeedMore`，那 2 字节安安静静待在缓冲区里，等剩下 3 字节到了凑够 5 字节再一起取走；
- **粘包**：如果缓冲区里有 10 字节（前 5 字节是本条请求的正文，后 5 字节是下一条请求），`retrieveAsString(5)` 只拿走前 5 字节，后 5 字节纹丝不动留给下一次解析！

---

## 五、防打爆内存：容易被新手忽略的 4 条安全护栏

写玩具解析器时大家常常只管“正常报文能跑通”，但真实的 HTTP 服务器面对的是不可信的网络输入。`HttpContext` 在短短 160 行里布了 4 道非常扎实的防线：

1. **未找到 `\r\n` 时也要检查头部总长（防 Slowloris / 超长行内存耗尽）**
   ```cpp
   const char* crlf = buffer->findCRLF();
   if (!crlf) {
       if (headerBytes_ + buffer->readableBytes() > maxHeader) { // maxHeader = 8192
           return fail(431, "Request Header Fields Too Large", R"({"error":"headers too large"})");
       }
       return Result::NeedMore;
   }
   ```
   试想如果恶意客户端连上来，不停发送 `'A'` 却**永远不发 `\r\n`**。如果不写这句判断，服务器就会一直等 `\r\n`，把内存撑爆。加上这句后，只要累计字节数超过 `8192`，立刻返回 `431` 断掉连接。
2. **正文上限 `maxBody = 65536`（64 KB）**
   在解析 `Content-Length` 阶段就提前拦截并返回 `413`，根本不等对方把几个 GB 的垃圾数据传过来。
3. **错误状态锁死（Sticky Error）**
   一旦进入 `State::Error`，后续就算误调 `parse()` 也会直接返回 `Result::Error`，不会把错误状态覆盖掉。
4. **未完成禁止访问 `request()`**
   ```cpp
   const HttpRequest& HttpContext::request() const {
       if (state_ != State::Complete) {
           throw std::logic_error("request is not complete");
       }
       return request_;
   }
   ```
   强制调用方必须先确认 `parse() == Result::Complete`，绝不暴露解析到一半的半成品对象。

---

## 六、跟着真实单元测试，走一遍“拆包 + 粘包”全过程

结合 `tests/http_request_test.cpp` 里的 `checkFragmentedRequest()`，我们用一张图直观看看两次投喂数据后 `HttpContext` 和 `Buffer` 的变化：

```mermaid
sequenceDiagram
    participant Net as 模拟网络输入
    participant Buf as Muduo Buffer
    participant Ctx as HttpContext

    Net->>Buf: 投喂第 1 批数据：<br/>请求行 + 3 个请求头 + 空行 + " H" (正文仅 2/5 字节)
    Ctx->>Buf: parse(&buffer)
    Note over Ctx: 1. 消费请求行 → State::Headers<br/>2. 消费 3 行请求头(记录 contentLength_=5)<br/>3. 消费空行 → State::Body<br/>4. 发现 readableBytes()==2 < 5
    Ctx-->>Net: 返回 Result::NeedMore（" H" 留在 Buffer 未消费）

    Net->>Buf: 投喂第 2 批数据："i \nextra"
    Note over Buf: 此时 Buffer 中共有 10 字节：" Hi \nextra"
    Ctx->>Buf: parse(&buffer)
    Note over Ctx: 仍在 State::Body！<br/>发现 readableBytes()==10 >= 5<br/>精确 retrieveAsString(5) → " Hi \n"
    Ctx-->>Net: 返回 Result::Complete<br/>Buffer 中精确剩余 5 字节 "extra" 给下一条请求
```

看看这里最爽的地方：**两次 `parse()` 之间，前面解析好的请求行和请求头完全不需要重来**，因为 `state_` 已经停在了 `State::Body`；第二次数据一来，直接续上，拿走精确的 5 字节正文，把黏在后面的 `"extra"` 原封不动留了下来。

---

## 七、本篇小结与思考题

### 1. 一句话总结 `HttpContext`
`HttpContext` 是一台**与网络循环解耦的增量解析状态机**：给它喂 `muduo::net::Buffer`，它就告诉你“不够（`NeedMore`）”、“错了（`Error` + 状态码）”还是“好了（`Complete` + 只读 `HttpRequest`）”。

### 2. 留给自己的 3 个思考题

1. 如果一个合法的 HTTP/1.1 `GET` 请求没有任何请求体（也没有 `Content-Length` 头），在 `HttpContext::parse()` 读到空行进入 `State::Body` 后，它是怎么结束并变成 `State::Complete` 的？
2. 当一条 TCP 长连接（Keep-Alive）处理完第一条请求后，准备解析同一连接上的第二条请求时，能直接拿同一个 `HttpContext` 继续调 `parse()` 吗？还是必须重置它？（提示：看看 `parse()` 开头对 `state_ == State::Complete` 的处理，第 5 篇我们会在 `HttpServer` 里揭晓答案。）
3. 现在我们已经能从 TCP 字节流稳定产出一个个合法的 `HttpRequest` 了。接下来怎么根据它的 `method` 和 `path`（比如 `/chat/sessions/123`）找到对应的业务处理函数，又怎么在不污染每个业务函数的前提下统一加上日志和跨域（CORS）检查？

---

> **下一篇预告**：《从 0 学写 C++ HTTP 框架（三）：让请求各找各家——Router 路由与 Middleware 洋葱模型》
> 我们将走出“协议解析”，进入业务解耦层，看看如何用不到 150 行代码实现静态/动态路由和可扩展的洋葱中间件链。
