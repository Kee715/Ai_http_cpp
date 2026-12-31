#pragma once

#include "network/ApiClient.h"
#include <QMainWindow>

class ChatPage;
class LoginPage;
class SettingsDialog;
class QLabel;
class QStackedWidget;

// 负责页面切换、账号生命周期和定时同步。
class ChatWindow : public QMainWindow {
public:
    explicit ChatWindow(const QUrl &serverUrl = QUrl("http://127.0.0.1:8080"));

private:
    void showLogin();
    void showUser(const QString &username);
    void sessionExpired();
    void setNotice(const QString &message);

    ApiClient api_;
    QStackedWidget *pages_;
    LoginPage *login_;
    ChatPage *chat_;
    SettingsDialog *settings_;
    QLabel *notice_;
};
