#include "SessionList.h"
#include "chat/ChatManager.h"
#include "chat/SessionManager.h"

#include <QMouseEvent>
#include <QSignalBlocker>

SessionList::SessionList(SessionManager &sessions, const ChatManager &chat)
    : sessions_(sessions), chat_(chat) {
    setObjectName("sessions");
    setWordWrap(false);
    setTextElideMode(Qt::ElideRight);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setContextMenuPolicy(Qt::CustomContextMenu);
    viewport()->installEventFilter(this);
    connect(this, &QListWidget::currentRowChanged, this, [this] {
        const auto *entry = currentItem();
        sessions_.select(entry ? entry->data(Qt::UserRole).toString() : QString{});
    });
    connect(&sessions_, &SessionManager::listChanged, this, &SessionList::refresh);
    connect(&sessions_, &SessionManager::selectionChanged, this, &SessionList::selectCurrent);
}

bool SessionList::eventFilter(QObject *watched, QEvent *event) {
    // 右键打开菜单时保留原来的会话选择。
    if (watched == viewport() &&
        (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease) &&
        static_cast<QMouseEvent *>(event)->button() == Qt::RightButton) return true;
    return QListWidget::eventFilter(watched, event);
}

QListWidgetItem *SessionList::findEntry(const QString &id) const {
    for (int row = 0; row < count(); ++row) {
        if (item(row)->data(Qt::UserRole).toString() == id) return item(row);
    }
    return nullptr;
}

QString SessionList::title(const QString &id) const {
    const auto *entry = findEntry(id);
    return entry ? entry->text() : QString{};
}

void SessionList::refreshTitle(const QString &id) {
    if (auto *entry = findEntry(id)) renderTitle(entry);
}

void SessionList::renderTitle(QListWidgetItem *entry) {
    const auto storedTitle = entry->data(Qt::UserRole + 1).toString();
    const auto title = storedTitle.isEmpty() ? QStringLiteral("新对话") : storedTitle;
    const bool active = chat_.active(entry->data(Qt::UserRole).toString());
    entry->setText((active ? "●   " : "◌   ") + title);
    entry->setToolTip("<p>" + (active ? QStringLiteral("回复中 · ") : QString{}) + title.toHtmlEscaped() + "</p>");
}

void SessionList::selectCurrent() {
    const QSignalBlocker blocker(this);
    setCurrentItem(findEntry(sessions_.currentId()));
}

void SessionList::refresh() {
    const auto &entries = sessions_.entries();
    bool sameOrder = count() == entries.size();
    for (int i = 0; sameOrder && i < count(); ++i)
        sameOrder = item(i)->data(Qt::UserRole).toString() == entries.at(i).toObject().value("id").toString();

    // 轮询刷新时尽量复用原来的列表项，保留选中项和滚动位置。
    const QSignalBlocker blocker(this);
    if (!sameOrder) clear();
    for (int i = 0; i < entries.size(); ++i) {
        const auto session = entries.at(i).toObject();
        const auto title = session.value("title").toString();
        auto *entry = sameOrder ? item(i) : new QListWidgetItem(this);
        if (sameOrder && (title.isEmpty() || entry->data(Qt::UserRole + 1).toString() == title)) continue;
        entry->setData(Qt::UserRole, session.value("id").toString());
        entry->setData(Qt::UserRole + 1, title);
        entry->setSizeHint(QSize(180, 46));
        renderTitle(entry);
    }
    if (!sameOrder) selectCurrent();
}
