#pragma once

#include "chat/ChatManager.h"
#include "chat/SessionManager.h"
#include <QWidget>

class ConversationView;
class SessionList;
class QLabel;
class QPushButton;
class QTextEdit;
class QTimer;

class ChatPage : public QWidget {
    Q_OBJECT
public:
    explicit ChatPage(ApiClient &api);
    void showUser(const QString &username);
    void showModel(const QString &model);
    void sync();
    void reset();

signals:
    void settingsRequested();
    void logoutRequested();
    void sessionExpired();
    void notice(const QString &message);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QWidget *buildSidebar();
    QWidget *buildWorkspace();
    void bindConversation();
    void openSessionMenu(const QPoint &position);
    void refreshComposer();
    void sendQuestion();
    void sendToSession(const QString &id, const QString &question);
    void replyCompleted(const QString &id, const QString &question, const QString &answer);
    void replyFailed(const QString &id, const QString &error);

    ApiClient &api_;
    ChatManager chat_;
    SessionManager sessions_;
    SessionList *list_;
    ConversationView *conversation_;
    QLabel *userLabel_;
    QLabel *sidebarModel_;
    QLabel *sidebarState_;
    QTextEdit *question_ = nullptr;
    QPushButton *send_;
    QPushButton *newSession_;
    QTimer *streamPaintTimer_;
};
