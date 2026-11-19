#pragma once 

#include <string>
//将聊天时间发布到RabbitMQ
class ChatEventPublisher{
public:
    static bool enabled();//检查是否启用事件发布

    static void publish(const std::string& eventJson);

    // 通知历史消费者处理发件箱；正文不经过消息队列。
    static void publishHistory(const std::string& eventId);//发布一条聊天事件
};