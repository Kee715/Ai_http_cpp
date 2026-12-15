#include "chat/ChatService.h"

ChatService::ChatService(const std::string& username) {
    try {
        configured_ = UserModelConfigStore::load(username, config_);
    } catch (const std::exception&) {
        throw AIConfigError("custom model config unavailable");
    }
}

std::string ChatService::ask(const std::vector<ChatMessage>& history, const ToolRegistry& tools,
                             const ModelTextSink& onText) const {
    if (history.empty() || history.back().role != "user") throw AIRequestError("invalid chat history");
    try {
        if (!configured_) {
            const auto answer = history.back().content == "现在几点？"
                ? "[模拟模型使用工具] 当前服务器时间：" + tools.invoke("get_time", {})
                : "[模拟AI]收到你的消息" + history.back().content + "此前消息数： " + std::to_string(history.size() - 1);
            if (onText) onText(answer);
            return answer;
        }
        return AIClient(config_).ask(history, tools, onText);
    } catch (const std::exception&) {
        throw AIRequestError("AI request failed");
    }
}
