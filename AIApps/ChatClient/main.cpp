#include "ChatWindow.h"

#include <QApplication>
#include <QFile>
#include <QFont>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setStyle("Fusion");
    QFont font = app.font();
    font.setPointSize(11);
    app.setFont(font);
    QFile stylesheet(":/client/style.qss");
    if (stylesheet.open(QIODevice::ReadOnly)) app.setStyleSheet(QString::fromUtf8(stylesheet.readAll()));
    ChatWindow window;
    window.show();
    return app.exec();
}
