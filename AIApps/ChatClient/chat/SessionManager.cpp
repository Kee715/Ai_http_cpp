#include "SessionManager.h"
#include "ChatManager.h"
#include "network/ApiClient.h"

#include <utility>

using Method = ApiClient::Method;

SessionManager::SessionManager(ApiClient &api, ChatManager &chat) : api_(api), chat_(chat) {
    connect(&chat_, &ChatManager::titleChanged, this, &SessionManager::updateTitle);
}

void SessionManager::reset() {
    invalidateList();
    entries_ = {};
    page_ = 1;
    hasNextPage_ = creating_ = deleting_ = false;
    select({});
    emit listChanged();
}

void SessionManager::sync() {
    if (!loadingList_) loadSessions(page_);
    if (!loadingHistory_) loadHistory();
}

int SessionManager::indexOf(const QString &id) const {
    for (int i = 0; i < entries_.size(); ++i) {
        if (entries_.at(i).toObject().value("id").toString() == id) return i;
    }
    return -1;
}

// 异步操作修改了列表，之前发出的分页请求不能覆盖新结果。
void SessionManager::invalidateList() {
    ++listSequence_;
    loadingList_ = false;
}

void SessionManager::updateTitle(const QString &id, const QString &title) {
    if (title.isEmpty()) return;
    const int index = indexOf(id);
    if (index < 0) return;
    auto entry = entries_.at(index).toObject();
    if (entry.value("title").toString() == title) return;
    invalidateList();
    entry["title"] = title;
    entries_[index] = entry;
    emit listChanged();
}

void SessionManager::create(std::function<void(const QString &)> onCreated) {
    if (creating_) return;
    creating_ = true;
    emit creationChanged();
    api_.request("/chat/sessions", {}, [this, onCreated](const QJsonObject &result) {
        const auto id = result.value("sessionId").toString();
        if (id.isEmpty()) {
            emit errorOccurred("无法创建新对话");
            return;
        }
        invalidateList();
        if (page_ != 1) entries_ = {};
        page_ = 1;
        hasNextPage_ = false;
        if (indexOf(id) < 0) entries_.append(QJsonObject{{"id", id}, {"title", result.value("title")}});
        emit listChanged();
        select(id);
        onCreated(id);
    }, Method::Post, false, [this] {
        creating_ = false;
        emit creationChanged();
    });
}

void SessionManager::remove(const QString &id) {
    if (id.isEmpty() || chat_.active(id) || deleting_) return;
    deleting_ = true;
    api_.request("/chat/sessions/" + id, {}, [this, id](const QJsonObject &) {
        invalidateList();
        chat_.clearDraft(id);
        const int index = indexOf(id);
        if (index >= 0) entries_.removeAt(index);
        if (currentId_ == id) select({});
        emit listChanged();
    }, Method::Delete, false, [this] { deleting_ = false; });
}

void SessionManager::loadSessions(int page) {
    const int sequence = ++listSequence_;
    loadingList_ = true;
    const auto path = QString("/chat/sessions?page=%1&limit=50").arg(page);
    api_.request(path, {}, [this, sequence, page](const QJsonObject &result) {
        if (sequence != listSequence_) return;
        const auto entries = result.value("sessions").toArray();
        if (entries.isEmpty() && page > 1) return loadSessions(page - 1);
        page_ = page;
        hasNextPage_ = result.value("hasMore").toBool();
        entries_ = entries;
        if (!currentId_.isEmpty() && indexOf(currentId_) < 0) select({});
        emit listChanged();
    }, Method::Get, true, [this, sequence] {
        if (sequence == listSequence_) loadingList_ = false;
    });
}

void SessionManager::select(const QString &id) {
    ++historySequence_;
    loadingHistory_ = false;
    firstId_ = lastId_ = 0;
    currentId_ = id;
    const auto *pending = chat_.pending(id);
    history_ = pending ? pending->history : QJsonArray{};
    emit olderAvailable(false);
    emit historyLoading(false);
    emit selectionChanged();
    loadHistory(false);
}

void SessionManager::loadHistory(bool silent, bool older) {
    const auto id = currentId_;
    if (id.isEmpty() || chat_.active(id)) return;
    const int sequence = ++historySequence_;
    const bool append = !older && lastId_ > 0;
    QString path = "/chat/sessions/" + id + "/history?limit=50";
    if (older) path += "&beforeId=" + QString::number(firstId_);
    else if (append) path += "&afterId=" + QString::number(lastId_);
    loadingHistory_ = true;
    emit historyLoading(true);
    api_.request(path, {}, [this, id, sequence, append, older](const QJsonObject &result) {
        if (sequence != historySequence_ || id != currentId_ || chat_.active(id)) return;
        const auto messages = result.value("messages").toArray();
        const bool incremental = append && !result.value("reset").toBool();
        if (older) {
            if (messages.isEmpty()) {
                emit olderAvailable(false);
                return;
            }
            auto combined = messages;
            for (const auto &message : std::as_const(history_)) combined.append(message);
            history_ = std::move(combined);
            firstId_ = result.value("firstId").toInt();
        } else {
            lastId_ = result.value("lastId").toInt();
            if (incremental) {
                if (messages.isEmpty()) return;
                if (!firstId_) firstId_ = result.value("firstId").toInt();
                for (const auto &message : messages) history_.append(message);
            } else {
                history_ = messages;
                firstId_ = result.value("firstId").toInt();
            }
        }
        emit olderAvailable(firstId_ > 1);
        emit historyChanged(older);
        if (incremental && result.value("hasMore").toBool()) loadHistory();
    }, Method::Get, silent, [this, sequence] {
        if (sequence != historySequence_) return;
        loadingHistory_ = false;
        emit historyLoading(false);
    });
}
