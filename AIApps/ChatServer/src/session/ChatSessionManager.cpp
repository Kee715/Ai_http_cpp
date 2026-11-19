#include "session/ChatSessionManager.h"
#include "storage/DbConnectionPool.h"
#include "messaging/ChatEventPublisher.h"

#include <boost/json.hpp>
#include <openssl/rand.h>
#include <iostream>

#include <exception>

#include <cppconn/connection.h>
#include <cppconn/exception.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>

#include <cstdlib>
#include <limits>
#include <memory>
#include <utility>

namespace{

std::string envOr(
    const char* name,
    const char* fallback
) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}

bool validId(const std::string& id){
    if(id.empty() || id[0]=='0'|| id.size()>20){
        return false;
    }

    std::uint64_t number = 0;

    for(char c : id){
        if (c < '0' || c > '9') {
            return false;
        }

         const unsigned digit =
            static_cast<unsigned>(c - '0');

        const auto max = std::numeric_limits<std::uint64_t>::max();

        if (number > (max - digit) / 10) {
            return false;
        }
        number = number * 10 + digit;
    }
    return true;
}

// 每个发件箱事件使用随机 ID，便于消费者重投时去重。
std::string newEventId() {
    unsigned char bytes[16];
    if (RAND_bytes(bytes, sizeof bytes) != 1) throw ChatStorageError("event id unavailable");
    constexpr char hex[] = "0123456789abcdef";
    std::string id;
    for (unsigned char b : bytes) { id += hex[b >> 4]; id += hex[b & 15]; }
    return id;
}

std::string encodeMessages(const std::vector<ChatMessage>& messages) {
    boost::json::array data;
    for (const auto& message : messages)
        data.push_back(boost::json::object{{"role", message.role}, {"content", message.content}});
    auto result = boost::json::serialize(data);
    if (result.size() > 8 * 1024 * 1024) throw ChatStorageError("chat history too large");
    return result;
}

std::vector<ChatMessage> decodeMessages(const std::string& body) {
    boost::system::error_code ec;
    const auto value = boost::json::parse(body, ec);
    if (ec || !value.is_array()) throw ChatStorageError("invalid chat snapshot");
    std::vector<ChatMessage> messages;
    for (const auto& item : value.as_array()) {
        if (!item.is_object()) throw ChatStorageError("invalid chat snapshot");
        const auto* role = item.as_object().if_contains("role");
        const auto* content = item.as_object().if_contains("content");
        if (!role || !role->is_string() || !content || !content->is_string() ||
            (role->as_string() != "user" && role->as_string() != "assistant"))
            throw ChatStorageError("invalid chat snapshot");
        messages.push_back({std::string(role->as_string()), std::string(content->as_string())});
    }
    return messages;
}

bool owned (
    sql::Connection& conn,
    const std::string& id,
    const std::string& owner
){
    std::unique_ptr<sql::PreparedStatement> stmt(
        conn.prepareStatement(
            "SELECT id "
            "FROM chat_sessions "
            "WHERE id = ? AND owner = ?"
        )
    );

    stmt->setString(1, id);
    stmt->setString(2, owner);

    std::unique_ptr<sql::ResultSet> rows(
        stmt->executeQuery()
    );

    return rows->next();
}

}//namespace

ChatSessionManager::ChatSessionManager() {
    const auto mode = envOr("AI_CHAT_STORE","memory");

    if (mode != "memory" && mode != "mysql") {
        throw std::invalid_argument(
            "invalid AI_CHAT_STORE"
        );
    }

    mysqlMode_ = mode == "mysql";
    const auto async = envOr("AI_CHAT_ASYNC", "0");
    if (async != "0" && async != "1") throw std::invalid_argument("invalid AI_CHAT_ASYNC");
    asyncMode_ = async == "1";
    if (asyncMode_ && !mysqlMode_) throw std::invalid_argument("async chat requires mysql chat storage");

    if (
        mysqlMode_ &&envOr("AI_USER_STORE", "memory") != "mysql") {
        throw std::invalid_argument(
            "mysql chat storage requires mysql user storage"
        );
    }
}

std::string ChatSessionManager::create(const std::string& owner) {//创建一个会话
    if (!mysqlMode_) {
        if (nextId_ == 0) {
            throw std::overflow_error(
                "session IDs exhausted"
            );
        }

        const auto id = std::to_string(nextId_++);

        sessions_.emplace(id,ChatSession{id, owner, {}});

        return id;
    }

    try {
        auto conn = DbConnectionPool::instance().acquire();

        std::unique_ptr<sql::PreparedStatement> stmt(
            conn->prepareStatement(
                "INSERT INTO chat_sessions (owner) "
                "VALUES (?)"
            )
        );

        stmt->setString(1, owner);//把owner的值赋给？
        stmt->executeUpdate();//执行

        // LAST_INSERT_ID() 获取当前连接刚生成的自增 ID。
        std::unique_ptr<sql::PreparedStatement> query(
            conn->prepareStatement(
                "SELECT LAST_INSERT_ID() AS id"
            )
        );

        std::unique_ptr<sql::ResultSet> row(
            query->executeQuery()
        );

        if (!row->next()) {
            throw ChatStorageError(
                "missing session ID"
            );
        }

        return std::string(
            row->getString("id")
        );
    } catch (const std::exception&) {
        throw ChatStorageError(
            "chat storage unavailable"
        );
    }
}

