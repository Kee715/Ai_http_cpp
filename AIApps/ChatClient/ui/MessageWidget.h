#pragma once

#include <QWidget>

class QLabel;

// 一条消息的角色标签和内容。用户消息按纯文本展示，AI 回复支持 Markdown。
class MessageWidget : public QWidget {
public:
    MessageWidget(bool isUser, const QString &content);
    void setContent(const QString &content);

private:
    bool isUser_;
    QLabel *text_;
};
