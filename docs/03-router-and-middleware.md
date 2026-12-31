# 从 0 学写 C++ HTTP 框架（三）：让请求各找各家——Router 路由与 Middleware 洋葱模型

> 经过前两篇，我们已经能从 TCP 字节流稳定解析出一个完整的 `HttpRequest`，也知道如何用 `HttpResponse` 组装响应报文。
> 接下来要解决两个紧挨着的业务问题：
> 1. 收到 `GET /chat/sessions/42/history` 时，框架怎么知道该调用哪个 C++ 函数，并顺手把 `42` 抠出来？——这就是 **`Router`** 的工作。
> 2. 如果有 20 个接口都需要打请求日志、处理浏览器跨域（CORS），总不能把相同代码复制粘贴 20 遍吧？——这就是 **`Middleware`（中间件）** 的工作。

---

## 本篇在整体架构中的位置

```mermaid
flowchart LR
    Req["HttpRequest<br/>（第 1、2 篇产出）"] --> B1["Middleware 1<br/>before()"]
    B1 -->|true| B2["Middleware 2<br/>before()"]
    B2 -->|true| Router["Router<br/>匹配路由 → 业务 Handler"]
    Router --> A2["Middleware 2<br/>after()"]
    A2 --> A1["Middleware 1<br/>after()"]
    A1 --> Resp["HttpResponse"]

    B2 -. "false（提前拦截，如 CORS 预检）" .-> A2
```

注意：**这一层依然完全不依赖 Muduo、Socket 或多线程**。它只做一件事：输入 `HttpRequest`，输出 `HttpResponse`。

---

## 一、Router：告别 `if-else` 地狱，实现静态与动态路由

对应源码：`HttpServer/include/router/Router.h`、`HttpServer/src/router/Router.cpp`。

### 1. 路由的本质是什么？

一个 Web 服务往往有几十个接口，比如本项目的：
- `GET /health`
- `POST /login`
- `GET /chat/sessions/:sessionId/history`
- `DELETE /chat/sessions/:sessionId`

在 `Router` 里，每个业务处理函数都被统一抽象成同一种签名：

```cpp
using Handler = std::function<HttpResponse(const HttpRequest&)>;
```

无论是普通函数、Lambda 表达式，还是绑定了对象指针的成员函数，只要“接收 `const HttpRequest&`，返回 `HttpResponse`”，就能通过 `router.addRoute(method, path, handler)` 注册进来。

### 2. 路径分段函数 `segments()`：为什么要保留“空段”？

路由匹配的第一步，是把路径按 `/` 切分成一段一段的字符串数组：

```cpp
// 保留空路径段，避免 /a、/a/ 和 /a//b 被误认为同一路径。
std::vector<std::string> segments(const std::string& path) {
    if (path.empty() || path.front() != '/') throw std::invalid_argument("route must start with /");
    std::vector<std::string> result;
    std::size_t start = 1;
    for (;;) {
        const auto end = path.find('/', start);
        result.push_back(path.substr(start, end == std::string::npos ? end : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return result;
}
```

看看它对几种相似路径的切分结果：

| 输入路径 | 切分后的 `segments` |
| :--- | :--- |
| `/users/42` | `["users", "42"]` |
| `/users/42/` | `["users", "42", ""]` |
| `/users//42` | `["users", "", "42"]` |
| `/` | `[""]` |

新手自己写 `split` 时经常顺手把空字符串过滤掉，结果导致 `/users//sessions/1` 竟然错误地匹配到了 `/users/:userId/sessions/:id`！保留空段后，段数和位置严格一一对应，后面匹配时再显式禁止参数段为空，就能彻底堵住这类漏洞。

### 3. 注册路由 `addRoute()`：静态、动态分开存，顺便做“结构查重”

注册一条路由时，`Router` 会扫描每一段，判断有没有以 `:` 开头的动态参数（如 `:sessionId`）：

1. **参数合法性检查**
   - 去掉冒号后的参数名必须非空，且只能包含字母、数字、下划线；
   - 同一条路由里不能出现两个同名参数（用 `std::set<std::string> names` 检查，例如 `/users/:id/posts/:id` 会直接抛异常）。
2. **非常巧妙的“规范化查重（canonical）”**
   - 扫描的同时，`addRoute` 会拼出一个把所有参数名都抹掉的模板串 `canonical`：
     - `/users/:userId/sessions/:id` → 归一化成 `/users/:/sessions/:`
     - `/users/:other/sessions/:different` → 归一化成 `/users/:/sessions/:`
   - 虽然两条路由的参数名字不一样，但匹配结构完全冲突！如果不拦截，运行时第二条永远不会被匹配到。通过比对 `method + canonical`，框架在**服务器启动阶段**就能直接抛出 `duplicate dynamic route`，把 bug 扼杀在摇篮里。
