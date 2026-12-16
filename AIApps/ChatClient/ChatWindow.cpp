#include "ChatWindow.h"
#include <utility>

#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTextBlock>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <memory>

namespace {
class MarkdownDocument : public QTextDocument {
protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

void writeMessage(QLabel *widget, bool isUser, const QString &content) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    if (!isUser) {
        MarkdownDocument document;
        document.setMarkdown(content, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
                                      QTextDocument::MarkdownNoHTML);
        QList<QPair<int, int>> images;
        for (auto block = document.begin(); block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const auto fragment = it.fragment();
                if (fragment.charFormat().isImageFormat())
                    images.prepend({fragment.position(), fragment.length()});
            }
        }
        for (const auto &image : images) {
            QTextCursor cursor(&document);
            cursor.setPosition(image.first);
            cursor.setPosition(image.first + image.second, QTextCursor::KeepAnchor);
            cursor.insertText("[图片]", QTextCharFormat{});
        }
        widget->setTextFormat(Qt::RichText);
        widget->setText(document.toHtml());
        return;
    }
#endif
    widget->setTextFormat(Qt::PlainText);
    widget->setText(content);
}

class ComboBox : public QComboBox {
protected:
    void paintEvent(QPaintEvent *event) override {
        QComboBox::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(isEnabled() ? QColor("#74849b") : QColor("#b0b8c5"), 1.5));
        const int center = height() / 2;
        painter.drawLine(width() - 19, center - 2, width() - 15, center + 2);
        painter.drawLine(width() - 15, center + 2, width() - 11, center - 2);
    }
};

QLabel *label(const QString &text, const QString &name = {}, bool muted = false) {
    auto *widget = new QLabel(text);
    widget->setTextFormat(Qt::PlainText);
    widget->setObjectName(name);
    widget->setProperty("muted", muted);
    return widget;
}

QPushButton *button(const QString &text, const QString &name = {}, bool primary = false) {
    auto *widget = new QPushButton(text);
    widget->setObjectName(name);
    widget->setProperty("primary", primary);
    widget->setCursor(Qt::PointingHandCursor);
    return widget;
}

QVBoxLayout *column(QWidget *widget, int margin = 0, int spacing = 12) {
    auto *layout = new QVBoxLayout(widget);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(spacing);
    return layout;
}
}

ChatWindow::ChatWindow(const QUrl &serverUrl) : serverUrl_(serverUrl) {
    setWindowTitle(QStringLiteral("AI Chat · 对话工作台"));
    resize(1120, 790);
    setMinimumSize(860, 650);
    auto *root = new QWidget;
    root->setObjectName("root");
    auto *layout = column(root);
    pages_ = new QStackedWidget;
    pages_->setObjectName("pages");
    layout->addWidget(pages_);
    notice_ = label({}, "notice");
    notice_->setWordWrap(true);
    notice_->setVisible(false);
    layout->addWidget(notice_);
    setCentralWidget(root);
    buildLogin();
    buildChat();
    buildSettings();
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (pages_->currentIndex() != 1) return;
        if (!sessionsLoading_) loadSessions(sessionPage_);
        if (!historyLoading_ && !sessionId().isEmpty()) loadHistory();
        loadModel();
    });
    timer->start(3000);
    showLogin();
}

void ChatWindow::buildLogin() {
    auto *page = new QWidget;
    auto *layout = new QHBoxLayout(page);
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
    pages_->addWidget(page);
    connect(login_, &QPushButton::clicked, this, [this] { authenticate(false); });
    connect(register_, &QPushButton::clicked, this, [this] { authenticate(true); });
    connect(password_, &QLineEdit::returnPressed, this, [this] { authenticate(false); });
}

