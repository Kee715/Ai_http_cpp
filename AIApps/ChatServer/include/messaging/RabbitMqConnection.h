#pragma once

#include <SimpleAmqpClient/SimpleAmqpClient.h>
#include <string>

enum class ChatQueueType {
    Events,
    History
};

struct RabbitMqQueue {
    AmqpClient::Channel::ptr_t channel;
    std::string name;
};

RabbitMqQueue openChatQueue(ChatQueueType type);
