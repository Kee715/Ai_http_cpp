#include "messaging/RabbitMqConnection.h"

#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace {
std::string envOr(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}
}

RabbitMqQueue openChatQueue(ChatQueueType type) {
    const auto portText = envOr("AI_MQ_PORT", "5672");
    std::size_t parsed = 0;
    const int port = std::stoi(portText, &parsed);
    if (parsed != portText.size() || port < 1 || port > 65535) {
        throw std::invalid_argument(
            type == ChatQueueType::History ? "invalid MQ port" : "invalid AI_MQ_PORT");
    }

    AmqpClient::Channel::OpenOpts options;
    options.host = envOr("AI_MQ_HOST", "127.0.0.1");
    options.port = port;
    options.vhost = envOr("AI_MQ_VHOST", "/");
    options.auth = AmqpClient::Channel::OpenOpts::BasicAuth(
        envOr("AI_MQ_USER", "guest"), envOr("AI_MQ_PASSWORD", "guest"));

    auto name = type == ChatQueueType::History
        ? envOr("AI_MQ_HISTORY_QUEUE", "ai_http_chat_history_v1")
        : envOr("AI_MQ_QUEUE", "ai_http_chat_events_v1");
    auto channel = AmqpClient::Channel::Open(options);
    channel->DeclareQueue(name, false, true, false, false);
    return {std::move(channel), std::move(name)};
}
