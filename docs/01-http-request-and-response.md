# 从 0 学写 C++ HTTP 框架（一）：先把“信封”造好——HttpSyntax、HttpRequest 与 HttpResponse

> 本系列基于本仓库的 `HttpServer/` 模块，按照 **“点（独立协议类）→ 线（核心业务组件）→ 面（网络综合集成）”** 的顺序，带你从 0 理解一个可运行的 C++ HTTP/1.1 框架是如何搭起来的。
>
> **本篇目标**：暂时忘掉 socket、epoll、线程池和 Muduo。我们先只看框架最底层、完全不依赖网络和多线程的三个纯协议组件：`httpSyntax`、`HttpRequest` 和 `HttpResponse`。

---

## 系列学习地图

在动笔写服务器之前，先把整个 `HttpServer/` 框架的层次摊开来看。每一层都只依赖更底层，本篇聚焦在最底部的**协议数据层**：

```mermaid
flowchart TB
    subgraph L3["面：网络集成层（第 5 篇）"]
        Server["HttpServer<br/>Muduo 连接管理 / 超时 / 复用"]
        Writer["HttpResponseWriter<br/>跨线程发送 / Chunked 分块"]
    end

    subgraph L2["线：业务与并发组件（第 2 ~ 4 篇）"]
        Ctx["HttpContext<br/>TCP 字节流状态机解析（第 2 篇）"]
        Router["Router & Middleware<br/>路径匹配 / 洋葱模型（第 3 篇）"]
        Disp["TaskExecutor & HttpDispatcher<br/>有界线程池 / 业务编排（第 4 篇）"]
    end

    subgraph L1["点：协议数据层（本篇）"]
        Syntax["httpSyntax<br/>基础语法工具"]
        Req["HttpRequest<br/>请求数据模型"]
        Resp["HttpResponse<br/>响应数据模型"]
    end

    Server --> Ctx
    Server --> Disp
    Server --> Writer
    Disp --> Router
    Ctx --> Req
    Ctx --> Syntax
    Req --> Syntax
    Router --> Req
    Router --> Resp
    Writer --> Resp
```

**为什么要从这三个类开始学？**
因为它们没有任何外部依赖（甚至不 `#include` 任何 Muduo 头文件），纯靠 C++ 标准库就能跑通。把“请求长什么样”和“响应怎么拼”搞清楚，后面学状态机、路由和网络 I/O 时，脑子里就始终有清晰的输入和输出。

---

## 一、先从 0 认识：一条 HTTP 报文到底长什么样？

浏览器和服务器在 TCP 连接上传输的，本质上是一串**按特定格式排版的文本（加上可选的二进制正文）**。

### 1. 一条典型的 HTTP/1.1 请求

```http
POST /chat/stream?lang=zh&tag=c%2B%2B HTTP/1.1\r\n
Host: 127.0.0.1:8080\r\n
Content-Type: application/json\r\n
Cookie: theme=dark; auth_session=AbC==\r\n
Content-Length: 31\r\n
\r\n
{"sessionId":"1","question":"hi"}
```

它严格由 4 部分组成：
1. **请求行**：`方法 空格 路径(?查询参数) 空格 协议版本\r\n`（注意换行必须是 `\r\n`，即 CRLF）。
2. **请求头**：若干行 `名称: 值\r\n`。
3. **空行**：单独一个 `\r\n`，标志着“头部结束，下面开始是正文”。
4. **请求体（Body）**：长度由 `Content-Length` 指定的原始字节。

### 2. 一条典型的 HTTP/1.1 响应

```http
HTTP/1.1 200 OK\r\n
Content-Type: application/json;charset=utf-8\r\n
Content-Length: 15\r\n
Connection: keep-alive\r\n
\r\n
{"status":"ok"}
```

结构完全对称：**状态行 + 响应头 + 空行 + 响应体**。

### 3. 为什么要封装成类，而不是直接传字符串？

如果把原始报文直接扔给业务函数（比如登录、聊天接口），每个接口都要自己去切空格、找 `\r\n`、把 `%2B` 解码成 `+`、忽略请求头大小写、防拼装出错……很快代码就会一团糟。

