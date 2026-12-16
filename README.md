# Ai_http_cpp：HTTP 框架与 AI 对话项目

这是一个以业务闭环为主线的 C++17 学习项目。基于 Muduo 实现 HTTP 请求处理和路由，并为 Web 和 Qt 客户端提供登录、会话和流式 AI 对话接口。模型接入支持 OpenAI Chat Completions 和 Anthropic Messages，工具调用接入阿里云百炼知识库与 AutoMCP。聊天历史可保存在内存或 MySQL 中，也可使用 RabbitMQ 通知消费者异步写入历史表。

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
    client -->|校验与分发| tools[ToolRegistry：工具注册与分发]
    tools --> local[本地时间工具]
    tools --> mcp[AutoMCP：发现及调用工具]
    tools --> rag[百炼知识库检索]
    local --> client
    mcp --> client
    rag --> client
    client -->|最终回答| chat
    history --> memory[内存存储]
    history --> mysql[MySQL 聊天记录]
    history --> outbox[MySQL 发件箱]
    history -.提交后发送事件 ID 通知.-> mq[RabbitMQ 历史队列]
    mq --> consumer[聊天历史消费者]
    consumer --> mysql
    outbox -.定期扫描待处理记录.-> consumer
    chat -->|聊天回复使用 NDJSON 流| browser
```

一次典型的聊天流程：

1. 用户登录后，网页或 Qt 客户端通过 Cookie 携带登录令牌。选中会话时继续聊天，未选中时发送第一条消息会自动新建会话。
2. HTTP 框架解析请求，将完整请求交给工作线程，经中间件和路由进入聊天处理器。
3. 聊天处理器校验登录状态与会话归属，读取历史，由 ChatService 解析当前用户的模型连接。
4. 模型可以直接回答，也可以让服务端调用本地工具、MCP 工具或知识库；工具结果返回给模型后，再生成最终回答。
5. 服务端保存用户问题和最终回答，将结果返回客户端。具体保存方式取决于存储配置。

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
│   │   ├── CMakeLists.txt     后端、共享库、消费者和事件重放目标
│   │   ├── include/、src/     后端入口和各模块，头文件与实现目录对应
│   │   │   ├── auth/         注册、登录、用户仓储
│   │   │   ├── chat/         聊天接口、会话、对话流程
│   │   │   ├── model/        模型请求、协议适配、流式解析、账号模型配置
│   │   │   ├── tools/        模型工具注册、本地工具、MCP、百炼知识库
│   │   │   ├── storage/      MySQL 连接池、会话快照和历史表操作
│   │   │   ├── messaging/    RabbitMQ 连接、发布和事件日志
│   │   │   └── common/       聊天消息类型、Boost.JSON 编译入口
│   │   ├── programs/         独立消费者和事件重放程序
│   │   └── sql/              数据库建表和迁移脚本
│   ├── ChatClient/            Qt Widgets 桌面客户端和内嵌样式
│   └── WebClient/             浏览器端页面、样式、Markdown 渲染资源
├── tests/                     CTest 单元测试和 Python HTTP 集成测试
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
    context -->|格式错误| err[返回错误响应]
    context -->|请求完整| queue[TaskExecutor 业务队列]
    queue --> before[中间件 before]
    before --> router[Router 匹配路由]
    router --> handler[业务处理函数]
    handler --> after[中间件 after]
    after --> response[序列化响应]
    response --> io[回到连接的 I/O 线程发送]
    io --> close[关闭写方向并回收连接]
```

