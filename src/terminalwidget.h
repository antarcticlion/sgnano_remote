#pragma once

#include "embfont16loader.h"
#include "terminalbuffer.h"

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QColor>
#include <QFont>
#include <QImage>
#include <QPoint>
#include <QString>

class QContextMenuEvent;
class QEvent;
class QFocusEvent;
class QInputMethodEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QTimer;

// TerminalBuffer (VT220) を EmbFont16 (8x16 / 16x16) でピクセル等倍描画し、
// ウィンドウサイズ基準の画面幅・画面高、キーボード入力、選択・コピー/貼り付けを扱う端末ウィジェット。
class TerminalWidget : public QAbstractScrollArea
{
    Q_OBJECT

public:
    explicit TerminalWidget(QWidget *parent = nullptr);

    bool loadEmbFont(const QString &filePath, QString *error = nullptr);
    bool hasEmbFont() const { return m_embFont.isLoaded(); }
    QString embFontName() const { return m_embFont.fontName(); }
    QString embFontPath() const { return m_embFont.loadedPath(); }

    void feed(const QByteArray &data);
    void clear();
    void resetTerminal();

    int terminalCols() const { return m_buffer.cols(); }
    int terminalRows() const { return m_buffer.rows(); }
    QString plainText() const { return m_buffer.plainText(); }

    void setSendCrlf(bool crlf) { m_sendCrlf = crlf; }
    bool sendCrlf() const { return m_sendCrlf; }

    void setImplicitCrOnLf(bool enabled) { m_buffer.setImplicitCrOnLf(enabled); }
    bool implicitCrOnLf() const { return m_buffer.implicitCrOnLf(); }

    void setFontScale(int scale);
    int fontScale() const { return m_fontScale; }

    bool hasSelection() const;

public slots:
    void copySelection();
    void pasteClipboard();

signals:
    void inputGenerated(const QByteArray &bytes);
    void terminalSizeChanged(int cols, int rows);
    void fontInfoChanged();

protected:
    bool event(QEvent *event) override;
    bool focusNextPrevChild(bool next) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

private:
    struct CellPos {
        int line = 0; // 論理行（0 = 最古スクロールバック）
        int col = 0;
    };

    void updateMetrics();
    void syncBufferSize();
    void updateScrollBar(bool followBottom);
    CellPos pointToCell(const QPoint &pos) const;
    bool isCellSelected(int logicalLine, int col) const;
    QColor resolveColor(const TerminalColor &c, bool isFg, bool bold) const;
    void drawEmbGlyph(QImage &fb, int px, int py, const EmbFont16Loader::Glyph &glyph,
                      QRgb fgRgb, uint32_t attrs, bool dh, bool dw, bool dhLower, bool dwRight) const;

    TerminalBuffer m_buffer;
    EmbFont16Loader m_embFont;
    QImage m_fb;

    // EmbFont16 が見つからない場合や未収録文字のフォールバック用
    QFont m_fallbackFont;
    QFont m_fallbackBoldFont;
    int m_fallbackAscent = 12;

    int m_fontScale = 1; // 1 = 8x16, 2 = 16x32, 3 = 24x48
    int m_cellWidth = 8;
    int m_cellHeight = 16;
    int m_margin = 4;

    bool m_sendCrlf = false;
    bool m_cursorBlinkOn = true;
    QTimer *m_blinkTimer = nullptr;

    bool m_selecting = false;
    bool m_hasSelection = false;
    CellPos m_selAnchor;
    CellPos m_selActive;
};
