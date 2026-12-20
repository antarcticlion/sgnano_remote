#include "serialconsole.h"

#include "seriallink.h"
#include "terminalwidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>

SerialConsoleWidget::SerialConsoleWidget(QWidget *parent)
    : QWidget(parent)
    , m_link(new SerialLink(this))
{
    buildUi();

    connect(m_link, &SerialLink::opened, this, &SerialConsoleWidget::onOpened);
    connect(m_link, &SerialLink::closed, this, &SerialConsoleWidget::onClosed);
    connect(m_link, &SerialLink::dataReceived, this, &SerialConsoleWidget::onDataReceived);
    connect(m_link, &SerialLink::errorOccurred, this, &SerialConsoleWidget::onError);

    refreshPorts();
    loadSettings();
    setConnectedUi(false);
    updateCounters();
    updateFontLabel();
}

SerialConsoleWidget::~SerialConsoleWidget()
{
    saveSettings();
    disconnect(m_link, nullptr, this, nullptr);
    if (m_link->isOpen()) {
        // 終了時はフォアグラウンドのアプリだけ止めてバックグラウンドタスクは残す
        m_link->write(QByteArray("\x1d\x03", 2));
        QThread::msleep(30);
        m_link->close();
    }
}

void SerialConsoleWidget::buildUi()
{
    m_portCombo = new QComboBox(this);
    m_portCombo->setEditable(true);
    m_portCombo->setInsertPolicy(QComboBox::NoInsert);
    m_portCombo->setMinimumWidth(210);
    m_portCombo->setToolTip(tr("シリアルポート（既定 %1）").arg(SerialLink::defaultPort()));

    m_scanButton = new QToolButton(this);
    m_scanButton->setText(tr("再検索"));
    m_scanButton->setToolTip(tr("シリアルポートを探し直す"));

    m_baudCombo = new QComboBox(this);
    m_baudCombo->addItems(SerialLink::standardBaudRates());
    m_baudCombo->setToolTip(tr("sgnano / sgcore の既定は 921600 baud"));

    m_connectButton = new QPushButton(tr("接続"), this);
    m_connectButton->setDefault(false);

    auto *connectRow = new QHBoxLayout;
    connectRow->setContentsMargins(0, 0, 0, 0);
    connectRow->addWidget(new QLabel(tr("ポート:"), this));
    connectRow->addWidget(m_portCombo, 1);
    connectRow->addWidget(m_scanButton);
    connectRow->addSpacing(8);
    connectRow->addWidget(new QLabel(tr("速度:"), this));
    connectRow->addWidget(m_baudCombo);
    connectRow->addWidget(m_connectButton);

    m_ctrlCButton = new QPushButton(tr("Ctrl-C"), this);
    m_ctrlCButton->setToolTip(tr("割り込み (0x03) を送る"));
    m_ctrlCButton->setEnabled(false);

    m_ctrlZButton = new QPushButton(tr("Ctrl-Z"), this);
    m_ctrlZButton->setToolTip(tr("一時停止 (0x1A) を送る"));
    m_ctrlZButton->setEnabled(false);

    m_ctrlEscButton = new QPushButton(tr("Ctrl-["), this);
    m_ctrlEscButton->setToolTip(tr("デバッグログへ切替 (0x1B / ESC) を送る"));
    m_ctrlEscButton->setEnabled(false);

    m_ctrlBracketButton = new QPushButton(tr("Ctrl-]"), this);
    m_ctrlBracketButton->setToolTip(tr("シェルへ戻る (0x1D) を送る"));
    m_ctrlBracketButton->setEnabled(false);

    m_newlineCombo = new QComboBox(this);
    m_newlineCombo->addItem(QStringLiteral("CR"), false);
    m_newlineCombo->addItem(QStringLiteral("CRLF"), true);
    m_newlineCombo->setToolTip(tr("Enter キーで送る改行コード"));

    m_lfToCrlfCheck = new QCheckBox(tr("LF→CRLF"), this);
    m_lfToCrlfCheck->setToolTip(tr("受信した LF を自動的に CR+LF として扱う"));

    m_localEchoCheck = new QCheckBox(tr("ローカルエコー"), this);
    m_localEchoCheck->setToolTip(tr("送信した文字を端末にも表示する"));

    m_clearButton = new QPushButton(tr("画面クリア"), this);
    m_clearButton->setToolTip(tr("表示とスクロール履歴を消す"));

    m_resetButton = new QPushButton(tr("端末リセット"), this);
    m_resetButton->setToolTip(tr("VT220 状態を初期化する"));

    m_saveLogButton = new QPushButton(tr("ログ保存"), this);
    m_saveLogButton->setToolTip(tr("端末の表示内容と履歴をテキストファイルへ保存する"));

    m_scaleCombo = new QComboBox(this);
    m_scaleCombo->addItem(QStringLiteral("1x (8x16)"), 1);
    m_scaleCombo->addItem(QStringLiteral("2x (16x32)"), 2);
    m_scaleCombo->addItem(QStringLiteral("3x (24x48)"), 3);
    m_scaleCombo->setToolTip(tr("EmbFont16 の表示倍率（画面幅・高さはウィンドウサイズに合わせて自動追従）"));

    m_fontButton = new QToolButton(this);
    m_fontButton->setText(tr("フォント…"));
    m_fontButton->setToolTip(tr("EmbFont16 のバイナリファイル (.bin) を選ぶ"));

    auto *toolRow = new QHBoxLayout;
    toolRow->setContentsMargins(0, 0, 0, 0);
    toolRow->addWidget(m_ctrlCButton);
    toolRow->addWidget(m_ctrlZButton);
    toolRow->addWidget(m_ctrlEscButton);
    toolRow->addWidget(m_ctrlBracketButton);
    toolRow->addSpacing(10);
    toolRow->addWidget(new QLabel(tr("Enter:"), this));
    toolRow->addWidget(m_newlineCombo);
    toolRow->addWidget(m_lfToCrlfCheck);
    toolRow->addWidget(m_localEchoCheck);
    toolRow->addSpacing(8);
    toolRow->addWidget(m_scaleCombo);
    toolRow->addWidget(m_fontButton);
    toolRow->addStretch(1);
    toolRow->addWidget(m_clearButton);
    toolRow->addWidget(m_resetButton);
    toolRow->addWidget(m_saveLogButton);

    m_terminal = new TerminalWidget(this);

    m_statusLabel = new QLabel(tr("未接続"), this);
    m_fontLabel = new QLabel(this);
    m_fontLabel->setForegroundRole(QPalette::PlaceholderText);
    m_sizeLabel = new QLabel(QStringLiteral("%1x%2")
                                 .arg(m_terminal->terminalCols())
                                 .arg(m_terminal->terminalRows()),
                             this);
    m_sizeLabel->setForegroundRole(QPalette::PlaceholderText);
    m_countersLabel = new QLabel(this);
    m_countersLabel->setForegroundRole(QPalette::PlaceholderText);

    auto *hintLabel = new QLabel(tr("VT220 | Ctrl+Shift+C: コピー / Ctrl+Shift+V: 貼り付け / Ctrl+±: 倍率"), this);
    hintLabel->setForegroundRole(QPalette::PlaceholderText);

    auto *footerRow = new QHBoxLayout;
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->addWidget(m_statusLabel);
    footerRow->addSpacing(12);
    footerRow->addWidget(m_fontLabel);
    footerRow->addSpacing(12);
    footerRow->addWidget(m_sizeLabel);
    footerRow->addSpacing(12);
    footerRow->addWidget(m_countersLabel);
    footerRow->addStretch(1);
    footerRow->addWidget(hintLabel);

    auto *line = new QFrame(this);
    line->setFrameShape(QFrame::HLine);
    line->setFrameShadow(QFrame::Sunken);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 6);
    layout->setSpacing(6);
    layout->addLayout(connectRow);
    layout->addLayout(toolRow);
    layout->addWidget(line);
    layout->addWidget(m_terminal, 1);
    layout->addLayout(footerRow);

    connect(m_scanButton, &QToolButton::clicked, this, &SerialConsoleWidget::refreshPorts);
    connect(m_connectButton, &QPushButton::clicked, this, &SerialConsoleWidget::toggleConnection);
    connect(m_ctrlCButton, &QPushButton::clicked, this, [this] {
        sendControlByte('\x03', QStringLiteral("Ctrl-C"));
    });
    connect(m_ctrlZButton, &QPushButton::clicked, this, [this] {
        sendControlByte('\x1a', QStringLiteral("Ctrl-Z"));
    });
    connect(m_ctrlEscButton, &QPushButton::clicked, this, [this] {
        sendControlByte('\x1b', QStringLiteral("Ctrl-["));
    });
    connect(m_ctrlBracketButton, &QPushButton::clicked, this, [this] {
        sendControlByte('\x1d', QStringLiteral("Ctrl-]"));
    });
    connect(m_newlineCombo, &QComboBox::currentIndexChanged, this, [this](int idx) {
        m_terminal->setSendCrlf(m_newlineCombo->itemData(idx).toBool());
    });
    connect(m_lfToCrlfCheck, &QCheckBox::toggled, m_terminal, &TerminalWidget::setImplicitCrOnLf);
    connect(m_clearButton, &QPushButton::clicked, m_terminal, &TerminalWidget::clear);
    connect(m_resetButton, &QPushButton::clicked, m_terminal, &TerminalWidget::resetTerminal);
    connect(m_saveLogButton, &QPushButton::clicked, this, &SerialConsoleWidget::saveLogToFile);
    connect(m_scaleCombo, &QComboBox::currentIndexChanged, this, [this](int idx) {
        m_terminal->setFontScale(m_scaleCombo->itemData(idx).toInt());
    });
    connect(m_fontButton, &QToolButton::clicked, this, &SerialConsoleWidget::chooseEmbFontFile);

    connect(m_terminal, &TerminalWidget::inputGenerated, this, &SerialConsoleWidget::onTerminalInput);
    connect(m_terminal, &TerminalWidget::terminalSizeChanged, this, [this](int cols, int rows) {
        m_sizeLabel->setText(QStringLiteral("%1x%2").arg(cols).arg(rows));
    });
    connect(m_terminal, &TerminalWidget::fontInfoChanged, this, &SerialConsoleWidget::updateFontLabel);
}

