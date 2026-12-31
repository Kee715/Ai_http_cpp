#pragma once

#include <QJsonArray>
#include <QObject>
#include <functional>

class ApiClient;
class ChatManager;

// 只保留当前页的会话列表和当前选中会话的历史。生成中的回复由 ChatManager 保存。
class SessionManager : public QObject {
    Q_OBJECT
public:
    SessionManager(ApiClient &api, ChatManager &chat);
    void reset();
    void sync();
    void loadSessions(int page);
    void select(const QString &id);
    void loadHistory(bool silent = true, bool older = false);
    void create(std::function<void(const QString &)> onCreated);
    void remove(const QString &id);

    int page() const { return page_; }
    bool hasNextPage() const { return hasNextPage_; }
    bool creating() const { return creating_; }
    bool deleting() const { return deleting_; }
    const QJsonArray &entries() const { return entries_; }
    const QString &currentId() const { return currentId_; }
    const QJsonArray &history() const { return history_; }

signals:
    void listChanged();
    void selectionChanged();
    void creationChanged();
    void historyChanged(bool older);
    void historyLoading(bool loading);
    void olderAvailable(bool available);
    void errorOccurred(const QString &message);

private:
    void invalidateList();
    void updateTitle(const QString &id, const QString &title);
    int indexOf(const QString &id) const;

    ApiClient &api_;
    ChatManager &chat_;
    QJsonArray entries_;
    int page_ = 1;
    bool hasNextPage_ = false;
    bool creating_ = false;
    bool deleting_ = false;
    bool loadingList_ = false;
    int listSequence_ = 0;

    QString currentId_;
    QJsonArray history_;
    int firstId_ = 0;
    int lastId_ = 0;
    int historySequence_ = 0;
    bool loadingHistory_ = false;
};
