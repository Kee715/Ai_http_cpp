# Ai_http_cpp：HTTP 框架与 AI 对话项目

这是一个以业务闭环为主线的 C++ 学习项目。基于 Muduo 实现 HTTP 请求处理和路由，并为 Web 和 Qt 客户端提供登录、会话和流式 AI 对话接口。模型接入支持 OpenAI Chat Completions 和 Anthropic Messages，工具调用接入阿里云百炼知识库与 AutoMCP。每轮问答直接追加到 MySQL。长对话在后台生成摘要，原始消息完整保留。

项目定位是理解模块如何协作的学习实现。它已覆盖主要业务流程，但不代表 HTTP 协议的完整实现，也没有经过生产级并发验证。

## 1. 总体流程

```mermaid
flowchart TD
    browser[网页或 Qt 桌面客户端：注册、登录、管理会话、发送问题] --> http[Muduo 与自研 HTTP 框架]
    http --> middleware[中间件与路由]
    middleware --> auth[认证与登录会话]
    middleware --> chat[聊天处理器]
    chat --> history[读取或保存聊天历史]
    chat --> service[ChatService：读取当前用户的模型连接]
    service --> mock[模拟模型]
    service --> client[AIClient：协议适配与工具调用循环]
    client --> model[OpenAI 或 Anthropic 兼容模型服务]
    model -->|工具调用请求| client
    client -->|工具名称和参数| tools[ToolRegistry：工具注册与分发]
    tools --> local[本地时间工具]
    tools --> mcp[AutoMCP：发现及调用工具]
    tools --> rag[百炼知识库检索]
    local --> client
    mcp --> client
    rag --> client
    client -->|最终回答| chat
    history -->|每轮追加两条消息| mysql[MySQL 聊天记录]
    mysql -->|按消息 ID 读取| history
    chat -.后台整理较早的对话.-> summaries[会话摘要]
    summaries -.更新会话摘要及覆盖条数.-> mysql
    history -.随会话读取已有摘要.-> service
    chat -->|聊天回复使用 NDJSON 流| browser
```

一次典型的聊天流程：

1. 用户登录后，网页或 Qt 客户端通过 Cookie 携带登录令牌。选中会话时继续聊天，未选中时发送第一条消息会自动新建会话。
2. HTTP 框架解析请求，将完整请求交给工作线程，经中间件和路由进入聊天处理器。
3. 聊天处理器根据当前账号的模型配置加载上下文。查询先校验会话归属，有可用摘要时只取摘要之后的原文。
4. 模型可以直接回答，也可以让服务端调用本地工具、MCP 工具或知识库；工具结果返回给模型后，再生成最终回答。
5. 流式生成完成后，服务端将问题和回答一起写入 MySQL，提交成功后才向客户端发送 `done`。

## 2. 项目目录

```text
Ai_http_cpp/
├── HttpServer/
│   ├── CMakeLists.txt         http_framework 构建目标
│   ├── include/、src/
│   │   ├── http/              请求解析、响应序列化与连接管理
│   │   ├── router/            精确路由与动态路径参数
│   │   ├── middleware/        中间件链、日志和 CORS
│   │   └── concurrency/       有界业务线程池
├── AIApps/
│   ├── ChatServer/
│   │   ├── CMakeLists.txt     后端与共享库构建目标
│   │   ├── include/、src/     后端入口和各模块，头文件与实现目录对应
│   │   │   ├── auth/         注册、登录、用户仓储
│   │   │   ├── chat/         聊天接口、会话、对话流程
│   │   │   ├── model/        模型请求、协议适配、流式解析、账号模型配置
│   │   │   ├── tools/        模型工具注册、本地工具、MCP、百炼知识库
│   │   │   ├── storage/      MySQL 连接池、历史读取和增量入库
│   │   │   └── common/       聊天消息类型、Boost.JSON 编译入口
│   │   └── sql/              数据库建表和迁移脚本
│   ├── ChatClient/            Qt 客户端，ChatWindow 负责页面切换与定时同步
│   │   ├── network/          HTTP 请求和流式响应解析
│   │   ├── chat/             会话列表、历史记录、草稿和生成任务
│   │   └── ui/               登录页、聊天页、设置窗口和消息控件
│   └── WebClient/             浏览器端页面、样式、Markdown 渲染资源
│       └── js/                原生 JavaScript 模块，入口为 app.js
├── tests/                     CTest 单元测试
├── CMakeLists.txt
└── README.md
```

后端从 [main.cpp](AIApps/ChatServer/src/main.cpp) 启动，由 [ChatServer.cpp](AIApps/ChatServer/src/ChatServer.cpp) 注册路由、组装认证和聊天处理器，并提供 Web 端的静态文件。聊天入口在 [ChatHandler.cpp](AIApps/ChatServer/src/chat/ChatHandler.cpp)，沿着 `ChatService` 可以跟到模型请求，沿着 `ChatSessionManager` 可以跟到会话存储。

