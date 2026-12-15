#pragma once

#include "common/ChatMessage.h"

#include <boost/json/array.hpp>
#include <string>
#include <vector>

namespace sql {
class Connection;
}

namespace chat_history {

std::string encodeSnapshot(const std::vector<ChatMessage>& messages);
boost::json::array parseSnapshot(const std::string& body);
std::vector<ChatMessage> decodeMessages(const boost::json::array& snapshot);

// 调用方持有事务，并负责会话归属校验和提交。
void replaceMessages(sql::Connection& conn, const std::string& sessionId,
                     const std::vector<ChatMessage>& messages);

}