所以我们需要把原始文本封装成两个“标准信封”：
- **`HttpRequest`**：进来的信封，解析完后供路由、中间件和业务层**安全只读**；
- **`HttpResponse`**：出去的信封，业务层只管填状态码、响应头和正文，由它统一、安全地**序列化成合法的 HTTP 报文**。

---

## 二、最小基石 `httpSyntax`：30 行代码里的协议规范

对应源码：`HttpServer/src/http/HttpSyntax.h`。

这是一个只供 `HttpServer` 内部使用的工具头文件（所以放在 `src/http/` 而不是对外暴露的 `include/http/`），里面只有 3 个非常短的内联函数，但每一行都紧扣 HTTP/1.1 规范：

```cpp
namespace httpSyntax {

// 1. 去掉首尾的 HTTP 可选空白（OWS）
inline std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

// 2. ASCII 转小写
inline std::string lower(std::string_view text) {
    std::string result(text);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return result;
}

// 3. 校验合法的 HTTP token
inline bool isToken(std::string_view text) {
    constexpr std::string_view allowed =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^_`|~";
    return !text.empty() && text.find_first_not_of(allowed) == std::string_view::npos;
}

} // namespace httpSyntax
```

别小看这 30 行，初学者最容易踩的 3 个坑都在这里被避开了：

1. **为什么 `trim` 只裁剪空格 `' '` 和制表符 `'\t'`？**
   - HTTP 规范定义的可选空白（OWS, Optional Whitespace）**只有 SP（空格）和 HTAB（`\t`）**。
   - 它不会去动字符串**中间**的空格，也不会默默吞掉非法的 `\r`、`\n` 或控制字符（那些应该在解析时直接判 400 报错）。
   - 例如请求头 `X-Test:\t Foo  Bar \t`，裁剪后精准得到 `"Foo  Bar"`。
   - 参数和返回值都用 C++17 的 `std::string_view`，它只记录“指针 + 长度”，**零内存分配、零拷贝**。

2. **为什么 `lower` 自己写 `c >= 'A' && c <= 'Z'` 而不是调 `std::tolower`？**
   - `std::tolower(int ch)` 有两个经典 C++ 坑：第一，如果直接传有符号 `char`（比如中文 UTF-8 字节是负数），属于未定义行为（UB）；第二，它的行为受全局 `std::locale` 影响。
   - HTTP 协议头名称只涉及 ASCII 字母，手写区间判断既安全又快。

3. **什么是 `isToken`？**
   - HTTP 请求方法（如 `GET`、`POST`）、请求头名（如 `Content-Type`）、Cookie 名都必须属于 RFC 定义的 `tchar`（token 字符集）：不能包含空格、冒号、`@`、括号等分隔符。
   - 因此像 `G@T / HTTP/1.1` 或 `Bad Name: 1` 这样的非法报文，用 `isToken` 一行就能拦下来。

---

## 三、请求对象 `HttpRequest`：如何设计一个“安全只读”的请求模型？

对应源码：`HttpServer/include/http/HttpRequest.h`、`HttpServer/src/http/HttpRequest.cpp`。

### 1. 第一眼最值得学的设计：私有构造 + 友元写入

打开 `HttpRequest.h`，你会发现一个很有意思的权限划分：

```cpp
class HttpRequest {
public:
    // 对外全部是 const 只读方法！
    const std::string& method() const { return method_; }
    const std::string& path() const { return path_; }
    const std::string& version() const { return version_; }
    const std::string& query() const { return query_; }
    const QueryParams& queryParams() const { return queryParams_; }
    const std::string& queryParam(const std::string& name) const;
    const std::string& body() const { return body_; }
    const Fields& pathParams() const { return pathParams_; }
    const Fields& headers() const { return headers_; }
    const std::string& header(const std::string& name) const;
    const std::string& cookie(const std::string& name) const;
    const std::optional<std::vector<std::string>>& requestedHeaderNames() const;

private:
    friend class HttpContext; // 只有解析器能构造并写入基本字段
    friend class Router;      // 只有路由器能在副本上填入路径参数 :id
    HttpRequest() = default;

