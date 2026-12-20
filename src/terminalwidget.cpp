#include "terminalwidget.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QEvent>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTimer>

#include <algorithm>
#include <array>

namespace {

// sgnano 実機（src/video/text.c の PC-98 アナログ 16 色パレット）に準拠
const QColor kDefaultBg(0x00, 0x00, 0x00);
const QColor kDefaultFg(0xFF, 0xFF, 0xFF);
const QColor kSelectionBg(0x2D, 0x5A, 0x88);
const QColor kCursorColor(0xFF, 0xFF, 0xFF);

// ANSI 0..15（0..7 は 0/7 暗側、8 は暗白 #777777、9..15 は 0/15 明側）
const QColor kAnsi16[16] = {
    QColor(0x00, 0x00, 0x00), // 0 Black
    QColor(0x77, 0x00, 0x00), // 1 Red
    QColor(0x00, 0x77, 0x00), // 2 Green
    QColor(0x77, 0x77, 0x00), // 3 Yellow
    QColor(0x00, 0x00, 0x77), // 4 Blue
    QColor(0x77, 0x00, 0x77), // 5 Magenta
    QColor(0x00, 0x77, 0x77), // 6 Cyan
    QColor(0x77, 0x77, 0x77), // 7 White (Gray)
    QColor(0x77, 0x77, 0x77), // 8 Bright Black (実機 sh_term.c と同じ暗白)
    QColor(0xFF, 0x00, 0x00), // 9 Bright Red
    QColor(0x00, 0xFF, 0x00), // 10 Bright Green
    QColor(0xFF, 0xFF, 0x00), // 11 Bright Yellow
    QColor(0x00, 0x00, 0xFF), // 12 Bright Blue
    QColor(0xFF, 0x00, 0xFF), // 13 Bright Magenta
    QColor(0x00, 0xFF, 0xFF), // 14 Bright Cyan
    QColor(0xFF, 0xFF, 0xFF), // 15 Bright White
};

QColor indexed256Color(uint8_t idx)
{
    if (idx < 16)
        return kAnsi16[idx];
    if (idx < 232) {
        const int n = idx - 16;
        const int r = (n / 36) % 6;
        const int g = (n / 6) % 6;
        const int b = n % 6;
        auto level = [](int v) { return v == 0 ? 0 : 55 + v * 40; };
        return QColor(level(r), level(g), level(b));
    }
    const int gray = 8 + (idx - 232) * 10;
    return QColor(gray, gray, gray);
}

void fillRectRgb32(QImage &img, int x, int y, int w, int h, QRgb rgb)
{
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(img.width(), x + w);
    const int y1 = std::min(img.height(), y + h);
    if (x0 >= x1 || y0 >= y1)
        return;

    for (int row = y0; row < y1; ++row) {
        auto *scan = reinterpret_cast<QRgb *>(img.scanLine(row));
        std::fill(scan + x0, scan + x1, rgb);
    }
}

uint16_t rev16(uint16_t x)
{
    x = uint16_t(((x & 0x5555u) << 1) | ((x >> 1) & 0x5555u));
    x = uint16_t(((x & 0x3333u) << 2) | ((x >> 2) & 0x3333u));
    x = uint16_t(((x & 0x0F0Fu) << 4) | ((x >> 4) & 0x0F0Fu));
    return uint16_t((x << 8) | (x >> 8));
}

// 実機 src/video/text.c の rotate16() と同一
void rotate16(std::array<uint16_t, 16> &rows, unsigned rot)
{
    std::array<uint16_t, 16> t = {};
    if (rot == 2u) {
        for (unsigned y = 0; y < 16u; ++y)
            t[y] = rev16(rows[15u - y]);
    } else {
        for (unsigned y = 0; y < 16u; ++y) {
            for (unsigned x = 0; x < 16u; ++x) {
                const unsigned sx = (rot == 1u) ? y : (15u - y);
                const unsigned sy = (rot == 1u) ? (15u - x) : x;
                if (rows[sy] & (0x8000u >> sx))
                    t[y] |= uint16_t(0x8000u >> x);
            }
        }
    }
    rows = t;
}

} // namespace