## 3. HTTP 框架

### 3.1 请求、线程与响应

```mermaid
flowchart LR
    socket[TCP 连接] --> context[HttpContext 解析请求]
    context -->|数据不足| wait[等待后续数据]
    context -->|格式错误| err[发送错误响应后关闭连接]
    context -->|请求完整| queue[HttpDispatcher 提交到 TaskExecutor]
    queue --> before[中间件 before]
    before --> router[Router 匹配路由]
    router --> handler[业务处理函数]
    handler --> after[中间件 after]
    after --> response[序列化响应]
    response --> io[回到连接的 I/O 线程发送]
    io -->|可复用且输出缓冲区已排空| context
    io -->|不再复用| close[关闭写方向并回收连接]
```

- **网络层**：Muduo 负责 TCP 连接和事件循环。当前配置两个 I/O 线程；`TaskExecutor` 默认使用 16 个工作线程和容量为 128 的等待队列，可通过环境变量调整；队列满时返回 `503`。
- **解析层**：[HttpContext](HttpServer/src/http/HttpContext.cpp) 逐步解析请求行、请求头和请求正文。请求行和请求头共用 8192 字节上限，正文上限为 65536 字节。解析完成后通过 `context.request()` 读取请求。
- **请求数据**：[HttpRequest](HttpServer/include/http/HttpRequest.h) 对业务代码提供只读接口。请求头名称统一为小写，值去掉两端的空格和制表符。`header("Origin")` 忽略头名称大小写，`cookie("auth_session")` 按区分大小写的名称取值。`body()` 保留原始正文字节，JSON 字段由业务层解析。
- **响应层**：[HttpResponse](HttpServer/src/http/HttpResponse.cpp) 生成状态行、响应头和正文。
- **连接回收**：HTTP/1.1 默认保持连接。单条连接不限制累计请求数。客户端指定 `Connection: close`、解析失败或全局业务队列满时，发送响应后关闭连接。关闭写端后最多再等 10 秒回收连接。

当前解析器只接受 HTTP/1.1，使用 `Content-Length` 读取正文，不支持 `Transfer-Encoding`；不提供服务器自身的 HTTPS 监听。

每条连接拥有独立的 `HttpContext`，每次只解析一个请求。数据不足时保留解析进度，收到完整请求后暂停该连接的读取。后续请求的原始字节留在 Muduo 输入缓冲区中，其他连接可以并发处理。

[HttpDispatcher](HttpServer/src/http/HttpDispatcher.cpp) 将当前请求提交到共享线程池，[HttpResponseWriter](HttpServer/src/http/HttpResponseWriter.cpp) 负责普通和流式响应。连接可复用时，[HttpServer](HttpServer/src/http/HttpServer.cpp) 等当前响应结束、输出缓冲区排空后重置解析器，优先处理输入缓冲区中的剩余数据。流式响应中途异常则关闭连接。

模型客户端通过 libcurl 复用上游 HTTPS 连接。每次请求重新校验端点，按主机、端口和解析后的 IP 匹配空闲句柄。池中最多保留 16 个空闲句柄，每个句柄最多缓存一条连接。借出期间由单个请求独占，成功归还前重置认证头、请求体和回调。实际复用取决于上游是否保持连接。此池独立于 MySQL 连接池。

### 3.2 路由与中间件

[Router](HttpServer/src/router/Router.cpp) 先查找精确路由，再按注册顺序查找动态路由。路径参数以 `:名称` 表示，例如：

```cpp
router.addRoute("GET", "/users/:id", [](const HttpRequest& request) {
    const auto& id = request.pathParams().at("id");
    return HttpResponse(200, "OK", id);
});
```

精确路由优先；相同方法下匹配结构相同的动态路由不能重复注册。路径参数保留 URL 编码形式。通过 `request.query()` 读取问号后的原始查询字符串。`request.queryParam("name")` 返回第一个解码后的值，`request.queryParams()` 保留所有同名值。先拆分再解码，`+` 表示空格，`%2B` 表示加号。非法百分号编码、控制字符或空参数名返回 400。

[MiddlewareChain](HttpServer/src/middleware/MiddlewareChain.cpp) 按注册顺序执行 `before`，路由完成后按逆序执行 `after`。已有请求日志和 CORS 中间件；CORS 默认不开放，可通过 `CORS_ALLOWED_ORIGIN` 指定一个允许的来源。