- **网络层**：Muduo 负责 TCP 连接和事件循环。当前配置两个 I/O 线程；`TaskExecutor` 默认使用 16 个工作线程和容量为 128 的等待队列，可通过环境变量调整；队列满时返回 `503`。
- **解析层**：[HttpContext](HttpServer/src/http/HttpContext.cpp) 逐步解析请求行、请求头和请求正文。请求行和请求头共用 8192 字节上限，正文上限为 65536 字节。解析完成后通过 `context.request()` 读取请求。
- **请求数据**：[HttpRequest](HttpServer/include/http/HttpRequest.h) 对业务代码提供只读接口。请求头名称统一为小写，值去掉两端的空格和制表符。`getHeader("Origin")` 忽略头名称大小写，`getCookie("auth_session")` 按区分大小写的名称取值。`body()` 保留原始正文字节，JSON 字段由业务层解析。
- **响应层**：[HttpResponse](HttpServer/src/http/HttpResponse.cpp) 生成状态行、响应头和正文。
- **连接回收**：当前一条连接处理一个请求。处理期间暂停读取，响应后重新监听对端关闭；对端未关闭时，代码设置 10 秒后的强制关闭。这个期限也可能影响极慢的客户端。

当前解析器只接受 HTTP/1.1，使用 `Content-Length` 读取正文，不支持 `Transfer-Encoding`；不提供 HTTP 长连接、管线化多请求或服务器自身的 HTTPS 监听。

### 3.2 路由与中间件

[Router](HttpServer/src/router/Router.cpp) 先查找精确路由，再按注册顺序查找动态路由。路径参数以 `:名称` 表示，例如：

```cpp
router.addRoute("GET", "/users/:id", [](const HttpRequest& request) {
    const auto& id = request.pathParams().at("id");
    return HttpResponse(200, "OK", id);
});
```

精确路由优先；相同方法下匹配结构相同的动态路由不能重复注册。路径参数保留 URL 编码形式。通过 `request.query()` 读取问号后的原始查询字符串。`request.getQueryParam("name")` 返回第一个解码后的值，`request.queryParams()` 保留所有同名值。先拆分再解码，`+` 表示空格，`%2B` 表示加号。非法百分号编码、控制字符或空参数名返回 400。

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

[AuthHandler](AIApps/ChatServer/src/auth/AuthHandler.cpp) 使用 PBKDF2-HMAC-SHA256 及随机盐处理密码；登录后生成随机令牌，Cookie 包含 `HttpOnly` 和 `SameSite=Strict` 属性。登录会话保存在服务进程内，有效期为 30 分钟；服务重启后需要重新登录。

[UserRepository](AIApps/ChatServer/src/auth/UserRepository.cpp) 按 `AI_USER_STORE` 选择内存或 MySQL。聊天会话由 [ChatSessionManager](AIApps/ChatServer/src/chat/ChatSessionManager.cpp) 管理，查询、发送和清空都校验会话归属。登录会话和聊天会话是两个不同概念。

## 5. 模型协议与工具调用

### 5.1 模型选择

[ChatService](AIApps/ChatServer/include/chat/ChatService.h) 按账号读取配置。没有 API 配置时自动模拟回答，保存 API 配置后立即启用所选模型，删除配置后恢复模拟模式。后续登录和服务重启都会读取同一账号最后一次保存的模型。

API 连接支持 `openai_chat_completions` 与 `anthropic_messages`。使用 MySQL 账号库时，协议、Base URL、最后选中的模型和加密后的 API Key 随账号保存在 `user_model_configs` 表。已有的本地配置会在首次读取时迁移。内存账号模式仍将配置写入本地文件。

自定义地址要求公网 HTTPS，连接前会重新解析并固定到经检查的公网 IPv4；本地和内网地址不支持。协议由用户明确选择，不根据域名猜测。两种协议分别适配消息、鉴权、流式文本和工具结果格式，共用工具执行与调用次数限制。

在配置弹窗中填写协议、Base URL 和 API Key 后，两端会尝试获取模型列表；也可以点击「获取」刷新。模型名可下拉选择，也可手动填写。列表由后端请求服务商的 `/models` 接口，支持 Anthropic 分页，不会把请求密钥返回客户端；服务商不支持查询、密钥无权限或网络失败时，提示用户手动输入。列表中的模型不一定都支持对话，仍需选择适合的模型。Base URL 通常包含 `/v1`，也兼容已填写完整聊天端点的旧配置。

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
        C->>T: 校验并分发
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
| `mcp_call` | 调用本次请求中已发现的 AutoMCP 工具 | MCP 地址、百炼密钥 |
| `knowledge_search` | 检索百炼知识库并返回文档片段 | 知识库地址、索引 ID、百炼密钥 |