TerminalWidget::TerminalWidget(QWidget *parent)
    : QAbstractScrollArea(parent)
    , m_buffer(80, 24, 4000)
{
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
    viewport()->setAutoFillBackground(false);

    // 既定の EmbFont16 バイナリを自動探索して読み込む
    const QString defaultFont = EmbFont16Loader::findDefaultFontPath(QCoreApplication::applicationDirPath());
    if (!defaultFont.isEmpty())
        m_embFont.load(defaultFont);

    m_fallbackFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    m_fallbackFont.setStyleHint(QFont::Monospace);
    updateMetrics();

    // カーソルおよび SGR 5/6 (Blink) 用の 550ms 点滅タイマー
    m_blinkTimer = new QTimer(this);
    m_blinkTimer->setInterval(550);
    connect(m_blinkTimer, &QTimer::timeout, this, [this] {
        m_cursorBlinkOn = !m_cursorBlinkOn;
        viewport()->update();
    });
    m_blinkTimer->start();

    updateScrollBar(true);
}

bool TerminalWidget::loadEmbFont(const QString &filePath, QString *error)
{
    if (!m_embFont.load(filePath, error))
        return false;
    updateMetrics();
    syncBufferSize();
    viewport()->update();
    emit fontInfoChanged();
    return true;
}

void TerminalWidget::updateMetrics()
{
    m_cellWidth = 8 * m_fontScale;
    m_cellHeight = 16 * m_fontScale;

    m_fallbackFont.setPixelSize(std::max(10, m_cellHeight - 2));
    m_fallbackBoldFont = m_fallbackFont;
    m_fallbackBoldFont.setBold(true);
    m_fallbackAscent = QFontMetrics(m_fallbackFont).ascent();
}

void TerminalWidget::setFontScale(int scale)
{
    scale = std::clamp(scale, 1, 3);
    if (scale == m_fontScale)
        return;
    m_fontScale = scale;
    updateMetrics();
    syncBufferSize();
    viewport()->update();
    emit fontInfoChanged();
}

void TerminalWidget::feed(const QByteArray &data)
{
    if (data.isEmpty())
        return;

    QScrollBar *sb = verticalScrollBar();
    const bool atBottom = (sb->value() >= sb->maximum());

    m_buffer.feed(data);

    const QByteArray responses = m_buffer.takeResponses();
    if (!responses.isEmpty())
        emit inputGenerated(responses);

    updateScrollBar(atBottom);
    viewport()->update();
}

void TerminalWidget::clear()
{
    m_hasSelection = false;
    m_selecting = false;
    m_buffer.clearAll();
    updateScrollBar(true);
    viewport()->update();
}

void TerminalWidget::resetTerminal()
{
    m_hasSelection = false;
    m_selecting = false;
    m_buffer.reset();
    updateScrollBar(true);
    viewport()->update();
}

bool TerminalWidget::hasSelection() const
{
    return m_hasSelection;
}

void TerminalWidget::copySelection()
{
    if (!m_hasSelection)
        return;
    const QString text = m_buffer.textRange(m_selAnchor.line, m_selAnchor.col,
                                            m_selActive.line, m_selActive.col);
    if (!text.isEmpty())
        QApplication::clipboard()->setText(text);
}

void TerminalWidget::pasteClipboard()
{
    const QString text = QApplication::clipboard()->text();
    if (text.isEmpty())
        return;

    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    normalized.replace(QLatin1Char('\n'), m_sendCrlf ? QStringLiteral("\r\n") : QStringLiteral("\r"));

    verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    emit inputGenerated(normalized.toUtf8());
}