void SerialConsoleWidget::loadSettings()
{
    QSettings settings;
    const QString port = settings.value(QStringLiteral("console/port")).toString().trimmed();
    if (!port.isEmpty())
        m_portCombo->setCurrentText(port);

    const QString baud = settings.value(QStringLiteral("console/baud"), QStringLiteral("921600")).toString();
    const int baudIdx = m_baudCombo->findText(baud);
    if (baudIdx >= 0)
        m_baudCombo->setCurrentIndex(baudIdx);

    const bool sendCrlf = settings.value(QStringLiteral("console/sendCrlf"), false).toBool();
    m_newlineCombo->setCurrentIndex(sendCrlf ? 1 : 0);
    m_terminal->setSendCrlf(sendCrlf);

    const bool lfToCrlf = settings.value(QStringLiteral("console/lfToCrlf"), false).toBool();
    m_lfToCrlfCheck->setChecked(lfToCrlf);
    m_terminal->setImplicitCrOnLf(lfToCrlf);

    const bool localEcho = settings.value(QStringLiteral("console/localEcho"), false).toBool();
    m_localEchoCheck->setChecked(localEcho);

    const QString customFont = settings.value(QStringLiteral("console/embFontPath")).toString().trimmed();
    if (!customFont.isEmpty())
        m_terminal->loadEmbFont(customFont);

    const int fontScale = settings.value(QStringLiteral("console/fontScale"), 1).toInt();
    m_terminal->setFontScale(fontScale);
    const int scaleIdx = m_scaleCombo->findData(m_terminal->fontScale());
    if (scaleIdx >= 0) {
        m_scaleCombo->blockSignals(true);
        m_scaleCombo->setCurrentIndex(scaleIdx);
        m_scaleCombo->blockSignals(false);
    }
}

