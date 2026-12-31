#include "chat/ChatSessionManager.h"
#include "storage/ChatHistoryStorage.h"
#include "storage/DbConnectionPool.h"
#include <exception>

#include <cppconn/connection.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace{
//给这一行数据加锁，别的指针只允许普通查询
bool lockSession(sql::Connection& conn, const std::string& id, const std::string& owner) {
    std::unique_ptr<sql::PreparedStatement> query(conn.prepareStatement("SELECT id FROM chat_sessions WHERE id = ? AND owner = ? FOR UPDATE"));
    query->setString(1, id);
    query->setString(2, owner);
    std::unique_ptr<sql::ResultSet> rows(query->executeQuery());
    return rows->next();
}

}//namespace
//创建新会话，id自动增长，指定owner
std::string ChatSessionManager::create(const std::string& owner) {
    try {
        auto conn = DbConnectionPool::instance().acquire();
        std::unique_ptr<sql::PreparedStatement> stmt(conn->prepareStatement("INSERT INTO chat_sessions (owner) ""VALUES (?)"));
        stmt->setString(1, owner);//把owner的值赋给？
        stmt->executeUpdate();//执行

        // LAST_INSERT_ID() 获取当前连接刚生成的自增 ID。
        std::unique_ptr<sql::PreparedStatement> query(conn->prepareStatement("SELECT LAST_INSERT_ID() AS id"));
        std::unique_ptr<sql::ResultSet> row(query->executeQuery());
        if (!row->next()) throw ChatStorageError("missing session ID");
        return std::string(row->getString("id"));
    } catch (const std::exception&) {
        throw ChatStorageError("chat storage unavailable");
    }
}

std::optional<ChatSession> ChatSessionManager::loadContext(
    const std::string& id, const std::string& owner, bool useSummary) const {
    try {
        auto conn = DbConnectionPool::instance().acquire();
        std::unique_ptr<sql::PreparedStatement> query(conn->prepareStatement(
            "SELECT title, summary, summary_last_message_id FROM chat_sessions WHERE id = ? AND owner = ?"));
        query->setString(1, id);
        query->setString(2, owner);
        std::unique_ptr<sql::ResultSet> row(query->executeQuery());
        if (!row->next()) return std::nullopt;

        ChatSession session{id, owner};
        if (!row->isNull("title")) session.title = row->getString("title");
        if (useSummary && !row->isNull("summary")) {
            const auto lastId = row->getUInt64("summary_last_message_id");
            std::string text = row->getString("summary");
            if (lastId && !text.empty()) session.summary = {lastId, std::move(text)};
        }
        session.messages = ChatHistoryStorage::readAfter(*conn, id, session.summary.lastMessageId);
        return session;
    } catch (const std::exception&) {
        throw ChatStorageError("chat storage unavailable");
    }
}

std::optional<ChatHistoryPage> ChatSessionManager::historyPage(
    const std::string& id, const std::string& owner, const HistoryQuery& query) const {
    try {
        auto conn = DbConnectionPool::instance().acquire();
        // 在同一个读事务中计算页边界、取原文，避免中途追加新消息使页码错位。
        conn->setAutoCommit(false);
        std::unique_ptr<sql::PreparedStatement> stmt(conn->prepareStatement(
            "SELECT title, (SELECT COUNT(*) FROM chat_messages WHERE session_id = s.id) AS total "
            "FROM chat_sessions s WHERE s.id = ? AND s.owner = ?"));
        stmt->setString(1, id);
        stmt->setString(2, owner);
        std::unique_ptr<sql::ResultSet> row(stmt->executeQuery());
        if (!row->next()) return std::nullopt;

        ChatHistoryPage page;
        if (!row->isNull("title")) page.title = row->getString("title");
        const std::size_t total = row->getUInt64("total");
        const auto after = query.afterId.value_or(0);
        page.reset = after > total;
        // [begin, end) 是会话内的下标范围；增量向后取，普通翻页从最新消息向前取。
        std::size_t begin, end;
        if (query.afterId && !page.reset) {
            begin = after;
            end = begin + std::min(query.page.limit, total - begin);
            page.hasMore = end < total;
        } else {
            end = query.beforeId ? std::min(total, *query.beforeId - 1)
                                 : total - std::min(total, query.page.offset);
            begin = end - std::min(query.page.limit, end);
            page.hasMore = begin > 0;
        }
        page.firstId = begin == end ? 0 : begin + 1;
        page.lastId = end;
        page.messages = ChatHistoryStorage::readPage(*conn, id, total - end, end - begin);
        conn->commit();
        return page;
    } catch (const std::exception&) {
        throw ChatStorageError("chat storage unavailable");
    }
}

