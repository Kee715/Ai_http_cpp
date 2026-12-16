#pragma once

#include "common/ChatMessage.h"
#include "chat/ChatQuery.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <stdexcept>
//一个连天对话的id和消息列表
struct ChatSession{
    std::string id;
    std::string owner;//会话的用户名
    std::string title;
    std::vector<ChatMessage> messages;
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

    ChatSessionManager();
    static bool validId(const std::string& id);

    std::string create(const std::string& owner);

    ChatSession* find(const std::string& id,const std::string& owner);

    std::vector<ChatSessionSummary> list(const std::string& owner, const SessionQuery& query) const;

    std::optional<std::string> setInitialTitle(ChatSession& session, std::string_view prompt);
    bool save(const std::string& id,const std::string& owner,const std::vector<ChatMessage>& messages);
    bool remove(const std::string& id, const std::string& owner);
private:

    bool mysqlMode_ =false;
    bool asyncMode_ = false;

    std::uint64_t nextId_ = 1;
    
    std::map<std::string,ChatSession> sessions_;
};
