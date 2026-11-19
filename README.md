# Ai_http_cpp：HTTP 框架与 AI 对话项目

这是一个以业务闭环为主线的 C++17 学习项目：基于 Muduo 实现 HTTP 请求处理和路由，提供注册、登录、多会话和 AI 对话，并接入 DeepSeek、阿里云百炼知识库与 AutoMCP。聊天历史可保存在内存或 MySQL 中，也可使用 RabbitMQ 通知消费者异步写入历史表。

项目定位是理解模块如何协作的学习实现。它已覆盖主要业务流程，但不代表 HTTP 协议的完整实现，也没有经过生产级并发验证。

## 1. 总体流程

```mermaid
flowchart TD
    browser[浏览器：注册、登录、管理会话、发送问题] --> http[Muduo 与自研 HTTP 框架]
    http --> middleware[中间件与路由]
    middleware --> auth[认证与登录会话]
    middleware --> chat[聊天处理器]
    chat --> history[读取或保存聊天历史]
    chat --> strategy[选择对话策略]
    strategy --> mock[模拟模型]
    strategy --> client[AIClient：DeepSeek 或自定义模型]
    client --> model[Chat Completions 模型服务]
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
    chat -->|JSON 响应| browser
```

一次典型的聊天流程：

1. 用户登录后，浏览器通过 Cookie 携带登录令牌，并创建或选择会话。
2. HTTP 框架解析请求，将完整请求交给工作线程，经中间件和路由进入聊天处理器。
3. 聊天处理器校验登录状态与会话归属，读取历史，选择模型策略。
4. 模型可以直接回答，也可以让服务端调用本地工具、MCP 工具或知识库；工具结果返回给模型后，再生成最终回答。
5. 服务端保存用户问题和最终回答，将结果返回浏览器。具体保存方式取决于存储配置。

## 2. 项目目录

```text
Ai_http_cpp/
├── HttpServer/
│   ├── include/、src/
│   │   ├── http/              请求解析、响应序列化与连接管理
│   │   ├── router/            精确路由与动态路径参数
│   │   ├── middleware/        中间件链、日志和 CORS
│   │   └── concurrency/       有界业务线程池
├── AIApps/ChatServer/
│   ├── include/、src/
│   │   ├── auth/              注册、登录和登录会话
│   │   ├── handlers/          聊天接口、模型配置及静态页面
│   │   ├── session/           多会话与聊天历史
│   │   ├── ai/                模型策略、模型请求、用户模型配置
│   │   ├── tools/             本地工具、AutoMCP、百炼知识库
│   │   ├── storage/           用户仓储与 MySQL 连接池
│   │   └── messaging/         RabbitMQ 事件发布及事件日志
│   ├── resource/              前端页面、样式和发件箱建表脚本
│   └── tools/                 独立消费者和事件重放工具
├── tests/                     路由、连接生命周期与并发一致性测试
├── CMakeLists.txt
└── README.md
```

建议从 [main.cpp](AIApps/ChatServer/src/main.cpp) 和 [ChatServer.cpp](AIApps/ChatServer/src/ChatServer.cpp) 开始阅读，再沿路由进入各个模块。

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
- **解析层**：[HttpContext](HttpServer/src/http/HttpContext.cpp) 逐步解析请求行、请求头和请求正文，处理分段到达的数据；请求头和正文有大小限制。
- **响应层**：[HttpResponse](HttpServer/src/http/HttpResponse.cpp) 生成状态行、响应头和正文。
- **连接回收**：当前一条连接处理一个请求。处理期间暂停读取，响应后重新监听对端关闭；对端未关闭时，代码设置 10 秒后的强制关闭。这个期限也可能影响极慢的客户端。

当前解析器只接受 HTTP/1.1，使用 `Content-Length` 读取正文，不支持 `Transfer-Encoding`；不提供 HTTP 长连接、管线化多请求或服务器自身的 HTTPS 监听。

### 3.2 路由与中间件

[Router](HttpServer/src/router/Router.cpp) 先查找精确路由，再按注册顺序查找动态路由。路径参数以 `:名称` 表示，例如：

```cpp
router.addRoute("GET", "/users/:id", [](const HttpRequest& request) {
    const auto& id = request.pathParams.at("id");
    return HttpResponse(200, "OK", id);
});
```

精确路由优先；相同方法下匹配结构相同的动态路由不能重复注册。路径参数保留 URL 编码形式。解析器将原始查询字符串保存在 `request.query`，不自动拆分为参数表。应用中已有登录保护的动态路由 `GET /chat/sessions/:sessionId/history`。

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

[UserRepository](AIApps/ChatServer/src/storage/UserRepository.cpp) 按 `AI_USER_STORE` 选择内存或 MySQL。聊天会话由 [ChatSessionManager](AIApps/ChatServer/src/session/ChatSessionManager.cpp) 管理，查询、发送和清空都校验会话归属；登录会话和聊天会话是两个不同概念。

