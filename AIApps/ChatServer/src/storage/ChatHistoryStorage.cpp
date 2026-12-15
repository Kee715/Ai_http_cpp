#include "storage/ChatHistoryStorage.h"

#include <boost/json.hpp>
#include <cppconn/connection.h>
#include <cppconn/prepared_statement.h>
#include <memory>
#include <stdexcept>
#include <utility>

namespace chat_history {

std::string encodeSnapshot(const std::vector<ChatMessage>& messages) {
    boost::json::array data;
    for (const auto& message : messages) {
        data.push_back(boost::json::object{{"role", message.role}, {"content", message.content}});
    }
    auto snapshot = boost::json::serialize(data);
    if (snapshot.size() > 8 * 1024 * 1024) {
        throw std::runtime_error("chat history too large");
    }
    return snapshot;
}

boost::json::array parseSnapshot(const std::string& body) {
    boost::system::error_code error;
    auto value = boost::json::parse(body, error);
    if (error || !value.is_array()) {
        throw std::runtime_error("invalid history snapshot");
    }
    return std::move(value.as_array());
}

std::vector<ChatMessage> decodeMessages(const boost::json::array& snapshot) {
    std::vector<ChatMessage> messages;
    for (const auto& item : snapshot) {
        if (!item.is_object()) {
            throw std::runtime_error("invalid history message");
        }
        const auto* role = item.as_object().if_contains("role");
        const auto* content = item.as_object().if_contains("content");
        if (!role || !role->is_string() || !content || !content->is_string() ||
            (role->as_string() != "user" && role->as_string() != "assistant")) {
            throw std::runtime_error("invalid history message");
        }
        messages.push_back({std::string(role->as_string()), std::string(content->as_string())});
    }
    return messages;
}

void replaceMessages(sql::Connection& conn, const std::string& sessionId,
                     const std::vector<ChatMessage>& messages) {
    std::unique_ptr<sql::PreparedStatement> erase(conn.prepareStatement(
        "DELETE FROM chat_messages WHERE session_id = ?"));
    erase->setString(1, sessionId);
    erase->executeUpdate();

    std::unique_ptr<sql::PreparedStatement> insert(conn.prepareStatement(
        "INSERT INTO chat_messages (session_id, role, content) VALUES (?, ?, ?)"));
    for (const auto& message : messages) {
        insert->setString(1, sessionId);
        insert->setString(2, message.role);
        insert->setString(3, message.content);
        insert->executeUpdate();
    }
}

}