void TerminalWidget::syncBufferSize()
{
    const int availW = std::max(0, viewport()->width() - m_margin * 2);
    const int availH = std::max(0, viewport()->height() - m_margin * 2);
    const int newCols = std::max(20, availW / m_cellWidth);
    const int newRows = std::max(6, availH / m_cellHeight);

    if (newCols != m_buffer.cols() || newRows != m_buffer.rows()) {
        const bool atBottom = (verticalScrollBar()->value() >= verticalScrollBar()->maximum());
        m_buffer.resize(newCols, newRows);
        m_hasSelection = false;
        updateScrollBar(atBottom);
        emit terminalSizeChanged(m_buffer.cols(), m_buffer.rows());
    }
}

void TerminalWidget::updateScrollBar(bool followBottom)
{
    QScrollBar *sb = verticalScrollBar();
    const int maxVal = std::max(0, m_buffer.totalLines() - m_buffer.rows());
    sb->setRange(0, maxVal);
    sb->setPageStep(m_buffer.rows());
    sb->setSingleStep(1);
    if (followBottom || m_buffer.altScreenActive())
        sb->setValue(maxVal);
}

QColor TerminalWidget::resolveColor(const TerminalColor &c, bool isFg, bool bold) const
{
    if (c.kind == TerminalColor::Kind::Default)
        return isFg ? kDefaultFg : kDefaultBg;
    if (c.kind == TerminalColor::Kind::Rgb)
        return QColor(c.r, c.g, c.b);

    uint8_t idx = c.r;
    if (isFg && bold && idx < 8)
        idx = uint8_t(idx + 8);
    return indexed256Color(idx);
}

bool TerminalWidget::isCellSelected(int logicalLine, int col) const
{
    if (!m_hasSelection)
        return false;

    CellPos a = m_selAnchor;
    CellPos b = m_selActive;
    if (a.line > b.line || (a.line == b.line && a.col > b.col))
        std::swap(a, b);

    if (logicalLine < a.line || logicalLine > b.line)
        return false;
    if (a.line == b.line)
        return col >= a.col && col <= b.col;
    if (logicalLine == a.line)
        return col >= a.col;
    if (logicalLine == b.line)
        return col <= b.col;
    return true;
}

TerminalWidget::CellPos TerminalWidget::pointToCell(const QPoint &pos) const
{
    const int topLogical = verticalScrollBar()->value();
    const int row = std::clamp((pos.y() - m_margin) / m_cellHeight, 0, m_buffer.rows() - 1);
    const int col = std::clamp((pos.x() - m_margin) / m_cellWidth, 0, m_buffer.cols() - 1);
    const int line = std::clamp(topLogical + row, 0, std::max(0, m_buffer.totalLines() - 1));
    return { line, col };
}