## 4. 用户认证与会话

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant A as AuthHandler
    participant U as UserRepository
    B->>A: POST /register：用户名、密码
    A->>A: 生成随机盐并计算密码摘要
    A->>U: 保存用户名、盐和摘要
    B->>A: POST /login：用户名、密码
    A->>U: 查询用户并验证摘要
    A-->>B: 设置 auth_session Cookie
    B->>A: 后续请求携带 Cookie
    A-->>B: 校验成功后允许访问聊天接口
```

[AuthHandler](AIApps/ChatServer/src/auth/AuthHandler.cpp) 使用 PBKDF2-HMAC-SHA256 及随机盐处理密码。登录后生成随机令牌，Cookie 包含 `HttpOnly` 和 `SameSite=Strict` 属性。登录会话保存在服务进程内，服务重启后需要重新登录。

登录有效期为 30 分钟。发送消息、新建或删除对话、保存或移除模型配置时，服务端在返回 2xx 响应时为当前令牌续期 30 分钟，同时刷新 Cookie 的 `Max-Age`。流式聊天以发出响应头为准，后续生成失败不会撤销续期。查询登录状态、读取列表和历史、查询模型配置或发现模型都不续期，因此页面后台轮询不会延长登录时间。

每次认证都会检查过期时间。Muduo 每隔 60 秒向现有工作线程池提交一次清理任务，移除无人继续访问的过期记录。队列满时跳过本轮，过期令牌仍会被拒绝。

[UserRepository](AIApps/ChatServer/src/auth/UserRepository.cpp) 通过 MySQL 保存用户账号。聊天会话由 [ChatSessionManager](AIApps/ChatServer/src/chat/ChatSessionManager.cpp) 管理，查询、发送和删除都校验会话归属。登录会话和聊天会话是两个不同概念。

## 5. 模型协议与工具调用

### 5.1 模型选择

[ChatService](AIApps/ChatServer/include/chat/ChatService.h) 按账号读取配置。没有 API 配置时自动模拟回答，保存 API 配置后立即启用所选模型，删除配置后恢复模拟模式。后续登录和服务重启都会读取同一账号最后一次保存的模型。

API 连接支持 `openai_chat_completions` 与 `anthropic_messages`。协议、Base URL、最后选中的模型和加密后的 API Key 随账号保存在 `user_model_configs` 表。

自定义地址要求公网 HTTPS，连接前会重新解析并固定到经检查的公网 IPv4；本地和内网地址不支持。协议由用户明确选择，不根据域名猜测。两种协议分别适配消息、鉴权、流式文本和工具结果格式，共用工具执行与调用次数限制。

在配置弹窗中填写协议、Base URL 和 API Key 后，两端会尝试获取模型列表；也可以点击「获取」刷新。模型名可下拉选择，也可手动填写。列表由后端请求服务商的 `/models` 接口，支持 Anthropic 分页，不会把请求密钥返回客户端；服务商不支持查询、密钥无权限或网络失败时，提示用户手动输入。列表中的模型不一定都支持对话，仍需选择适合的模型。Base URL 只填写 HTTPS 基础地址，例如 `https://api.example.com/v1`。请去掉末尾的 `/chat/completions`、`/messages` 或 `/models`。旧配置若包含这些后缀，请改为基础地址并重新输入 API Key 保存。

旧配置未指定协议时按 OpenAI Chat Completions 读取。API Key 使用 AES-256-GCM 加密，新配置将协议纳入认证数据；地址和协议不变时可以留空保留密钥，更换连接需重新输入。备份数据库时需要同时安全保存 `.model-config/master.key`，丢失后无法解密已有密钥。可用 `AI_MODEL_CONFIG_DIR` 指定固定目录，以便服务重启后读取同一份主密钥。

### 5.2 Agent 工具流程

```mermaid
sequenceDiagram
    participant H as ChatHandler
    participant C as AIClient
    participant M as 模型
    participant T as ToolRegistry
    participant S as 外部服务或本地函数
    H->>C: 用户问题与历史
    C->>M: messages + 可用 tools
    alt 模型直接回答
        M-->>C: assistant 文本
    else 模型请求调用工具
        M-->>C: tool_calls：名称和参数
        C->>T: 按名称调用已注册的工具
        T->>S: 执行工具
        S-->>T: 执行结果
        T-->>C: 工具结果
        C->>M: assistant 工具请求 + tool 结果
        M-->>C: 最终回答或下一轮工具请求
    end
    C-->>H: 最终回答
```

[AIClient](AIApps/ChatServer/src/model/AIClient.cpp) 负责组装消息和驱动多轮工具调用，`ModelHttpClient`、`ModelProtocol` 和 `ModelStream` 分别处理请求发送、协议适配和增量解析。[ToolRegistry](AIApps/ChatServer/src/tools/ToolRegistry.cpp) 将模型给出的工具名称映射到服务端函数并执行。