此外，输入 `/time` 会由聊天处理器直接调用时间工具，不经过模型。

工具循环最多执行三轮、总计八次调用，单轮最多四次；`mcp_call` 只能选择本次请求之前轮次已发现的候选工具。工具发现结果只在当前请求中使用。工具调用失败时，服务端会把失败信息传给模型；是否成功仍取决于外部服务、权限和额度。

**动态 MCP 的操作边界**：网关可能发现具有不同权限或操作效果的工具。项目目前没有为有副作用的工具提供人工确认或通用参数 schema 校验；不要把它视为完整的通用 MCP 客户端或生产级权限系统。

### 5.3 AutoMCP 与知识库

[McpWebSearch](AIApps/ChatServer/src/tools/McpWebSearch.cpp) 与百炼 AutoMCP 通信。一次调用会建立 MCP 会话，发送 `initialize` 和 `notifications/initialized`，再通过 JSON-RPC `tools/call` 调用网关：

- 固定联网搜索使用 `call_tool` 执行指定的网页搜索工具。
- 动态发现使用 `search_tool`，本项目一次最多向模型返回三个候选；后续 `mcp_call` 使用候选的服务名、工具名与模型生成的参数。

[BailianKnowledge](AIApps/ChatServer/src/tools/BailianKnowledge.cpp) 通过百炼检索接口查询已配置的云知识库，整理文档来源和片段交给模型。这是“使用已有知识库检索并辅助回答”，不包含本地文档切分、向量化或向量数据库的构建流程。

MCP 搜索词和知识库查询会发送给阿里云；返回的工具或文档内容会发送给当前选择的模型服务商。模型输出和外部检索结果仍需由使用者判断。

## 6. 聊天记录与 RabbitMQ

### 6.1 三种保存方式

| 模式 | 配置 | 行为 |
| --- | --- | --- |
| 内存 | `AI_CHAT_STORE=memory`，默认 | 数据仅在进程内，重启后丢失 |
| MySQL 同步 | `AI_USER_STORE=mysql`、`AI_CHAT_STORE=mysql` | 同步事务更新 `chat_messages` |
| MySQL + 异步历史 | 在 MySQL 模式上设置 `AI_CHAT_ASYNC=1` | 先提交发件箱快照，通知独立消费者更新历史表 |

MySQL 聊天存储要求用户存储也使用 MySQL。连接由 [DbConnectionPool](AIApps/ChatServer/src/storage/DbConnectionPool.cpp) 管理。同步保存和历史消费者共用 [ChatHistoryStorage](AIApps/ChatServer/src/storage/ChatHistoryStorage.cpp) 的快照及历史表操作。两条路径分别负责归属检查、事务和提交。

### 6.2 异步历史：发件箱与通知

```mermaid
sequenceDiagram
    participant H as ChatHandler
    participant D as MySQL 发件箱
    participant Q as RabbitMQ 历史队列
    participant W as chat_history_consumer
    participant DB as MySQL chat_messages
    H->>D: 事务提交聊天快照与事件 ID
    H->>Q: 发布事件 ID 通知
    H-->>H: 快照已提交，可返回响应
    Q->>W: 通知消费者
    W->>D: 按顺序锁定待处理快照
    W->>DB: 事务更新聊天历史
    W->>D: 同一事务标记已处理并清空快照
    W-->>Q: 确认通知
    Note over W,D: 定期扫描待处理发件箱，通知失败后仍可恢复
```

这里 RabbitMQ 历史队列中的消息是**事件 ID 通知**，聊天正文首先持久化在 MySQL 发件箱，并非只存在于队列中。消费者在事务内更新 `chat_messages` 和事件状态；处理完的发件箱行保留，正文清空。查询时，如果该会话有未处理快照，优先读取最新快照，因此等待消费期间和服务重启后仍可读取已提交内容。

