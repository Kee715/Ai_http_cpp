# 从 0 学写 C++ HTTP 框架（四）：别卡住网络线程——TaskExecutor 线程池与 HttpDispatcher 业务编排

> 到第 3 篇为止，我们已经有了：
> - 装数据的 `HttpRequest` / `HttpResponse`（第 1 篇）
> - 解析字节流的 `HttpContext`（第 2 篇）
> - 匹配与拦截请求的 `Router` / `MiddlewareChain`（第 3 篇）
>
> 但它们现在都是**单线程同步函数**。这一篇我们跨进并发世界，看看框架如何通过 **`TaskExecutor`** 把耗时业务扔给后台线程池，再通过 **`HttpDispatcher`** 把“网络连接”和“业务处理”彻底解耦。

---

## 本篇在整体架构中的位置

```mermaid
flowchart LR
    IO["Muduo I/O 线程<br/>（只负责收发字节与解析）"] -->|"submit(request, reply)"| Disp

    subgraph Disp["【本篇】HttpDispatcher（不持有任何连接状态）"]
        Q["TaskExecutor<br/>有界任务队列（默认上限 128）"]
        W["工作线程池（默认 16 线程）"]
        Biz["MiddlewareChain → Router → 业务 Handler<br/>（外层兜底 catch → 500）"]
        Q -->|满载立刻返回 false → 503| Reject["快速失败（背压保护）"]
        Q -->|取出任务| W --> Biz
    end

    Biz -->|"调用 reply(HttpResponse)"| Writer["HttpResponseWriter<br/>回写 I/O 线程（第 5 篇）"]
```

---

## 一、从 0 理解：为什么不能在网络 I/O 线程里直接跑业务？

打个最直观的比方：把你的 HTTP 服务器想象成一家餐厅：
- **Muduo 的 2 个 I/O 线程** = 站在门口的 **2 位服务员**，专门负责迎客（建立连接）、记菜单（收字节流、跑 `HttpContext`）、端菜上桌（发响应）。
- **业务逻辑**（如登录时做 12 万次 PBKDF2 密码哈希、查 MySQL、解析大段 JSON）= **后厨炒菜**，动辄需要几毫秒到几十毫秒。

如果让前台服务员点完单之后，自己跑到后厨去炒菜，会发生什么？
门口剩下的 100 位客人连点单都没人理——**所有活跃连接都会被卡死**！

正确的做法是：**前厅与后厨分离**。
1. 服务员（I/O 线程）记好完整菜单（`HttpRequest`）后，把单子夹到**出单架（任务队列）**上，转身立刻继续接待下一位客人；
2. 后厨的 16 位厨师（**工作线程池 `TaskExecutor`**）不断从出单架取单炒菜；
3. 如果生意太火爆，出单架上已经堆满 128 张单子，服务员直接客气地告诉新来的客人“本店爆满请稍后再试”（返回 `503 Service Unavailable`），绝不让后厨和内存被无限积压的订单压垮。

---

## 二、手写一个有界线程池：`TaskExecutor`

对应源码：`HttpServer/include/concurrency/TaskExecutor.h`、`HttpServer/src/concurrency/TaskExecutor.cpp`。

这是一个非常干净的 **生产者-消费者模型**，整个实现只有 80 行，没有一行废代码。

### 1. 成员变量与职责

```cpp
class TaskExecutor {
    // 禁止拷贝：线程池管理着底层操作系统线程，不能被随手复制
    TaskExecutor(const TaskExecutor&) = delete;
    TaskExecutor& operator=(const TaskExecutor&) = delete;

private:
    std::size_t queueLimit_;                 // 任务队列最大容量（背压红线）
    std::mutex mutex_;                       // 互斥锁：保护 tasks_ 和 stopping_
    std::condition_variable ready_;          // 条件变量：没任务时让线程休眠，省 CPU
    std::queue<std::function<void()>> tasks_;// FIFO 待执行任务队列
    std::vector<std::thread> workers_;       // 固定数量的工作线程
    bool stopping_ = false;                  // 停机信号
};
```