当前工具包括：

| 模型可见名称 | 作用 | 需要的配置 |
| --- | --- | --- |
| `get_time` | 调用本地函数获取服务器时间和时区 | 无 |
| `web_search` | 通过 AutoMCP 固定调用 `WebSearch/bailian_web_search` | MCP 地址、百炼密钥 |
| `mcp_discover` | 按需求查找 AutoMCP 工具及其参数 | MCP 地址、百炼密钥 |
| `mcp_call` | 按服务标识、工具名称和参数直接调用 AutoMCP 工具 | MCP 地址、百炼密钥 |
| `knowledge_search` | 检索百炼知识库并返回文档片段 | 知识库地址、索引 ID、百炼密钥 |

此外，输入 `/time` 会由聊天处理器直接调用时间工具，不经过模型。

模型可以请求三轮工具调用，每轮可以包含多个调用。随后服务端将 `tool_choice` 设为 `none`，请求模型给出最终回答。`ToolRegistry` 只执行已注册的工具。工具名称未注册或执行失败时，服务端会把失败信息返回给模型。

**远程工具权限**由 AutoMCP 网关和服务端配置的密钥决定。注册 `mcp_call` 后，模型可以直接指定远程工具。项目不按发现记录限制调用，也没有为有副作用的操作提供人工确认。

### 5.3 AutoMCP 与知识库

[McpWebSearch](AIApps/ChatServer/src/tools/McpWebSearch.cpp) 与百炼 AutoMCP 通信。一次调用会建立 MCP 会话，发送 `initialize` 和 `notifications/initialized`，再通过 JSON-RPC `tools/call` 调用网关：

- 固定联网搜索使用 `call_tool` 执行指定的网页搜索工具。
- 已知 `server_code`、`tool_name` 和 `params` 时，模型可以直接使用 `mcp_call`。
- 需要查找工具或了解参数格式时，模型可以选择 `mcp_discover`。它通过 `search_tool` 查询，每次最多返回三个候选。

[BailianKnowledge](AIApps/ChatServer/src/tools/BailianKnowledge.cpp) 通过百炼检索接口查询已配置的云知识库，整理文档来源和片段交给模型。这是“使用已有知识库检索并辅助回答”，不包含本地文档切分、向量化或向量数据库的构建流程。

MCP 搜索词和知识库查询会发送给阿里云；返回的工具或文档内容会发送给当前选择的模型服务商。模型输出和外部检索结果仍需由使用者判断。

## 6. 聊天记录与长对话摘要

### 6.1 每轮追加两条消息

[ChatSessionManager](AIApps/ChatServer/src/chat/ChatSessionManager.cpp) 在事务中锁定会话并核对用户归属。[ChatHistoryStorage](AIApps/ChatServer/src/storage/ChatHistoryStorage.cpp) 用一条 `INSERT` 向 `chat_messages` 依次追加用户问题和助手回答。两条消息一起提交，失败时一起回滚。读取历史按 `session_id` 筛选，按消息 `id` 升序排列。会话只能追加新消息，已保存的消息不能单独修改或清空。删除整个会话时，服务在同一事务中删除消息和会话。

新会话先显示「新对话」。使用已配置的模型完成并保存一轮问答后，服务在后台把首条完整用户消息交给同一模型概括成标题。每次尝试会额外调用一次模型，回答无需等待标题。标题只写入会话表，已有标题保持不变。模拟回复和本地 `/time` 命令不会触发命名。

标题与下文的摘要共用进程内队列。队列满、模型失败或服务异常退出时，未生成的标题会在下次成功使用模型聊天时重试，仍以首条用户消息为准。会话删除后，后台返回的标题不会写回。

### 6.2 在后台压缩发给模型的上下文

[ContextSummaries](AIApps/ChatServer/src/chat/ContextSummaries.cpp) 默认保留最近 4 轮原文。更早的未摘要内容累计达到 8 轮或 16 KiB 时，后台使用当前账号配置的同一个模型合并旧摘要和新增问答。摘要任务不调用工具，不向客户端输出，也不插入历史表。模拟模型和本地 `/time` 命令不触发摘要。

例如，第 12 轮完成后可将前 8 轮整理为摘要。生成第 13 轮时，如果摘要已就绪，模型看到的是摘要、第 9 至 12 轮原文和新问题。摘要尚未就绪、生成失败或没有缩短内容时，继续沿用已有摘要和其余原文，没有摘要时使用完整历史。网页和 Qt 端始终能查询全部原文。