消费者需独立运行。队列不可用时，已提交的发件箱记录会保留；需要消费者恢复运行并重新连接后处理。同步与异步模式切换前，应先处理完待消费记录。当前每次保存使用会话完整快照，历史增长会增加写入和处理成本。

### 6.3 独立的聊天事件日志

`AI_MQ_ENABLED=1` 开启可选的完成事件日志。聊天保存成功后发布 `chat.completed` 事件，`chat_event_consumer` 将它写入 `chat_event_logs`，`replay_chat_event` 可用来验证重复事件去重。发布器和两个消费者共用 [RabbitMqConnection](AIApps/ChatServer/src/messaging/RabbitMqConnection.cpp) 读取连接配置，并分别声明事件日志队列和历史通知队列。

## 7. 编译和运行

### 7.1 依赖与构建

需要 CMake 3.16+、C++17 编译器、Qt 6 或 Qt 5 的 Widgets 和 Network 开发包、Muduo、Boost 1.75+（含 Boost.JSON）、MySQL Connector/C++、SimpleAmqpClient、libcurl、OpenSSL 和 nlohmann/json。运行 MySQL 或 RabbitMQ 模式时，还需对应服务。Debian/Ubuntu 上 Qt 6 可安装 `qt6-base-dev`、`qt6-base-dev-tools` 和 `qt6-qpa-plugins`（包名因发行版而异）。

SimpleAmqpClient 默认从项目目录 `.deps/` 查找；若安装在其他位置，可通过 CMake 参数 `-DSIMPLE_AMQP_ROOT=安装目录` 指定。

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

### 7.2 最小启动：内存与模拟模型

不依赖 MySQL、RabbitMQ 或模型密钥即可验证本地业务流程；但编译仍需要上述开发依赖。内存中的用户和聊天记录会在进程退出后丢失。

```bash
cd /path/to/Ai_http_cpp
AI_USER_STORE=memory AI_CHAT_STORE=memory AI_MQ_ENABLED=0 AI_CHAT_ASYNC=0 \
  ./build/ai_http_server
```

在有图形桌面的环境运行 `./build/ai_chat_client`（仅构建客户端时运行 `./build-qt/ai_chat_client`），或在浏览器打开 `http://127.0.0.1:8080/`，注册并登录后即可直接发送第一条消息。Qt 客户端固定连接本机的 `127.0.0.1:8080`，远程服务可使用 SSH 端口转发。两个客户端登录同一账号后共用后端数据，会话列表、当前会话历史和生效的模型约每 3 秒刷新。内存模式下服务重启后，账号和聊天历史会丢失，已保存的 API 配置仍在配置目录中。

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

### 7.4 使用 MySQL 与异步历史

1. 准备 MySQL 数据库及具备相应表读写权限的账号，并建立 `users`、`chat_sessions`、`chat_messages` 表。启用事件日志时还需 `chat_event_logs` 表。已有数据库请先核对结构，避免覆盖现有数据。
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

   -- 仅当启用独立的聊天完成事件日志时需要。
   CREATE TABLE IF NOT EXISTS chat_event_logs (
       id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
       event_type VARCHAR(32) CHARACTER SET ascii NOT NULL,
       username VARCHAR(32) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin NOT NULL,
       session_id VARCHAR(20) CHARACTER SET ascii NOT NULL,
       event_id CHAR(32) CHARACTER SET ascii COLLATE ascii_bin NULL,
       created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
       UNIQUE KEY uniq_chat_event_id (event_id)
   ) ENGINE=InnoDB;
   ```

   发件箱表仍需按下面第 3 步单独创建。这个示例只用于说明新数据库需要哪些表；已有数据库的迁移应先检查表结构和数据。

   </details>

2. 设置 `AI_DB_HOST`、`AI_DB_USER`、`AI_DB_PASSWORD`、`AI_DB_NAME`，以及：

   ```bash
   export AI_USER_STORE=mysql
   export AI_CHAT_STORE=mysql
   ```

   已有数据库的 `chat_sessions` 表若缺少 `title`，请在启动新版后端前用有权限的账号执行一次：

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/sql/chat_session_titles.sql
   ```

   后端启动时会根据已有会话的首条用户消息补填标题。新会话在收到首条消息时保存标题，清空聊天历史时保留会话名。

   新建和已有的 MySQL 账号库都需要创建模型配置表，并为应用账号授予该表的读取、插入和更新权限。

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/sql/user_model_configs.sql
   ```

3. 若只使用同步 MySQL 保存，保持 `AI_CHAT_ASYNC=0` 或不设置即可。若启用异步历史，先使用有建表权限的账号在对应数据库执行一次：

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/sql/chat_history_outbox.sql
   ```

   应用账号需要对新表具备读取、插入和更新权限。准备好 RabbitMQ 后，在服务与消费者的终端中配置相同的 `AI_DB_*` 和 `AI_MQ_*` 变量，再设置：

   ```bash
   export AI_CHAT_ASYNC=1
   ```

