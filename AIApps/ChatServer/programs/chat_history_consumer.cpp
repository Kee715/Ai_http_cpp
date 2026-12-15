#include "messaging/RabbitMqConnection.h"
#include "storage/ChatHistoryStorage.h"
#include "storage/DbConnectionPool.h"

#include <SimpleAmqpClient/SimpleAmqpClient.h>
#include <cppconn/connection.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>

#include <chrono>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace {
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
        const auto snapshot = chat_history::parseSnapshot(std::string(row->getString("snapshot")));
        std::unique_ptr<sql::PreparedStatement> check(conn->prepareStatement(
            "SELECT id FROM chat_sessions WHERE id = ? AND owner = ? FOR UPDATE"));
        check->setString(1, sessionId); check->setString(2, owner);
        std::unique_ptr<sql::ResultSet> session(check->executeQuery());
        if (session->next()) {
            chat_history::replaceMessages(*conn, sessionId, chat_history::decodeMessages(snapshot));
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
        const auto queue = openChatQueue(ChatQueueType::History);
        const auto tag = queue.channel->BasicConsume(queue.name, "", true, false, false, 1);
        std::cout << "Waiting for chat history notifications on " << queue.name << std::endl;
        for (;;) {
            // 即使通知丢失，也会定期扫描数据库中未处理的发件箱事件。
            for (int processed = 0; processed < 100 && saveNextHistory(); ++processed) {}
            AmqpClient::Envelope::ptr_t message;
            if (queue.channel->BasicConsumeMessage(tag, message, 1000)) queue.channel->BasicAck(message);
        }
    } catch (const std::exception& e) {
        std::cerr << "chat history consumer stopped: " << e.what() << std::endl;
        return 1;
    }
}