## 5. 模型策略与工具调用

### 5.1 模型选择

[ChatStrategy](AIApps/ChatServer/include/ai/ChatStrategy.h) 定义统一的 `ask` 接口。当前支持：

- `mock`：不访问外部模型的模拟回答，适合先验证本地流程。
- `deepseek`：使用 `DEEPSEEK_API_KEY` 和服务端配置调用 DeepSeek。
- `custom`：登录用户在页面填写自己的兼容 Chat Completions 的地址、模型名和密钥。

未设置 `AI_MODE` 时默认是 `mock`。页面可为用户保存个人模式；选择“跟随服务默认”会清除该个人模式。自定义模型配置按用户保存，API Key 使用 AES-256-GCM 加密，读取接口不回显；默认目录为启动时工作目录下的 `.model-config`，可由 `AI_MODEL_CONFIG_DIR` 调整。

自定义地址要求公网 HTTPS，连接前会重新解析并固定到经检查的公网 IPv4；本地和内网地址不支持。接入方需要支持项目使用的 Chat Completions 工具调用格式。备份自定义模型配置时需要同时安全保存 `.model-config/master.key`，丢失后无法解密已有密钥。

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

[AIClient](AIApps/ChatServer/src/ai/AIClient.cpp) 负责组装消息、发送请求、检查返回值及驱动多轮工具调用；[ToolRegistry](AIApps/ChatServer/src/tools/ToolRegistry.cpp) 将名称映射到服务端函数。模型只提出工具调用请求，真正的工具由服务端执行。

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

MySQL 聊天存储要求用户存储也使用 MySQL。连接由 [DbConnectionPool](AIApps/ChatServer/src/storage/DbConnectionPool.cpp) 管理。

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

`AI_MQ_ENABLED=1` 控制另一条可选链路：聊天保存成功后发布 `chat.completed` 事件；`chat_event_consumer` 消费并保存到 `chat_event_logs`。这条日志链路与异步历史队列分开，事件发布失败不会改变已完成的聊天响应。`replay_chat_event` 用于事件去重学习，不是聊天历史恢复工具。

## 7. 编译和运行

### 7.1 依赖与构建

需要 CMake 3.16+、C++17 编译器、Muduo、Boost 1.75+（含 Boost.JSON）、MySQL Connector/C++、SimpleAmqpClient、libcurl、OpenSSL 和 nlohmann/json。运行 MySQL 或 RabbitMQ 模式时，还需对应服务。

SimpleAmqpClient 默认从项目目录 `.deps/` 查找；若安装在其他位置，可通过 CMake 参数 `-DSIMPLE_AMQP_ROOT=安装目录` 指定。

```bash
cd /root/Ai_http_cpp
cmake -S . -B build
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

### 7.2 最小启动：内存与模拟模型

不依赖 MySQL、RabbitMQ 或模型密钥即可验证本地业务流程；但编译仍需要上述开发依赖。内存中的用户和聊天记录会在进程退出后丢失。

```bash
cd /root/Ai_http_cpp
AI_MODE=mock AI_USER_STORE=memory AI_CHAT_STORE=memory AI_MQ_ENABLED=0 AI_CHAT_ASYNC=0 \
  ./build/ai_http_server
```

打开 `http://127.0.0.1:8080/`，注册并登录，新建会话后即可发送问题。模拟模式输入 `现在几点？` 可观察固定规则的模拟工具调用；输入 `/time` 会直接执行本地时间工具。

若服务运行在远程机器，需要自行配置 SSH 端口转发或可信网络转发；服务本身只监听本机地址。

### 7.3 使用真实 DeepSeek、MCP 和知识库

在启动服务的终端导出自己的配置，不要把真实密钥写进仓库：

```bash
export DEEPSEEK_API_KEY='<你的 DeepSeek 密钥>'
export AI_MODE=deepseek

# 如需联网搜索和 AutoMCP：
export DASHSCOPE_API_KEY='<你的百炼密钥>'
export MCP_SERVER_URL='<你的 AutoMCP 地址>'

# 如需云知识库：
export BAILIAN_RAG_URL='<你的百炼知识库检索地址>'
export BAILIAN_RAG_INDEX_ID='<你的知识库索引 ID>'

./build/ai_http_server
```

MCP 或知识库配置不完整时，对应工具不会提供给模型；它们可以独立启用。实际调用会使用相应服务的额度。已保存的用户个人模型模式优先于 `AI_MODE`，如要改回环境变量决定的模式，可在页面选择“跟随服务默认”。

### 7.4 使用 MySQL 与异步历史

1. 准备 MySQL 数据库及具备相应表读写权限的账号，并建立 `users`、`chat_sessions`、`chat_messages`、`user_model_settings` 表；若启用事件日志，还需 `chat_event_logs` 表。**当前仓库只提供发件箱建表脚本，并没有完整的基础数据库初始化脚本。**已有数据库请先核对结构，不要直接覆盖现有数据。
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

   CREATE TABLE IF NOT EXISTS user_model_settings (
       username VARCHAR(32) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin PRIMARY KEY,
       mode VARCHAR(16) CHARACTER SET ascii NOT NULL,
       FOREIGN KEY (username) REFERENCES users(username)
   ) ENGINE=InnoDB;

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