### 2. 图解：生产者（I/O 线程）与消费者（工作线程）如何协作

```mermaid
sequenceDiagram
    participant IO as 生产者：Muduo I/O 线程
    participant Lock as mutex_ + tasks_ 队列
    participant CV as condition_variable ready_
    participant Worker as 消费者：某个工作线程

    Note over Worker: 队列为空，调用 ready_.wait()<br/>自动释放锁并进入休眠（不占 CPU）

    IO->>Lock: 加锁，检查 stopping_ 与 tasks_.size() >= queueLimit_
    alt 队列已满 或 正在停机
        Lock-->>IO: 解锁，立刻返回 false（绝不阻塞 I/O 线程！）
    else 有空位
        IO->>Lock: tasks_.push(std::move(task)) 并解锁
        IO->>CV: ready_.notify_one() 唤醒一个休眠线程
        IO-->>IO: 返回 true，立刻去处理其他网络连接
    end

    CV-->>Worker: 唤醒！重新加锁并检查条件
    Worker->>Lock: 取出队头 task = std::move(tasks_.front())，pop 后立刻解锁！
    Note over Worker: 不持锁执行 task()，并行度拉满
```

### 3. 新手必读的 4 个核心并发细节

写线程池很容易“能跑起来”，但写出**不死锁、不崩溃、不卡顿、可安全退出**的线程池，全看下面这 4 个细节：

#### 细节 ①：为什么方法叫 `trySubmit()`，队列满了直接返回 `false` 而不是死等？
```cpp
bool TaskExecutor::trySubmit(std::function<void()> task) {
    if (!task) return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || tasks_.size() >= queueLimit_) {
            return false;
        }
        tasks_.push(std::move(task));
    } // ← 注意：锁在这里就已经释放了！
    ready_.notify_one();
    return true;
}
```
- **绝不阻塞调用者**：调用 `trySubmit` 的是网络 I/O 线程。如果队列满了还阻塞等待，那“前厅服务员”照样会被卡死。立刻返回 `false`，让 `HttpServer` 马上回 `503 Service Unavailable`，既保护了内存，又能快速释放客户端连接。
- **先解锁，再 `notify_one()`**：注意 `{ lock_guard }` 用花括号刻意缩小了锁作用域。如果把 `notify_one()` 写在锁里面，被唤醒的工作线程第一时间去抢锁，却发现锁还被生产者攥着，只好再次阻塞切换上下文（俗称“唤醒后立即再睡”）。先解锁再唤醒，干脆利落。

#### 细节 ②：`runWorker()` 里为什么要在 `wait` 里传一个 Lambda 条件？
```cpp
void TaskExecutor::runWorker() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [this] {
                return stopping_ || !tasks_.empty();
            });
            if (tasks_.empty()) {
                // 能走到这里且队列为空，说明一定是 stopping_ == true
                return;
            }
            task = std::move(tasks_.front());
            tasks_.pop();
        } // ← 拿到任务后立刻释放锁！

        try {
            task();
        } catch (...) {
            // 吞掉意外异常，防止工作线程直接崩溃终止整个进程
        }
    }
}
```
这里藏着三个经典知识点：
1. **防虚假唤醒（Spurious Wakeup）**：操作系统底层有时会在没人调用 `notify` 的情况下把条件变量唤醒。传了谓词 `[this]{ return stopping_ || !tasks_.empty(); }` 后，`wait` 内部会自动循环检查，条件不满足就继续睡，绝不会对空队列调用 `tasks_.front()` 造成越界崩溃。
2. **锁的粒度极小**：`mutex_` 只在取任务的那几纳秒内持有；真正执行 `task()` 时锁早已释放，16 个线程才能真正并行干活。
3. **线程异常防火墙**：C++ 里如果一个 `std::thread` 的入口函数抛出了未捕获异常，运行时会直接调用 `std::terminate()` 把整个服务器进程杀掉！外层包一个 `try { task(); } catch (...) {}` 是线程池的基本修养。

