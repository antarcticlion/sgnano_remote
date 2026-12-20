#pragma once

#include <QByteArray>
#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QToolButton;
class SerialLink;
class TerminalWidget;

// シリアルコンソールタブ本体。
// SerialLink と TerminalWidget をつなぎ、接続設定・制御キー送信・ログ保存を提供する。
class SerialConsoleWidget : public QWidget
{
    Q_OBJECT

public:
    explicit SerialConsoleWidget(QWidget *parent = nullptr);
    ~SerialConsoleWidget() override;

    QString currentPort() const;
    int currentBaud() const;
    bool isConnected() const;
    void focusTerminal();
    void saveSettings();

public slots:
    void refreshPorts();
    void toggleConnection();
    void disconnectConsole();

signals:
    void beforeConnectRequested(const QString &port);
    void connectionStateChanged(bool connected, const QString &description);
    void logMessage(const QString &message);

private slots:
    void onOpened(const QString &port, int baud);
    void onClosed();
    void onDataReceived(const QByteArray &data);
    void onError(const QString &message);
    void onTerminalInput(const QByteArray &bytes);
    void saveLogToFile();
    void chooseEmbFontFile();

private:
    void buildUi();
    void loadSettings();
    void setConnectedUi(bool connected);
    void updateCounters();
    void updateFontLabel();
    void sendControlByte(char ch, const QString &label);

    SerialLink *m_link = nullptr;
    TerminalWidget *m_terminal = nullptr;

    QComboBox *m_portCombo = nullptr;
    QToolButton *m_scanButton = nullptr;
    QComboBox *m_baudCombo = nullptr;
    QPushButton *m_connectButton = nullptr;

    QPushButton *m_ctrlCButton = nullptr;
    QPushButton *m_ctrlZButton = nullptr;
    QPushButton *m_ctrlEscButton = nullptr;
    QPushButton *m_ctrlBracketButton = nullptr;
    QComboBox *m_newlineCombo = nullptr;
    QCheckBox *m_lfToCrlfCheck = nullptr;
    QCheckBox *m_localEchoCheck = nullptr;
    QPushButton *m_clearButton = nullptr;
    QPushButton *m_resetButton = nullptr;
    QPushButton *m_saveLogButton = nullptr;
    QComboBox *m_scaleCombo = nullptr;
    QToolButton *m_fontButton = nullptr;

    QLabel *m_statusLabel = nullptr;
    QLabel *m_fontLabel = nullptr;
    QLabel *m_sizeLabel = nullptr;
    QLabel *m_countersLabel = nullptr;

    quint64 m_rxBytes = 0;
    quint64 m_txBytes = 0;
};
