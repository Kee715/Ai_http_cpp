#pragma once

#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace widgets {
inline QLabel *label(const QString &text, const QString &name = {}, bool muted = false) {
    auto *widget = new QLabel(text);
    widget->setTextFormat(Qt::PlainText);
    widget->setObjectName(name);
    widget->setProperty("muted", muted);
    return widget;
}

inline QPushButton *button(const QString &text, const QString &name = {}, bool primary = false) {
    auto *widget = new QPushButton(text);
    widget->setObjectName(name);
    widget->setProperty("primary", primary);
    widget->setCursor(Qt::PointingHandCursor);
    return widget;
}

inline QVBoxLayout *column(QWidget *widget, int margin = 0, int spacing = 12) {
    auto *layout = new QVBoxLayout(widget);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(spacing);
    return layout;
}
}