void TerminalWidget::drawEmbGlyph(QImage &fb, int px, int py, const EmbFont16Loader::Glyph &glyph,
                                  QRgb fgRgb, uint32_t attrs,
                                  bool dh, bool dw, bool dhLower, bool dwRight) const
{
    // 実機 src/video/text.c の render_glyph() と同じ手順で 16 行ビットマップを組み立てる
    std::array<uint16_t, 16> rows = {};
    for (int gy = 0; gy < int(glyph.lineCount); ++gy) {
        const int r = int(glyph.startLine) + gy;
        if (r >= 0 && r < 16) {
            rows[size_t(r)] = uint16_t((uint16_t(glyph.bitmap[gy * 2]) << 8)
                                       | uint16_t(glyph.bitmap[gy * 2 + 1]));
        }
    }

    const bool half = glyph.isHalf;
    unsigned rot = (attrs & TerminalCell::RotMask) >> TerminalCell::RotShift;
    if (half) {
        if (rot == 1u)
            rot = 0u;
        if (rot == 3u)
            rot = 2u;
        if (rot == 2u) {
            std::array<uint16_t, 16> t = {};
            for (unsigned y = 0; y < 16u; ++y)
                t[y] = uint16_t(rev16(uint16_t(rows[15u - y] & 0xFF00u)) << 8);
            rows = t;
        }
    } else if (rot != 0u) {
        rotate16(rows, rot);
    }

    const uint16_t wmask = half ? 0xFF00u : 0xFFFFu;
    if (attrs & TerminalCell::Bold) {
        for (unsigned y = 0; y < 16u; ++y)
            rows[y] = uint16_t(rows[y] | (uint16_t((rows[y] & wmask) >> 1) & wmask));
    }

    if (attrs & TerminalCell::Italic) {
        // 上半分を 1 ドット右へ傾ける
        for (unsigned y = 0; y < 8u; ++y)
            rows[y] = uint16_t((rows[y] >> 1) & wmask);
    }

    const int scale = m_fontScale;
    const int imgW = fb.width();
    const int imgH = fb.height();
    const int glyphW = half ? 8 : 16;

    for (int y = 0; y < 16; ++y) {
        const int srcY = dh ? ((dhLower ? 8 : 0) + (y / 2)) : y;
        const uint16_t srcRow = rows[size_t(srcY)];
        const int dstY0 = py + y * scale;
        if (dstY0 >= imgH || dstY0 + scale <= 0)
            continue;

        for (int x = 0; x < glyphW; ++x) {
            const int srcX = dw ? (((dwRight ? glyphW : 0) + x) / 2) : x;
            if (!(srcRow & (0x8000u >> srcX)))
                continue;
            const int dstX0 = px + x * scale;
            if (dstX0 >= imgW || dstX0 + scale <= 0)
                continue;

            const int yStart = std::max(0, dstY0);
            const int yEnd = std::min(imgH, dstY0 + scale);
            const int xStart = std::max(0, dstX0);
            const int xEnd = std::min(imgW, dstX0 + scale);
            for (int sy = yStart; sy < yEnd; ++sy) {
                auto *scan = reinterpret_cast<QRgb *>(fb.scanLine(sy));
                for (int sx = xStart; sx < xEnd; ++sx)
                    scan[sx] = fgRgb;
            }
        }
    }
}

bool TerminalWidget::focusNextPrevChild(bool next)
{
    Q_UNUSED(next);
    // Tab / Shift+Tab で他のウィジェットへフォーカスが移るのを抑止し、端末（シェル補完等）へ渡す
    return false;
}

bool TerminalWidget::event(QEvent *event)
{
    if (event->type() == QEvent::ShortcutOverride) {
        auto *ke = static_cast<QKeyEvent *>(event);
        const Qt::KeyboardModifiers mods = ke->modifiers();
        const int key = ke->key();

        // タブ切替 (Ctrl+1/2) とログ表示 (Ctrl+Shift+L) 以外は端末入力を優先する
        const bool isTabSwitch = mods == Qt::ControlModifier
            && (key == Qt::Key_1 || key == Qt::Key_2);
        const bool isLogToggle = (mods == (Qt::ControlModifier | Qt::ShiftModifier))
            && key == Qt::Key_L;

        if (!isTabSwitch && !isLogToggle) {
            ke->accept();
            return true;
        }
    }
    return QAbstractScrollArea::event(event);
}

