#pragma once

#include "common/ChatMessage.h"
#include "chat/ChatQuery.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <stdexcept>

struct ContextSummary {
    std::uint64_t lastMessageId = 0; // 摘要覆盖的最后一条回答在 chat_messages 中的 ID
    std::string text;
};

// 模型上下文：已有摘要和它之后尚未压缩的原文。
struct ChatSession{
    std::string id;
    std::string owner;//会话的用户名
    std::string title;
    std::vector<ChatMessage> messages;
    ContextSummary summary;
};

// 客户端按会话内从 1 开始的序号翻页，与数据库的全局消息 ID 无关。
struct ChatHistoryPage {
    std::string title;
    std::vector<ChatMessage> messages;
    std::size_t firstId = 0;
    std::size_t lastId = 0;
    bool hasMore = false;
    bool reset = false;
};

struct ChatSessionSummary {
    std::string id;
    std::string title;
};

inline constexpr char newChatTitle[] = "新对话";

class ChatStorageError:public std::runtime_error{
public:
    using std::runtime_error::runtime_error;
};

//聊天会话管理器
class ChatSessionManager{
public:

    std::string create(const std::string& owner);//创建会话

    std::optional<ChatSession> loadContext(const std::string& id, const std::string& owner, bool useSummary) const;
    std::optional<ChatHistoryPage> historyPage(const std::string& id, const std::string& owner,
                                               const HistoryQuery& query) const;

    std::vector<ChatSessionSummary> list(const std::string& owner, const SessionQuery& query) const;//根据会话查询，列出会话列表

    std::optional<std::string> titleSource(const std::string& id, const std::string& owner) const;
    
    void saveTitle(const std::string& id, const std::string& owner, const std::string& title);
    void saveSummary(const std::string& id, const std::string& owner, const ContextSummary& summary);
    bool appendTurn(const std::string& id, const std::string& owner,const std::string& question, const std::string& answer);
    bool remove(const std::string& id, const std::string& owner);
};
