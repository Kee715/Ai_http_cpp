#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QMainWindow>
#include <QNetworkAccessManager>
#include <QUrl>
#include <functional>

class QComboBox;
class QDialog;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QTextEdit;
class QVBoxLayout;
class QTimer;

class ChatWindow : public QMainWindow {
public:
    explicit ChatWindow(const QUrl &serverUrl = QUrl("http://127.0.0.1:8080"));

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class Method { Get, Post, Delete };
    using Callback = std::function<void(const QJsonObject &)>;
    void buildLogin();
    void buildChat();
    void buildSettings();
    void request(const QString &path, const QJsonObject &body, Callback callback,
                 Method method = Method::Post, bool silent = false, std::function<void()> finished = {},
                 std::function<void(const QString &)> failed = {});
    void authenticate(bool registration);
    void showLogin();
    void openSettings();
    void renderModel(const QString &model);
    void loadModel();
    void loadCustom();
    void setSavedKey(bool saved);
    void fetchModels(bool explicitRequest = true);
    void invalidateModels();
    void loadSessions(int page);
    QListWidgetItem *addSessionItem(const QString &id, const QString &title);
    QListWidgetItem *findSessionItem(const QString &id) const;
    void refreshSessionTitle(QListWidgetItem *item);
    void updateSessionTitle(const QString &id, const QString &title);
    void createSession(std::function<void(const QString &)> onCreated);
    void loadHistory(bool silent = true, bool older = false);
    void renderHistory(const QJsonArray &messages, bool older = false);
    QWidget *appendMessage(bool isUser, const QString &content);
    void renderPendingReply();
    void selectCurrentSession();
    void deleteSession(const QString &id);
    void sendQuestion();
    void sendToSession(const QString &id, const QString &question);
    void setSending(bool sending);
    void setNotice(const QString &message);
    QString sessionId() const;

    QNetworkAccessManager network_;
    QUrl serverUrl_;
    int generation_ = 0;
    int sessionsSequence_ = 0;
    int historySequence_ = 0;
    int modelSequence_ = 0;
    int customSequence_ = 0;
    int modelsSequence_ = 0;
    bool hasSavedKey_ = false;
    bool sessionsLoading_ = false;
    bool historyLoading_ = false;
    bool modelLoading_ = false;
    bool sending_ = false;
    bool deletingSession_ = false;
    bool settingsBusy_ = false;
    bool followingLatest_ = true;
    bool renderingHistory_ = false;
    QByteArray renderedHistory_;
    QJsonArray historyMessages_;
    QString pendingSession_;
    QString pendingQuestion_;
    QString pendingAnswer_;
    int sessionPage_ = 1;
    int firstId_ = 0;
    int lastId_ = 0;
    QString checkpoint_;
    QPushButton *previousPage_ = nullptr;
    QPushButton *nextPage_ = nullptr;
    QPushButton *olderMessages_ = nullptr;
    QStackedWidget *pages_ = nullptr;
    QStackedWidget *conversation_ = nullptr;
    QDialog *settings_ = nullptr;
    QLabel *notice_ = nullptr;
    QLabel *userLabel_ = nullptr;
    QLabel *customStatus_ = nullptr;
    QLabel *settingsNotice_ = nullptr;
    QWidget *pendingUser_ = nullptr;
    QWidget *pendingAssistant_ = nullptr;
    QLabel *sidebarModel_ = nullptr;
    QLabel *sidebarState_ = nullptr;
    QLineEdit *username_ = nullptr;
    QLineEdit *password_ = nullptr;
    QLineEdit *customUrl_ = nullptr;
    QLineEdit *customName_ = nullptr;
    QLineEdit *customKey_ = nullptr;
    QTextEdit *question_ = nullptr;
    QComboBox *protocol_ = nullptr;
    QComboBox *availableModels_ = nullptr;
    QTimer *modelQueryTimer_ = nullptr;
    QTimer *streamPaintTimer_ = nullptr;
    QListWidget *sessions_ = nullptr;
    QScrollArea *messages_ = nullptr;
    QVBoxLayout *messageLayout_ = nullptr;
    QPushButton *send_ = nullptr;
    QPushButton *newSession_ = nullptr;
    QPushButton *login_ = nullptr;
    QPushButton *register_ = nullptr;
    QPushButton *saveCustom_ = nullptr;
    QPushButton *clearCustom_ = nullptr;
    QPushButton *refreshModel_ = nullptr;
    QPushButton *fetchModels_ = nullptr;
    QWidget *settingsForm_ = nullptr;
};