void TerminalWidget::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);

    const QSize vpSize = viewport()->size();
    if (vpSize.isEmpty())
        return;

    if (m_fb.size() != vpSize)
        m_fb = QImage(vpSize, QImage::Format_RGB32);

    const bool screenRev = m_buffer.screenReverse();
    const QRgb defaultBgRgb = (screenRev ? kDefaultFg : kDefaultBg).rgb();
    m_fb.fill(defaultBgRgb);

    struct FallbackChar {
        int x;
        int y;
        QChar ch;
        QColor fg;
        bool bold;
        bool italic;
    };
    QVector<FallbackChar> fallbacks;

    const int topLogical = verticalScrollBar()->value();
    const int total = m_buffer.totalLines();
    const int cols = m_buffer.cols();
    const int rows = m_buffer.rows();
    const int cursorLogical = (m_buffer.altScreenActive() ? 0 : m_buffer.scrollbackCount())
        + m_buffer.cursorRow();
    const bool useEmb = m_embFont.isLoaded();
    const int scale = m_fontScale;

    for (int r = 0; r < rows; ++r) {
        const int logicalLine = topLogical + r;
        if (logicalLine < 0 || logicalLine >= total)
            continue;

        const auto &line = m_buffer.lineAt(logicalLine);
        const TerminalLineAttr la = m_buffer.lineAttrAt(logicalLine);
        const bool lineDw = (la != TerminalLineAttr::Single);
        const bool lineDh = (la == TerminalLineAttr::DoubleHeightTop
                             || la == TerminalLineAttr::DoubleHeightBottom);
        const bool lineDhLower = (la == TerminalLineAttr::DoubleHeightBottom);
        const int y = m_margin + r * m_cellHeight;

        for (int c = 0; c < cols && c < int(line.size()); ++c) {
            const TerminalCell &cell = line[size_t(c)];
            if (cell.width == 0)
                continue;

            const int span = std::max(1, int(cell.width));
            // DECDHL/DECDWL 行属性のときは各セルを横 2 倍ピッチで描く
            const int drawCol = lineDw ? (c * 2) : c;
            if (drawCol >= cols)
                break;

            const int x = m_margin + drawCol * m_cellWidth;
            const int w = (lineDw ? (span * 2) : span) * m_cellWidth;

            const uint32_t attrs = cell.attrs;
            const bool bold = (attrs & TerminalCell::Bold) != 0;
            const bool dim = (attrs & TerminalCell::Dim) != 0;
            const bool italic = (attrs & TerminalCell::Italic) != 0;
            const bool blink = (attrs & TerminalCell::Blink) != 0;
            const bool invisible = (attrs & TerminalCell::Invisible) != 0;
            const bool reverse = ((attrs & TerminalCell::Reverse) != 0) != screenRev;
            const bool selected = isCellSelected(logicalLine, c);

            const bool dh = lineDh || ((attrs & TerminalCell::DoubleH) != 0);
            const bool dhLower = lineDh ? lineDhLower : ((attrs & TerminalCell::DhLower) != 0);
            const bool dw = lineDw || ((attrs & TerminalCell::DoubleW) != 0);
            const bool dwRight = !lineDw && ((attrs & TerminalCell::DwRight) != 0);

            QColor fg = resolveColor(cell.fg, true, bold);
            QColor bg = resolveColor(cell.bg, false, false);
            if (dim)
                fg = fg.darker(180);
            if (reverse)
                std::swap(fg, bg);
            if (selected) {
                bg = kSelectionBg;
                fg = Qt::white;
            }

            if (bg.rgb() != defaultBgRgb)
                fillRectRgb32(m_fb, x, y, w, m_cellHeight, bg.rgb());

            // Blink の消灯半周期または Invisible のときは前景を描かない
            const bool hideFg = invisible || (blink && !m_cursorBlinkOn);

            if (!hideFg && cell.ch != QLatin1Char(' ') && !cell.ch.isNull()) {
                EmbFont16Loader::Glyph glyph;
                if (useEmb && m_embFont.getGlyph(cell.ch.unicode(), &glyph)) {
                    if (lineDw) {
                        // DECDHL / DECDWL は 1 文字を左半分 + 右半分の 2 回に分けて描く
                        drawEmbGlyph(m_fb, x, y, glyph, fg.rgb(), attrs, dh, true, dhLower, false);
                        drawEmbGlyph(m_fb, x + span * m_cellWidth, y, glyph, fg.rgb(), attrs, dh, true, dhLower, true);
                    } else {
                        drawEmbGlyph(m_fb, x, y, glyph, fg.rgb(), attrs, dh, dw, dhLower, dwRight);
                    }
                } else {
                    fallbacks.append({ x, y, cell.ch, fg, bold, italic });
                }
            }

            // 実機 src/video/text.c と同じ 5 種の線（1 ドット幅 × scale、倍角は外周にのみ引く）
            if (!hideFg) {
                const bool lineOver = (!dh) || (!dhLower);
                const bool lineUnder = (!dh) || dhLower;
                const bool lineLeft = lineDw ? true : (!dw || !dwRight);
                const bool lineRight = lineDw ? true : (!dw || dwRight);

                if ((attrs & TerminalCell::Overline) && lineOver)
                    fillRectRgb32(m_fb, x, y, w, scale, fg.rgb());
                if (attrs & TerminalCell::Strike)
                    fillRectRgb32(m_fb, x, y + 8 * scale, w, scale, fg.rgb());
                if ((attrs & TerminalCell::Underline) && lineUnder)
                    fillRectRgb32(m_fb, x, y + 15 * scale, w, scale, fg.rgb());
                if ((attrs & TerminalCell::LeftLine) && lineLeft)
                    fillRectRgb32(m_fb, x, y, scale, m_cellHeight, fg.rgb());
                if ((attrs & TerminalCell::RightLine) && lineRight)
                    fillRectRgb32(m_fb, x + w - scale, y, scale, m_cellHeight, fg.rgb());
            }
        }

        // カーソル描画
        if (m_buffer.cursorVisible() && logicalLine == cursorLogical) {
            const int cx = m_margin + (lineDw ? m_buffer.cursorCol() * 2 : m_buffer.cursorCol()) * m_cellWidth;
            const QRgb curRgb = (screenRev ? kDefaultBg : kCursorColor).rgb();
            const QRgb invTextRgb = (screenRev ? kDefaultFg : kDefaultBg).rgb();
            if (hasFocus()) {
                if (m_cursorBlinkOn) {
                    fillRectRgb32(m_fb, cx, y, m_cellWidth, m_cellHeight, curRgb);
                    if (m_buffer.cursorCol() < int(line.size())) {
                        const TerminalCell &cell = line[size_t(m_buffer.cursorCol())];
                        if (cell.ch != QLatin1Char(' ') && cell.width != 0) {
                            EmbFont16Loader::Glyph glyph;
                            if (useEmb && m_embFont.getGlyph(cell.ch.unicode(), &glyph))
                                drawEmbGlyph(m_fb, cx, y, glyph, invTextRgb, 0, false, false, false, false);
                            else
                                fallbacks.append({ cx, y, cell.ch, QColor(invTextRgb), false, false });
                        }
                    }
                }
            } else {
                fillRectRgb32(m_fb, cx, y, m_cellWidth, 1, curRgb);
                fillRectRgb32(m_fb, cx, y + m_cellHeight - 1, m_cellWidth, 1, curRgb);
                fillRectRgb32(m_fb, cx, y, 1, m_cellHeight, curRgb);
                fillRectRgb32(m_fb, cx + m_cellWidth - 1, y, 1, m_cellHeight, curRgb);
            }
        }
    }

    QPainter painter(viewport());
    painter.drawImage(0, 0, m_fb);

    if (!fallbacks.isEmpty()) {
        for (const FallbackChar &fc : fallbacks) {
            QFont f = fc.bold ? m_fallbackBoldFont : m_fallbackFont;
            if (fc.italic)
                f.setItalic(true);
            painter.setFont(f);
            painter.setPen(fc.fg);
            painter.drawText(fc.x, fc.y + m_fallbackAscent + 1, QString(fc.ch));
        }
    }
}

