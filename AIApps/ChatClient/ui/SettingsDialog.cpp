#include "SettingsDialog.h"
#include "Widgets.h"
#include "network/ApiClient.h"

#include <QComboBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QLineEdit>
#include <QPainter>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTimer>

using namespace widgets;
using Method = ApiClient::Method;

namespace {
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
}

SettingsDialog::SettingsDialog(ApiClient &api, QWidget *parent) : QDialog(parent), api_(api) {
    setObjectName("settingsDialog");
    setWindowTitle("设置 · AI Chat");
    setWindowModality(Qt::WindowModal);
    resize(670, 620);
    setMinimumSize(540, 520);
    auto *layout = column(this, 22, 14);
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
    apiForm->addRow("基础地址（不含接口后缀）", customUrl_);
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
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(this, &QDialog::finished, this, [this] {
        customKey_->clear();
        modelQueryTimer_->stop();
        ++modelsSequence_;
        fetchModels_->setEnabled(true);
    });
    connect(refreshModel_, &QPushButton::clicked, this, [this] { loadModel(); loadCustom(); });
    connect(saveCustom_, &QPushButton::clicked, this, &SettingsDialog::saveConfig);
    connect(clearCustom_, &QPushButton::clicked, this, &SettingsDialog::clearConfig);
}

void SettingsDialog::setBusy(bool busy) {
    settingsBusy_ = busy;
    settingsForm_->setEnabled(!busy);
    refreshModel_->setEnabled(!busy);
    if (busy) {
        modelQueryTimer_->stop();
        ++modelsSequence_;
    } else {
        fetchModels_->setEnabled(true);
    }
}

void SettingsDialog::saveConfig() {
    if (customName_->text().trimmed().isEmpty()) {
        customStatus_->setText("请选择模型或输入模型 ID");
        return;
    }
    setBusy(true);
    api_.request("/model/custom", QJsonObject{{"baseUrl", customUrl_->text().trimmed()},
        {"protocol", protocol_->currentData().toString()},
        {"model", customName_->text().trimmed()}, {"apiKey", customKey_->text()}},
        [this](const QJsonObject &result) {
            customKey_->clear();
            setSavedKey(true);
            ++modelSequence_;
            emit modelChanged(result.value("model").toString());
            customStatus_->setText("已保存 API 连接");
            emit notice("API 连接已保存并启用");
        }, Method::Post, true, [this] { setBusy(false); },
        [this](const QString &error) { customStatus_->setText(error); });
}

void SettingsDialog::clearConfig() {
    setBusy(true);
    api_.request("/model/custom/clear", {}, [this](const QJsonObject &) {
        customUrl_->clear();
        availableModels_->clear();
        customKey_->clear();
        setSavedKey(false);
        customStatus_->setText("尚未配置 API，当前使用模拟模式");
        ++modelSequence_;
        emit modelChanged({});
        emit notice("API 连接已删除，已切换到模拟模式");
    }, Method::Post, false, [this] { setBusy(false); });
}

void SettingsDialog::setNotice(const QString &message) {
    settingsNotice_->setText(message);
    settingsNotice_->setVisible(!message.isEmpty());
}

void SettingsDialog::reset() {
    ++modelSequence_;
    ++customSequence_;
    ++modelsSequence_;
    modelLoading_ = false;
    reject();
    modelQueryTimer_->stop();
    setBusy(false);
    setSavedKey(false);
    customKey_->clear();
    customUrl_->clear();
    availableModels_->clear();
    customStatus_->clear();
    emit modelChanged({});
}

void SettingsDialog::openSettings() {
    emit notice({});
    show();
    raise();
    activateWindow();
    if (!settingsBusy_) {
        loadModel();
        loadCustom();
    }
}

void SettingsDialog::invalidateModels() {
    ++modelsSequence_;
    const QString current = customName_->text();
    availableModels_->clear();
    availableModels_->setEditText(current);
    fetchModels_->setEnabled(true);
    customStatus_->setText("连接信息已修改，正在等待获取模型列表…");
    if (isVisible() && !settingsBusy_) modelQueryTimer_->start();
}

void SettingsDialog::fetchModels(bool explicitRequest) {
    if (!isVisible() || settingsBusy_ || !customUrl_->isEnabled()) return;
    if (!customUrl_->text().trimmed().startsWith("https://") || (customKey_->text().isEmpty() && !hasSavedKey_)) {
        if (explicitRequest) customStatus_->setText("请先填写 HTTPS Base URL 和 API Key。");
        return;
    }
    modelQueryTimer_->stop();
    const int sequence = ++modelsSequence_;
    fetchModels_->setEnabled(false);
    customStatus_->setText("正在获取模型列表…");
    api_.request("/model/models", QJsonObject{{"baseUrl", customUrl_->text().trimmed()},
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

void SettingsDialog::loadModel() {
    if (modelLoading_ || settingsBusy_) return;
    modelLoading_ = true;
    const int sequence = modelSequence_;
    api_.request("/model/settings", {}, [this, sequence](const QJsonObject &result) {
        if (sequence != modelSequence_) return;
        emit modelChanged(result.value("model").toString());
    }, Method::Get, true, [this] { modelLoading_ = false; });
}

void SettingsDialog::loadCustom() {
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
    api_.request("/model/custom", {}, [this, sequence](const QJsonObject &result) {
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
        if (isVisible()) modelQueryTimer_->start();
    }, [this, sequence](const QString &error) {
        if (sequence != customSequence_) return;
        modelQueryTimer_->stop();
        customStatus_->setText("读取 API 配置失败：" + error);
    });
}

void SettingsDialog::setSavedKey(bool saved) {
    hasSavedKey_ = saved;
    customKey_->setPlaceholderText(saved ? "已保存，同一地址和协议可留空" : "请输入 API Key");
}
