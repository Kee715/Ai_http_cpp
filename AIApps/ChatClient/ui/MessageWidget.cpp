#include "MessageWidget.h"
#include "Widgets.h"

#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

namespace {
class MarkdownDocument : public QTextDocument {
protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }
};
}

MessageWidget::MessageWidget(bool isUser, const QString &content) : isUser_(isUser) {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto *rowLayout = new QHBoxLayout(this);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    auto *bubble = new QWidget;
    auto *bubbleLayout = widgets::column(bubble, 0, 7);
    auto *role = widgets::label(isUser ? "你" : "✦  AI CHAT", "messageRole");
    bubbleLayout->addWidget(role, 0, isUser ? Qt::AlignRight : Qt::AlignLeft);
    text_ = widgets::label({}, isUser ? "userMessage" : "assistantMessage");
    text_->setWordWrap(true);
    text_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    text_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    setContent(content);
    bubbleLayout->addWidget(text_);
    if (isUser) rowLayout->addSpacing(60);
    rowLayout->addWidget(bubble, 1);
    if (!isUser) rowLayout->addSpacing(24);
}

void MessageWidget::setContent(const QString &content) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    if (!isUser_) {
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
        text_->setTextFormat(Qt::RichText);
        text_->setText(document.toHtml());
        return;
    }
#endif
    text_->setTextFormat(Qt::PlainText);
    text_->setText(content);
}
