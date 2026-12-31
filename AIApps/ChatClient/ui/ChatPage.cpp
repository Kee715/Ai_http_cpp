#include "ChatPage.h"
#include "ConversationView.h"
#include "SessionList.h"
#include "Widgets.h"
#include "network/ApiClient.h"

#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTextEdit>
#include <QTimer>

using namespace widgets;

ChatPage::ChatPage(ApiClient &api) : api_(api), chat_(api), sessions_(api, chat_) {
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setObjectName("workspaceSplitter");
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter);
    splitter->addWidget(buildSidebar());
    splitter->addWidget(buildWorkspace());
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({250, 870});
    bindConversation();
}

QWidget *ChatPage::buildSidebar() {
    auto *sidebar = new QWidget;
    sidebar->setObjectName("sidebar");
    sidebar->setMinimumWidth(210);
    sidebar->setMaximumWidth(380);
    auto *sideLayout = column(sidebar, 14, 10);
    sideLayout->addWidget(label("✦  AI CHAT", "brand"));
    sideLayout->addWidget(label("桌面与网页，共享每一次对话", {}, true));
    sideLayout->addSpacing(6);
    newSession_ = button("＋   新建对话", "newSession");
    sideLayout->addWidget(newSession_);
    auto *settingsButton = button("⚙   API 与模型配置", "settingsButton");
    sideLayout->addWidget(settingsButton);
    sideLayout->addWidget(label("我的对话", "sidebarCaption"));
    list_ = new SessionList(sessions_, chat_);
    sideLayout->addWidget(list_, 1);
    auto *pagination = new QHBoxLayout;
    auto *previousPage = button("上一页", "previousPage");
    auto *nextPage = button("下一页", "nextPage");
    pagination->addWidget(previousPage);
    pagination->addWidget(nextPage);
    sideLayout->addLayout(pagination);
    connect(previousPage, &QPushButton::clicked, this, [this] { sessions_.loadSessions(sessions_.page() - 1); });
    connect(nextPage, &QPushButton::clicked, this, [this] { sessions_.loadSessions(sessions_.page() + 1); });
    connect(&sessions_, &SessionManager::listChanged, this, [this, previousPage, nextPage] {
        previousPage->setVisible(sessions_.page() > 1);
        nextPage->setVisible(sessions_.hasNextPage());
    });
    auto *status = new QWidget;
    status->setObjectName("statusPanel");
    auto *statusLayout = column(status, 12, 8);
    statusLayout->addWidget(label("运行状态", "sectionTitle"));
    sidebarState_ = label("● 准备就绪", "sidebarState");
    statusLayout->addWidget(sidebarState_);
    statusLayout->addWidget(label("当前模型", {}, true));
    sidebarModel_ = label("模拟模式", "sidebarModel");
    sidebarModel_->setWordWrap(true);
    statusLayout->addWidget(sidebarModel_);
    sideLayout->addWidget(status);
    auto *account = new QHBoxLayout;
    auto *avatar = label("U", "userAvatar");
    avatar->setFixedSize(32, 32);
    avatar->setAlignment(Qt::AlignCenter);
    account->addWidget(avatar);
    userLabel_ = label({});
    userLabel_->setMaximumWidth(110);
    account->addWidget(userLabel_, 1);
    auto *logout = button("退出", "logout");
    account->addWidget(logout);
    sideLayout->addSpacing(6);
    sideLayout->addLayout(account);

    connect(settingsButton, &QPushButton::clicked, this, &ChatPage::settingsRequested);
    connect(logout, &QPushButton::clicked, this, &ChatPage::logoutRequested);
    connect(newSession_, &QPushButton::clicked, this, [this] {
        sessions_.create([this](const QString &) { question_->setFocus(); });
    });
    connect(list_, &QListWidget::customContextMenuRequested, this, &ChatPage::openSessionMenu);
    return sidebar;
}

QWidget *ChatPage::buildWorkspace() {
    auto *workspace = new QWidget;
    auto *workspaceLayout = column(workspace);

    conversation_ = new ConversationView;
    connect(conversation_, &ConversationView::promptSelected, this, [this](const QString &prompt) {
        question_->setPlainText(prompt);
        question_->setFocus();
    });
    auto *older = button("加载更早的消息", "olderMessages");
    older->hide();
    connect(older, &QPushButton::clicked, this, [this] { sessions_.loadHistory(false, true); });
    connect(&sessions_, &SessionManager::olderAvailable, older, &QWidget::setVisible);
    connect(&sessions_, &SessionManager::historyLoading, older, &QWidget::setDisabled);
    workspaceLayout->addWidget(older, 0, Qt::AlignHCenter);
    workspaceLayout->addWidget(conversation_, 1);

    auto *composerWrap = new QWidget;
    auto *composerLayout = column(composerWrap, 12, 7);
    auto *composer = new QWidget;
    composer->setObjectName("composer");
    auto *inputLayout = column(composer, 14, 6);
    question_ = new QTextEdit;
    question_->setObjectName("question");
    question_->setAcceptRichText(false);
    question_->setPlaceholderText("发送消息，开始你的思考…");
    question_->setFixedHeight(62);
    question_->installEventFilter(this);
    inputLayout->addWidget(question_);
    auto *inputActions = new QHBoxLayout;
    inputActions->addWidget(label("Enter 发送 · Shift + Enter 换行", {}, true));
    inputActions->addStretch();
    send_ = button("发送   ↑", "send", true);
    inputActions->addWidget(send_);
    inputLayout->addLayout(inputActions);
    composerLayout->addWidget(composer);
    composerLayout->addWidget(label("AI 的回答仅供参考，重要信息请核实。", {}, true), 0, Qt::AlignHCenter);
    workspaceLayout->addWidget(composerWrap);

    connect(question_, &QTextEdit::textChanged, this, [this] {
        chat_.saveDraft(sessions_.currentId(), question_->toPlainText());
    });
    connect(send_, &QPushButton::clicked, this, &ChatPage::sendQuestion);
    return workspace;
}