// 查询session列表
// 多取一项，供调用者判断是否还有下一页。
std::vector<ChatSessionSummary> ChatSessionManager::list(
    const std::string& owner, const SessionQuery& query) const {
    const auto offset = query.page.offset;
    const auto count = query.page.limit + 1;
    std::vector<ChatSessionSummary> summaries;
    try {
        auto conn = DbConnectionPool::instance().acquire();
        std::string sql = "SELECT id, title FROM chat_sessions WHERE owner = ? ORDER BY id DESC LIMIT ? OFFSET ?";
        //myql自带关键字
        //limit:最多取出几条？
        //offset:跳过前面多少条？
        std::unique_ptr<sql::PreparedStatement> stmt(conn->prepareStatement(sql));
        stmt->setString(1, owner);
        stmt->setUInt64(2, count);
        stmt->setUInt64(3, offset);
        std::unique_ptr<sql::ResultSet> rows(stmt->executeQuery());
        while (rows->next()) {
            const auto title = rows->isNull("title") ? std::string{} : std::string(rows->getString("title"));
            summaries.push_back({std::string(rows->getString("id")), title.empty() ? newChatTitle : title});
        }
        return summaries;
    } catch (const std::exception&) {
        throw ChatStorageError("chat storage unavailable");
    }
}
//根据sessionid查找第一条message 根据他生成新的标题
// 重试时仍从数据库读取最早的用户消息，已有标题的会话不再请求模型。
std::optional<std::string> ChatSessionManager::titleSource(const std::string& id, const std::string& owner) const {
    auto conn = DbConnectionPool::instance().acquire();
    std::unique_ptr<sql::PreparedStatement> query(conn->prepareStatement(
        "SELECT m.content FROM chat_sessions s JOIN chat_messages m ON m.session_id = s.id "
        "WHERE s.id = ? AND s.owner = ? AND s.title IS NULL AND m.role = 'user' ORDER BY m.id LIMIT 1"));
    query->setString(1, id);
    query->setString(2, owner);
    std::unique_ptr<sql::ResultSet> row(query->executeQuery());
    if (!row->next()) return std::nullopt;
    return std::string(row->getString("content"));
}
//保存标题
void ChatSessionManager::saveTitle(const std::string& id, const std::string& owner, const std::string& title) {
    // 生成期间可能删除会话，或已有标题。只更新仍存在且没有标题的会话。
    auto conn = DbConnectionPool::instance().acquire();
    std::unique_ptr<sql::PreparedStatement> update(conn->prepareStatement("UPDATE chat_sessions SET title = ? WHERE id = ? AND owner = ? AND title IS NULL"));
    update->setString(1, title);
    update->setString(2, id);
    update->setString(3, owner);
    update->executeUpdate();
}

void ChatSessionManager::saveSummary(const std::string& id, const std::string& owner, const ContextSummary& summary) {
    // 仅更新仍存在的会话。旧任务即使晚到，也不能覆盖进度更靠前的摘要。
    auto conn = DbConnectionPool::instance().acquire();
    std::unique_ptr<sql::PreparedStatement> update(conn->prepareStatement(
        "UPDATE chat_sessions SET summary = ?, summary_last_message_id = ? "
        "WHERE id = ? AND owner = ? AND summary_last_message_id < ?"));
    update->setString(1, summary.text);
    update->setUInt64(2, summary.lastMessageId);
    update->setString(3, id);
    update->setString(4, owner);
    update->setUInt64(5, summary.lastMessageId);
    update->executeUpdate();
}

bool ChatSessionManager::appendTurn(const std::string& id, const std::string& owner,const std::string& question, const std::string& answer) {
    try {
        auto conn = DbConnectionPool::instance().acquire();
        conn->setAutoCommit(false);
        if (!lockSession(*conn, id, owner)) {
            conn->rollback();
            return false;
        }
        ChatHistoryStorage::appendTurn(*conn, id, question, answer);
        conn->commit();
        return true;
    } catch (const std::exception&) {
        // 连接归还时，连接池会回滚未提交的事务。
        throw ChatStorageError("chat storage unavailable");
    }
}

bool ChatSessionManager::remove(const std::string& id, const std::string& owner) {
    try {
        auto conn = DbConnectionPool::instance().acquire();
        conn->setAutoCommit(false);
        if (!lockSession(*conn, id, owner)) {
            conn->rollback();
            return false;
        }

        std::unique_ptr<sql::PreparedStatement> messages(conn->prepareStatement("DELETE FROM chat_messages WHERE session_id = ?"));
        messages->setString(1, id);
        messages->executeUpdate();
        std::unique_ptr<sql::PreparedStatement> erase(conn->prepareStatement("DELETE FROM chat_sessions WHERE id = ? AND owner = ?"));
        erase->setString(1, id);
        erase->setString(2, owner);
        erase->executeUpdate();
        conn->commit();
        return true;
    } catch (const std::exception&) {
        throw ChatStorageError("chat storage unavailable");
    }
}
