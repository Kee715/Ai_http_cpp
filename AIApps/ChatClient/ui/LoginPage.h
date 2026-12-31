#pragma once

#include <QWidget>

class ApiClient;
class QLineEdit;
class QPushButton;

class LoginPage : public QWidget {
    Q_OBJECT
public:
    explicit LoginPage(ApiClient &api);
    void reset();

signals:
    void loggedIn(const QString &username);
    void notice(const QString &message);

private:
    void authenticate(bool registration);

    ApiClient &api_;
    QLineEdit *username_;
    QLineEdit *password_;
    QPushButton *login_;
    QPushButton *register_;
};