3. **分表存储**
   - 不含 `:` 的**静态路由**：放进 `std::map<std::pair<std::string, std::string>, Handler> routes_`，查找复杂度 $O(\log N)$；
   - 包含 `:` 的**动态路由**：放进 `std::vector<DynamicRoute> dynamicRoutes_`，按注册顺序保存。

### 4. 路由匹配 `route()`：静态优先 + 拷贝副本注入参数

当一条真实请求到来时，`Router::route(const HttpRequest& request)` 的完整匹配路径如下：

```mermaid
flowchart TD
    Start["收到 HttpRequest"] --> Exact{"1. 在 routes_ 静态表中<br/>精确查找 (method, path)"}
    Exact -->|命中| CallExact["直接调用静态 Handler<br/>（静态路由永远优先！）"]
    Exact -->|未命中| Split["2. 调用 segments(path) 拆段"]
    Split -->|非法路径| Err400["返回 400 Bad Request"]
    Split -->|成功| Loop["3. 遍历 dynamicRoutes_"]

    Loop --> Cond{"method 相同 且<br/>段数相同？"}
    Cond -->|否| Next["检查下一条动态路由"]
    Cond -->|是| Copy["复制一份副本：<br/>HttpRequest matched = request"]
    Copy --> SegMatch{"逐段比对：<br/>参数段非空 → 写入 matched.pathParams_<br/>固定段 → 必须完全相等"}
    SegMatch -->|某段失败| Next
    SegMatch -->|全部匹配| CallDyn["调用动态 Handler(matched)"]

    Next -->|还有下一条| Loop
    Next -->|全部遍历完| Err404["返回 404 Not Found"]
```

请特别留意图里的两个精妙设计：

1. **静态路由永远优先于动态路由**
   假设你同时注册了：
   - 动态：`GET /users/:userId/sessions/:id`
   - 静态：`GET /users/me/sessions/1`
   哪怕动态路由先注册，请求 `/users/me/sessions/1` 时也会先查 `routes_` 并命中精确静态路由，不会被 `:userId = "me"` 抢走。

2. **为什么匹配动态路由时要拷贝一份 `HttpRequest matched = request`？**
   还记得第 1 篇我们讲过的 `HttpRequest` 里那句 `friend class Router;` 吗？在这里正式派上用场了！
   - 传进 `route()` 的 `request` 是 `const HttpRequest&`（只读的，外面的中间件等会儿在 `after()` 里还要用它）；
   - 如果某条动态路由匹配到第 1 个参数填进去了，结果第 2 段没匹配上，直接改原对象就会留下脏数据；
   - 所以 `Router` 对每条候选动态路由都在局部副本 `matched` 上写入 `matched.pathParams_[name] = path[i]`，只有全部段都匹配成功才把 `matched` 交给业务函数，**原始 `request` 始终干干净净**！

> **动手验证**：项目里 `tests/router_test.cpp` 把上面提到的静态优先、多参数提取、不污染原对象、空参数段拒匹配、歧义重复路由拦截全部测了一遍，可以运行：
> ```bash
> ctest --test-dir build -R router_test --output-on-failure
> ```

---

## 二、Middleware 与 MiddlewareChain：彻底搞懂“洋葱模型”

对应源码：`HttpServer/include/middleware/Middleware.h`、`MiddlewareChain.h`、`MiddlewareChain.cpp`。

### 1. 为什么叫“洋葱模型”？

如果把一次 HTTP 请求的处理过程想象成“穿透一颗洋葱”：
- **进入时（由外向内）**：依次经过每个中间件的 `before()`，做日志记录、权限检查、跨域预检等前置工作；
- **洋葱芯**：真正的路由 `Router::route()` 和业务逻辑；
- **出来时（由内向外）**：按**完全相反的顺序**依次经过每个中间件的 `after()`，补上通用响应头（如 CORS 头）、打印结束日志。

### 2. 基类 `Middleware`：只有两个纯虚函数

```cpp
class Middleware {
public:
    virtual ~Middleware() = default;

    // 路由前执行：返回 true 继续往下走；返回 false 表示“我已把响应写好，直接拦截！”
    virtual bool before(const HttpRequest& request, HttpResponse& response) = 0;

    // 路由后（或被拦截后）逆序执行
    virtual void after(const HttpRequest& request, HttpResponse& response) = 0;
};
```

### 3. `MiddlewareChain::process()`：不到 30 行实现“正向进入 + 短路拦截 + 逆序退出”

来看它的核心源码，每一行都非常清晰：

