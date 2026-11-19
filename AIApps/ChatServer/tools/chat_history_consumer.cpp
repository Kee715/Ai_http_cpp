#include "storage/DbConnectionPool.h"

#include <SimpleAmqpClient/SimpleAmqpClient.h>
#include <boost/json/src.hpp>
#include <cppconn/connection.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>

#include <chrono>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
std::string envOr(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}

// 将最早的一条快照写入历史表；同一事务标记发件箱事件已处理。
// FOR UPDATE 串行化消费者并保持快照顺序，防止重投覆盖较新的历史。
bool saveNextHistory() {
    auto conn = DbConnectionPool::instance().acquire();
    conn->setAutoCommit(false);
    try {
        std::unique_ptr<sql::PreparedStatement> select(conn->prepareStatement(
            "SELECT id, username, session_id, snapshot FROM chat_history_outbox "
            "WHERE processed = 0 ORDER BY id LIMIT 1 FOR UPDATE"));
        std::unique_ptr<sql::ResultSet> row(select->executeQuery());
        if (!row->next()) { conn->commit(); return false; }
        const std::string id = row->getString("id");
        const std::string owner = row->getString("username");
        const std::string sessionId = row->getString("session_id");
        const std::string snapshot = row->getString("snapshot");
        boost::system::error_code ec;
        const auto data = boost::json::parse(snapshot, ec);
        if (ec || !data.is_array()) throw std::runtime_error("invalid history snapshot");
        std::unique_ptr<sql::PreparedStatement> check(conn->prepareStatement(
            "SELECT id FROM chat_sessions WHERE id = ? AND owner = ? FOR UPDATE"));
        check->setString(1, sessionId); check->setString(2, owner);
        std::unique_ptr<sql::ResultSet> session(check->executeQuery());
        if (session->next()) {
            std::unique_ptr<sql::PreparedStatement> erase(conn->prepareStatement(
                "DELETE FROM chat_messages WHERE session_id = ?"));
            erase->setString(1, sessionId); erase->executeUpdate();
            std::unique_ptr<sql::PreparedStatement> insert(conn->prepareStatement(
                "INSERT INTO chat_messages (session_id, role, content) VALUES (?, ?, ?)"));
            for (const auto& item : data.as_array()) {
                if (!item.is_object()) throw std::runtime_error("invalid history message");
                const auto* role = item.as_object().if_contains("role");
                const auto* content = item.as_object().if_contains("content");
                if (!role || !role->is_string() || !content || !content->is_string() ||
                    (role->as_string() != "user" && role->as_string() != "assistant"))
                    throw std::runtime_error("invalid history message");
                insert->setString(1, sessionId);
                insert->setString(2, std::string(role->as_string()));
                insert->setString(3, std::string(content->as_string()));
                insert->executeUpdate();
            }
        }
        std::unique_ptr<sql::PreparedStatement> done(conn->prepareStatement(
            "UPDATE chat_history_outbox SET processed = 1, snapshot = NULL WHERE id = ?"));
        done->setString(1, id); done->executeUpdate();
        conn->commit();
        return true;
    } catch (...) {
        try { conn->rollback(); } catch (...) {}
        throw;
    }
}
}

int main() {
    try {
        AmqpClient::Channel::OpenOpts options;
        options.host = envOr("AI_MQ_HOST", "127.0.0.1");
        auto port = envOr("AI_MQ_PORT", "5672");
        std::size_t used = 0;
        options.port = std::stoi(port, &used);
        if (used != port.size() || options.port < 1 || options.port > 65535) throw std::invalid_argument("invalid MQ port");
        options.vhost = envOr("AI_MQ_VHOST", "/");
        options.auth = AmqpClient::Channel::OpenOpts::BasicAuth(envOr("AI_MQ_USER", "guest"), envOr("AI_MQ_PASSWORD", "guest"));
        const auto queue = envOr("AI_MQ_HISTORY_QUEUE", "ai_http_chat_history_v1");
        auto channel = AmqpClient::Channel::Open(options);
        channel->DeclareQueue(queue, false, true, false, false);
        const auto tag = channel->BasicConsume(queue, "", true, false, false, 1);
        std::cout << "Waiting for chat history notifications on " << queue << std::endl;
        for (;;) {
            // 即使通知丢失，也会定期扫描数据库中未处理的发件箱事件。
            for (int processed = 0; processed < 100 && saveNextHistory(); ++processed) {}
            AmqpClient::Envelope::ptr_t message;
            if (channel->BasicConsumeMessage(tag, message, 1000)) channel->BasicAck(message);
        }
    } catch (const std::exception& e) {
        std::cerr << "chat history consumer stopped: " << e.what() << std::endl;
        return 1;
    }
}
