#include "chat/ChatSessionManager.h"
#include "storage/ChatHistoryStorage.h"
#include "storage/DbConnectionPool.h"
#include "messaging/ChatEventPublisher.h"

#include <openssl/rand.h>
#include <iostream>

#include <exception>

#include <cppconn/connection.h>
#include <cppconn/exception.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>

#include <cstdlib>
#include <charconv>
#include <algorithm>
#include <memory>
#include <utility>

namespace{
constexpr std::size_t titleLength = 28;
constexpr std::size_t titleSourceLimit = 512;

std::string_view nextCharacter(std::string_view& text) {
    const auto first = static_cast<unsigned char>(text.front());
    std::size_t length = 1;
    if (first >= 0xf0) length = 4;
    else if (first >= 0xe0) length = 3;
    else if (first >= 0xc0) length = 2;
    const auto character = text.substr(0, length);
    text.remove_prefix(character.size());
    return character;
}

std::string envOr(
    const char* name,
    const char* fallback
) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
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

std::optional<std::string> storedTitle(
    sql::Connection& conn,
    const std::string& id,
    const std::string& owner
){
    std::unique_ptr<sql::PreparedStatement> stmt(
        conn.prepareStatement(
            "SELECT title "
            "FROM chat_sessions "
            "WHERE id = ? AND owner = ?"
        )
    );

    stmt->setString(1, id);
    stmt->setString(2, owner);

    std::unique_ptr<sql::ResultSet> rows(
        stmt->executeQuery()
    );

    if (!rows->next()) return std::nullopt;
    return rows->isNull("title") ? std::string{} : std::string(rows->getString("title"));
}

std::string displayTitle(const std::string& title) {
    return title.empty() ? newChatTitle : title;
}

std::string titleFromPrompt(std::string_view prompt) {
    std::string title;
    std::size_t length = 0;
    bool separate = false;
    for (std::size_t scanned = 0; !prompt.empty() && scanned < titleSourceLimit; ++scanned) {
        const auto character = nextCharacter(prompt);
        if (character == "\n" || character == "\r" || character == "\u2028" || character == "\u2029") {
            if (!title.empty()) break;
            continue;
        }
        if ((character.size() == 1 && static_cast<unsigned char>(character.front()) <= ' ') ||
            character == "　" || character == "\xc2\xa0") {
            separate = !title.empty();
            continue;
        }
        if (length + (separate ? 2 : 1) > titleLength) return title + "…";
        if (separate) { title += ' '; ++length; }
        title += character;
        ++length;
        separate = false;
    }
    return title;
}

void backfillTitles(sql::Connection& conn, bool asyncMode) {
    const std::string storedPrompt = "(SELECT message.content FROM chat_messages message "
        "WHERE message.session_id = chat.id AND message.role = 'user' ORDER BY message.id LIMIT 1)";
    std::string prompt = storedPrompt;
    std::string pendingJoin;
    if (asyncMode) {
        pendingJoin = " LEFT JOIN chat_history_outbox pending ON pending.id = "
            "(SELECT latest.id FROM chat_history_outbox latest "
            "WHERE latest.session_id = CAST(chat.id AS CHAR CHARACTER SET ascii) "
            "AND latest.username = chat.owner AND latest.processed = 0 ORDER BY latest.id DESC LIMIT 1)";
        prompt = "CASE WHEN pending.id IS NULL THEN " + storedPrompt +
            " ELSE JSON_UNQUOTE(JSON_EXTRACT(pending.snapshot, '$[0].content')) END";
    }
    const auto query = "SELECT chat.id, LEFT(" + prompt + ", " + std::to_string(titleSourceLimit) +
        ") AS prompt FROM chat_sessions chat" + pendingJoin + " WHERE chat.title IS NULL";
    std::vector<ChatSessionSummary> titles;
    {
        std::unique_ptr<sql::PreparedStatement> select(conn.prepareStatement(query));
        std::unique_ptr<sql::ResultSet> rows(select->executeQuery());
        while (rows->next()) {
            if (rows->isNull("prompt")) continue;
            auto title = titleFromPrompt(std::string(rows->getString("prompt")));
            if (!title.empty()) titles.push_back({std::string(rows->getString("id")), std::move(title)});
        }
    }
    if (titles.empty()) return;
    std::unique_ptr<sql::PreparedStatement> update(conn.prepareStatement(
        "UPDATE chat_sessions SET title = ? WHERE id = ? AND title IS NULL"));
    for (const auto& session : titles) {
        update->setString(1, session.title);
        update->setString(2, session.id);
        update->executeUpdate();
    }
}
}//namespace