#### 细节 ③：优雅停机（Graceful Shutdown）—— 队列里剩下的任务怎么办？
看 `stop()` 和 `runWorker()` 的配合：
```cpp
void TaskExecutor::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_all(); // 叫醒所有沉睡的线程
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join(); // 逐个等它们把活干完安全退出
        }
    }
}
```
注意看 `runWorker()` 的退出条件是 **`if (tasks_.empty()) return;`**，而不是 `if (stopping_) return;`！
这意味着：一旦调用 `stop()`：
- **新任务**：`trySubmit()` 看到 `stopping_ == true`，立刻拒绝接收；
- **已入队的旧任务**：工作线程会继续把队列里剩余的任务**全部做完**，直到 `tasks_.empty()` 才退出循环！
- 而且 `stop()` 检查了 `worker.joinable()`，可以安全地多次调用（比如先手动 `stopWorkers()`，析构函数再调一次 `stop()` 也不会出错）。

#### 细节 ④：构造函数里的异常安全
```cpp
try {
    for (std::size_t i = 0; i < workerCount; ++i) {
        workers_.emplace_back(&TaskExecutor::runWorker, this);
    }
} catch (...) {
    stop();
    throw;
}
```
假设要创建 16 个线程，建到第 10 个时操作系统线程数达到上限抛了 `std::system_error`。因为构造函数还没结束，**析构函数不会被自动调用**！如果不写这层 `catch (...) { stop(); throw; }`，前 9 个已经创建的 `std::thread` 在析构时因为仍处于 `joinable` 状态，会直接触发 `std::terminate()` 惨死。先 `stop()` 把前 9 个线程体面 `join` 掉再重抛，非常严谨。

---

## 三、业务编排器 `HttpDispatcher`：隔离“网络世界”与“业务世界”的墙

对应源码：`HttpServer/include/http/HttpDispatcher.h`、`HttpServer/src/http/HttpDispatcher.cpp`。

打开 `HttpDispatcher.cpp`，全部代码加起来只有 26 行：

```cpp
void HttpDispatcher::addRoute(const std::string& method, const std::string& path, Router::Handler handler) {
    router_.addRoute(method, path, std::move(handler));
}

void HttpDispatcher::addMiddleware(std::shared_ptr<Middleware> middleware) {
    middlewareChain_.add(std::move(middleware));
}

HttpResponse HttpDispatcher::handle(const HttpRequest& request) const {
    try {
        return middlewareChain_.process(request, [this](const HttpRequest& req) {
            return router_.route(req);
        });
    } catch (...) {
        return HttpResponse(500, "Internal Server Error", R"({"error":"request failed"})");
    }
}

bool HttpDispatcher::submit(HttpRequest request, Reply reply) {
    return executor_.trySubmit([this, request = std::move(request), reply = std::move(reply)] {
        reply(handle(request));
    });
}
```

初学者常会问：**“代码这么短，直接塞进 `HttpServer` 里不就行了吗，为什么要单独抽一个 `HttpDispatcher` 类？”**

看懂下面这张职责隔离图，你就明白架构师为什么一定要画这条分界线：

```mermaid
flowchart TB
    subgraph Net["网络层（HttpServer）"]
        N1["关注：TCP 连接、Muduo EventLoop、Buffer、<br/>空闲超时、Keep-Alive 复用、慢客户端排空"]
    end

    Wall["=== HttpDispatcher 边界：只传 HttpRequest 和 Reply 回调 ==="]

    subgraph Biz["业务调度层（HttpDispatcher）"]
        B1["关注：线程池提交、MiddlewareChain、Router、<br/>全局未捕获异常兜底 → 500"]
    end

    Net --> Wall --> Biz
```

抽出 `HttpDispatcher` 带来了 4 个实打实的好处：