4. 在一个终端启动消费者，在另一个使用同样配置的终端启动服务：

   ```bash
   ./build/chat_history_consumer
   ```

   ```bash
   ./build/ai_http_server
   ```

可选事件日志链路需要设置 `AI_MQ_ENABLED=1`，并另行运行 `./build/chat_event_consumer`；它与 `AI_CHAT_ASYNC` 控制的历史写入是两条独立链路。

### 7.5 常用配置

| 环境变量 | 作用与默认值 |
| --- | --- |
| `AI_HTTP_WORKERS` | HTTP 业务工作线程数；默认 `16`，有效范围 `1`～`128` |
| `AI_HTTP_QUEUE_LIMIT` | HTTP 业务等待队列容量；默认 `128`，有效范围 `1`～`4096` |
| `AI_MODEL_CONFIG_DIR` | 主密钥、本地配置及旧配置迁移目录，默认工作目录下的 `.model-config` |
| `AI_HTTP_PORT` | HTTP 服务监听端口，默认 `8080` |
| `AI_USER_STORE`、`AI_CHAT_STORE` | 用户和聊天存储：`memory` 或 `mysql`；默认 `memory` |
| `AI_CHAT_ASYNC` | 是否启用发件箱异步历史：`1` 启用；默认 `0` |
| `AI_DB_HOST`、`AI_DB_USER`、`AI_DB_PASSWORD`、`AI_DB_NAME` | MySQL 地址、用户、密码和数据库 |
| `AI_DB_POOL_SIZE` | 数据库连接池大小，默认 `3` |
| `AI_MQ_HOST`、`AI_MQ_PORT`、`AI_MQ_USER`、`AI_MQ_PASSWORD`、`AI_MQ_VHOST` | RabbitMQ 连接；默认本机 `5672`、`guest`、`/` |
| `AI_MQ_HISTORY_QUEUE` | 异步历史通知队列，默认 `ai_http_chat_history_v1` |
| `AI_MQ_ENABLED`、`AI_MQ_QUEUE` | 是否发布聊天完成事件及其队列；默认关闭，队列默认 `ai_http_chat_events_v1` |
| `DASHSCOPE_API_KEY` | 百炼 MCP 与知识库鉴权 |
| `MCP_SERVER_URL` | AutoMCP 服务地址 |
| `BAILIAN_RAG_URL`、`BAILIAN_RAG_INDEX_ID` | 百炼知识库检索地址和索引 ID |
| `CORS_ALLOWED_ORIGIN` | 允许跨域访问的单个来源；默认不开放跨域 |

## 8. 主要接口

除注册、登录、健康检查及静态页面外，聊天与模型设置接口需要登录 Cookie。