bool ChatSessionManager::validId(const std::string& id) {
    if (id.empty() || id.front() == '0') return false;
    std::uint64_t number;
    const auto end = id.data() + id.size();
    const auto parsed = std::from_chars(id.data(), end, number);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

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
    if (mysqlMode_) {
        auto conn = DbConnectionPool::instance().acquire();
        backfillTitles(*conn, asyncMode_);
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

        sessions_.emplace(id,ChatSession{id, owner, {}, {}});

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

        auto title = storedTitle(*conn, id, owner);
        if (!title) {
            return nullptr;
        }
        ChatSession session{id, owner, std::move(*title), {}};

        // 消费者尚未处理时，从最新发件箱快照读取，保证立即查看和重启后可读。
        if (asyncMode_) {
            std::unique_ptr<sql::PreparedStatement> pending(conn->prepareStatement(
                "SELECT snapshot FROM chat_history_outbox WHERE session_id = ? AND username = ? "
                "AND processed = 0 ORDER BY id DESC LIMIT 1"));
            pending->setString(1, id);
            pending->setString(2, owner);
            std::unique_ptr<sql::ResultSet> row(pending->executeQuery());
            if (row->next()) {
                const auto snapshot = chat_history::parseSnapshot(std::string(row->getString("snapshot")));
                session.messages = chat_history::decodeMessages(snapshot);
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

// 多取一项，供调用者判断是否还有下一页。
std::vector<ChatSessionSummary> ChatSessionManager::list(
    const std::string& owner, const SessionQuery& query) const {
    const auto offset = query.page.offset;
    const auto count = query.page.limit + 1;
    std::vector<ChatSessionSummary> summaries;
    if (!mysqlMode_) {
        for (const auto& [id, session] : sessions_) {
            if (session.owner != owner) continue;
            auto title = displayTitle(session.title);
            if (title.find(query.keyword) != std::string::npos)
                summaries.push_back({id, std::move(title)});
        }
        if (offset >= summaries.size()) return {};
        // 会话 ID 是无前导零的十进制字符串，不能把 "10" 排在 "2" 前面。
        std::sort(summaries.begin(), summaries.end(), [](const auto& a, const auto& b) {
            if (a.id.size() != b.id.size()) return a.id.size() < b.id.size();
            return a.id < b.id;
        });
        if (query.descending) std::reverse(summaries.begin(), summaries.end());
        const auto first = summaries.begin() + offset;
        return {first, first + std::min(count, summaries.size() - offset)};
    }

    try {
        auto conn = DbConnectionPool::instance().acquire();
        std::string sql = "SELECT id, title FROM chat_sessions WHERE owner = ?";
        if (!query.keyword.empty())
            sql += " AND LOCATE(BINARY ?, BINARY COALESCE(NULLIF(title, ''), '新对话')) > 0";
        sql += query.descending ? " ORDER BY id DESC" : " ORDER BY id ASC";
        sql += " LIMIT ? OFFSET ?";
        std::unique_ptr<sql::PreparedStatement> stmt(conn->prepareStatement(sql));
        unsigned index = 1;
        stmt->setString(index++, owner);
        if (!query.keyword.empty()) stmt->setString(index++, query.keyword);
        stmt->setUInt64(index++, count);
        stmt->setUInt64(index, offset);
        std::unique_ptr<sql::ResultSet> rows(stmt->executeQuery());
        while (rows->next()) {
            const auto title = rows->isNull("title") ? std::string{} : std::string(rows->getString("title"));
            summaries.push_back({std::string(rows->getString("id")), displayTitle(title)});
        }
        return summaries;
    } catch (const std::exception&) {
        throw ChatStorageError("chat storage unavailable");
    }
}

std::optional<std::string> ChatSessionManager::setInitialTitle(ChatSession& session, std::string_view prompt) {
    if (!session.title.empty()) return session.title;
    auto title = titleFromPrompt(prompt);
    if (title.empty()) return newChatTitle;

    if (mysqlMode_) {
        try {
            auto conn = DbConnectionPool::instance().acquire();
            std::unique_ptr<sql::PreparedStatement> update(conn->prepareStatement(
                "UPDATE chat_sessions SET title = ? WHERE id = ? AND owner = ? AND title IS NULL"));
            update->setString(1, title);
            update->setString(2, session.id);
            update->setString(3, session.owner);
            if (update->executeUpdate() == 0) {
                auto current = storedTitle(*conn, session.id, session.owner);
                if (!current) return std::nullopt;
                title = std::move(*current);
            }
        } catch (const std::exception&) {
            throw ChatStorageError("chat storage unavailable");
        }
    }
    session.title = std::move(title);
    return displayTitle(session.title);
}

bool ChatSessionManager::remove(const std::string& id, const std::string& owner) {
    if (!validId(id)) return false;
    if (!mysqlMode_) {
        if (!find(id, owner)) return false;
        sessions_.erase(id);
        return true;
    }
    try {
        auto conn = DbConnectionPool::instance().acquire();
        conn->setAutoCommit(false);
        if (asyncMode_) {
            std::unique_ptr<sql::PreparedStatement> outbox(conn->prepareStatement(
                "DELETE FROM chat_history_outbox WHERE session_id = ? AND username = ?"));
            outbox->setString(1, id);
            outbox->setString(2, owner);
            outbox->executeUpdate();
        }
        std::unique_ptr<sql::PreparedStatement> session(conn->prepareStatement(
            "SELECT id FROM chat_sessions WHERE id = ? AND owner = ? FOR UPDATE"));
        session->setString(1, id);
        session->setString(2, owner);
        std::unique_ptr<sql::ResultSet> match(session->executeQuery());
        if (!match->next()) {
            conn->rollback();
            return false;
        }
        match.reset();
        std::unique_ptr<sql::PreparedStatement> messages(conn->prepareStatement(
            "DELETE FROM chat_messages WHERE session_id = ?"));
        messages->setString(1, id);
        messages->executeUpdate();
        std::unique_ptr<sql::PreparedStatement> erase(conn->prepareStatement(
            "DELETE FROM chat_sessions WHERE id = ? AND owner = ?"));
        erase->setString(1, id);
        erase->setString(2, owner);
        erase->executeUpdate();
        conn->commit();
        return true;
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

        if (!storedTitle(*conn, id, owner)) {
            conn->rollback();
            return false;
        }

        if (asyncMode_) {
            // 事务先持久化待处理快照；MQ 只发送通知，失败后消费者仍可扫描恢复。
            const auto eventId = newEventId();
            const auto snapshot = chat_history::encodeSnapshot(messages);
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

        chat_history::replaceMessages(*conn, id, messages);
        conn->commit();

        return true;
    } catch (const std::exception&) {
        // 连接关闭时，连接池会回滚尚未提交的事务。
        throw ChatStorageError(
            "chat storage unavailable"
        );
    }
}
