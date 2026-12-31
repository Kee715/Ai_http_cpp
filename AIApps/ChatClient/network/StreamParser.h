#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>

// 每条回复独享一个解析器，跨多次读取保留未结束的行。
class StreamParser {
public:
    QList<QJsonObject> append(const QByteArray &bytes);

private:
    QByteArray buffer_;
};
