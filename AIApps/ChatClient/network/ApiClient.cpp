#include "ApiClient.h"

#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>

ApiClient::ApiClient(const QUrl &serverUrl) : serverUrl_(serverUrl) {}

void ApiClient::changeAccount(bool loggedIn) {
    loggedIn_ = loggedIn;
    ++generation_;
}

QNetworkReply *ApiClient::post(const QString &path, const QJsonObject &body) {
    QNetworkRequest request(serverUrl_.resolved(QUrl(path)));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    return network_.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
}

void ApiClient::request(const QString &path, const QJsonObject &body, Callback callback,
                        Method method, bool silent, std::function<void()> finished,
                        std::function<void(const QString &)> failed) {
    QNetworkReply *reply;
    if (method == Method::Post) {
        reply = post(path, body);
    } else {
        const QNetworkRequest request(serverUrl_.resolved(QUrl(path)));
        reply = method == Method::Delete ? network_.deleteResource(request) : network_.get(request);
    }

    const int generation = generation_;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation, callback, silent, finished, failed] {
        reply->deleteLater();
        // 退出或切换账号后，丢弃上一个账号发出的请求结果。
        if (generation != generation_) return;
        if (finished) finished();
        const auto document = QJsonDocument::fromJson(reply->readAll());
        if (reply->error() == QNetworkReply::NoError && document.isObject()) {
            callback(document.object());
            return;
        }
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto message = document.object().value("error").toString(reply->errorString());
        if (status == 401 && loggedIn_) emit sessionExpired();
        else if (failed) failed(message);
        else if (!silent) emit errorOccurred(message);
    });
}