| 方法和路径 | 用途 |
| --- | --- |
| `GET /`、`GET /style.css` | 前端页面和样式 |
| `GET /health` | 健康检查 |
| `POST /register`、`POST /login`、`POST /logout` | 注册、登录、退出 |
| `GET /auth/me` | 查询当前登录用户 |
| `POST /chat/sessions`、`GET /chat/sessions` | 创建和列出会话，列表包含会话标题 |
| `POST /chat/stream` | 唯一聊天发送入口，正文为 `{"sessionId":"123","question":"你好"}`，逐行返回 NDJSON |
| `GET /chat/sessions/:sessionId/history` | 按会话查询历史，支持分页和增量同步 |
| `DELETE /chat/sessions/:sessionId/history` | 清空消息，保留会话 |
| `DELETE /chat/sessions/:sessionId` | 删除会话和消息 |
| `GET /model/settings` | 查询当前生效的模型或模拟状态 |
| `GET /model/custom`、`POST /model/custom`、`POST /model/custom/clear` | 查询、保存和删除用户自定义模型配置 |
| `POST /model/models` | 根据协议、Base URL 和密钥获取服务商模型列表，不保存输入配置 |

流式发送时，每个 `delta` 事件包含文本片段，部分事件还带会话标题。以 `done` 确认保存成功；流开始后的错误通过 `error` 事件的 `status` 和 `error` 字段返回。客户端需要读取完整的结束事件，不能只判断 HTTP 状态码。

会话和历史默认每页 50 条，`page` 从 1 开始，`limit` 为 1～100，重复或非法的分页参数返回 400。

- `GET /chat/sessions?page=1&limit=20&sort=desc&keyword=cpp`：按标题子串筛选，按会话 ID 排序（默认 `asc`）。返回 `sessions` 和 `hasMore`。
- `GET /chat/sessions/123/history?limit=20`：第一页取最近 20 条消息，页内从旧到新。继续向前翻时传 `beforeId=<firstId>`。
- 增量刷新传 `afterId=<lastId>&checkpoint=<上次返回的摘要>`。消息序号只在会话内有效，不是数据库行号。若历史被清空或原有内容发生变化，`reset=true`，客户端用返回的最近一页替换旧消息。正常增量响应的 `hasMore` 表示还有新消息；向前翻页时表示还有更早消息。`page`、`beforeId`、`afterId` 互斥。
- 两端按页获取会话和历史，约每 3 秒同步。增量同步减少网络传输；当前历史查询仍从存储读取完整会话以核对摘要。

请求和响应的具体 JSON 字段可从 [ChatHandler.cpp](AIApps/ChatServer/src/chat/ChatHandler.cpp) 与前端 [index.html](AIApps/WebClient/index.html) 对照阅读。

## 9. 测试与当前边界

```bash
# 路由单元测试
ctest --test-dir build --output-on-failure

# 连接生命周期测试；测试会启动临时内存模式服务，要求 8080 空闲
python3 tests/connection_lifecycle_test.py --server ./build/ai_http_server --port 8080

# 同一会话并发发送的历史一致性测试；同样需要 8080 空闲
python3 tests/chat_concurrency_test.py --server ./build/ai_http_server --port 8080

# 配置与模型查询入口：使用隔离的配置目录，不访问真实模型服务
python3 tests/model_config_api_test.py --server ./build/ai_http_server --port 18083
```

连接生命周期测试覆盖短连接描述符回收、单连接重复请求、半关闭以及不主动关闭的客户端。并发一致性测试使用最多 16 个客户端向同一会话发送 40 条消息，检查 80 条问答记录是否完整且顺序正确。这两个测试都使用内存存储和模拟模型，不访问 MySQL、RabbitMQ 或外部模型。

`model_protocol_test` 随 CTest 运行，覆盖两种协议的消息与工具结果转换、原生 thinking 内容保留、地址拼接与校验、协议配置加密存取。`model_config_api_test.py` 覆盖登录保护、旧格式配置、密钥留空复用、协议与密钥绑定、配置篡改拒绝以及模型查询的内网地址拦截。已有服务占用 8080 时，其他服务测试可以设置 `AI_HTTP_PORT` 并传入匹配的 `--port`，无需停止原服务。

### 9.1 为什么修改后聊天并发提高了？

一次聊天要读取历史、等待模型回答，再保存问题和回答。模型调用可能需要几百毫秒甚至更长；在这段时间里，业务线程会等待网络返回。并发性能取决于其他线程能否在此期间处理不同会话。

