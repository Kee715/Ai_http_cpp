#include "chat/ChatService.h"
#include "chat/ContextSummaries.h"

ChatService::ChatService(const std::string& username) {
    try {
        configured_ = UserModelConfig::load(username, config_);
    } catch (const std::exception&) {
        throw AIConfigError("custom model config unavailable");
    }
}
//ModelTextSink& 流式文本输出回调函数
boost::asio::awaitable<std::string> ChatService::ask(const ChatSession& session, const ToolRegistry& tools, const ModelTextSink& onText) const {
    const auto& history = session.messages;
    try {
        if (!configured_) {
            const auto answer = history.back().content == "现在几点？"
                ? "[模拟模型使用工具] 当前服务器时间：" + tools.invoke("get_time", {})
                : "[模拟AI]收到你的消息" + history.back().content + "此前消息数： " + std::to_string(history.size() - 1);
            onText(answer);
            co_return answer;
        }
        auto context = ContextSummaries::withSummary(session);
        co_return co_await AIClient(config_).ask(context ? *context : history, tools, onText);
    } catch (const std::exception&) {
        throw AIRequestError("AI request failed");
    }
}
