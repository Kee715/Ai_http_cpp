#pragma once

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QUrl>
#include <functional>

// 一个窗口共用同一个网络管理器，普通请求和流式请求共享登录 Cookie。
class ApiClient : public QObject {
    Q_OBJECT
public:
    explicit ApiClient(const QUrl &serverUrl);

    enum class Method { Get, Post, Delete };
    using Callback = std::function<void(const QJsonObject &)>;

    void request(const QString &path, const QJsonObject &body, Callback callback,
                 Method method = Method::Post, bool silent = false,
                 std::function<void()> finished = {},
                 std::function<void(const QString &)> failed = {});
    QNetworkReply *post(const QString &path, const QJsonObject &body);
    void changeAccount(bool loggedIn);
    int generation() const { return generation_; }

signals:
    void sessionExpired();
    void errorOccurred(const QString &message);

private:
    QNetworkAccessManager network_;
    QUrl serverUrl_;
    int generation_ = 0;
    bool loggedIn_ = false;
};