void ChatWindow::buildChat() {
    auto *page = new QWidget;
    auto *layout = new QHBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setObjectName("workspaceSplitter");
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter);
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
    sessions_ = new QListWidget;
    sessions_->setObjectName("sessions");
    sessions_->setWordWrap(false);
    sessions_->setTextElideMode(Qt::ElideRight);
    sessions_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sessions_->setContextMenuPolicy(Qt::CustomContextMenu);
    sessions_->viewport()->installEventFilter(this);
    sideLayout->addWidget(sessions_, 1);
    auto *pagination = new QHBoxLayout;
    previousPage_ = button("上一页", "previousPage");
    nextPage_ = button("下一页", "nextPage");
    pagination->addWidget(previousPage_);
    pagination->addWidget(nextPage_);
    sideLayout->addLayout(pagination);
    connect(previousPage_, &QPushButton::clicked, this, [this] { loadSessions(sessionPage_ - 1); });
    connect(nextPage_, &QPushButton::clicked, this, [this] { loadSessions(sessionPage_ + 1); });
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
    splitter->addWidget(sidebar);

    auto *workspace = new QWidget;
    auto *workspaceLayout = column(workspace);

    conversation_ = new QStackedWidget;
    auto *empty = new QWidget;
    auto *emptyLayout = column(empty, 32, 14);
    emptyLayout->addStretch();
    auto *mark = label("✦", "heroMark");
    mark->setFixedSize(68, 68);
    mark->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(mark, 0, Qt::AlignHCenter);
    emptyLayout->addSpacing(8);
    emptyLayout->addWidget(label("今天，想聊些什么？", "heroTitle"), 0, Qt::AlignHCenter);
    emptyLayout->addWidget(label("整理思路、探索知识，或让一个灵感慢慢成形。", {}, true), 0, Qt::AlignHCenter);
    emptyLayout->addSpacing(20);
    const QStringList suggestions{"帮我梳理一个新的想法", "解释一个复杂的概念", "一起写一段更好的文字"};
    for (const auto &suggestion : suggestions) {
        auto *starter = button(suggestion + "   ↗", "starter");
        starter->setMaximumWidth(420);
        starter->setMinimumWidth(330);
        emptyLayout->addWidget(starter, 0, Qt::AlignHCenter);
        connect(starter, &QPushButton::clicked, this, [this, suggestion] {
            question_->setPlainText(suggestion);
            question_->setFocus();
        });
    }
    emptyLayout->addStretch();
    conversation_->addWidget(empty);
    messages_ = new QScrollArea;
    messages_->setObjectName("messages");
    messages_->setWidgetResizable(true);
    messages_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *messageContent = new QWidget;
    messageContent->setObjectName("messageContent");
    messageLayout_ = column(messageContent, 32, 22);
    streamPaintTimer_ = new QTimer(this);
    streamPaintTimer_->setSingleShot(true);
    streamPaintTimer_->setInterval(33);
    connect(streamPaintTimer_, &QTimer::timeout, this, &ChatWindow::renderPendingReply);
    messageLayout_->setAlignment(Qt::AlignTop);
    messages_->setWidget(messageContent);
    connect(messages_->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int maximum) {
        if (followingLatest_) messages_->verticalScrollBar()->setValue(maximum);
    });
    connect(messages_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (!renderingHistory_) followingLatest_ = value >= messages_->verticalScrollBar()->maximum() - 40;
    });
    conversation_->addWidget(messages_);
    olderMessages_ = button("加载更早的消息", "olderMessages");
    olderMessages_->hide();
    connect(olderMessages_, &QPushButton::clicked, this, [this] { loadHistory(false, true); });
    workspaceLayout->addWidget(olderMessages_, 0, Qt::AlignHCenter);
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
    splitter->addWidget(workspace);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({250, 870});
    pages_->addWidget(page);

    connect(settingsButton, &QPushButton::clicked, this, &ChatWindow::openSettings);
    connect(logout, &QPushButton::clicked, this, [this] {
        request("/logout", {}, [this](const QJsonObject &) { showLogin(); setNotice("已退出登录"); });
    });
    connect(newSession_, &QPushButton::clicked, this, [this] {
        createSession([this](const QString &) { question_->setFocus(); });
    });
    connect(sessions_, &QListWidget::currentRowChanged, this, &ChatWindow::selectCurrentSession);
    connect(sessions_, &QListWidget::customContextMenuRequested, this, [this](const QPoint &position) {
        const auto *item = sessions_->itemAt(position);
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        const int generation = generation_;
        auto *menu = new QMenu(sessions_);
        connect(menu, &QMenu::aboutToHide, menu, &QMenu::deleteLater);
        auto *remove = menu->addAction("删除对话");
        remove->setEnabled(!sending_ && !deletingSession_);
        connect(remove, &QAction::triggered, this, [this, id, generation] {
            if (generation == generation_) deleteSession(id);
        });
        menu->popup(sessions_->viewport()->mapToGlobal(position));
    });
    connect(send_, &QPushButton::clicked, this, &ChatWindow::sendQuestion);
}