摘要和标题一起保存在 `chat_sessions`。其中 `summary` 是摘要正文，`summary_last_message_id` 是最后一条已摘要回答的真实 `chat_messages.id`。多个会话交错写入时，某个会话的第 16 条消息可能是 ID 1081。下一次提问时，`loadContext()` 只读取该会话中 `id > 1081` 的消息，按 ID 升序与旧摘要一起交给模型。没有有效摘要或关闭摘要时读取全部原文。

后台仍按未摘要的完整问答逐批更新。每次在同一条 SQL 中写入摘要和对应的最后一条回答 ID，只有进度向前时才更新。服务重启后继续使用已保存的进度，删除会话会同时删除摘要。

摘要可能遗漏细节，且每次生成会额外调用模型并消耗额度。启动前设置 `AI_CHAT_SUMMARY=0` 可停用摘要的使用和生成，已保存的摘要仍保留在数据库中。

## 7. 编译和运行

### 7.1 依赖与构建

需要 CMake 3.16+、支持 C++20 协程的编译器（HTTP 框架与 Qt 客户端仍用 C++17）、Qt 6 或 Qt 5 的 Widgets 和 Network 开发包、Muduo、Boost 1.75+（含 Boost.JSON）、MySQL Connector/C++、libcurl、OpenSSL 和 nlohmann/json。后端运行时需要 MySQL。Debian/Ubuntu 上 Qt 6 可安装 `qt6-base-dev`、`qt6-base-dev-tools` 和 `qt6-qpa-plugins`（包名因发行版而异）。

从仓库根目录配置 CMake。根配置选择构建范围，各子目录分别定义 HTTP 框架、服务端、Qt 客户端和测试目标。可执行文件输出到构建目录的根路径。Web 端由后端直接读取 `AIApps/WebClient/` 下的静态文件，无需单独构建。Muduo 等依赖安装在非标准目录时，可用 `-DCMAKE_PREFIX_PATH=安装前缀` 指定。

```bash
cd /path/to/Ai_http_cpp
cmake -S . -B build
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

只构建桌面客户端时无需后端编译依赖：

```bash
cmake -S . -B build-qt -DBUILD_SERVER=OFF
cmake --build build-qt --target ai_chat_client
```

只构建服务端时可指定 `-DBUILD_QT_CLIENT=OFF`。若项目从其他机器复制而来，请使用新的构建目录，避免旧 CMake 缓存中的路径和架构不匹配。

### 7.2 启动服务与模拟模型

先按第 7.4 节准备 MySQL 表并设置数据库连接参数，然后启动服务。无需模型密钥即可使用模拟模型。

```bash
./build/ai_http_server
```

在有图形桌面的环境运行 `./build/ai_chat_client`（仅构建客户端时运行 `./build-qt/ai_chat_client`），或在浏览器打开 `http://127.0.0.1:8080/`，注册并登录后即可直接发送第一条消息。Qt 客户端固定连接本机的 `127.0.0.1:8080`，远程服务可使用 SSH 端口转发。两个客户端登录同一账号后共用后端数据，会话列表、当前会话历史和生效的模型约每 3 秒刷新。服务重启后需重新登录，聊天记录仍可读取。

两端采用会话侧栏与聊天工作区布局。点击侧栏的「API 与模型配置」打开独立弹窗，切换模型或填写自定义 API；密钥输入在关闭弹窗时清空。聊天输入框支持 Enter 发送、Shift + Enter 换行，欢迎页的建议卡片可将问题填入输入框。网页端适配手机和窄屏，Qt 配置弹窗支持滚动。
Qt 界面参考本机 PengyCPP 的白灰底色、蓝色强调和可调整侧栏。登录、会话、模型请求和工具执行由本项目 HTTP 后端处理。

模拟模式输入 `现在几点？` 可观察固定规则的模拟工具调用；输入 `/time` 会直接执行本地时间工具。

若服务运行在远程机器，需要自行配置 SSH 端口转发或可信网络转发；服务本身只监听本机地址。

### 7.3 使用真实模型、MCP 和知识库

在 Qt 或网页的「API 与模型配置」里填写服务商的协议、Base URL 和 API Key，再选择模型并保存。DeepSeek 可选择 OpenAI Chat Completions 协议。

如需联网搜索、AutoMCP 或知识库，在启动后端前导出相应变量：

```bash
# 如需联网搜索和 AutoMCP：
export DASHSCOPE_API_KEY='<你的百炼密钥>'
export MCP_SERVER_URL='<你的 AutoMCP 地址>'

# 如需云知识库：
export BAILIAN_RAG_URL='<你的百炼知识库检索地址>'
export BAILIAN_RAG_INDEX_ID='<你的知识库索引 ID>'

./build/ai_http_server
```

MCP 和知识库可独立启用。后端仅向模型提供已经配置的工具，实际调用会使用相应服务的额度。

