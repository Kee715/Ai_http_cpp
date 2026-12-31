#include "ChatWindow.h"
#include "ui/ChatPage.h"
#include "ui/LoginPage.h"
#include "ui/SettingsDialog.h"
#include "ui/Widgets.h"

#include <QStackedWidget>
#include <QTimer>

ChatWindow::ChatWindow(const QUrl &serverUrl) : api_(serverUrl) {
    setWindowTitle(QStringLiteral("AI Chat · 对话工作台"));
    resize(1120, 790);
    setMinimumSize(860, 650);
    auto *root = new QWidget;
    root->setObjectName("root");
    auto *layout = widgets::column(root);
    pages_ = new QStackedWidget;
    pages_->setObjectName("pages");
    layout->addWidget(pages_);
    notice_ = widgets::label({}, "notice");
    notice_->setWordWrap(true);
    notice_->setVisible(false);
    layout->addWidget(notice_);
    setCentralWidget(root);

    login_ = new LoginPage(api_);
    pages_->addWidget(login_);
    chat_ = new ChatPage(api_);
    pages_->addWidget(chat_);
    settings_ = new SettingsDialog(api_, this);

    connect(login_, &LoginPage::loggedIn, this, &ChatWindow::showUser);
    connect(chat_, &ChatPage::logoutRequested, this, [this] {
        api_.request("/logout", {}, [this](const QJsonObject &) {
            showLogin();
            setNotice("已退出登录");
        });
    });
    connect(chat_, &ChatPage::settingsRequested, settings_, &SettingsDialog::openSettings);
    connect(settings_, &SettingsDialog::modelChanged, chat_, &ChatPage::showModel);
    connect(&api_, &ApiClient::sessionExpired, this, &ChatWindow::sessionExpired);
    connect(chat_, &ChatPage::sessionExpired, this, &ChatWindow::sessionExpired);
    connect(&api_, &ApiClient::errorOccurred, this, &ChatWindow::setNotice);
    connect(login_, &LoginPage::notice, this, &ChatWindow::setNotice);
    connect(chat_, &ChatPage::notice, this, &ChatWindow::setNotice);
    connect(settings_, &SettingsDialog::notice, this, &ChatWindow::setNotice);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (pages_->currentWidget() != chat_) return;
        chat_->sync();
        settings_->loadModel();
    });
    timer->start(3000);
    showLogin();
}

void ChatWindow::showUser(const QString &username) {
    api_.changeAccount(true);
    pages_->setCurrentWidget(chat_);
    setNotice({});
    chat_->showUser(username);
    settings_->loadModel();
}

void ChatWindow::showLogin() {
    api_.changeAccount(false);
    settings_->reset();
    pages_->setCurrentWidget(login_);
    login_->reset();
    chat_->reset();
    setNotice({});
}

void ChatWindow::sessionExpired() {
    showLogin();
    setNotice("登录已过期，请重新登录");
}

void ChatWindow::setNotice(const QString &message) {
    notice_->setText(message);
    notice_->setVisible(!message.isEmpty());
    settings_->setNotice(message);
}
