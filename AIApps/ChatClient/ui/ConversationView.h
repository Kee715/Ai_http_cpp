#pragma once

#include "chat/ChatManager.h"
#include <QStackedWidget>

class MessageWidget;
class QScrollArea;
class QVBoxLayout;

// 在欢迎页和消息列表之间切换，负责气泡展示和滚动位置。
class ConversationView : public QStackedWidget {
    Q_OBJECT
public:
    ConversationView();
    void showSession(const QJsonArray &messages, const ChatManager::PendingReply *pending);
    void renderHistory(const QJsonArray &messages, bool older = false);
    void renderPending(const ChatManager::PendingReply *pending);

signals:
    void promptSelected(const QString &prompt);

private:
    MessageWidget *appendMessage(bool isUser, const QString &content);
    void updateHistory(const QJsonArray &messages, const ChatManager::PendingReply *pending, bool older);

    QScrollArea *messages_;
    QVBoxLayout *messageLayout_;
    MessageWidget *pendingUser_ = nullptr;
    MessageWidget *pendingAssistant_ = nullptr;
    bool followingLatest_ = true;
    bool renderingHistory_ = false;
    QByteArray renderedHistory_;
};