### 7.4 准备 MySQL

1. 准备 MySQL 数据库及具备相应表读写权限的账号，并建立 `users`、`chat_sessions`、`chat_messages` 表。已有数据库请先核对结构，避免覆盖现有数据。
   对于**新建的空数据库**，可参考以下最小表结构。先使用管理员连接 MySQL 并选择目标数据库；如果表已经存在，`IF NOT EXISTS` 不会检查或升级其结构。

   <details>
   <summary>展开基础表结构示例</summary>

   ```sql
   CREATE TABLE IF NOT EXISTS users (
       username VARCHAR(32) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin PRIMARY KEY,
       salt_hex CHAR(32) CHARACTER SET ascii NOT NULL,
       hash_hex CHAR(64) CHARACTER SET ascii NOT NULL
   ) ENGINE=InnoDB;

   CREATE TABLE IF NOT EXISTS chat_sessions (
       id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
       owner VARCHAR(32) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin NOT NULL,
       title VARCHAR(32) CHARACTER SET utf8mb4 NULL DEFAULT NULL,
       summary TEXT CHARACTER SET utf8mb4 NULL,
       summary_last_message_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
       FOREIGN KEY (owner) REFERENCES users(username)
   ) ENGINE=InnoDB;

   CREATE TABLE IF NOT EXISTS chat_messages (
       id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
       session_id BIGINT UNSIGNED NOT NULL,
       role VARCHAR(16) NOT NULL,
       content MEDIUMTEXT NOT NULL,
       INDEX (session_id, id),
       FOREIGN KEY (session_id) REFERENCES chat_sessions(id)
   ) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

   ```

   </details>

2. 设置 `AI_DB_HOST`、`AI_DB_USER`、`AI_DB_PASSWORD`、`AI_DB_NAME`。

   已有数据库的 `chat_sessions` 表若缺少 `title`，请在启动新版后端前用有权限的账号执行一次：

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/sql/chat_session_titles.sql
   ```

   服务启动时不会批量生成标题，已有标题不会被覆盖。

   旧库升级前先停止旧服务写入。根据 `chat_sessions` 的列选择以下一种方式，已有 `summary_last_message_id` 的库无需执行。

   若已有 `summary_covered`，执行一次以下脚本。它按会话内的消息顺序将旧条数转换成真实 ID，然后移除旧列（需要 MySQL 8+ 或 MariaDB 10.2+）：

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/sql/chat_summary_cursor.sql
   ```

   若尚未添加过摘要字段，执行一次：

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/sql/chat_session_summaries.sql
   ```

   两种迁移都保留原标题和消息。没有摘要的会话在后续成功对话达到阈值时再生成。

   新建和已有的 MySQL 账号库都需要创建模型配置表，并为应用账号授予该表的读取、插入和更新权限。

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/sql/user_model_configs.sql
   ```

3. 已有数据库保留 `chat_messages` 原有记录即可。若从旧版异步存储升级，请先停止旧服务写入并确认所有积压的问答已经入库，再切换到新版。

### 7.5 常用配置

| 环境变量 | 作用与默认值 |
| --- | --- |
| `AI_HTTP_WORKERS` | HTTP 业务工作线程数；默认 `16`，有效范围 `1`～`128` |
| `AI_HTTP_QUEUE_LIMIT` | HTTP 业务等待队列容量；默认 `128`，有效范围 `1`～`4096` |
| `AI_HTTP_IDLE_SECONDS` | 等待输入或响应末尾待写数据排空的超时秒数，默认 30，范围 1～3600。业务执行和流式生成期间不计时 |
| `AI_MODEL_CONFIG_DIR` | 主密钥、本地配置及旧配置迁移目录，默认工作目录下的 `.model-config` |
| `AI_HTTP_PORT` | HTTP 服务监听端口，默认 `8080` |
| `AI_CHAT_SUMMARY` | 默认开启长对话后台摘要，设为 `0` 关闭 |
| `AI_DB_HOST`、`AI_DB_USER`、`AI_DB_PASSWORD`、`AI_DB_NAME` | MySQL 地址、用户、密码和数据库 |
| `AI_DB_POOL_SIZE` | 数据库连接池大小，默认 `3` |
| `DASHSCOPE_API_KEY` | 百炼 MCP 与知识库鉴权 |
| `MCP_SERVER_URL` | AutoMCP 服务地址 |
| `BAILIAN_RAG_URL`、`BAILIAN_RAG_INDEX_ID` | 百炼知识库检索地址和索引 ID |
| `CORS_ALLOWED_ORIGIN` | 允许跨域访问的单个来源；默认不开放跨域 |

## 8. 主要接口

除注册、登录、健康检查及静态页面外，聊天与模型设置接口需要登录 Cookie。