void ChatWindow::buildSettings() {
    settings_ = new QDialog(this);
    settings_->setObjectName("settingsDialog");
    settings_->setWindowTitle("设置 · AI Chat");
    settings_->setWindowModality(Qt::WindowModal);
    settings_->resize(670, 620);
    settings_->setMinimumSize(540, 520);
    auto *layout = column(settings_, 22, 14);
    auto *heading = new QHBoxLayout;
    heading->addWidget(label("设置", "pageTitle"));
    heading->addStretch();
    auto *close = button("完成", "closeSettings");
    heading->addWidget(close);
    layout->addLayout(heading);
    settingsNotice_ = label({}, "settingsNotice");
    settingsNotice_->setWordWrap(true);
    settingsNotice_->hide();
    layout->addWidget(settingsNotice_);
    settingsForm_ = new QWidget;
    settingsForm_->setObjectName("settingsForm");
    auto *formLayout = column(settingsForm_);
    auto *apiSection = new QWidget;
    apiSection->setObjectName("settingsPanel");
    auto *apiLayout = column(apiSection, 20, 12);
    auto *apiForm = new QFormLayout;
    apiForm->setSpacing(14);
    apiForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    protocol_ = new ComboBox;
    protocol_->setObjectName("protocol");
    protocol_->addItem("OpenAI Chat Completions", "openai_chat_completions");
    protocol_->addItem("Anthropic Messages", "anthropic_messages");
    apiForm->addRow("API 协议", protocol_);
    customUrl_ = new QLineEdit;
    customUrl_->setObjectName("customUrl");
    customUrl_->setMaxLength(1000);
    customUrl_->setPlaceholderText("https://api.example.com/v1");
    apiForm->addRow("Base URL", customUrl_);
    customKey_ = new QLineEdit;
    customKey_->setObjectName("customKey");
    customKey_->setMaxLength(2048);
    customKey_->setEchoMode(QLineEdit::Password);
    customKey_->setPlaceholderText("输入密钥以获取模型列表");
    apiForm->addRow("API Key", customKey_);
    auto *modelRow = new QHBoxLayout;
    availableModels_ = new ComboBox;
    availableModels_->setObjectName("availableModels");
    availableModels_->setEditable(true);
    availableModels_->setInsertPolicy(QComboBox::NoInsert);
    customName_ = availableModels_->lineEdit();
    customName_->setObjectName("customName");
    customName_->setMaxLength(200);
    customName_->setPlaceholderText("选择模型，或手动输入模型 ID");
    fetchModels_ = button("↻ 获取", "fetchModels");
    modelRow->addWidget(availableModels_, 1);
    modelRow->addWidget(fetchModels_);
    apiForm->addRow("模型", modelRow);
    apiLayout->addLayout(apiForm);
    customStatus_ = label("填写连接信息后自动获取模型；也可以手动填写。", {}, true);
    customStatus_->setObjectName("customStatus");
    customStatus_->setWordWrap(true);
    apiLayout->addWidget(customStatus_);
    auto *keyHint = label("密钥保存在后端，读取时不会回显。连接地址和协议不变时，留空可沿用已保存密钥。", {}, true);
    keyHint->setWordWrap(true);
    apiLayout->addWidget(keyHint);
    apiLayout->addStretch();
    auto *actions = new QHBoxLayout;
    clearCustom_ = button("删除配置", "clearCustom");
    clearCustom_->setProperty("danger", true);
    saveCustom_ = button("保存并使用", "saveCustom", true);
    actions->addWidget(clearCustom_);
    actions->addStretch();
    actions->addWidget(saveCustom_);
    apiLayout->addLayout(actions);
    auto *settingsScroll = new QScrollArea;
    settingsScroll->setObjectName("settingsScroll");
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    settingsScroll->setWidget(apiSection);
    formLayout->addWidget(settingsScroll);
    layout->addWidget(settingsForm_, 1);
    auto *footer = new QHBoxLayout;
    footer->addWidget(label("设置同步到当前账号的所有会话", {}, true));
    footer->addStretch();
    refreshModel_ = button("刷新配置", "refreshModel");
    footer->addWidget(refreshModel_);
    layout->addLayout(footer);

    modelQueryTimer_ = new QTimer(this);
    modelQueryTimer_->setSingleShot(true);
    modelQueryTimer_->setInterval(900);
    connect(modelQueryTimer_, &QTimer::timeout, this, [this] { fetchModels(false); });
    connect(customUrl_, &QLineEdit::textEdited, this, [this] { invalidateModels(); });
    connect(customKey_, &QLineEdit::textEdited, this, [this] { invalidateModels(); });
    connect(protocol_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { invalidateModels(); });
    connect(fetchModels_, &QPushButton::clicked, this, [this] { fetchModels(); });
    connect(close, &QPushButton::clicked, settings_, &QDialog::reject);
    connect(settings_, &QDialog::finished, this, [this] {
        customKey_->clear();
        modelQueryTimer_->stop();
        ++modelsSequence_;
        fetchModels_->setEnabled(true);
    });
    connect(refreshModel_, &QPushButton::clicked, this, [this] { loadModel(); loadCustom(); });
    auto finishSettings = [this] {
        settingsBusy_ = false;
        settingsForm_->setEnabled(true);
        refreshModel_->setEnabled(true);
        fetchModels_->setEnabled(true);
    };
    connect(saveCustom_, &QPushButton::clicked, this, [this, finishSettings] {
        if (customName_->text().trimmed().isEmpty()) { customStatus_->setText("请选择模型或输入模型 ID"); return; }
        settingsBusy_ = true;
        modelQueryTimer_->stop();
        ++modelsSequence_;
        settingsForm_->setEnabled(false);
        refreshModel_->setEnabled(false);
        request("/model/custom", QJsonObject{{"baseUrl", customUrl_->text().trimmed()},
            {"protocol", protocol_->currentData().toString()},
            {"model", customName_->text().trimmed()}, {"apiKey", customKey_->text()}},
            [this](const QJsonObject &result) {
                customKey_->clear();
                setSavedKey(true);
                ++modelSequence_;
                renderModel(result.value("model").toString());
                customStatus_->setText("已保存 API 连接");
                setNotice("API 连接已保存并启用");
            }, Method::Post, true, finishSettings, [this](const QString &error) { customStatus_->setText(error); });
    });
    connect(clearCustom_, &QPushButton::clicked, this, [this, finishSettings] {
        settingsBusy_ = true;
        modelQueryTimer_->stop();
        ++modelsSequence_;
        settingsForm_->setEnabled(false);
        refreshModel_->setEnabled(false);
        request("/model/custom/clear", {}, [this](const QJsonObject &) {
            customUrl_->clear(); availableModels_->clear(); customKey_->clear();
            setSavedKey(false);
            customStatus_->setText("尚未配置 API，当前使用模拟模式");
            ++modelSequence_;
            renderModel({});
            setNotice("API 连接已删除，已切换到模拟模式");
        }, Method::Post, false, finishSettings);
    });
}

