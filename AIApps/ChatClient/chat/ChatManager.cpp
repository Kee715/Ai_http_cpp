#include "ChatManager.h"
#include "network/ApiClient.h"

#include <QJsonDocument>
#include <QNetworkReply>

ChatManager::ChatManager(ApiClient &api) : api_(api) {}

const ChatManager::PendingReply *ChatManager::pending(const QString &id) const {
    const auto it = tasks_.constFind(id);
    return it == tasks_.cend() ? nullptr : &it->pending;
}

void ChatManager::saveDraft(const QString &id, const QString &text) {
    if (text.isEmpty()) drafts_.remove(id);
    else drafts_.insert(id, text);
}

void ChatManager::reset() {
    // abort() 可能立即触发 finished，先移走旧任务，避免它们再次修改界面。
    QHash<QString, Task> previous;
    tasks_.swap(previous);
    drafts_.clear();
    for (const auto &task : previous) task.reply->abort();
}

void ChatManager::send(const QString &id, const QString &question, const QJsonArray &history) {
    if (id.isEmpty() || active(id)) return;
    auto *reply = api_.post("/chat/stream", {{"sessionId", id}, {"question", question}});
    tasks_.insert(id, Task{reply, {question, {}, history}, {}, {}, false});
    clearDraft(id);
    connect(reply, &QNetworkReply::readyRead, this, [this, id, reply] { receive(id, reply); });
    connect(reply, &QNetworkReply::finished, this, [this, id, reply] { finish(id, reply); });
}

void ChatManager::receive(const QString &id, QNetworkReply *reply) {
    auto task = tasks_.find(id);
    if (task == tasks_.end() || task->reply != reply) return;
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return;
    const auto events = task->parser.append(reply->readAll());
    for (const auto &event : events) {
        if (task->done || !task->error.isEmpty()) break;
        const auto type = event.value("type").toString();
        if (type == "delta" && event.value("text").isString()) {
            emit titleChanged(id, event.value("title").toString());
            const auto text = event.value("text").toString();
            if (text.isEmpty()) continue;
            task->pending.answer += text;
            emit textReceived(id);
        } else if (type == "done" && event.value("answer").isString()) {
            task->pending.answer = event.value("answer").toString();
            task->done = true;
            emit titleChanged(id, event.value("title").toString());
        } else {
            task->error = event.value("error").toString("回复中断，请重试");
        }
    }
}

void ChatManager::finish(const QString &id, QNetworkReply *reply) {
    reply->deleteLater();
    receive(id, reply);
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || it->reply != reply) return;
    auto task = tasks_.take(id);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 401) {
        emit sessionExpired();
        return;
    }
    if (task.done) {
        emit completed(id, task.pending.question, task.pending.answer);
        return;
    }
    if (status != 200) {
        const auto error = QJsonDocument::fromJson(reply->readAll()).object();
        task.error = error.value("error").toString(reply->errorString());
    }
    if (draft(id).isEmpty()) saveDraft(id, task.pending.question);
    emit failed(id, task.error.isEmpty() ? QStringLiteral("回复中断，请重试") : task.error);
}
