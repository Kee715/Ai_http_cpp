#include "StreamParser.h"

#include <QJsonDocument>

QList<QJsonObject> StreamParser::append(const QByteArray &bytes) {
    buffer_ += bytes;
    QList<QJsonObject> events;
    int start = 0;
    int end;
    while ((end = buffer_.indexOf('\n', start)) >= 0) {
        if (end > start) {
            const auto line = buffer_.mid(start, end - start);
            events.append(QJsonDocument::fromJson(line).object());
        }
        start = end + 1;
    }
    buffer_.remove(0, start);
    return events;
}