1. **彻底不持有连接状态**：`HttpDispatcher` 连 `TcpConnection` 长什么样都不知道。不管外面换 Muduo、Boost.Asio 还是本地测试桩，它都能原封不动复用。
2. **统一 500 兜底防线**（回答了第 3 篇思考题 2！）：无论业务 Handler 还是某个中间件里不小心抛出了未捕获异常，`handle()` 里的 `try-catch(...)` 都会接住，稳稳返回一个标准的 `500 Internal Server Error` JSON 响应，不会让客户端苦等超时，更不会把线程搞挂。
3. **跨线程生命周期安全（按值移动 `request`）**：
   注意 `submit(HttpRequest request, Reply reply)` 的第一个参数是**按值传参**，随后通过 `request = std::move(request)` 移进 Lambda 闭包。
   为什么不能传 `const HttpRequest&`？因为 `submit()` 在 I/O 线程上瞬间返回，而这个 Lambda 要等工作线程稍后才执行——那时 I/O 线程里的原对象可能已经重置或销毁了！按值移动进闭包，让每个异步任务独占一份 `HttpRequest`，彻底杜绝悬空引用。
4. **用回调 `Reply` 反转控制**：
   ```cpp
   using Reply = std::function<void(const HttpResponse&)>;
   ```
   工作线程算出 `HttpResponse` 后，只管调一句 `reply(response)`。它不用管“响应怎么跨线程发回 I/O 线程”、“是不是 `HEAD` 请求”、“要不要 `Keep-Alive`”、“是不是流式 Chunked 输出”——这些全部打包在 `HttpServer` 传进来的 `reply` 闭包里，交由第 5 篇的 `HttpResponseWriter` 解决！

---

## 四、本篇小结与思考题

### 1. 本篇组件的职责对照

| 组件 | 源码位置 | 核心职责 | 关键设计要点 |
| :--- | :--- | :--- | :--- |
| `TaskExecutor` | `HttpServer/include/concurrency/TaskExecutor.h` | 有界业务线程池 | 非阻塞 `trySubmit` 背压、先解锁再 `notify_one`、带谓词 `wait` 防虚假唤醒、不持锁执行任务、做完存量任务再优雅退出 |
| `HttpDispatcher` | `HttpServer/include/http/HttpDispatcher.h` | 业务侧总编排器 | 组合线程池 + 中间件链 + 路由、不持有网络连接、全局异常转 500、按值移动请求保证跨线程安全 |

### 2. 留给自己的 3 个思考题

1. 在 `TaskExecutor::trySubmit` 中，如果队列已经满了（比如同时来了 200 个很慢的请求，超过 `queueLimit_ = 128`），框架会返回 `false`，外层随后给客户端发 `503`。为什么说“拒绝一部分请求”反而比“用无界队列把所有请求全接进来”更安全？
2. `HttpDispatcher` 的 `addRoute()` 和 `addMiddleware()` 并没有加锁，但工作线程却在并发调用 `router_.route()` 和 `middlewareChain_.process()`，这会有线程安全问题吗？为什么？（提示：观察这两个方法是在服务器启动前还是启动后调用的，且工作线程调用的是 `const` 只读操作。）
3. 现在工作线程已经算出了 `HttpResponse`，并准备调用 `reply(response)` 发给客户端。但别忘了：**工作线程不是这条 TCP 连接所属的 Muduo I/O 线程**，而且如果这是一个 AI 聊天流式响应（`Transfer-Encoding: chunked`），数据还要一块一块持续发送好几秒。跨线程回写、流式分块、连接复用和超时断开怎么安全配合？

---

> **下一篇（收官篇）预告**：《从 0 学写 C++ HTTP 框架（五）：由点成面——HttpResponseWriter 与 HttpServer 的完整请求生命周期》
> 我们将把前 4 篇的所有积木全部拼在一起，站在 Muduo Reactor 之上，走完一条 HTTP 连接从建立、解析、异步处理、普通/流式回写、Keep-Alive 复用到最终关闭回收的全过程！