    void storeHeader(std::string name, std::string value);
    bool storeQuery(std::string_view query);
    // ... 成员变量
};
```

**为什么这么写？**
想象一个团队一起开发：
- 业务开发者拿到 `const HttpRequest& req`，只能读，不能改，也无法自己随手 `HttpRequest req;` 捏造一个不合法的请求。
- 谁负责填数据？只有两个被显式授权的“朋友”：
  - `HttpContext`：把 TCP 字节流解析成 `method_`、`path_`、`query_`、`headers_`、`body_`；
  - `Router`：匹配 `/chat/sessions/:sessionId` 时，在请求副本上填入 `pathParams_["sessionId"]`。

这叫**把不变式（Invariant）守在类的边界内**——一旦 `HttpRequest` 离开解析层，调用者就可以放心认为它的数据格式已经过校验。

### 2. 成员变量总览

| 成员变量 | 类型 | 含义 | 示例（对应前面那条报文） |
| :--- | :--- | :--- | :--- |
| `method_` | `std::string` | 请求方法 | `"POST"` |
| `path_` | `std::string` | 问号前的路径 | `"/chat/stream"` |
| `version_` | `std::string` | 协议版本 | `"HTTP/1.1"` |
| `query_` | `std::string` | 问号后的原始查询串 | `"lang=zh&tag=c%2B%2B"` |
| `queryParams_` | `unordered_map<string, vector<string>>` | 解码后的查询参数表 | `{"lang": ["zh"], "tag": ["c++"]}` |
| `body_` | `std::string` | 原始请求体字节 | `R"({"sessionId":"1",...})"` |
| `pathParams_` | `unordered_map<string, string>` | 动态路由提取的参数 | `{"sessionId": "123"}` |
| `headers_` | `unordered_map<string, string>` | 小写键名的请求头 | `{"content-type": "application/json"}` |
| `cookies_` | `unordered_map<string, string>` | 区分大小写的 Cookie | `{"theme": "dark", "auth_session": "AbC=="}` |
| `requestedHeaderNames_` | `std::optional<std::vector<std::string>>` | CORS 预检声明的请求头列表 | `{"content-type"}` 或 `std::nullopt` |

### 3. 核心难点一：查询参数（Query）为什么要“先切分，再解码”？

假设客户端发来这样一条看起来很刁钻的 URL（这正是项目测试 `tests/http_request_test.cpp` 里的真实用例）：

```text
GET /items?tag=c%2B%2B&tag=two+words&%6Eame=%E4%B8%AD%26%3D=x&flag&empty= HTTP/1.1
```

如果新手先对整段 Query 做 URL 解码，会发生什么灾难？
- `%26` 会先变成 `&`，`%3D` 会先变成 `=`；
- 原本的值 `%E4%B8%AD%26%3D=x`（意思是 `中&==x`）就会被提前炸开，系统误以为 `&` 后面是一个新参数！

所以 `HttpRequest::storeQuery` 的处理顺序非常讲究：

```mermaid
flowchart LR
    A["原始 query 串"] --> B["1. 先按 & 切成若干项"]
    B --> C["2. 每项按第一个 = 切成 name 和 value"]
    C --> D["3. 分别对 name 和 value 做 URL 解码"]
    D --> E["4. 校验：name 非空且无控制字符"]
    E --> F["5. 追加进 queryParams_[name]"]
