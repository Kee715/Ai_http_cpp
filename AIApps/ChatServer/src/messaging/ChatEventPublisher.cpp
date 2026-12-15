#include "messaging/ChatEventPublisher.h"
#include "messaging/RabbitMqConnection.h"

#include <cstdlib>
#include <string_view>

namespace {
void publishTo(ChatQueueType type, const std::string& body) {
    const auto queue = openChatQueue(type);
    auto message = AmqpClient::BasicMessage::Create(body);
    message->DeliveryMode(AmqpClient::BasicMessage::dm_persistent);
    // 默认交换机按队列名路由。
    queue.channel->BasicPublish("", queue.name, message);
}
} // namespace

bool ChatEventPublisher::enabled() {
    const char* enabled = std::getenv("AI_MQ_ENABLED");
    return enabled && std::string_view(enabled) == "1";
}

void ChatEventPublisher::publish(const std::string& eventJson) {
    publishTo(ChatQueueType::Events, eventJson);
}

void ChatEventPublisher::publishHistory(const std::string& eventId) {
    publishTo(ChatQueueType::History, eventId);
}
