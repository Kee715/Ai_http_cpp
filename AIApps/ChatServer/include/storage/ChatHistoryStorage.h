#pragma once

#include "common/ChatMessage.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sql {
class Connection;
}

namespace ChatHistoryStorage {

// 调用方负责校验会话归属和管理事务。
std::vector<ChatMessage> readAfter(sql::Connection& conn, const std::string& sessionId,
                                   std::uint64_t lastMessageId);
std::vector<ChatMessage> readPage(sql::Connection& conn, const std::string& sessionId,
                                  std::size_t skipNewest, std::size_t count);

void appendTurn(sql::Connection& conn, const std::string& sessionId,const std::string& question, const std::string& answer);

}  // namespace ChatHistoryStorage