3. 若只使用同步 MySQL 保存，保持 `AI_CHAT_ASYNC=0` 或不设置即可。若启用异步历史，先使用有建表权限的账号在对应数据库执行一次：

   ```bash
   mysql -u root -p "$AI_DB_NAME" < AIApps/ChatServer/resource/chat_history_outbox.sql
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
| `AI_MODE` | 服务默认模型模式：`mock` 或 `deepseek`；默认 `mock` |
| `DEEPSEEK_API_KEY` | DeepSeek 密钥 |
| `DEEPSEEK_API_URL`、`DEEPSEEK_MODEL` | 服务级 DeepSeek 地址与模型；默认地址为 DeepSeek Chat Completions，模型为 `deepseek-flash` |
| `AI_MODEL_CONFIG_DIR` | 自定义模型配置目录；默认工作目录下的 `.model-config` |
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
| `POST /chat/sessions`、`GET /chat/sessions` | 创建和列出会话 |
| `POST /chat/send` | 向指定会话发送问题 |
| `POST /chat/history` | 根据请求正文中的会话 ID 查询历史 |
| `GET /chat/sessions/:sessionId/history` | 使用动态路径参数查询历史 |
| `POST /chat/clear` | 清空指定会话历史 |
| `GET /model/settings`、`POST /model/settings` | 查询和切换用户模型模式 |
| `GET /model/custom`、`POST /model/custom`、`POST /model/custom/clear` | 查询、保存和删除用户自定义模型配置 |

请求和响应的具体 JSON 字段可从 [ChatHandler.cpp](AIApps/ChatServer/src/handlers/ChatHandler.cpp) 与前端 [index.html](AIApps/ChatServer/resource/index.html) 对照阅读。

## 9. 测试与当前边界

```bash
# 路由单元测试
ctest --test-dir build --output-on-failure

# 连接生命周期测试；测试会启动临时内存模式服务，要求 8080 空闲
python3 tests/connection_lifecycle_test.py --server ./build/ai_http_server --port 8080

# 同一会话并发发送的历史一致性测试；同样需要 8080 空闲
python3 tests/chat_concurrency_test.py --server ./build/ai_http_server --port 8080
```

连接生命周期测试覆盖短连接描述符回收、单连接重复请求、半关闭以及不主动关闭的客户端。并发一致性测试使用最多 16 个客户端向同一会话发送 40 条消息，检查 80 条问答记录是否完整且顺序正确。这两个测试都使用内存存储和模拟模型，不访问 MySQL、RabbitMQ 或外部模型。

### 9.1 为什么修改后聊天并发提高了？

一次聊天要读取历史、等待模型回答，再保存问题和回答。模型调用可能需要几百毫秒甚至更长；在这段时间里，业务线程会等待网络返回。并发性能取决于其他线程能否在此期间处理不同会话。

**修改前：一把全局锁覆盖整个聊天过程。** `ChatServer::guarded` 获取 `chatMutex_` 后才调用聊天处理器，直到处理器返回才释放锁。读取历史、调用模型、保存历史都在锁内。即使 A 和 B 属于不同会话，B 也必须等 A 的模型调用结束：

```text
请求 A：取得全局锁 → 读取历史 → 等待模型 → 保存历史 → 释放全局锁
请求 B：             └────────── 等待 A 释放锁 ──────────┘ → 处理
```

因此，即使线程池有多个工作线程，也只有一个聊天请求能进入这段处理逻辑。假设模型每次固定等待 0.5 秒，其他耗时忽略不计，串行执行的粗略上限只有 `1 / 0.5 = 2` 次/秒；这是帮助理解的估算，并非实际服务容量。

**修改后：同一会话串行，不同会话可以并行。** [ChatServer::guarded](AIApps/ChatServer/src/ChatServer.cpp) 不再用全局聊天锁包住完整的发送和清空操作，改由 [ChatHandler](AIApps/ChatServer/src/handlers/ChatHandler.cpp) 协调两种锁：

1. **会话锁**：按会话 ID 获取。同一会话的发送和清空依次执行，避免两个请求各自读取旧历史后相互覆盖，也避免清空后旧请求又把历史写回。
2. **共享状态锁**：读写会话数据和获取模型设置时使用。复制出聊天历史及模型配置后释放，在等待模型和工具调用时不持有这把锁；模型返回后，再持锁保存历史。其他聊天管理接口仍由 `ChatServer::guarded` 使用该锁保护。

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

项目没有实现流式模型输出、HTTP 长连接或独立 HTTPS 监听，也未进行完整生产环境安全与性能验证。前端目前以纯文本显示回答；清空历史已有后端接口，但页面没有对应按钮。