```cpp
HttpResponse MiddlewareChain::process(
    const HttpRequest& request,
    const std::function<HttpResponse(const HttpRequest&)>& route
) const {
    HttpResponse response(500, "Internal Server Error", R"({"error":"request on handled"})");

    std::size_t excuted = 0; // 记录有多少个中间件执行过 before
    bool proceed = true;     // 是否继续进入路由

    // 1. 按注册顺序执行 before
    for (const auto& middleware : middlewares_) {
        ++excuted;
        if (!middleware->before(request, response)) {
            proceed = false; // 提前短路！不再执行后续中间件和路由
            break;
        }
    }

    // 2. 所有中间件都放行，才执行路由
    if (proceed) {
        response = route(request);
    }

    // 3. 无论是否短路，按相反顺序对“已执行过 before 的中间件”执行 after
    while (excuted > 0) {
        --excuted;
        middlewares_[excuted]->after(request, response);
    }
    return response;
}
```

**初学者最容易问的问题**：为什么上面循环里 `++excuted` 写在 `if (!middleware->before(...))` **之前**？也就是说，**把请求拦下来的那个中间件自己，等会儿也会执行自己的 `after()`**！

光看抽象代码可能有点懵，我们直接看下面这个真实场景的时序图，你瞬间就会拍案叫绝。

---

## 三、实战剖析：框架自带的两个中间件如何配合？

在 `ChatServer.cpp` 中，服务端按顺序注册了两个中间件：
1. `RequestLogMiddleware`（外层）
2. `CorsMiddleware`（内层）

### 1. `RequestLogMiddleware`：最简中间件模板

源码：`HttpServer/src/middleware/RequestLogMiddleware.cpp`：

```cpp
bool RequestLogMiddleware::before(const HttpRequest& request, HttpResponse&) {
    std::clog << "[thread " << std::this_thread::get_id() << "]  [before]"
              << request.method() << " " << request.path() << std::endl;
    return true; // 永远放行
}

void RequestLogMiddleware::after(const HttpRequest& request, HttpResponse&) {
    std::clog << "[after]" << request.method() << " " << request.path() << std::endl;
}
```

它不拦截任何请求，只是在请求进出时各打一行日志，而且打印了工作线程 ID——第 4 篇学线程池时，靠它就能亲眼看到不同请求被分到了不同的工作线程。

### 2. `CorsMiddleware`：把“短路”和“逆序 `after`”用到极致

源码：`HttpServer/src/middleware/CorsMiddleware.cpp`。

先给零基础读者用两句话科普 **CORS（跨域资源共享）**：
- 当网页跑在 `http://localhost:5173`，却想请求 `http://127.0.0.1:8080` 的后端接口时，浏览器出于安全考虑（同源策略）会拦住响应，除非后端在响应头里明确声明 `Access-Control-Allow-Origin: http://localhost:5173`。
- 对于带 JSON Body 的 `POST` 或 `DELETE` 请求，浏览器在发真正请求前，还会先发一条 `OPTIONS` **预检请求（Preflight）** 试探后端：“我等会儿想发一个带 `Content-Type` 的 `POST` 请求，你允许吗？”

现在来看 `CorsMiddleware` 是怎么处理的：

1. **构造函数拒绝通配符 `"*"`**
   ```cpp
   if (allowOrigin_ == "*" || allowOrigin_.find_first_of("\r\n") != std::string::npos) {
       throw std::invalid_argument("invalid CORS origin");
   }
   ```
   为什么？因为本项目的登录态靠 Cookie 传递，响应里必须带 `Access-Control-Allow-Credentials: true`。浏览器规范明确禁止 `Credentials: true` 与 `Allow-Origin: *` 同时出现，且生产里开放 `*` 也有安全风险，所以这里强制只允许配置单个明确来源（留空则默认关闭跨域）。

2. **`before()`：专门处理 `OPTIONS` 预检并短路**
   - 不是 `OPTIONS`，或没带 `Origin` / `Access-Control-Request-Method` → 不是预检请求，直接 `return true` 放行给路由。
   - 是预检请求 → 检查三项：
     1. `origin == allowOrigin_`（来源匹配）；
     2. 请求方法在 `GET / POST / DELETE` 白名单内；
     3. 第 1 篇 `HttpRequest` 解析好的 `request.requestedHeaderNames()` 合法（非 `nullopt`）且全部都是 `content-type`。
   - **任一项不通过** → 把 `response` 改成 `403 Forbidden`，`return false` 拦截；
   - **全部通过** → 把 `response` 改成 `204 No Content`，加上 `Access-Control-Allow-Methods` 和 `Access-Control-Allow-Headers`，`return false` **跳过业务路由**！