void SerialConsoleWidget::saveSettings()
{
    QSettings settings;
    settings.setValue(QStringLiteral("console/port"), m_portCombo->currentText().trimmed());
    settings.setValue(QStringLiteral("console/baud"), m_baudCombo->currentText());
    settings.setValue(QStringLiteral("console/sendCrlf"), m_terminal->sendCrlf());
    settings.setValue(QStringLiteral("console/lfToCrlf"), m_terminal->implicitCrOnLf());
    settings.setValue(QStringLiteral("console/localEcho"), m_localEchoCheck->isChecked());
    settings.setValue(QStringLiteral("console/fontScale"), m_terminal->fontScale());
    if (m_terminal->hasEmbFont())
        settings.setValue(QStringLiteral("console/embFontPath"), m_terminal->embFontPath());
}

QString SerialConsoleWidget::currentPort() const
{
    return m_link->isOpen() ? m_link->portName() : m_portCombo->currentText().trimmed();
}

int SerialConsoleWidget::currentBaud() const
{
    bool ok = false;
    const int baud = m_baudCombo->currentText().toInt(&ok);
    return ok ? baud : 921600;
}

bool SerialConsoleWidget::isConnected() const
{
    return m_link->isOpen();
}

void SerialConsoleWidget::focusTerminal()
{
    m_terminal->setFocus();
}

