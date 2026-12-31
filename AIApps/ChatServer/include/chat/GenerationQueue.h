#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/thread_pool.hpp>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

// 每个 key 对应一条 FIFO。全局上限同时计算正在生成和等待中的任务。
class GenerationQueue {
public:
    using Task = std::function<boost::asio::awaitable<void>()>;//返回一个可以被 co_await 等待的异步操作，完成后没有返回值。
    using Finish = std::function<void(bool)>;

    GenerationQueue(std::size_t threads, std::size_t capacity);
    ~GenerationQueue();
    bool submit(const std::string& key, Task task, Finish finish);
    bool active(const std::string& key) const;
    void drain();

private:
    struct Job {
        Task run;
        Finish finish;//任务完成之后需要调用的回调函数
    };

    boost::asio::awaitable<void> runSession(std::string key);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::deque<Job>> queues_;
    std::size_t outstanding_ = 0;//尚未完成的任务数量
    const std::size_t capacity_;//限制的是所有会话的未完成任务总数
    bool stopping_ = false;
    boost::asio::thread_pool workers_;
};
