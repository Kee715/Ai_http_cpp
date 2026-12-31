#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

//声明这两个类，在cpp中正式引入这两个头文件
namespace sql {
class Connection;
namespace mysql {
class MySQL_Driver;
}
}  // namespace sql

// MySQL 数据库连接池（进程内单例，借出的连接通过 shared_ptr 自动归还）。
class DbConnectionPool {
public:
    static DbConnectionPool& instance();

    // 借出一条数据库连接；离开作用域时自动归还到池中。
    std::shared_ptr<sql::Connection> acquire();

    DbConnectionPool(const DbConnectionPool&) = delete;
    DbConnectionPool& operator=(const DbConnectionPool&) = delete;

private:
    using Clock = std::chrono::steady_clock;

    DbConnectionPool();
    ~DbConnectionPool();

    std::unique_ptr<sql::Connection> takeOrReserve(Clock::time_point deadline);
    std::unique_ptr<sql::Connection> openConnection();
    void releaseSlot() noexcept;
    void release(sql::Connection* raw) noexcept;

    std::string host_;
    std::string user_;
    std::string password_;
    std::string database_;
    std::size_t limit_;
    sql::mysql::MySQL_Driver* driver_;

    std::mutex mutex_;         // 保护 idle_ 和 total_
    std::mutex connectMutex_;  // 串行调用 driver_->connect
    std::condition_variable available_;
    std::vector<std::unique_ptr<sql::Connection>> idle_;//数据库连接池
    std::size_t total_ = 0;    // 总数 = 空闲 + 已借出 + 正在创建
};