```

来看上面那条测试用例在 `storeQuery` 里会被如何精准拆解：

| 原始片段 | 切分后原始 key / val | 解码后结果 | 说明 |
| :--- | :--- | :--- | :--- |
| `tag=c%2B%2B` | `tag` / `c%2B%2B` | `tag` → `"c++"` | `%2B` 解码成 `+` |
| `tag=two+words` | `tag` / `two+words` | `tag` → `"two words"` | 裸 `+` 解码成空格，**保留同名多值顺序** |
| `%6Eame=%E4%B8%AD%26%3D=x` | `%6Eame` / `%E4%B8%AD%26%3D=x` | `name` → `"中&==x"` | 键也能解码；值里的 `%26`、`%3D` 和第二个 `=` 都不破坏结构 |
| `flag` | `flag` / (无 `=`) | `flag` → `""` | 键存在、值为空串 |
| `empty=` | `empty` / `""` | `empty` → `""` | 键存在、值为空串 |

再看解码函数 `decodeQueryPart` 里的两个细节：
- 使用 C++17 的 `std::from_chars(begin, begin + 2, c, 16)` 把 `%` 后面两个字符按 16 进制转成字节，不抛异常、不依赖 locale，像 `%`、`%A`、`%zz` 都会返回 `false`（让上层直接回 `400 Bad Request`）。
- 解码后检查 `if (c < 0x20 || c == 0x7f) return false;`，拦截 `%00`（空字节截断）、`%0D`/`%0A`（回车换行）等控制字符。

**为什么要同时提供 `queryParam(name)` 和 `queryParams()`？**
- 平时图方便，用 `req.queryParam("page")` 直接拿第一个值，缺失时返回空字符串；
- 当业务需要严格区分“参数没传”、“传了空值 `?flag`”或“传了重复参数 `?page=1&page=2`”（比如本项目分页接口要求重复参数报 400）时，就用 `req.queryParams()`。

### 4. 核心难点二：请求头、Cookie 与多行头合并

`HttpRequest::storeHeader(std::string name, std::string value)` 接收的 `name` 已经被解析器转成了小写。它内部专门处理了两个特殊请求头：

1. **Cookie 解析（`name == "cookie"`）**
   - 报文示例：`cOOkie: theme=dark;\t auth_session=AbC==; auth_session=second`
   - 请求头名 `cOOkie` 不区分大小写，但解析出来的 Cookie 键 `auth_session` **严格区分大小写**（`cookie("AUTH_SESSION")` 会返回空串）。
   - 按 `;` 分段后只找**第一个 `=`**，所以 Base64 末尾的 `==`（`AbC==`）会被完整保留。
   - 用 `cookies.emplace(...)` 而不是 `operator[]`：当出现同名 Cookie（两个 `auth_session`）时，`emplace` 遇到已存在的键不会覆盖，从而**保留第一个值**。

2. **CORS 预检头列表（`name == "access-control-request-headers"`）**
   - 客户端可能分两行发送同一个头：
     ```http
     Access-Control-Request-Headers: X-Test
     Access-Control-Request-Headers: Content-Type
     ```
   - 如果直接用后一行覆盖前一行，原本不允许的 `X-Test` 就会被悄悄盖掉，造成安全绕过！
   - 所以 `storeHeader` 会把之前存的值用 `", "` 拼起来再统一解析，并存入 `std::optional<std::vector<std::string>> requestedHeaderNames_`：
     - 没发这个头 → 默认是空 `vector`（`has_value() == true`，但 `empty()`）；
     - 合法列表 → 存下全部小写化的头名称；
     - 列表格式有错（如末尾多余逗号 `Content-Type,`）→ 设为 `std::nullopt`。
   - 这样到第 3 篇写 `CorsMiddleware` 时，只需检查列表里是不是都在白名单里即可，职责分得非常干净。

### 5. 一个小巧的 C++ 习惯用法：`lookup` 辅助函数

```cpp
const std::string& lookup(const HttpRequest::Fields& fields, const std::string& name) {
    static const std::string empty;
    const auto it = fields.find(name);
    return it == fields.end() ? empty : it->second;
}
```

初学者写查找函数时，常常要么按值返回 `std::string`（每次调用都拷贝字符串），要么返回局部变量的引用（导致悬空引用崩溃）。这里用一个函数内 `static const std::string empty;`，在找不到键时安全返回一个全局静态空串的引用，既零拷贝又不会崩溃。

---

## 四、响应对象 `HttpResponse`：把内存数据安全地变回 HTTP 报文

对应源码：`HttpServer/include/http/HttpResponse.h`、`HttpServer/src/http/HttpResponse.cpp`。

`HttpRequest` 是“文本 → 对象”，`HttpResponse` 正好反过来，是“对象 → 文本”。

### 1. 构造与两种响应模式

一个普通 JSON 响应构造起来非常直白：

```cpp
HttpResponse resp(200, "OK", R"({"status":"ok"})");
```

默认 `Content-Type` 是 `"application/json;charset=utf-8"`（因为本项目主要是 API 服务），静态网页或文本可以用 `setContentType(...)` 改掉。

但本项目是一个 **AI 对话服务**，大模型是一个字一个字往外吐的，不可能等 20 秒生成完再一次性返回。于是 `HttpResponse` 还支持**流式响应**：

```cpp
using StreamWriter = std::function<void(const std::string&)>; // 往客户端吐出一块数据
using StreamFinish = std::function<void(bool)>;               // 通知框架：流结束了（true 正常 / false 异常）
using StreamBody   = std::function<void(StreamWriter, StreamFinish)>;