void ChatPage::bindConversation() {
    connect(&sessions_, &SessionManager::errorOccurred, this, &ChatPage::notice);
    connect(&sessions_, &SessionManager::creationChanged, this, &ChatPage::refreshComposer);
    connect(&sessions_, &SessionManager::selectionChanged, this, [this] {
        const auto &id = sessions_.currentId();
        const QSignalBlocker blocker(question_);
        question_->setPlainText(chat_.draft(id));
        refreshComposer();
        conversation_->showSession(sessions_.history(), chat_.pending(id));
    });
    connect(&sessions_, &SessionManager::historyChanged, this, [this](bool older) {
        conversation_->renderHistory(sessions_.history(), older);
    });

    // 同一个屏幕刷新周期内的多个增量合并显示，切换后只绘制当前会话。
    streamPaintTimer_ = new QTimer(this);
    streamPaintTimer_->setSingleShot(true);
    streamPaintTimer_->setInterval(33);
    connect(streamPaintTimer_, &QTimer::timeout, this, [this] {
        conversation_->renderPending(chat_.pending(sessions_.currentId()));
    });
    connect(&chat_, &ChatManager::textReceived, this, [this](const QString &id) {
        if (id == sessions_.currentId() && !streamPaintTimer_->isActive()) streamPaintTimer_->start();
    });
    connect(&chat_, &ChatManager::completed, this, &ChatPage::replyCompleted);
    connect(&chat_, &ChatManager::failed, this, &ChatPage::replyFailed);
    connect(&chat_, &ChatManager::sessionExpired, this, &ChatPage::sessionExpired);
}

void ChatPage::openSessionMenu(const QPoint &position) {
    const auto *item = list_->itemAt(position);
    if (!item) return;
    const auto id = item->data(Qt::UserRole).toString();
    const int generation = api_.generation();
    auto *menu = new QMenu(list_);
    connect(menu, &QMenu::aboutToHide, menu, &QMenu::deleteLater);
    auto *remove = menu->addAction("删除对话");
    remove->setEnabled(!chat_.active(id) && !sessions_.deleting());
    connect(remove, &QAction::triggered, this, [this, id, generation] {
        if (generation != api_.generation() || chat_.active(id) || sessions_.deleting()) return;
        const auto choice = QMessageBox::question(window(), "删除对话", "删除这段对话及其消息？",
                                                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (choice == QMessageBox::Yes && generation == api_.generation()) sessions_.remove(id);
    });
    menu->popup(list_->viewport()->mapToGlobal(position));
}

bool ChatPage::eventFilter(QObject *watched, QEvent *event) {
    if (watched == question_ && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !(key->modifiers() & Qt::ShiftModifier)) {
            sendQuestion();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ChatPage::showUser(const QString &username) {
    userLabel_->setText(userLabel_->fontMetrics().elidedText(username, Qt::ElideRight, 110));
    userLabel_->setToolTip(username);
    sessions_.loadSessions(sessions_.page());
    question_->setFocus();
}

void ChatPage::showModel(const QString &model) {
    sidebarModel_->setText(model.isEmpty() ? QStringLiteral("模拟模式") : model);
}

void ChatPage::sync() {
    sessions_.sync();
}

void ChatPage::reset() {
    streamPaintTimer_->stop();
    chat_.reset();
    sessions_.reset();
}

void ChatPage::refreshComposer() {
    const bool active = chat_.active(sessions_.currentId());
    send_->setEnabled(!sessions_.creating() && !active);
    newSession_->setEnabled(!sessions_.creating());
    send_->setText(active ? "回复中…" : "发送   ↑");
    sidebarState_->setText(active ? "● 回复中" : "● 准备就绪");
}

void ChatPage::sendQuestion() {
    const QString question = question_->toPlainText();
    if (!send_->isEnabled() || sessions_.deleting() || question.trimmed().isEmpty()) return;
    const QString id = sessions_.currentId();
    emit notice({});
    if (id.isEmpty()) {
        sessions_.create([this, question](const QString &createdId) {
            chat_.clearDraft(QString{});
            sendToSession(createdId, question);
        });
        return;
    }
    sendToSession(id, question);
}

void ChatPage::sendToSession(const QString &id, const QString &question) {
    chat_.send(id, question, sessions_.history());
    question_->clear();
    list_->refreshTitle(id);
    refreshComposer();
    conversation_->renderPending(chat_.pending(id));
}

void ChatPage::replyCompleted(const QString &id, const QString &question, const QString &answer) {
    list_->refreshTitle(id);
    if (id != sessions_.currentId()) return;
    refreshComposer();
    auto messages = sessions_.history();
    messages.append(QJsonObject{{"role", "user"}, {"content", question}});
    messages.append(QJsonObject{{"role", "assistant"}, {"content", answer}});
    conversation_->renderHistory(messages);
    sessions_.loadHistory(false);
    question_->setFocus();
}

void ChatPage::replyFailed(const QString &id, const QString &error) {
    list_->refreshTitle(id);
    const bool visible = sessions_.currentId() == id;
    if (visible) {
        refreshComposer();
        conversation_->renderPending(nullptr);
        if (question_->toPlainText().isEmpty()) question_->setPlainText(chat_.draft(id));
    }
    const auto title = list_->title(id);
    emit notice(!visible && !title.isEmpty() ? title + " · " + error : error);
}