void ChatWindow::invalidateModels() {
    ++modelsSequence_;
    const QString current = customName_->text();
    availableModels_->clear();
    availableModels_->setEditText(current);
    fetchModels_->setEnabled(true);
    customStatus_->setText("连接信息已修改，正在等待获取模型列表…");
    if (settings_->isVisible() && !settingsBusy_) modelQueryTimer_->start();
}

void ChatWindow::fetchModels(bool explicitRequest) {
    if (!settings_->isVisible() || settingsBusy_ || !customUrl_->isEnabled()) return;
    if (!customUrl_->text().trimmed().startsWith("https://") || (customKey_->text().isEmpty() && !hasSavedKey_)) {
        if (explicitRequest) customStatus_->setText("请先填写 HTTPS Base URL 和 API Key。");
        return;
    }
    modelQueryTimer_->stop();
    const int sequence = ++modelsSequence_;
    fetchModels_->setEnabled(false);
    customStatus_->setText("正在获取模型列表…");
    request("/model/models", QJsonObject{{"baseUrl", customUrl_->text().trimmed()},
        {"protocol", protocol_->currentData().toString()}, {"apiKey", customKey_->text()}},
        [this, sequence](const QJsonObject &result) {
            if (sequence != modelsSequence_) return;
            const QString previous = customName_->text();
            availableModels_->clear();
            const auto models = result.value("models").toArray();
            for (const auto &value : models) {
                const auto model = value.toObject();
                availableModels_->addItem(model.value("id").toString());
                availableModels_->setItemData(availableModels_->count() - 1, model.value("name").toString(), Qt::ToolTipRole);
            }
            if (!previous.isEmpty()) availableModels_->setEditText(previous);
            customStatus_->setText(models.isEmpty() ? "服务未返回模型，可以手动填写模型 ID。"
                : QString("已获取 %1 个模型，请选择支持对话的模型。").arg(models.size()));
        }, Method::Post, true,
        [this, sequence] { if (sequence == modelsSequence_) fetchModels_->setEnabled(true); },
        [this, sequence](const QString &error) { if (sequence == modelsSequence_) customStatus_->setText(error); });
}