| 方法和路径 | 用途 |
| --- | --- |
| `GET /`、`GET /style.css`、`GET /markdown-it.js`、`GET /js/app.js` | 网页、样式、Markdown 库和脚本入口。各脚本文件由 ChatServer 逐一注册 |
| `GET /health` | 健康检查 |
| `POST /register`、`POST /login`、`POST /logout` | 注册、登录、退出 |
| `GET /auth/me` | 查询当前登录用户 |
| `POST /chat/sessions`、`GET /chat/sessions` | 创建和列出会话，列表包含会话标题 |
| `POST /chat/stream` | 唯一聊天发送入口，正文为 `{"sessionId":"123","question":"你好"}`，逐行返回 NDJSON |
| `GET /chat/sessions/:sessionId/history` | 按会话查询历史，支持分页和增量同步 |
| `DELETE /chat/sessions/:sessionId` | 删除会话和消息 |
| `GET /model/settings` | 查询当前生效的模型或模拟状态 |
| `GET /model/custom`、`POST /model/custom`、`POST /model/custom/clear` | 查询、保存和删除用户自定义模型配置 |
| `POST /model/models` | 根据协议、Base URL 和密钥获取服务商模型列表，不保存输入配置 |

流式发送时，每个 `delta` 事件包含文本片段，部分事件还带会话标题。以 `done` 确认保存成功；流开始后的错误通过 `error` 事件的 `status` 和 `error` 字段返回。客户端需要读取完整的结束事件，不能只判断 HTTP 状态码。

会话和历史默认每页 50 条，`page` 从 1 开始，`limit` 为 1～100，重复或非法的分页参数返回 400。

- `GET /chat/sessions?page=1&limit=20&sort=desc&keyword=cpp`：按标题子串筛选，按会话 ID 排序（默认 `asc`）。返回 `sessions` 和 `hasMore`。
- `GET /chat/sessions/123/history?limit=20`：第一页取最近 20 条消息，页内从旧到新。继续向前翻时传 `beforeId=<firstId>`。
- 增量刷新传 `afterId=<lastId>`。消息序号从 1 开始，在当前会话内有效。若传入的序号超过会话消息总数，服务返回 `reset=true` 和最近一页消息，客户端据此重新同步。增量刷新时 `hasMore` 表示还有新消息，向前翻页时表示还有更早消息。`page`、`beforeId`、`afterId` 互斥。
- 两端按页获取会话和历史，约每 3 秒同步。`historyPage()` 按会话内序号计算页边界，用 SQL 只取当页原文，包含已被摘要的旧消息。上述客户端序号和摘要使用的数据库 ID 相互独立。

前端可以先从一行 JSON 如何变成一条事件读起，再跟到界面。两端的代码可按下表对照，服务端接口见 [ChatHandler.cpp](AIApps/ChatServer/src/chat/ChatHandler.cpp)。

| 职责 | Web | Qt |
| --- | --- | --- |
| 识别流式响应中的完整事件 | [stream.js](AIApps/WebClient/js/stream.js) | [StreamParser](AIApps/ChatClient/network/StreamParser.cpp) |
| 发送 HTTP 请求 | [api.js](AIApps/WebClient/js/api.js) | [ApiClient](AIApps/ChatClient/network/ApiClient.cpp) |
| 显示消息 | [message.js](AIApps/WebClient/js/message.js) | [MessageWidget](AIApps/ChatClient/ui/MessageWidget.cpp)、[ConversationView](AIApps/ChatClient/ui/ConversationView.cpp) |
| 登录和模型设置 | [auth.js](AIApps/WebClient/js/auth.js)、[settings.js](AIApps/WebClient/js/settings.js) | [LoginPage](AIApps/ChatClient/ui/LoginPage.cpp)、[SettingsDialog](AIApps/ChatClient/ui/SettingsDialog.cpp) |
| 管理会话列表和历史 | [session.js](AIApps/WebClient/js/session.js)、[conversation.js](AIApps/WebClient/js/conversation.js) | [SessionManager](AIApps/ChatClient/chat/SessionManager.cpp)、[SessionList](AIApps/ChatClient/ui/SessionList.cpp) |
| 按会话管理生成中的回复 | [chat.js](AIApps/WebClient/js/chat.js) | [ChatManager](AIApps/ChatClient/chat/ChatManager.cpp)、[ChatPage](AIApps/ChatClient/ui/ChatPage.cpp) |
| 页面切换和定时同步 | [app.js](AIApps/WebClient/js/app.js) | [ChatWindow](AIApps/ChatClient/ChatWindow.cpp) |

## 9. 测试与当前边界

```bash
ctest --test-dir build --output-on-failure
```

