#pragma once

#include <QDialog>

class ApiClient;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(ApiClient &api, QWidget *parent);
    void openSettings();
    void loadModel();
    void setNotice(const QString &message);
    void reset();

signals:
    void modelChanged(const QString &model);
    void notice(const QString &message);

private:
    void loadCustom();
    void setSavedKey(bool saved);
    void fetchModels(bool explicitRequest = true);
    void invalidateModels();
    void setBusy(bool busy);
    void saveConfig();
    void clearConfig();

    ApiClient &api_;
    int modelSequence_ = 0;
    int customSequence_ = 0;
    int modelsSequence_ = 0;
    bool hasSavedKey_ = false;
    bool modelLoading_ = false;
    bool settingsBusy_ = false;
    QLabel *customStatus_;
    QLabel *settingsNotice_;
    QLineEdit *customUrl_;
    QLineEdit *customName_;
    QLineEdit *customKey_;
    QComboBox *protocol_;
    QComboBox *availableModels_;
    QTimer *modelQueryTimer_;
    QPushButton *saveCustom_;
    QPushButton *clearCustom_;
    QPushButton *refreshModel_;
    QPushButton *fetchModels_;
    QWidget *settingsForm_;
};
