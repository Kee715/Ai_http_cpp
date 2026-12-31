#include "storage/ChatHistoryStorage.h"

#include <cppconn/connection.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>

#include <algorithm>
#include <memory>

namespace ChatHistoryStorage {

namespace {
std::vector<ChatMessage> readRows(sql::PreparedStatement& query) {
    std::vector<ChatMessage> messages;
    std::unique_ptr<sql::ResultSet> rows(query.executeQuery());
    while (rows->next()) {
        messages.push_back({std::string(rows->getString("role")), std::string(rows->getString("content")),
                            rows->getUInt64("id")});
    }
    return messages;
}
}  // namespace

std::vector<ChatMessage> readAfter(sql::Connection& conn, const std::string& sessionId,
                                   std::uint64_t lastMessageId) {
    std::unique_ptr<sql::PreparedStatement> query(conn.prepareStatement(
        "SELECT id, role, content FROM chat_messages WHERE session_id = ? AND id > ? ORDER BY id"));
    query->setString(1, sessionId);
    query->setUInt64(2, lastMessageId);
    return readRows(*query);
}

std::vector<ChatMessage> readPage(sql::Connection& conn, const std::string& sessionId,
                                  std::size_t skipNewest, std::size_t count) {
    if (count == 0) return {};
    // 从最新消息向前取一页，再按对话顺序返回客户端。
    std::unique_ptr<sql::PreparedStatement> query(conn.prepareStatement(
        "SELECT id, role, content FROM chat_messages WHERE session_id = ? ORDER BY id DESC LIMIT ? OFFSET ?"));
    query->setString(1, sessionId);
    query->setUInt64(2, count);
    query->setUInt64(3, skipNewest);
    auto messages = readRows(*query);
    std::reverse(messages.begin(), messages.end());
    return messages;
}

void appendTurn(sql::Connection& conn, const std::string& sessionId,const std::string& question, const std::string& answer) {
    // 一条 INSERT 追加两条消息，用户提问在前，助手回答在后。
    std::unique_ptr<sql::PreparedStatement> insert(conn.prepareStatement(
        "INSERT INTO chat_messages (session_id, role, content) "
        "VALUES (?, 'user', ?), (?, 'assistant', ?)"));
    insert->setString(1, sessionId);
    insert->setString(2, question);
    insert->setString(3, sessionId);
    insert->setString(4, answer);
    insert->executeUpdate();
}

}  // namespace ChatHistoryStorage
