#include "ConversationView.h"
#include "MessageWidget.h"
#include "Widgets.h"

#include <QJsonDocument>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>

using namespace widgets;

ConversationView::ConversationView() {
    auto *empty = new QWidget;
    auto *emptyLayout = column(empty, 32, 14);
    emptyLayout->addStretch();
    auto *mark = label("✦", "heroMark");
    mark->setFixedSize(68, 68);
    mark->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(mark, 0, Qt::AlignHCenter);
    emptyLayout->addSpacing(8);
    emptyLayout->addWidget(label("今天，想聊些什么？", "heroTitle"), 0, Qt::AlignHCenter);
    emptyLayout->addWidget(label("整理思路、探索知识，或让一个灵感慢慢成形。", {}, true), 0, Qt::AlignHCenter);
    emptyLayout->addSpacing(20);
    const QStringList suggestions{"帮我梳理一个新的想法", "解释一个复杂的概念", "一起写一段更好的文字"};
    for (const auto &suggestion : suggestions) {
        auto *starter = button(suggestion + "   ↗", "starter");
        starter->setMaximumWidth(420);
        starter->setMinimumWidth(330);
        emptyLayout->addWidget(starter, 0, Qt::AlignHCenter);
        connect(starter, &QPushButton::clicked, this, [this, suggestion] {
            emit promptSelected(suggestion);
        });
    }
    emptyLayout->addStretch();
    addWidget(empty);
    messages_ = new QScrollArea;
    messages_->setObjectName("messages");
    messages_->setWidgetResizable(true);
    messages_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *messageContent = new QWidget;
    messageContent->setObjectName("messageContent");
    messageLayout_ = column(messageContent, 32, 22);
    messageLayout_->setAlignment(Qt::AlignTop);
    messages_->setWidget(messageContent);
    connect(messages_->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int maximum) {
        if (followingLatest_) messages_->verticalScrollBar()->setValue(maximum);
    });
    connect(messages_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (!renderingHistory_) followingLatest_ = value >= messages_->verticalScrollBar()->maximum() - 40;
    });
    addWidget(messages_);
}

MessageWidget *ConversationView::appendMessage(bool isUser, const QString &content) {
    auto *row = new MessageWidget(isUser, content);
    messageLayout_->addWidget(row);
    return row;
}

void ConversationView::renderPending(const ChatManager::PendingReply *pending) {
    if (!pending) {
        delete pendingUser_;
        delete pendingAssistant_;
        pendingUser_ = pendingAssistant_ = nullptr;
    } else {
        if (!pendingUser_) {
            pendingUser_ = appendMessage(true, pending->question);
            pendingAssistant_ = appendMessage(false, {});
        }
        pendingAssistant_->setContent(pending->answer.isEmpty() ? QStringLiteral("等待回复…") : pending->answer);
    }
    setCurrentIndex(messageLayout_->count() == 0 ? 0 : 1);
}

void ConversationView::showSession(const QJsonArray &messages, const ChatManager::PendingReply *pending) {
    // 即使历史相同，切换会话时也需要重新构造临时气泡。
    renderedHistory_.clear();
    updateHistory(messages, pending, false);
}

void ConversationView::renderHistory(const QJsonArray &messages, bool older) {
    updateHistory(messages, nullptr, older);
}

void ConversationView::updateHistory(const QJsonArray &messages, const ChatManager::PendingReply *pending, bool older) {
    const auto serialized = QJsonDocument(messages).toJson(QJsonDocument::Compact);
    if (renderedHistory_ == serialized) { renderPending(pending); return; }
    auto *scroll = messages_->verticalScrollBar();
    const bool atBottom = !older && (renderedHistory_.isEmpty() || scroll->value() >= scroll->maximum() - 40);
    renderedHistory_ = serialized;
    followingLatest_ = atBottom;
    renderingHistory_ = true;
    const int previousScroll = scroll->value();
    const int previousMaximum = scroll->maximum();
    pendingUser_ = pendingAssistant_ = nullptr;
    while (auto *item = messageLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const auto &value : messages) {
        const auto message = value.toObject();
        appendMessage(message.value("role").toString() == "user", message.value("content").toString());
    }
    renderPending(pending);
    QTimer::singleShot(0, this, [this, atBottom, previousScroll, previousMaximum, older] {
        auto *bar = messages_->verticalScrollBar();
        bar->setValue(atBottom ? bar->maximum() : previousScroll + (older ? bar->maximum() - previousMaximum : 0));
        renderingHistory_ = false;
    });
}
