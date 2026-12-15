#include "messaging/ChatEventStore.h"
#include "messaging/RabbitMqConnection.h"

#include <exception>
#include <iostream>

int main() {
    try {
        const auto queue = openChatQueue(ChatQueueType::Events);
        const auto& channel = queue.channel;
        const auto tag = channel->BasicConsume(queue.name, "", true, false, false, 1);
        std::cout << "Waiting for chat events on" << queue.name << std::endl;
        const ChatEventStore store;

        for (;;) {
            AmqpClient::Envelope::ptr_t envelope;
            if (!channel->BasicConsumeMessage(tag, envelope, 1000)) {
                continue;
            }

            bool inserted = false;
            try {
                inserted = store.save(envelope->Message()->Body());
            } catch (const InvalidChatEvent&) {
                // 格式错误的事件无需重新放回队列。
                channel->BasicReject(envelope, false);
                std::cerr << "invalid chat event discarded" << std::endl;
                continue;
            }

            // 数据库写入成功或确认是重复事件后，向 RabbitMQ 确认消费完成。
            channel->BasicAck(envelope);
            std::cout << (inserted ? "chat event saved" : "duplicate chat event ignored") << std::endl;
        }
    } catch (const std::exception&) {
        std::cerr
            << "chat event consumer failed; "
            << "unacknowledged messages may be redelivered"
            << std::endl;

        return 1;
    }
}
