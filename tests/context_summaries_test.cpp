#include "chat/ContextSummaries.h"
#include "model/ModelHttpClient.h"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <stdexcept>

using namespace std::chrono_literals;

namespace {
std::atomic<int> calls{0};
std::promise<void> started, release;
std::atomic<bool> invalidPayload{false};
struct Write {
    std::string id, owner;
    ContextSummary summary;
};
// 每次仅启动一个后台线程，主线程在 drain() 后检查写回内容。
std::vector<Write> writes;
const std::string firstPrompt = "你好，想请教一个问题。\n如何用 C++ 实现线程池？";

void check(bool ok) {
    if (!ok) throw std::runtime_error("context summary invariant failed");
}

// 模拟 SQL 只返回尚未摘要的消息；其他会话也在写入，ID 并不连续。
ContextSummaries::History history(int rounds, int firstRound = 1) {
    ContextSummaries::History result;
    for (int i = firstRound; i <= rounds; ++i) {
        const std::uint64_t id = 1000 + i * 10;
        result.push_back({"user", "question-" + std::to_string(i), i == rounds ? 0 : id});
        if (i != rounds) result.push_back({"assistant", std::string(80, 'a'), id + 1});
    }
    return result;
}
}

void ChatSessionManager::saveSummary(const std::string& id, const std::string& owner, const ContextSummary& summary) {
    writes.push_back({id, owner, summary});
}

// 替代网络层，不使用真实模型或密钥。
boost::asio::awaitable<boost::json::object> streamModelMessage(
    const UserModelConfig& config, const boost::json::object& payload,
    const ModelTextSink& sink, std::string outputPrefix) {
    check(outputPrefix.empty());
    const bool anthropic = config.protocol == ModelProtocol::AnthropicMessages;
    const auto& messages = payload.at("messages").as_array();
    if (payload.at("max_tokens").as_int64() == 96) {
        check(!sink && !payload.contains("tools") && !payload.contains("tool_choice"));
        check(payload.contains("system") == anthropic && messages.size() == (anthropic ? 1u : 2u));
        check(messages.back().at("role") == "user" && messages.back().at("content").as_string() == firstPrompt);
        co_return boost::json::object{{"content", config.model}};
    }
    ++calls;
    const auto data = boost::json::parse(messages.back().as_object().at("content").as_string());
    if (sink || payload.contains("tools") || payload.contains("tool_choice") ||
        payload.at("max_tokens").as_int64() != 768 || payload.contains("system") != anthropic ||
        data.at("turns").as_array().size() != (config.model == "large" ? 1u : 8u)) invalidPayload = true;
    if (config.model == "slow") {
        started.set_value();
        release.get_future().wait_for(2s);
    }
    if (config.model == "failed") throw std::runtime_error("model offline");
    if (config.model == "update" && (data.at("previous").as_string() != "first" ||
        data.at("turns").as_array().front().at("question") != "question-9")) invalidPayload = true;
    co_return boost::json::object{{"content", config.model}};
}

int main() {
    unsetenv("AI_CHAT_SUMMARY");
    ChatSessionManager sessions;
    const ChatSession original{"1", "alice", "", history(12), {}};
    UserModelConfig config;
    config.model = "slow";
    {
        GenerationQueue summariesJobs(1, 4);
        ContextSummaries summaries(summariesJobs, sessions);
        summaries.schedule({"1", "alice", "", history(11), {}}, config);
        check(calls == 0);
        summaries.schedule(original, config);
        check(started.get_future().wait_for(1s) == std::future_status::ready);
        check(!ContextSummaries::withSummary(original));
        summaries.schedule(original, config);
        release.set_value();
        summariesJobs.drain();
        check(calls == 1 && writes.size() == 1 && writes.back().summary.lastMessageId == 1081);
        check(writes.back().id == "1" && writes.back().owner == "alice");
    }

    GenerationQueue summariesJobs(1, 4);
    ContextSummaries summaries(summariesJobs, sessions);
    config.model = "first";
    summaries.schedule(original, config);
    summariesJobs.drain();
    check(writes.size() == 2 && writes.back().summary.text == "first");

    // 新请求直接复用随会话读取的摘要，无需先在本进程生成。
    const ChatSession next{"1", "alice", "", history(13, 9), writes.back().summary};
    const auto compact = ContextSummaries::withSummary(next);
    check(compact && compact->size() == 9);
    check(compact->front().content.find("first") != std::string::npos);
    check(compact->front().content.ends_with("question-9") && compact->back().content == "question-13");
    check(next.messages.size() == 9 && next.messages.front().content == "question-9");
    check(!ContextSummaries::withSummary({"2", "bob", "", history(13), {}}));

    GenerationQueue updateJobs(1, 4);
    ContextSummaries updates(updateJobs, sessions);
    config.model = "update";
    config.protocol = ModelProtocol::AnthropicMessages;
    updates.schedule({"1", "alice", "", history(20, 9), next.summary}, config);
    config.model = "failed";
    updates.schedule({"2", "bob", "", history(12), {}}, config);
    updateJobs.drain();
    check(writes.size() == 3 && writes.back().summary.lastMessageId == 1161);
    const auto updated = ContextSummaries::withSummary({"1", "alice", "", history(21, 17), writes.back().summary});
    check(updated && updated->size() == 9 && updated->front().content.find("update") != std::string::npos);
    check(!invalidPayload && calls == 4);
    GenerationQueue longTurnJobs(1, 4);
    ContextSummaries longTurn(longTurnJobs, sessions);
    auto large = history(5);
    large.front().content.assign(64 * 1024, 'a');
    config.model = "large";
    longTurn.schedule({"3", "alice", "", std::move(large), {}}, config);
    longTurnJobs.drain();
    check(writes.size() == 4 && writes.back().id == "3" && writes.back().summary.lastMessageId == 1011);
    const auto reduced = ContextSummaries::withSummary({"3", "alice", "", history(6, 2), writes.back().summary});
    check(reduced && reduced->size() == 9 && !invalidPayload && calls == 5);

    setenv("AI_CHAT_SUMMARY", "0", 1);
    GenerationQueue disabledJobs(1, 4);
    ContextSummaries disabled(disabledJobs, sessions);
    check(!ContextSummaries::withSummary(next));
    disabled.schedule(original, config);
    disabledJobs.drain();
    check(calls == 5);

    // 禁用长对话摘要不影响标题。模拟模型返回概括后的标题或无效内容。
    auto titleFor = [&](const std::string& reply) {
        config.model = reply;
        boost::asio::io_context loop;
        auto result = boost::asio::co_spawn(loop, ContextSummaries::generateTitle(config, firstPrompt),
                                            boost::asio::use_future);
        loop.run();
        return result.get();
    };
    check(titleFor("  C++ 线程池实现\n") == "C++ 线程池实现");
    config.protocol = ModelProtocol::OpenAIChatCompletions;
    check(titleFor("线程池设计") == "线程池设计");
    check(titleFor(" \n").empty() && titleFor("标题\n多余的解释").empty());
    check(titleFor(std::string(29, 'x')).empty());
}