void SerialConsoleWidget::refreshPorts()
{
    if (m_link->isOpen())
        return;

    const QString current = m_portCombo->currentText().trimmed();
    const QStringList ports = SerialLink::availablePorts();

    m_portCombo->blockSignals(true);
    m_portCombo->clear();
    m_portCombo->addItems(ports);
    if (!current.isEmpty())
        m_portCombo->setCurrentText(current);
    else if (m_portCombo->count() == 0)
        m_portCombo->setCurrentText(SerialLink::defaultPort());
    m_portCombo->blockSignals(false);

    if (m_portCombo->currentText().isEmpty())
        m_portCombo->setCurrentText(SerialLink::defaultPort());
}

void SerialConsoleWidget::disconnectConsole()
{
    if (!m_link->isOpen())
        return;

    // 切断前にフォアグラウンドアプリを終了させる（Ctrl-] でログ画面を抜けてから Ctrl-C）。
    // バックグラウンドのジョブ・タスクはそのまま残る。
    m_link->write(QByteArray("\x1d\x03", 2));
    QThread::msleep(30);
    m_link->close();
}

void SerialConsoleWidget::toggleConnection()
{
    if (m_link->isOpen()) {
        disconnectConsole();
        return;
    }

    const QString port = m_portCombo->currentText().trimmed();
    bool ok = false;
    const int baud = m_baudCombo->currentText().toInt(&ok);
    if (port.isEmpty() || !ok) {
        emit logMessage(tr("コンソール: 接続先またはボーレートが正しくありません"));
        return;
    }

    emit beforeConnectRequested(port);

    QString error;
    emit logMessage(tr("コンソール接続中: %1 @ %2").arg(port).arg(baud));
    if (!m_link->open(port, baud, &error)) {
        emit logMessage(tr("コンソール: %1").arg(error));
        m_statusLabel->setText(tr("接続失敗: %1").arg(error));
        setConnectedUi(false);
    }
}

void SerialConsoleWidget::onOpened(const QString &port, int baud)
{
    m_rxBytes = 0;
    m_txBytes = 0;
    updateCounters();
    m_statusLabel->setText(tr("接続済み: %1 @ %2 baud").arg(port).arg(baud));
    setConnectedUi(true);
    m_terminal->setFocus();

    const QString banner = tr("\r\n--- 接続しました: %1 @ %2 baud ---\r\n").arg(port).arg(baud);
    m_terminal->feed(banner.toUtf8());

    emit logMessage(tr("コンソールを開きました: %1 @ %2").arg(port).arg(baud));
    emit connectionStateChanged(true, QStringLiteral("%1 @ %2").arg(port).arg(baud));
}

void SerialConsoleWidget::onClosed()
{
    m_statusLabel->setText(tr("未接続"));
    setConnectedUi(false);
    m_terminal->feed(tr("\r\n--- 切断しました ---\r\n").toUtf8());

    emit logMessage(tr("コンソールを閉じました"));
    emit connectionStateChanged(false, tr("未接続"));
}

