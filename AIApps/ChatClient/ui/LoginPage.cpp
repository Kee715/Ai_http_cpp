#include "LoginPage.h"
#include "Widgets.h"
#include "network/ApiClient.h"

#include <QLineEdit>

using namespace widgets;

LoginPage::LoginPage(ApiClient &api) : api_(api) {
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *brand = new QWidget;
    brand->setObjectName("loginBrand");
    brand->setMinimumWidth(330);
    auto *brandLayout = column(brand, 44, 20);
    brandLayout->addWidget(label("✦  AI CHAT", "brand"));
    brandLayout->addStretch();
    brandLayout->addWidget(label("让想法，\n有新的可能。", "brandHeadline"));
    auto *description = label("一个安静的空间，\n留给每一次提问、思考与灵感。", {}, true);
    brandLayout->addWidget(description);
    brandLayout->addStretch();
    brandLayout->addWidget(label("YOUR SPACE TO THINK", {}, true));
    layout->addWidget(brand, 4);

    auto *right = new QWidget;
    auto *rightLayout = column(right, 48, 18);
    rightLayout->addStretch();
    auto *card = new QWidget;
    card->setObjectName("loginCard");
    card->setMaximumWidth(440);
    auto *form = column(card, 32, 16);
    form->addWidget(label("WELCOME BACK", "eyebrow"));
    form->addWidget(label("开始一段好对话", "heroTitle"));
    form->addWidget(label("登录后，你的会话将在桌面端与网页端同步。", {}, true));
    form->addSpacing(12);
    form->addWidget(label("用户名"));
    username_ = new QLineEdit;
    username_->setObjectName("username");
    username_->setMaxLength(32);
    username_->setPlaceholderText("3–32 位字母、数字或下划线");
    form->addWidget(username_);
    form->addWidget(label("密码"));
    password_ = new QLineEdit;
    password_->setObjectName("password");
    password_->setEchoMode(QLineEdit::Password);
    password_->setPlaceholderText("请输入密码，至少 8 字节");
    form->addWidget(password_);
    login_ = button("登 录", "login", true);
    register_ = button("创建新账号", "register");
    form->addSpacing(8);
    form->addWidget(login_);
    form->addWidget(register_);
    rightLayout->addWidget(card, 0, Qt::AlignHCenter);
    rightLayout->addStretch();
    layout->addWidget(right, 6);
    connect(login_, &QPushButton::clicked, this, [this] { authenticate(false); });
    connect(register_, &QPushButton::clicked, this, [this] { authenticate(true); });
    connect(password_, &QLineEdit::returnPressed, this, [this] { authenticate(false); });
}

void LoginPage::reset() {
    password_->clear();
    login_->setEnabled(true);
    register_->setEnabled(true);
}

void LoginPage::authenticate(bool registration) {
    if (!login_->isEnabled()) return;
    if (username_->text().isEmpty() || password_->text().isEmpty()) {
        emit notice("请填写用户名和密码");
        return;
    }
    emit notice({});
    login_->setEnabled(false);
    register_->setEnabled(false);
    api_.request(registration ? "/register" : "/login",
        QJsonObject{{"username", username_->text()}, {"password", password_->text()}},
        [this, registration](const QJsonObject &) {
            if (registration) { emit notice("注册成功，现在可以登录"); return; }
            api_.request("/auth/me", {}, [this](const QJsonObject &user) {
                password_->clear();
                emit loggedIn(user.value("username").toString());
            }, ApiClient::Method::Get);
        }, ApiClient::Method::Post, false, [this] { login_->setEnabled(true); register_->setEnabled(true); });
}