ChatSession* ChatSessionManager::find(const std::string& id,const std::string& owner) {
    if (!validId(id)) {
        return nullptr;
    }

    if (!mysqlMode_) {
        auto it = sessions_.find(id);

        if (it == sessions_.end() ||it->second.owner != owner) {
            return nullptr;
        }

        return &it->second;
    }

    try {
        auto conn = DbConnectionPool::instance().acquire();

        if (!owned(*conn, id, owner)) {
            return nullptr;
        }

        // 消费者尚未处理时，从最新发件箱快照读取，保证立即查看和重启后可读。
        if (asyncMode_) {
            std::unique_ptr<sql::PreparedStatement> pending(conn->prepareStatement(
                "SELECT snapshot FROM chat_history_outbox WHERE session_id = ? AND username = ? "
                "AND processed = 0 ORDER BY id DESC LIMIT 1"));
            pending->setString(1, id);
            pending->setString(2, owner);
            std::unique_ptr<sql::ResultSet> row(pending->executeQuery());
            if (row->next()) {
                ChatSession session{id, owner, decodeMessages(std::string(row->getString("snapshot")))};
                return &sessions_.insert_or_assign(id, std::move(session)).first->second;
            }
        }
        std::unique_ptr<sql::PreparedStatement> stmt(
            conn->prepareStatement(
                "SELECT role, content "
                "FROM chat_messages "
                "WHERE session_id = ? "
                "ORDER BY id"
            )
        );

        stmt->setString(1, id);

        std::unique_ptr<sql::ResultSet> rows(
            stmt->executeQuery()
        );

        ChatSession session{id, owner, {}};

        while (rows->next()) {
            session.messages.push_back({std::string(rows->getString("role")),std::string(rows->getString("content"))});
        }

        // 找到则替换，找不到则插入。
        auto it = sessions_.insert_or_assign(id,std::move(session)).first;

        return &it->second;
    } catch (const std::exception&) {
        throw ChatStorageError(
            "chat storage unavailable"
        );
    }
}

std::vector<std::string> ChatSessionManager::list(//查找会话
    const std::string& owner
) const {
    std::vector<std::string> ids;

    if (!mysqlMode_) {
        for (const auto& entry : sessions_) {
            if (entry.second.owner == owner) {
                ids.push_back(entry.first);
            }
        }

        return ids;
    }

    try {
        auto conn = DbConnectionPool::instance().acquire();

        std::unique_ptr<sql::PreparedStatement> stmt(
            conn->prepareStatement(
                "SELECT id "
                "FROM chat_sessions "
                "WHERE owner = ? "
                "ORDER BY id"
            )
        );

        stmt->setString(1, owner);

        std::unique_ptr<sql::ResultSet> rows(stmt->executeQuery());

        while (rows->next()) {
            ids.push_back(
                std::string(rows->getString("id"))
            );
        }

        return ids;
    } catch (const std::exception&) {
        throw ChatStorageError("chat storage unavailable");
    }
}

bool ChatSessionManager::save(
    const std::string& id,
    const std::string& owner,
    const std::vector<ChatMessage>& messages
) {
    if (!validId(id)) {
        return false;
    }

    if (!mysqlMode_) {
        auto* session = find(id, owner);

        if (!session) {
            return false;
        }

        session->messages = messages;
        return true;
    }

    try {
        auto conn = DbConnectionPool::instance().acquire();

        // 关闭自动提交，开始将以下操作作为一个事务。
        conn->setAutoCommit(false);

        if (!owned(*conn, id, owner)) {
            conn->rollback();
            return false;
        }

        if (asyncMode_) {
            // 事务先持久化待处理快照；MQ 只发送通知，失败后消费者仍可扫描恢复。
            const auto eventId = newEventId();
            const auto snapshot = encodeMessages(messages);
            std::unique_ptr<sql::PreparedStatement> pending(conn->prepareStatement(
                "INSERT INTO chat_history_outbox (event_id, username, session_id, snapshot) VALUES (?, ?, ?, ?)"));
            pending->setString(1, eventId);
            pending->setString(2, owner);
            pending->setString(3, id);
            pending->setString(4, snapshot);
            pending->executeUpdate();
            conn->commit();
            try { ChatEventPublisher::publishHistory(eventId); }
            catch (const std::exception&) { std::clog << "[chat-history] notification failed; outbox retained" << std::endl; }
            return true;
        }

        std::unique_ptr<sql::PreparedStatement> erase(
            conn->prepareStatement(
                "DELETE FROM chat_messages "
                "WHERE session_id = ?"
            )
        );

        erase->setString(1, id);
        erase->executeUpdate();

        std::unique_ptr<sql::PreparedStatement> insert(
            conn->prepareStatement(
                "INSERT INTO chat_messages "
                "(session_id, role, content) "
                "VALUES (?, ?, ?)"
            )
        );

        for (const auto& message : messages) {
            insert->setString(1, id);
            insert->setString(2, message.role);
            insert->setString(3, message.content);

            insert->executeUpdate();
        }

        // 删除和插入都成功后，才提交。
        conn->commit();

        return true;
    } catch (const std::exception&) {
        // 连接关闭时，连接池会回滚尚未提交的事务。
        throw ChatStorageError(
            "chat storage unavailable"
        );
    }
}