void TerminalWidget::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    syncBufferSize();
    viewport()->update();
}

void TerminalWidget::keyPressEvent(QKeyEvent *event)
{
    const Qt::KeyboardModifiers mods = event->modifiers();
    const int key = event->key();

    if (mods == (Qt::ControlModifier | Qt::ShiftModifier)) {
        if (key == Qt::Key_C) {
            copySelection();
            event->accept();
            return;
        }
        if (key == Qt::Key_V) {
            pasteClipboard();
            event->accept();
            return;
        }
    }

    if (mods == Qt::ControlModifier) {
        if (key == Qt::Key_Plus || key == Qt::Key_Equal) {
            setFontScale(m_fontScale + 1);
            event->accept();
            return;
        }
        if (key == Qt::Key_Minus) {
            setFontScale(m_fontScale - 1);
            event->accept();
            return;
        }
        if (key == Qt::Key_0) {
            setFontScale(1);
            event->accept();
            return;
        }
    }

    if (mods == Qt::ShiftModifier) {
        if (key == Qt::Key_PageUp) {
            verticalScrollBar()->setValue(verticalScrollBar()->value() - m_buffer.rows());
            event->accept();
            return;
        }
        if (key == Qt::Key_PageDown) {
            verticalScrollBar()->setValue(verticalScrollBar()->value() + m_buffer.rows());
            event->accept();
            return;
        }
    }

    const QByteArray encoded = TerminalBuffer::encodeKey(
        key, mods, event->text(), m_buffer.appCursorKeys(), m_sendCrlf);

    if (encoded.isEmpty()) {
        QAbstractScrollArea::keyPressEvent(event);
        return;
    }

    m_cursorBlinkOn = true;
    m_blinkTimer->start();

    verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    emit inputGenerated(encoded);
    event->accept();
}

