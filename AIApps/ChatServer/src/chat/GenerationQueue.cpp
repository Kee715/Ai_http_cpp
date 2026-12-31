#include "chat/GenerationQueue.h"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <stdexcept>

GenerationQueue::GenerationQueue(std::size_t threads, std::size_t capacity)
    : capacity_(capacity), workers_(threads) {
    if (!threads || !capacity) throw std::invalid_argument("invalid generation queue size");
}

GenerationQueue::~GenerationQueue() {
    drain();
}

void GenerationQueue::drain() {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
    }
    workers_.join();//回收工作线程
}
//查阅session是否活跃，也就是建是否还存在？
bool GenerationQueue::active(const std::string& key) const {
    std::lock_guard lock(mutex_);
    return queues_.count(key) != 0;
}

bool GenerationQueue::submit(const std::string& key, Task task, Finish finish) {
    std::lock_guard lock(mutex_);
    if (!task || !finish || stopping_ || outstanding_ >= capacity_) return false;
    //如果键不存在，创建这个键以及对应的空队列。
    //如果键已经存在，保留原来的队列。
    //first:表示这次是否成功创建了新键值对
    auto [it, first] = queues_.try_emplace(key);
    try {
        it->second.push_back({std::move(task), std::move(finish)});
        // 新建队列时,启动消费协程。同一会话后续提交的任务由它依次取走。
        if (first) boost::asio::co_spawn(workers_, runSession(key), boost::asio::detached);
    } catch (...) {
        if (first) queues_.erase(it);
        throw;
    }
    ++outstanding_;//尚未完成的任务++

    return true;
}

boost::asio::awaitable<void> GenerationQueue::runSession(std::string key) {
    for (;;) {
        Job job;
        {
            std::lock_guard lock(mutex_);
            auto& queue = queues_.at(key);//取出会话的任务队列
            job = std::move(queue.front());//取出任务队列的第一个任务
            queue.pop_front();//任务出队
        }

        // 等待模型期间保留key，不持锁，也不阻塞线程。
        bool completed = true;
        try {
            co_await job.run();
        } catch (...) {
            completed = false;
        }

        bool more;
        {
            std::lock_guard lock(mutex_);
            --outstanding_;//未完成任务-1
            auto it = queues_.find(key);
            more = !it->second.empty();//队列是否为空
            if (!more) queues_.erase(it);//去除
        }
        try {
            job.finish(completed);//完成回调
        } catch (...) {
            // 单个连接的结束回调失败不能阻止后续任务。
        }
        if (!more) co_return;//任务队列所有任务都处理完毕
    }
}