**修改前：一把全局锁覆盖整个聊天过程。** `ChatServer::guarded` 获取 `chatMutex_` 后才调用聊天处理器，直到处理器返回才释放锁。读取历史、调用模型、保存历史都在锁内。即使 A 和 B 属于不同会话，B 也必须等 A 的模型调用结束：

```text
请求 A：取得全局锁 → 读取历史 → 等待模型 → 保存历史 → 释放全局锁
请求 B：             └────────── 等待 A 释放锁 ──────────┘ → 处理
```

因此，即使线程池有多个工作线程，也只有一个聊天请求能进入这段处理逻辑。假设模型每次固定等待 0.5 秒，其他耗时忽略不计，串行执行的粗略上限只有 `1 / 0.5 = 2` 次/秒；这是帮助理解的估算，并非实际服务容量。

**修改后：同一会话串行，不同会话可以并行。** [ChatServer::guarded](AIApps/ChatServer/src/ChatServer.cpp) 不再用全局聊天锁包住完整的发送和清空操作，改由 [ChatHandler](AIApps/ChatServer/src/chat/ChatHandler.cpp) 协调两种锁：

1. **会话锁**：按会话 ID 获取。同一会话的发送和清空依次执行，避免两个请求各自读取旧历史后相互覆盖，也避免清空后旧请求又把历史写回。
2. **共享状态锁**：由 `ChatHandler` 在读写会话和模型配置时获取。复制出聊天历史及模型配置后释放，在等待模型和工具调用时不持有这把锁；模型返回后，再持锁保存历史。`ChatServer::guarded` 负责验证登录并分发请求。

```text
会话 A：取得 A 的会话锁 → 共享锁读历史 → 释放共享锁 → 等待模型 → 共享锁保存 → 完成
会话 B：取得 B 的会话锁 → 共享锁读历史 → 释放共享锁 → 等待模型 → 共享锁保存 → 完成
                                                ↑ 两个会话可以同时等待模型 ↑
```

共享状态锁的作用是保护共享数据，并不保证每次持锁都很快：例如读取或保存涉及 MySQL 等外部存储时仍可能等待。独立会话也受工作线程数量、数据库、模型服务和网络状况限制；同一个会话的请求仍会排队，并在等待期间占用工作线程。

**线程池和队列的变化：** [HttpServer](HttpServer/src/http/HttpServer.cpp) 中的业务线程由 4 个调整为默认 16 个，等待队列由 32 个调整为默认 128 个，分别可通过 `AI_HTTP_WORKERS` 和 `AI_HTTP_QUEUE_LIMIT` 配置。更多工作线程可以同时等待不同会话的模型请求；更大的队列可以暂存更多请求，但不会增加模型或线程池本身的处理速度，也可能增加等待时间。队列满时会拒绝新任务并返回 `503`。

例如，模型固定等待 0.5 秒、且 16 个工作线程都能用于独立会话时，忽略其他开销的粗略处理上限为 `16 / 0.5 = 32` 次/秒。它只解释这组测试中约 31 次/秒的来源，不能作为其他模型或部署环境的容量承诺。

### 9.2 本机测试结果与适用范围

以下数据来自同一台机器上的短时测试：2 个可用 CPU，压测客户端和服务进程共享机器资源，使用短连接。聊天测试为一个测试账号的不同会话，使用内存存储和本地模拟模型，模型固定等待 500 毫秒；没有将真实 DeepSeek、MySQL、RabbitMQ、MCP 或 RAG 纳入压测。发压采用闭环方式：客户端收到结果后才开始下一次请求。吞吐量按成功数除以发压及等待剩余请求完成的总时间计算，P95 只统计成功请求。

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

两端发送时先显示用户消息，再逐段显示模型回复，并以 Markdown 渲染回答。标题由后端从首条用户消息提取并在两端同步。右键左侧对话列表中的任一条即可打开「删除对话」，确认后移除该对话及其消息。服务每条 HTTP 连接处理一个请求，当前未提供独立 HTTPS 监听。