`context_summaries_test` 使用模拟模型和模拟存储验证标题生成、摘要复用与增量更新、失败回退和禁用开关，不需要模型密钥。验证 MySQL 增量写入时，可以在测试库中连续发送两轮问题，确认消息表新增四行且第一轮的 ID 保持不变。

### 9.1 多对话生成和线程分工

Web 和 Qt 客户端按会话 ID 保存草稿、正在生成的内容和网络请求。侧栏的实心圆表示正在回复，切换或新建对话不会取消之前的生成。客户端只限制当前正在生成的对话重复发送。浏览器和 Qt 网络库自行分配、复用 HTTP/1.1 连接。重新打开客户端可读取已保存的历史，不能恢复一条中断的实时流。

[GenerationQueue](AIApps/ChatServer/src/chat/GenerationQueue.cpp) 用用户名和会话 ID 区分队列。同一会话按入队顺序完成生成和保存，不同会话可并发生成。每个服务进程有 4 个生成线程，执行中和排队中的任务总数上限为 128。队列满时，已经开始的 NDJSON 响应会返回带有 503 状态的错误事件。生成或排队期间删除该会话会收到 HTTP 409。

[ChatHandler](AIApps/ChatServer/src/chat/ChatHandler.cpp) 提交生成任务后，HTTP 工作线程就能接收其他任务。[ModelHttpClient](AIApps/ChatServer/src/model/ModelHttpClient.cpp) 用 libcurl multi 推进网络传输，等待时通过 Boost.Asio 定时器挂起协程，每 10 毫秒检查一次。模型返回增量时，响应写入任务交给连接所属的 Muduo I/O 线程。生成结束后才发送 HTTP 结束块。

模型地址解析、工具调用、存储访问和模型列表查询仍有同步操作。实际容量还受数据库、网络、模型服务和客户端连接数限制。生成队列只保存在进程内，服务重启不会恢复未完成任务。

### 9.2 旧版同步模型调用的本机测试结果

下表比较的是早期全局锁和会话锁两个版本。当前异步生成版本没有复用这些数字作为性能指标。

以下数据来自同一台机器上的短时测试：2 个可用 CPU，压测客户端和服务进程共享机器资源，使用短连接。聊天测试为一个测试账号的不同会话，使用内存存储和本地模拟模型，模型固定等待 500 毫秒；没有将真实 DeepSeek、MySQL、MCP 或 RAG 纳入压测。发压采用闭环方式：客户端收到结果后才开始下一次请求。吞吐量按成功数除以发压及等待剩余请求完成的总时间计算，P95 只统计成功请求。

| 场景 | 修改前 | 修改后 |
| --- | --- | --- |
| 8 个不同会话，各发送一次聊天请求 | 总耗时约 4.04 秒 | 8 次全部成功，总耗时约 0.53 秒 |
| 50 个不同会话，各发送一次聊天请求 | 36 次成功、14 次 `503` | 50 次全部成功，总耗时约 2.57 秒 |

修改前后均使用固定 500 毫秒的模拟模型；50 个请求是一次短时突发，不等同于持续 50 并发的生产流量。修改后进一步测试得到：

| 场景 | 发压窗口 | 结果 | 成功请求 P95 |
| --- | --- | --- | --- |
| 聊天接口，100 个并发会话 | 60 秒 | 1,988 次全部成功，约 31.5 次/秒 | 约 3.42 秒 |
| 聊天接口，140 个并发会话 | 15 秒 | 604 次全部成功，约 31.3 次/秒 | 约 4.55 秒 |
| 聊天接口，160 个并发会话 | 12 秒 | 512 次成功，384 次 `503` | 约 4.59 秒 |
| 轻量接口 `GET /health`，200 个并发客户端 | 8 秒 | 18,295 次全部成功，约 2,278 次/秒 | 约 111 毫秒 |
| 轻量接口 `GET /health`，950 个并发客户端 | 8 秒 | 17,140 次全部成功，约 2,102 次/秒 | 约 695 毫秒 |

轻量接口测试不调用模型，不能把它的吞吐量当作聊天接口的吞吐量。950 并发档位中，服务进程的文件描述符峰值为 964，接近测试时 1,024 的软限制；客户端也与服务器共享 CPU。因此这只是最高测试档位，不是测得的最大并发量。以上结果均为本机短时结果，不代表长期稳定性、真实依赖环境或生产容量。

两端发送时先显示用户消息，再逐段显示模型回复，并以 Markdown 渲染回答。模型在后台根据首条用户消息拟定标题，两端刷新会话列表时同步更新。右键左侧对话列表中的任一条即可打开「删除对话」，确认后移除该对话及其消息。服务支持 HTTP/1.1 持久连接，当前未提供独立 HTTPS 监听。