void TerminalWidget::inputMethodEvent(QInputMethodEvent *event)
{
    const QString commit = event->commitString();
    if (!commit.isEmpty()) {
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
        emit inputGenerated(commit.toUtf8());
    }
    event->accept();
}

void TerminalWidget::mousePressEvent(QMouseEvent *event)
{
    setFocus(Qt::MouseFocusReason);

    if (event->button() == Qt::LeftButton) {
        m_selecting = true;
        m_hasSelection = false;
        m_selAnchor = pointToCell(event->pos());
        m_selActive = m_selAnchor;
        viewport()->update();
        event->accept();
        return;
    }

    if (event->button() == Qt::MiddleButton) {
        pasteClipboard();
        event->accept();
        return;
    }

    QAbstractScrollArea::mousePressEvent(event);
}

void TerminalWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (m_selecting) {
        m_selActive = pointToCell(event->pos());
        m_hasSelection = (m_selActive.line != m_selAnchor.line || m_selActive.col != m_selAnchor.col);
        viewport()->update();
        event->accept();
        return;
    }
    QAbstractScrollArea::mouseMoveEvent(event);
}

void TerminalWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_selecting) {
        m_selecting = false;
        viewport()->update();
        event->accept();
        return;
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
}

void TerminalWidget::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    QAction *copyAct = menu.addAction(tr("コピー (Ctrl+Shift+C)"));
    copyAct->setEnabled(m_hasSelection);
    connect(copyAct, &QAction::triggered, this, &TerminalWidget::copySelection);

    QAction *pasteAct = menu.addAction(tr("貼り付け (Ctrl+Shift+V)"));
    pasteAct->setEnabled(!QApplication::clipboard()->text().isEmpty());
    connect(pasteAct, &QAction::triggered, this, &TerminalWidget::pasteClipboard);

    menu.addSeparator();
    QAction *clearAct = menu.addAction(tr("画面をクリア"));
    connect(clearAct, &QAction::triggered, this, &TerminalWidget::clear);

    menu.exec(event->globalPos());
}

void TerminalWidget::focusInEvent(QFocusEvent *event)
{
    m_cursorBlinkOn = true;
    m_blinkTimer->start();
    viewport()->update();
    QAbstractScrollArea::focusInEvent(event);
}

void TerminalWidget::focusOutEvent(QFocusEvent *event)
{
    // ブリンク文字 (SGR 5/6) のためタイマーは止めず、枠線カーソルへ切り替えるだけにする
    viewport()->update();
    QAbstractScrollArea::focusOutEvent(event);
}