3. **`after()`：统一补齐 `Vary` 与允许来源头**
   ```cpp
   void CorsMiddleware::after(const HttpRequest& request, HttpResponse& response) {
       if (allowOrigin_.empty()) return;

       response.addHeader("Vary", "Origin");
       if (request.header("Origin") == allowOrigin_) {
           response.addHeader("Access-Control-Allow-Origin", allowOrigin_);
           response.addHeader("Access-Control-Allow-Credentials", "true");
       }
   }
   ```
   - `Vary: Origin` 告诉浏览器和中间代理：“这份响应会随请求头 `Origin` 的不同而变化，别把给 A 站点的响应缓存误发给 B 站点”。

### 3. 一张图看懂“预检短路”的完整执行顺序

现在把刚才的疑问彻底解开——当浏览器发来一条合法的 `OPTIONS /chat/stream` 预检请求时，整个 `MiddlewareChain` 的执行流程如下：

```mermaid
sequenceDiagram
    participant Chain as MiddlewareChain
    participant Log as 1. RequestLogMiddleware
    participant Cors as 2. CorsMiddleware
    participant Router as Router（业务路由）

    Chain->>Log: before(req, resp) [excuted = 1]
    Note over Log: 打印 [before] OPTIONS /chat/stream
    Log-->>Chain: return true（放行）

    Chain->>Cors: before(req, resp) [excuted = 2]
    Note over Cors: 校验通过！<br/>写入 204 No Content + Allow-Methods/Headers
    Cors-->>Chain: return false（短路！）

    Note over Chain,Router: proceed == false，跳过 Router！<br/>业务代码完全不被打扰

    Chain->>Cors: after(req, resp) [逆序第 1 个]
    Note over Cors: 顺手给 204 响应补上<br/>Vary: Origin + Allow-Origin + Allow-Credentials！

    Chain->>Log: after(req, resp) [逆序第 2 个]
    Note over Log: 打印 [after] OPTIONS /chat/stream，日志有始有终！
```

看到了吗？正因为 `++excuted` 写在 `before()` 之前：
- `CorsMiddleware::before()` 不用重复写 `Allow-Origin` 和 `Vary` 的逻辑，短路之后立刻进自己的 `after()` 自动补齐；
- `RequestLogMiddleware` 也不会因为内层短路而丢失 `[after]` 日志，始终成对出现！

---

## 四、本篇小结与思考题

### 1. 本篇组件的职责对照

| 组件 | 源码位置 | 核心职责 | 关键设计要点 |
| :--- | :--- | :--- | :--- |
| `Router` | `HttpServer/include/router/Router.h` | 把请求分发到对应业务函数 | 保留空段防错配、静态优先、`canonical` 结构查重、拷贝副本写入 `pathParams_` |
| `Middleware` | `HttpServer/include/middleware/Middleware.h` | 拦截/增强请求的扩展接口 | `before` 返回 `bool` 控制是否短路，`after` 统一收尾 |
| `MiddlewareChain` | `HttpServer/include/middleware/MiddlewareChain.h` | 串联多个中间件与路由 | 洋葱模型：正向 `before`、逆序 `after`、对已执行中间件保证收尾 |
| `CorsMiddleware` | `HttpServer/include/middleware/CorsMiddleware.h` | 跨域预检与响应头处理 | 拒绝 `*`、预检短路 `204/403`、`after` 统一补 `Vary` 与允许头 |

### 2. 留给自己的 3 个思考题

1. 如果你在注册路由时先写了 `addRoute("GET", "/files/:name", h1)`，再写 `addRoute("GET", "/files/logo", h2)`，请求 `GET /files/logo` 时会调用 `h1` 还是 `h2`？如果再写 `addRoute("GET", "/files/:file", h3)` 会发生什么？
2. 假如你的业务函数里不小心抛出了一个未捕获的 `std::runtime_error`，在目前的 `MiddlewareChain::process()` 里，`after()` 还会执行吗？谁来兜底把这个异常变成 `500 Internal Server Error`？（提示：第 4 篇的 `HttpDispatcher` 会回答这个问题！）
3. 到目前为止，解析、中间件、路由全都是**同步执行**的。如果一个业务接口需要查 MySQL 或调大模型花 2 秒钟，直接放在网络 I/O 线程里跑，其他 100 个用户发来的请求会发生什么？

---

> **下一篇预告**：《从 0 学写 C++ HTTP 框架（四）：别卡住网络线程——TaskExecutor 线程池与 HttpDispatcher 业务编排》
> 我们将进入并发层，看看如何手写一个带队列上限（背压保护）的 C++ 线程池，并用 `HttpDispatcher` 把线程池、中间件和路由编织成独立的业务引擎。
