#pragma once

#include "chat/ChatSessionManager.h"
#include "chat/GenerationQueue.h"
#include "model/UserModelConfig.h"

#include <optional>
#include <vector>

// 使用会话中已有的摘要，后台增量生成下一份摘要。
class ContextSummaries {
public:
    ContextSummaries(GenerationQueue& jobs, ChatSessionManager& sessions) : jobs_(jobs), sessions_(sessions) {}
    using History = std::vector<ChatMessage>;

    static bool enabled();
    // session.messages 已排除摘要覆盖的消息，以本轮用户提问结尾。
    static std::optional<History> withSummary(const ChatSession& session);
    void schedule(const ChatSession& session, const UserModelConfig& config);
    static boost::asio::awaitable<std::string> generateTitle(const UserModelConfig& config,const std::string& firstPrompt);

private:
    GenerationQueue& jobs_;
    ChatSessionManager& sessions_;
};
