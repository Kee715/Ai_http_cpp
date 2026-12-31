#pragma once

#include <QListWidget>

class ChatManager;
class SessionManager;

class SessionList : public QListWidget {
public:
    SessionList(SessionManager &sessions, const ChatManager &chat);
    void refreshTitle(const QString &id);
    QString title(const QString &id) const;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void refresh();
    void selectCurrent();
    void renderTitle(QListWidgetItem *entry);
    QListWidgetItem *findEntry(const QString &id) const;

    SessionManager &sessions_;
    const ChatManager &chat_;
};
