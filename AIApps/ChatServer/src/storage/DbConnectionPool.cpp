#include "storage/DbConnectionPool.h"

#include <cppconn/connection.h>
#include <mysql_driver.h>

#include <charconv>
#include <cstdlib>
#include <stdexcept>

namespace {

std::string envOr(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}

std::size_t readPoolSize() {
    const auto text = envOr("AI_DB_POOL_SIZE", "3");
    std::size_t size = 0;
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, size);
    if (result.ec != std::errc{} || result.ptr != end || size < 1 || size > 32) {
        throw std::invalid_argument("invalid AI_DB_POOL_SIZE");
    }
    return size;
}

// 每个使用 MySQL 连接的线程首次访问时初始化驱动，线程退出时自动清理。
class MysqlThreadScope {
public:
    explicit MysqlThreadScope(sql::mysql::MySQL_Driver* driver) : driver_(driver) {
        driver_->threadInit();
    }

    ~MysqlThreadScope() {
        try {
            driver_->threadEnd();
        } catch (...) {
        }
    }

    MysqlThreadScope(const MysqlThreadScope&) = delete;
    MysqlThreadScope& operator=(const MysqlThreadScope&) = delete;

private:
    sql::mysql::MySQL_Driver* driver_;
};

void ensureMysqlThread(sql::mysql::MySQL_Driver* driver) {
    thread_local MysqlThreadScope scope(driver);
}

bool isHealthy(sql::Connection& conn) noexcept {
    try {
        return conn.isValid();
    } catch (...) {
        return false;
    }
}

bool resetForReuse(sql::Connection& conn) noexcept {//重置自动提交模式
    try {
        if (!conn.getAutoCommit()) {
            conn.rollback();
            conn.setAutoCommit(true);
        }
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace

DbConnectionPool::DbConnectionPool()
    : host_(envOr("AI_DB_HOST", "tcp://127.0.0.1:3306")),
      user_(envOr("AI_DB_USER", "ai_http_user")),
      password_(envOr("AI_DB_PASSWORD", "")),
      database_(envOr("AI_DB_NAME", "ai_http_learning")),
      limit_(readPoolSize()),
      driver_(sql::mysql::get_mysql_driver_instance()) {
    idle_.reserve(limit_);
}

DbConnectionPool::~DbConnectionPool() = default;

DbConnectionPool& DbConnectionPool::instance() {
    // 进程级单例永不提前析构，确保退出阶段归还连接时 this 始终有效。
    static auto* pool = new DbConnectionPool();
    return *pool;
}

std::unique_ptr<sql::Connection> DbConnectionPool::takeOrReserve(Clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(mutex_);
    const bool ready = available_.wait_until(lock, deadline, [&] {
        return !idle_.empty() || total_ < limit_;
    });
    if (!ready) {
        throw std::runtime_error("database pool wait timeout");
    }

    if (!idle_.empty()) {
        auto conn = std::move(idle_.back());
        idle_.pop_back();
        return conn;
    }

    ++total_;
    return nullptr;
}

std::unique_ptr<sql::Connection> DbConnectionPool::openConnection() {//创建连接
    try {
        std::lock_guard<std::mutex> lock(connectMutex_);
        std::unique_ptr<sql::Connection> conn(driver_->connect(host_, user_, password_));
        conn->setSchema(database_);
        return conn;
    } catch (...) {
        releaseSlot();
        throw;
    }
}

void DbConnectionPool::releaseSlot() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        --total_;
    }
    available_.notify_one();
}

void DbConnectionPool::release(sql::Connection* raw) noexcept {//归还连接符
    std::unique_ptr<sql::Connection> conn(raw);
    if (!resetForReuse(*conn)) {
        conn.reset();
        releaseSlot();
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        idle_.push_back(std::move(conn));
    }
    available_.notify_one();
}

std::shared_ptr<sql::Connection> DbConnectionPool::acquire() {
    ensureMysqlThread(driver_);

    const auto deadline = Clock::now() + std::chrono::seconds(1);
    while (true) {
        auto conn = takeOrReserve(deadline);
        if (!conn) {
            conn = openConnection();
        } else if (!isHealthy(*conn)) {
            conn.reset();
            releaseSlot();
            continue;
        }
        // std::shared_ptr<类型>(原始指针, 自定义删除器);
        return std::shared_ptr<sql::Connection>(conn.release(),[this](sql::Connection* raw) noexcept { release(raw); });
    }
}