bool ChatWindow::eventFilter(QObject *watched, QEvent *event) {
    if (sessions_ && watched == sessions_->viewport() &&
        (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease) &&
        static_cast<QMouseEvent *>(event)->button() == Qt::RightButton) return true;
    if (watched == question_ && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !(key->modifiers() & Qt::ShiftModifier)) {
            sendQuestion();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void ChatWindow::setNotice(const QString &message) {
    notice_->setText(message);
    notice_->setVisible(!message.isEmpty());
    settingsNotice_->setText(message);
    settingsNotice_->setVisible(!message.isEmpty());
}

void ChatWindow::request(const QString &path, const QJsonObject &body, Callback callback,
                         Method method, bool silent, std::function<void()> finished,
                         std::function<void(const QString &)> failedCallback) {
    QNetworkRequest networkRequest(serverUrl_.resolved(QUrl(path)));
    QNetworkReply *reply;
    if (method == Method::Post) {
        networkRequest.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        reply = network_.post(networkRequest, QJsonDocument(body).toJson(QJsonDocument::Compact));
    } else if (method == Method::Delete) {
        reply = network_.deleteResource(networkRequest);
    } else {
        reply = network_.get(networkRequest);
    }
    const int generation = generation_;
    connect(reply, &QNetworkReply::finished, this, [this, reply, callback, generation, silent, finished, failedCallback] {
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto document = QJsonDocument::fromJson(reply->readAll());
        const auto error = reply->errorString();
        const bool failed = reply->error() != QNetworkReply::NoError || !document.isObject();
        reply->deleteLater();
        if (generation != generation_) return;
        if (finished) finished();
        if (failed) {
            if (status == 401 && pages_->currentIndex() == 1) {
                showLogin();
                setNotice("登录已过期，请重新登录");
            } else if (failedCallback) {
                failedCallback(document.object().value("error").toString(error));
            } else if (!silent) {
                setNotice(document.object().value("error").toString(error));
            }
            return;
        }
        callback(document.object());
    });
}

void ChatWindow::authenticate(bool registration) {
    if (!login_->isEnabled()) return;
    if (username_->text().isEmpty() || password_->text().isEmpty()) {
        setNotice("请填写用户名和密码");
        return;
    }
    setNotice({});
    login_->setEnabled(false);
    register_->setEnabled(false);
    request(registration ? "/register" : "/login",
        QJsonObject{{"username", username_->text()}, {"password", password_->text()}},
        [this, registration](const QJsonObject &) {
            if (registration) { setNotice("注册成功，现在可以登录"); return; }
            request("/auth/me", {}, [this](const QJsonObject &user) {
                ++generation_;
                password_->clear();
                const QString username = user.value("username").toString();
                userLabel_->setText(userLabel_->fontMetrics().elidedText(username, Qt::ElideRight, 110));
                userLabel_->setToolTip(username);
                pages_->setCurrentIndex(1);
                setNotice({});
                loadSessions(sessionPage_);
                loadModel();
                question_->setFocus();
            }, Method::Get);
        }, Method::Post, false, [this] { login_->setEnabled(true); register_->setEnabled(true); });
}

void ChatWindow::showLogin() {
    ++generation_;
    ++sessionsSequence_;
    ++historySequence_;
    ++modelSequence_;
    ++customSequence_;
    ++modelsSequence_;
    setSavedKey(false);
    sessionsLoading_ = historyLoading_ = modelLoading_ = settingsBusy_ = false;
    deletingSession_ = false;
    settings_->reject();
    settingsForm_->setEnabled(true);
    refreshModel_->setEnabled(true);
    pages_->setCurrentIndex(0);
    password_->clear(); customKey_->clear(); customUrl_->clear(); availableModels_->clear();
    sessionPage_ = 1;
    previousPage_->hide();
    nextPage_->hide();
    sessions_->clear(); question_->clear();
    pendingQuestion_.clear();
    pendingAnswer_.clear();
    pendingSession_.clear();
    streamPaintTimer_->stop();
    selectCurrentSession();
    renderModel({});
    customStatus_->clear();
    setSending(false);
    setNotice({});
}

void ChatWindow::openSettings() {
    if (pages_->currentIndex() != 1) return;
    setNotice({});
    settings_->show();
    settings_->raise();
    settings_->activateWindow();
    if (!settingsBusy_) { loadModel(); loadCustom(); }
}

void ChatWindow::renderModel(const QString &model) {
    const QString display = model.isEmpty() ? QStringLiteral("模拟模式") : model;
    sidebarModel_->setText(display);
}

void ChatWindow::loadModel() {
    if (modelLoading_ || settingsBusy_) return;
    modelLoading_ = true;
    const int sequence = modelSequence_;
    request("/model/settings", {}, [this, sequence](const QJsonObject &result) {
        if (sequence != modelSequence_) return;
        renderModel(result.value("model").toString());
    }, Method::Get, true, [this] { modelLoading_ = false; });
}

void ChatWindow::loadCustom() {
    const int sequence = ++customSequence_;
    customUrl_->setEnabled(false);
    customName_->setEnabled(false);
    customKey_->setEnabled(false);
    protocol_->setEnabled(false);
    availableModels_->setEnabled(false);
    modelQueryTimer_->stop();
    ++modelsSequence_;
    saveCustom_->setEnabled(false);
    clearCustom_->setEnabled(false);
    request("/model/custom", {}, [this, sequence](const QJsonObject &result) {
        if (sequence != customSequence_) return;
        customUrl_->setText(result.value("baseUrl").toString());
        availableModels_->clear();
        customName_->setText(result.value("model").toString());
        const QSignalBlocker blocker(protocol_);
        protocol_->setCurrentIndex(qMax(0, protocol_->findData(result.value("protocol").toString("openai_chat_completions"))));
        setSavedKey(result.value("hasKey").toBool());
        customKey_->clear();
        customStatus_->setText(hasSavedKey_ ? "已保存 API 连接" : "尚未配置 API，当前使用模拟模式");
    }, Method::Get, true, [this, sequence] {
        if (sequence != customSequence_) return;
        customUrl_->setEnabled(true); customName_->setEnabled(true);
        customKey_->setEnabled(true); saveCustom_->setEnabled(true); clearCustom_->setEnabled(true);
        protocol_->setEnabled(true); availableModels_->setEnabled(true); fetchModels_->setEnabled(true);
        if (settings_->isVisible()) modelQueryTimer_->start();
    }, [this, sequence](const QString &error) {
        if (sequence != customSequence_) return;
        modelQueryTimer_->stop();
        customStatus_->setText("读取 API 配置失败：" + error);
    });
}

void ChatWindow::setSavedKey(bool saved) {
    hasSavedKey_ = saved;
    customKey_->setPlaceholderText(saved ? "已保存，同一地址和协议可留空" : "请输入 API Key");
}

QString ChatWindow::sessionId() const {
    const auto *item = sessions_->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString{};
}

QListWidgetItem *ChatWindow::addSessionItem(const QString &id, const QString &title) {
    auto *item = new QListWidgetItem(sessions_);
    item->setData(Qt::UserRole, id);
    item->setData(Qt::UserRole + 1, title);
    item->setSizeHint(QSize(180, 46));
    refreshSessionTitle(item);
    return item;
}

QListWidgetItem *ChatWindow::findSessionItem(const QString &id) const {
    for (int row = 0; row < sessions_->count(); ++row) {
        auto *item = sessions_->item(row);
        if (item->data(Qt::UserRole).toString() == id) return item;
    }
    return nullptr;
}

void ChatWindow::refreshSessionTitle(QListWidgetItem *item) {
    if (!item) return;
    const auto storedTitle = item->data(Qt::UserRole + 1).toString();
    const auto title = storedTitle.isEmpty() ? QStringLiteral("新对话") : storedTitle;
    item->setText("◌   " + title);
    item->setToolTip("<p>" + title.toHtmlEscaped() + "</p>");
}

void ChatWindow::updateSessionTitle(const QString &id, const QString &title) {
    auto *item = findSessionItem(id);
    if (!item || title.isEmpty() || item->data(Qt::UserRole + 1).toString() == title) return;
    ++sessionsSequence_;
    sessionsLoading_ = false;
    item->setData(Qt::UserRole + 1, title);
    refreshSessionTitle(item);
}

void ChatWindow::createSession(std::function<void(const QString &)> onCreated) {
    newSession_->setEnabled(false);
    send_->setEnabled(false);
    request("/chat/sessions", {}, [this, onCreated](const QJsonObject &result) {
        const QString id = result.value("sessionId").toString();
        if (id.isEmpty()) {
            setSending(false);
            setNotice("无法创建新对话");
            return;
        }
        ++sessionsSequence_;
        sessionsLoading_ = false;
        if (sessionPage_ != 1) sessions_->clear();
        sessionPage_ = 1;
        previousPage_->hide();
        nextPage_->hide();
        auto *item = findSessionItem(id);
        if (!item) item = addSessionItem(id, result.value("title").toString());
        sessions_->setCurrentItem(item);
        onCreated(id);
    }, Method::Post, false, [this] {
        newSession_->setEnabled(!sending_);
        send_->setEnabled(!sending_);
    }, [this](const QString &error) {
        setSending(false);
        setNotice(error);
    });
}

void ChatWindow::loadSessions(int page) {
    const int sequence = ++sessionsSequence_;
    sessionsLoading_ = true;
    const auto path = QString("/chat/sessions?sort=desc&page=%1&limit=50").arg(page);
    request(path, {}, [this, sequence, page](const QJsonObject &result) {
        if (sequence != sessionsSequence_) return;
        const QString previous = sessionId();
        const auto entries = result.value("sessions").toArray();
        if (entries.isEmpty() && page > 1) return loadSessions(page - 1);
        sessionPage_ = page;
        previousPage_->setVisible(page > 1);
        nextPage_->setVisible(result.value("hasMore").toBool());
        bool sameOrder = sessions_->count() == entries.size();
        for (int index = 0; sameOrder && index < entries.size(); ++index)
            sameOrder = sessions_->item(index)->data(Qt::UserRole) == entries.at(index).toObject().value("id").toString();
        if (sameOrder) {
            for (int index = 0; index < entries.size(); ++index) {
                auto *item = sessions_->item(index);
                const auto title = entries.at(index).toObject().value("title").toString();
                if (title.isEmpty() || item->data(Qt::UserRole + 1).toString() == title) continue;
                item->setData(Qt::UserRole + 1, title);
                refreshSessionTitle(item);
            }
            return;
        }
        {
            const QSignalBlocker blocker(sessions_);
            sessions_->clear();
            int selectedRow = -1;
            for (const auto &value : entries) {
                const auto session = value.toObject();
                const auto id = session.value("id").toString();
                addSessionItem(id, session.value("title").toString());
                if (id == previous) selectedRow = sessions_->count() - 1;
            }
            sessions_->setCurrentRow(selectedRow);
        }
        if (previous != sessionId()) selectCurrentSession();
    }, Method::Get, true, [this, sequence] { if (sequence == sessionsSequence_) sessionsLoading_ = false; });
}

void ChatWindow::loadHistory(bool silent, bool older) {
    const QString id = sessionId();
    if (id.isEmpty() || (sending_ && pendingSession_ == id)) return;
    const int sequence = ++historySequence_;
    const bool append = !older && !checkpoint_.isEmpty();
    QString path = "/chat/sessions/" + id + "/history?limit=50";
    if (older) path += "&beforeId=" + QString::number(firstId_);
    else if (append) path += "&afterId=" + QString::number(lastId_) + "&checkpoint=" + checkpoint_;
    historyLoading_ = true;
    olderMessages_->setEnabled(false);
    request(path, {}, [this, id, sequence, append, older](const QJsonObject &result) {
        if (sequence != historySequence_ || id != sessionId() || (sending_ && pendingSession_ == id)) return;
        const auto messages = result.value("messages").toArray();
        const bool incremental = append && !result.value("reset").toBool();
        if (older) {
            if (messages.isEmpty()) { olderMessages_->hide(); return; }
            auto combined = messages;
            for (const auto& message : std::as_const(historyMessages_)) combined.append(message);
            historyMessages_ = std::move(combined);
            firstId_ = result.value("firstId").toInt();
        } else {
            lastId_ = result.value("lastId").toInt();
            checkpoint_ = result.value("checkpoint").toString();
            if (incremental) {
                if (messages.isEmpty()) return;
                if (!firstId_) firstId_ = result.value("firstId").toInt();
                for (const auto& message : messages) historyMessages_.append(message);
            } else {
                historyMessages_ = messages;
                firstId_ = result.value("firstId").toInt();
            }
        }
        olderMessages_->setVisible(firstId_ > 1);
        renderHistory(historyMessages_, older);
        if (incremental && result.value("hasMore").toBool()) loadHistory();
    }, Method::Get, silent, [this, sequence] {
        if (sequence != historySequence_) return;
        historyLoading_ = false;
        olderMessages_->setEnabled(true);
    });
}

void ChatWindow::selectCurrentSession() {
    ++historySequence_;
    historyLoading_ = false;
    firstId_ = lastId_ = 0;
    checkpoint_.clear();
    olderMessages_->hide();
    historyMessages_ = {};
    renderHistory(historyMessages_);
    loadHistory(false);
}

void ChatWindow::deleteSession(const QString &id) {
    if (id.isEmpty() || sending_ || deletingSession_) return;
    const int generation = generation_;
    if (QMessageBox::question(this, "删除对话", "删除这段对话及其消息？",
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes ||
        generation != generation_ || sending_) return;
    deletingSession_ = true;
    request("/chat/sessions/" + id, {}, [this, id](const QJsonObject &) {
        ++sessionsSequence_;
        sessionsLoading_ = false;
        const bool wasSelected = sessionId() == id;
        {
            const QSignalBlocker blocker(sessions_);
            for (int row = 0; row < sessions_->count(); ++row) {
                if (sessions_->item(row)->data(Qt::UserRole).toString() != id) continue;
                delete sessions_->takeItem(row);
                break;
            }
            if (wasSelected) sessions_->setCurrentRow(-1);
        }
        if (wasSelected) selectCurrentSession();
    }, Method::Delete, false, [this] {
        deletingSession_ = false;
    });
}

QWidget *ChatWindow::appendMessage(bool isUser, const QString &content) {
    auto *row = new QWidget;
    row->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto *rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    auto *bubble = new QWidget;
    auto *bubbleLayout = column(bubble, 0, 7);
    auto *role = label(isUser ? "你" : "✦  AI CHAT", "messageRole");
    bubbleLayout->addWidget(role, 0, isUser ? Qt::AlignRight : Qt::AlignLeft);
    auto *text = label({}, isUser ? "userMessage" : "assistantMessage");
    text->setWordWrap(true);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    text->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    writeMessage(text, isUser, content);
    bubbleLayout->addWidget(text);
    if (isUser) rowLayout->addSpacing(60);
    rowLayout->addWidget(bubble, 1);
    if (!isUser) rowLayout->addSpacing(24);
    messageLayout_->addWidget(row);
    return row;
}

void ChatWindow::renderPendingReply() {
    const bool visible = sending_ && !pendingQuestion_.isEmpty() && pendingSession_ == sessionId();
    if (!visible) {
        delete pendingUser_;
        delete pendingAssistant_;
        pendingUser_ = pendingAssistant_ = nullptr;
    } else {
        if (!pendingUser_) {
            pendingUser_ = appendMessage(true, pendingQuestion_);
            pendingAssistant_ = appendMessage(false, {});
        }
        auto *assistant = pendingAssistant_->findChild<QLabel*>("assistantMessage");
        writeMessage(assistant, false, pendingAnswer_.isEmpty() ? QStringLiteral("等待回复…") : pendingAnswer_);
    }
    conversation_->setCurrentIndex(messageLayout_->count() == 0 ? 0 : 1);
}

void ChatWindow::renderHistory(const QJsonArray &messages, bool older) {
    const auto serialized = QJsonDocument(messages).toJson(QJsonDocument::Compact);
    if (renderedHistory_ == serialized) { renderPendingReply(); return; }
    auto *scroll = messages_->verticalScrollBar();
    const bool atBottom = !older && (renderedHistory_.isEmpty() || scroll->value() >= scroll->maximum() - 40);
    renderedHistory_ = serialized;
    followingLatest_ = atBottom;
    renderingHistory_ = true;
    const int previousScroll = scroll->value();
    const int previousMaximum = scroll->maximum();
    pendingUser_ = pendingAssistant_ = nullptr;
    while (auto *item = messageLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const auto &value : messages) {
        const auto message = value.toObject();
        appendMessage(message.value("role").toString() == "user", message.value("content").toString());
    }
    renderPendingReply();
    QTimer::singleShot(0, this, [this, atBottom, previousScroll, previousMaximum, older] {
        auto *bar = messages_->verticalScrollBar();
        bar->setValue(atBottom ? bar->maximum() : previousScroll + (older ? bar->maximum() - previousMaximum : 0));
        renderingHistory_ = false;
    });
}

void ChatWindow::setSending(bool sending) {
    sending_ = sending;
    send_->setEnabled(!sending);
    newSession_->setEnabled(!sending);
    send_->setText(sending ? "回复中…" : "发送   ↑");
    sidebarState_->setText(sending ? "● 回复中" : "● 准备就绪");
    if (!sending) {
        pendingSession_.clear();
        pendingQuestion_.clear();
        pendingAnswer_.clear();
        streamPaintTimer_->stop();
        renderPendingReply();
    }
}

void ChatWindow::sendQuestion() {
    const QString question = question_->toPlainText();
    if (!send_->isEnabled() || deletingSession_ || question.trimmed().isEmpty()) return;
    const QString id = sessionId();
    setNotice({});
    pendingSession_ = id;
    pendingQuestion_ = question;
    setSending(true);
    renderPendingReply();
    if (id.isEmpty()) {
        createSession([this, question](const QString &createdId) {
            pendingSession_ = createdId;
            renderPendingReply();
            sendToSession(createdId, question);
        });
        return;
    }
    sendToSession(id, question);
}

void ChatWindow::sendToSession(const QString &id, const QString &question) {
    struct StreamResult {
        QByteArray buffer;
        QString answer;
        QString error;
        QString title;
        bool done = false;
    };
    QNetworkRequest request(serverUrl_.resolved(QUrl("/chat/stream")));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    const QJsonDocument payload(QJsonObject{{"sessionId", id}, {"question", question}});
    auto *reply = network_.post(request, payload.toJson(QJsonDocument::Compact));
    const int generation = generation_;
    const auto result = std::make_shared<StreamResult>();
    const auto receive = [this, reply, generation, result, id] {
        if (generation != generation_ || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return;
        result->buffer += reply->readAll();
        int newline;
        while (!result->done && result->error.isEmpty() && (newline = result->buffer.indexOf('\n')) >= 0) {
            const auto line = result->buffer.left(newline);
            result->buffer.remove(0, newline + 1);
            const auto event = QJsonDocument::fromJson(line).object();
            const auto type = event.value("type").toString();
            if (type == "delta" && event.value("text").isString()) {
                updateSessionTitle(id, event.value("title").toString());
                const auto text = event.value("text").toString();
                if (text.isEmpty()) continue;
                pendingAnswer_ += text;
                if (!streamPaintTimer_->isActive()) streamPaintTimer_->start();
            } else if (type == "done" && event.value("answer").isString()) {
                result->answer = event.value("answer").toString();
                result->title = event.value("title").toString();
                result->done = true;
            } else {
                result->error = event.value("error").toString("回复中断，请重试");
            }
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, receive);
    connect(reply, &QNetworkReply::finished, this, [this, reply, result, receive, generation, id, question] {
        reply->deleteLater();
        if (generation != generation_) return;
        receive();
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 401) {
            showLogin();
            setNotice("登录已过期，请重新登录");
            return;
        }
        if (status != 200) {
            result->error = QJsonDocument::fromJson(reply->readAll()).object()
                .value("error").toString(reply->errorString());
        }
        if (result->done) updateSessionTitle(id, result->title);
        setSending(false);
        if (!result->done) {
            setNotice(result->error.isEmpty() ? QStringLiteral("回复中断，请重试") : result->error);
            return;
        }
        if (question_->toPlainText() == question) question_->clear();
        if (sessionId() == id) {
            auto messages = historyMessages_;
            messages.append(QJsonObject{{"role", "user"}, {"content", question}});
            messages.append(QJsonObject{{"role", "assistant"}, {"content", result->answer}});
            renderHistory(messages);
            loadHistory(false);
        }
        question_->setFocus();
    });
}