void SerialConsoleWidget::onDataReceived(const QByteArray &data)
{
    m_rxBytes += quint64(data.size());
    updateCounters();
    m_terminal->feed(data);
}

void SerialConsoleWidget::onError(const QString &message)
{
    emit logMessage(tr("コンソール: %1").arg(message));
}

void SerialConsoleWidget::onTerminalInput(const QByteArray &bytes)
{
    if (!m_link->isOpen() || bytes.isEmpty())
        return;

    const qint64 written = m_link->write(bytes);
    if (written > 0) {
        m_txBytes += quint64(written);
        updateCounters();
        if (m_localEchoCheck->isChecked()) {
            QByteArray echo = bytes;
            echo.replace("\r", "\r\n");
            m_terminal->feed(echo);
        }
    }
}

void SerialConsoleWidget::sendControlByte(char ch, const QString &label)
{
    if (!m_link->isOpen())
        return;

    const QByteArray data(1, ch);
    const qint64 written = m_link->write(data);
    if (written > 0) {
        m_txBytes += quint64(written);
        updateCounters();
        emit logMessage(tr("コンソール送信: %1").arg(label));
    }
    m_terminal->setFocus();
}

void SerialConsoleWidget::saveLogToFile()
{
    const QString defaultName = QStringLiteral("sgnano_console_%1.txt")
                                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")));
    const QString path = QFileDialog::getSaveFileName(
        this, tr("シリアルコンソールログを保存"), defaultName,
        tr("テキストファイル (*.txt);;すべてのファイル (*)"));
    if (path.isEmpty())
        return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QMessageBox::warning(this, tr("ログ保存"),
                             tr("ファイルを開けません: %1").arg(file.errorString()));
        return;
    }

    const QByteArray utf8 = m_terminal->plainText().toUtf8();
    file.write(utf8);
    file.write("\n");
    file.close();
    emit logMessage(tr("コンソールログを保存しました: %1").arg(path));
}

void SerialConsoleWidget::setConnectedUi(bool connected)
{
    m_portCombo->setEnabled(!connected);
    m_scanButton->setEnabled(!connected);
    m_baudCombo->setEnabled(!connected);
    m_connectButton->setText(connected ? tr("切断") : tr("接続"));
    m_ctrlCButton->setEnabled(connected);
    m_ctrlZButton->setEnabled(connected);
    m_ctrlEscButton->setEnabled(connected);
    m_ctrlBracketButton->setEnabled(connected);
}

void SerialConsoleWidget::updateCounters()
{
    const QLocale loc;
    m_countersLabel->setText(tr("受信 %1 / 送信 %2")
                                 .arg(loc.formattedDataSize(qint64(m_rxBytes)),
                                      loc.formattedDataSize(qint64(m_txBytes))));
}

void SerialConsoleWidget::updateFontLabel()
{
    const int scale = m_terminal->fontScale();
    const int scaleIdx = m_scaleCombo->findData(scale);
    if (scaleIdx >= 0 && m_scaleCombo->currentIndex() != scaleIdx) {
        m_scaleCombo->blockSignals(true);
        m_scaleCombo->setCurrentIndex(scaleIdx);
        m_scaleCombo->blockSignals(false);
    }

    if (m_terminal->hasEmbFont()) {
        m_fontLabel->setText(tr("EmbFont16 (%1x)").arg(scale));
        m_fontLabel->setToolTip(m_terminal->embFontPath());
    } else {
        m_fontLabel->setText(tr("フォールバック等幅 (%1x)").arg(scale));
        m_fontLabel->setToolTip(tr("EmbFont16*.bin が見つかりません。「フォント…」から選択できます"));
    }
}

void SerialConsoleWidget::chooseEmbFontFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("EmbFont16 バイナリを選択"), m_terminal->embFontPath(),
        tr("EmbFont16 バイナリ (*.bin);;すべてのファイル (*)"));
    if (path.isEmpty())
        return;

    QString error;
    if (!m_terminal->loadEmbFont(path, &error)) {
        QMessageBox::warning(this, tr("EmbFont16"), error);
        return;
    }
    emit logMessage(tr("EmbFont16 を読み込みました: %1").arg(path));
}
