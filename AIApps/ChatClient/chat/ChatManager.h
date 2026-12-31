#pragma once

#include "network/StreamParser.h"
#include <QHash>
#include <QJsonArray>
#include <QObject>

class ApiClient;
class QNetworkReply;

// 切换页面只影响显示。每个会话各自保存草稿、发送前的历史和正在接收的回复。
class ChatManager : public QObject {
    Q_OBJECT
public:
    explicit ChatManager(ApiClient &api);
    void send(const QString &id, const QString &question, const QJsonArray &history);
    void reset();

    struct PendingReply {
        QString question;
        QString answer;
        QJsonArray history;
    };
    const PendingReply *pending(const QString &id) const;
    bool active(const QString &id) const { return tasks_.contains(id); }
    QString draft(const QString &id) const { return drafts_.value(id); }
    void saveDraft(const QString &id, const QString &text);
    void clearDraft(const QString &id) { drafts_.remove(id); }

signals:
    void titleChanged(const QString &id, const QString &title);
    void textReceived(const QString &id);
    void completed(const QString &id, const QString &question, const QString &answer);
    void failed(const QString &id, const QString &error);
    void sessionExpired();

private:
    struct Task {
        QNetworkReply *reply;
        PendingReply pending;
        StreamParser parser;
        QString error;
        bool done = false;
    };
    void receive(const QString &id, QNetworkReply *reply);
    void finish(const QString &id, QNetworkReply *reply);

    ApiClient &api_;
    QHash<QString, Task> tasks_;
    QHash<QString, QString> drafts_;
};