void setStream(StreamBody stream);
```

注意这里的设计妙处：**`HttpResponse` 自己并不知道怎么操作 socket！**
它只是保存了一个回调函数 `stream_`。业务层（比如聊天接口）把“怎么生成数据”打包成 `StreamBody` 塞进 `HttpResponse`；等响应传到网络层 `HttpResponseWriter` 时，网络层再把真正的 `writeChunk` 和 `finish` 函数传给 `stream_` 启动推送。

这样就做到了：**既支持异步流式输出，又让 `HttpResponse` 保持零网络依赖。**

### 2. 安全护栏：为什么 setter 里要做这么多校验？

翻看 `HttpResponse.cpp`，你会发现 `addHeader`、`setCookie`、`setContentType` 遇到非法输入都会直接抛出 `std::invalid_argument`。它们在防两类问题：

1. **防止 HTTP 响应拆分（CRLF 注入）**
   - 假设某段代码把用户输入拼进了某个响应头的值，而这个值里藏着 `\r\nSet-Cookie: admin=1`。
   - 序列化后，浏览器就会以为服务器多发了一条 `Set-Cookie` 头！
   - 因此三个方法一律检查 `find_first_of("\r\n") != std::string::npos`，只要包含回车或换行，直接拒绝。

2. **防止覆盖框架托管的“保留头”**
   - `addHeader` 还会把头名称校验为合法字符并转小写，然后禁止业务层手动添加以下 5 个头：
     - `content-length`
     - `transfer-encoding`
     - `content-type`
     - `connection`
     - `set-cookie`
   - 原因很简单：这 5 个头由 `HttpResponse` 的专用字段或 `serialize()` 根据协议规则自动生成。如果允许通过 `extraHeaders_` 再加一遍，就会出现两个 `Content-Length` 或同时出现 `Content-Length` 与 `Transfer-Encoding`，这在 HTTP/1.1 里是严重协议错误（也是经典请求走私/响应污染的根源）。

### 3. 核心方法 `serialize(bool keepAlive, bool headOnly)` 逐行拆解

这是 `HttpResponse` 最核心的方法，完整还原 HTTP/1.1 响应报文：

```cpp
std::string HttpResponse::serialize(bool keepAlive, bool headOnly) const {
    std::string response;
    // 1. 状态行
    response += "HTTP/1.1 " + std::to_string(status_) + " " + reason_ + "\r\n";

    // 2. Content-Type
    response += "Content-Type: " + contentType_ + "\r\n";

    // 3. 决定是否允许带正文，以及用哪种传输长度声明
    const bool bodyAllowed = status_ >= 200 && status_ != 204 && status_ != 304;
    if (bodyAllowed) {
        if (stream_) response += "Transfer-Encoding: chunked\r\n";
        else response += "Content-Length: " + std::to_string(body_.size()) + "\r\n";
    }

    // 4. 连接保活策略
    response += keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";

    // 5. Cookie 与额外响应头
    if (!cookie_.empty()) {
        response += "Set-Cookie: " + cookie_ + "\r\n";
    }
    for (const auto& entry : extraHeaders_) {
        response += entry.first + ": " + entry.second + "\r\n";
    }

    // 6. 头部结束空行
    response += "\r\n";

    // 7. 只有允许带正文、不是 HEAD 请求、且不是流式响应时，才直接附带 body_
    if (bodyAllowed && !headOnly && !stream_) response += body_;

    return response;
}
```

里面藏着 4 个非常标准的 HTTP/1.1 知识点：
- **为什么 `204 No Content`（如 CORS 预检成功）、`304 Not Modified` 和 `1xx` 状态码不写 `Content-Length` 也不发正文？**
  HTTP/1.1 规范明确规定这几类响应不得包含消息体。
- **普通响应 vs 流式响应的区别**：
  普通响应已经知道正文总字节数，写 `Content-Length: N`；流式响应发头时还不知道 AI 最终会说多少字，所以写 `Transfer-Encoding: chunked`，并且第 7 步不拼 `body_`——`serialize()` 在流式场景下只负责生成“状态行 + 响应头 + 空行”。
- **为什么 `headOnly`（对应 `HEAD` 请求）第 3 步照常写 `Content-Length`，第 7 步却不拼 `body_`？**
  HTTP 的 `HEAD` 方法语义是：“请告诉我如果我发 `GET` 会收到什么响应头（包括正文有多大），但别把正文发给我”。
- **为什么 `keepAlive` 是参数而不是成员变量？**
  因为业务层只关心“返回什么内容”，不关心底层的 TCP 连接要不要复用；要不要复用取决于客户端请求头里有没有 `Connection: close`，由网络层在最终发送时传入。

---

## 五、动手验证与本篇小结

### 1. 本篇三个类的职责总结

| 组件 | 源码位置 | 一句话职责 | 关键设计要点 |
| :--- | :--- | :--- | :--- |
| `httpSyntax` | `HttpServer/src/http/HttpSyntax.h` | 协议基础字符工具 | `string_view` 零拷贝、仅裁空格/`\t`、手写 ASCII 小写、`token` 字符校验 |
| `HttpRequest` | `HttpServer/include/http/HttpRequest.h` | 只读请求数据模型 | 私有构造 + 友元写入、Query 先切分再解码、头忽略大小写、Cookie 区分大小写、预检头多行合并 |
| `HttpResponse` | `HttpServer/include/http/HttpResponse.h` | 响应构造与序列化 | 防 CRLF 注入、保护保留头、区分普通/HEAD/204/流式（chunked）序列化、与网络层解耦 |

### 2. 亲自跑一遍单元测试

由于这几个类完全不依赖网络端口或数据库，项目直接把它们编进了单元测试 `tests/http_request_test.cpp`。如果你已经构建了项目，可以立刻运行验证：

```bash
ctest --test-dir build -R http_request_test --output-on-failure
```

你可以打开 `tests/http_request_test.cpp` 对照着看 `checkQuery()` 和 `checkFragmentedRequest()`，里面测到的每一个边界用例都能在本篇找到对应的代码。

### 3. 留给自己的 3 个思考题

1. 如果一个请求发送了 `?a=1&a=2`，调用 `request.queryParam("a")` 和 `request.queryParams().at("a")` 分别会得到什么？为什么框架不把 `queryParams_` 直接设计成 `unordered_map<string, string>`？
2. 为什么 `HttpResponse::addHeader` 里把头名统一转成小写存进 `extraHeaders_`（`std::map`），如果业务代码连续调用两次 `addHeader("X-Foo", "1")` 和 `addHeader("x-foo", "2")` 会发生什么？
3. 现在我们有了 `HttpRequest` 用来装解析结果，但现实中 TCP 是“字节流”，服务器一次 `read()` 可能只收到半行请求头，也可能一次收到两条黏在一起的请求。`HttpRequest` 自己能解决这件事吗？

---

> **下一篇预告**：《从 0 学写 C++ HTTP 框架（二）：用有限状态机啃下 TCP 字节流——HttpContext 详解》
> 我们将把 `HttpRequest` 交给 `HttpContext`，一步步拆解它如何在 Muduo 的 `Buffer` 上处理半包、粘包、长度防护与 Keep-Alive 判定。
