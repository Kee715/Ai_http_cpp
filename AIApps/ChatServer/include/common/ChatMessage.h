#pragma once 

#include <cstdint>
#include <string>

struct ChatMessage {
    std::string role;    // 谁说的："user"（用户）或 "assistant"（AI）
    std::string content; // 具体说了什么内容
    std::uint64_t id = 0; // chat_messages.id；本轮尚未入库的提问为 0
};
