#include "terminalbuffer.h"

#include <QStringList>

#include <algorithm>

namespace {

QVector<int> parseCsiParams(const QString &raw)
{
    QVector<int> out;
    if (raw.isEmpty())
        return out;

    const QStringList parts = raw.split(QLatin1Char(';'), Qt::KeepEmptyParts);
    out.reserve(parts.size());
    for (const QString &part : parts) {
        if (part.isEmpty()) {
            out.append(0);
            continue;
        }
        bool ok = false;
        const int v = part.toInt(&ok);
        out.append(ok ? v : 0);
    }
    return out;
}

int paramOrDefault(const QVector<int> &params, int index, int defVal)
{
    if (index < 0 || index >= params.size())
        return defVal;
    return params.at(index) <= 0 ? defVal : params.at(index);
}

bool isWideCodePoint(uint u)
{
    // 東アジア全角文字の代表的な範囲（日本語のひらがな・カタカナ・漢字・全角記号・罫線）
    if (u >= 0x1100 && u <= 0x115F)
        return true;
    if (u == 0x2329 || u == 0x232A)
        return true;
    if (u >= 0x2E80 && u <= 0x303E)
        return true;
    if (u >= 0x3041 && u <= 0x33FF)
        return true;
    if (u >= 0x3400 && u <= 0x4DBF)
        return true;
    if (u >= 0x4E00 && u <= 0xA4CF)
        return true;
    if (u >= 0xAC00 && u <= 0xD7A3)
        return true;
    if (u >= 0xF900 && u <= 0xFAFF)
        return true;
    if (u >= 0xFE10 && u <= 0xFE19)
        return true;
    if (u >= 0xFE30 && u <= 0xFE6F)
        return true;
    if (u >= 0xFF01 && u <= 0xFF60)
        return true;
    if (u >= 0xFFE0 && u <= 0xFFE6)
        return true;
    return false;
}

// DEC Special Graphics (ESC ( 0 / ESC ) 0) → Unicode 罫線・記号
QChar mapDecSpecialGraphics(QChar ch)
{
    switch (ch.unicode()) {
    case '`': return QChar(0x25C6); // ◆
    case 'a': return QChar(0x2592); // ▒
    case 'f': return QChar(0x00B0); // °
    case 'g': return QChar(0x00B1); // ±
    case 'j': return QChar(0x2518); // ┘
    case 'k': return QChar(0x2510); // ┐
    case 'l': return QChar(0x250C); // ┌
    case 'm': return QChar(0x2514); // └
    case 'n': return QChar(0x253C); // ┼
    case 'o': return QChar(0x23BA); // ⎺
    case 'p': return QChar(0x23BB); // ⎻
    case 'q': return QChar(0x2500); // ─
    case 'r': return QChar(0x23BC); // ⎼
    case 's': return QChar(0x23BD); // ⎽
    case 't': return QChar(0x251C); // ├
    case 'u': return QChar(0x2524); // ┤
    case 'v': return QChar(0x2534); // ┴
    case 'w': return QChar(0x252C); // ┬
    case 'x': return QChar(0x2502); // │
    case 'y': return QChar(0x2264); // ≤
    case 'z': return QChar(0x2265); // ≥
    case '{': return QChar(0x03C0); // π
    case '|': return QChar(0x2260); // ≠
    case '}': return QChar(0x00A3); // £
    case '~': return QChar(0x00B7); // ·
    default:  return ch;
    }
}

int xtermModParam(Qt::KeyboardModifiers mods)
{
    int m = 0;
    if (mods.testFlag(Qt::ShiftModifier))
        m |= 1;
    if (mods.testFlag(Qt::AltModifier))
        m |= 2;
    if (mods.testFlag(Qt::ControlModifier))
        m |= 4;
    return m == 0 ? 0 : (m + 1);
}

QByteArray encodeCsiTilde(int code, Qt::KeyboardModifiers mods)
{
    const int mp = xtermModParam(mods);
    if (mp > 0)
        return QStringLiteral("\x1b[%1;%2~").arg(code).arg(mp).toLatin1();
    return QStringLiteral("\x1b[%1~").arg(code).toLatin1();
}

QByteArray encodeCursorOrPf(char finalChar, char normalLead, Qt::KeyboardModifiers mods)
{
    const int mp = xtermModParam(mods);
    if (mp > 0)
        return QStringLiteral("\x1b[1;%1%2").arg(mp).arg(QLatin1Char(finalChar)).toLatin1();
    QByteArray out;
    out.append('\x1b');
    out.append(normalLead);
    out.append(finalChar);
    return out;
}

} // namespace

TerminalBuffer::TerminalBuffer(int cols, int rows, int maxScrollback)
    : m_cols(std::max(10, cols))
    , m_rows(std::max(4, rows))
    , m_maxScrollback(std::max(0, maxScrollback))
    , m_scrollTop(0)
    , m_scrollBottom(std::max(4, rows) - 1)
    , m_utf8Decoder(QStringDecoder::Utf8)
{
    m_screen.resize(size_t(m_rows));
    m_lineAttrs.assign(size_t(m_rows), TerminalLineAttr::Single);
    for (int r = 0; r < m_rows; ++r)
        m_screen[size_t(r)] = makeBlankLine(m_cols);
    resetTabStops();
}

int TerminalBuffer::charWidth(QChar ch)
{
    return isWideCodePoint(ch.unicode()) ? 2 : 1;
}

void TerminalBuffer::resetTabStops()
{
    m_tabStops.assign(size_t(m_cols), false);
    for (int c = 8; c < m_cols; c += 8)
        m_tabStops[size_t(c)] = true;
}

void TerminalBuffer::moveToNextTab(int count)
{
    m_pendingWrap = false;
    count = std::max(1, count);
    for (int n = 0; n < count; ++n) {
        int next = m_cols - 1;
        for (int c = m_cursorCol + 1; c < m_cols; ++c) {
            if (c < int(m_tabStops.size()) && m_tabStops[size_t(c)]) {
                next = c;
                break;
            }
        }
        m_cursorCol = next;
    }
}

void TerminalBuffer::moveToPrevTab(int count)
{
    m_pendingWrap = false;
    count = std::max(1, count);
    for (int n = 0; n < count; ++n) {
        int prev = 0;
        for (int c = m_cursorCol - 1; c >= 0; --c) {
            if (c < int(m_tabStops.size()) && m_tabStops[size_t(c)]) {
                prev = c;
                break;
            }
        }
        m_cursorCol = prev;
    }
}

QChar TerminalBuffer::mapCharset(QChar ch) const
{
    const Charset cs = m_useG1 ? m_g1 : m_g0;
    if (cs == Charset::DecSpecialGraphics && ch.unicode() >= 0x60 && ch.unicode() <= 0x7E)
        return mapDecSpecialGraphics(ch);
    return ch;
}

const std::vector<TerminalCell> &TerminalBuffer::lineAt(int logicalLine) const
{
    if (m_altScreen) {
        if (logicalLine >= 0 && logicalLine < m_rows)
            return m_screen[size_t(logicalLine)];
        return m_emptyLine;
    }

    const int sb = int(m_scrollback.size());
    if (logicalLine < 0)
        return m_emptyLine;
    if (logicalLine < sb)
        return m_scrollback[size_t(logicalLine)];
    const int row = logicalLine - sb;
    if (row >= 0 && row < m_rows)
        return m_screen[size_t(row)];
    return m_emptyLine;
}

const std::vector<TerminalCell> &TerminalBuffer::screenLine(int row) const
{
    if (row >= 0 && row < m_rows)
        return m_screen[size_t(row)];
    return m_emptyLine;
}

TerminalLineAttr TerminalBuffer::lineAttrAt(int logicalLine) const
{
    if (m_altScreen) {
        if (logicalLine >= 0 && logicalLine < int(m_lineAttrs.size()))
            return m_lineAttrs[size_t(logicalLine)];
        return TerminalLineAttr::Single;
    }
    const int sb = int(m_scrollback.size());
    const int row = logicalLine - sb;
    if (row >= 0 && row < int(m_lineAttrs.size()))
        return m_lineAttrs[size_t(row)];
    return TerminalLineAttr::Single;
}

void TerminalBuffer::feed(const QByteArray &bytes)
{
    if (bytes.isEmpty())
        return;

    const QString decoded = m_utf8Decoder.decode(bytes);
    for (const QChar ch : decoded)
        processChar(ch);
}

QByteArray TerminalBuffer::takeResponses()
{
    QByteArray out;
    out.swap(m_responses);
    return out;
}

void TerminalBuffer::resize(int cols, int rows)
{
    cols = std::max(10, cols);
    rows = std::max(4, rows);
    if (cols == m_cols && rows == m_rows)
        return;

    for (auto &line : m_screen)
        line.resize(size_t(cols), blankCell());

    if (rows < m_rows) {
        const int excess = m_rows - rows;
        const int dropTop = std::min(excess, std::max(0, m_cursorRow - rows + 1));
        if (dropTop > 0) {
            if (!m_altScreen && m_maxScrollback > 0) {
                for (int i = 0; i < dropTop; ++i) {
                    m_scrollback.push_back(std::move(m_screen[size_t(i)]));
                    while (int(m_scrollback.size()) > m_maxScrollback)
                        m_scrollback.pop_front();
                }
            }
            m_screen.erase(m_screen.begin(), m_screen.begin() + dropTop);
            m_lineAttrs.erase(m_lineAttrs.begin(), m_lineAttrs.begin() + dropTop);
            m_cursorRow = std::max(0, m_cursorRow - dropTop);
        }
        m_screen.resize(size_t(rows), makeBlankLine(cols));
        m_lineAttrs.resize(size_t(rows), TerminalLineAttr::Single);
    } else if (rows > m_rows) {
        const int add = rows - m_rows;
        for (int i = 0; i < add; ++i) {
            m_screen.push_back(makeBlankLine(cols));
            m_lineAttrs.push_back(TerminalLineAttr::Single);
        }
    }

    const int oldCols = m_cols;
    m_cols = cols;
    m_rows = rows;
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    m_pendingWrap = false;

    if (m_cols != oldCols) {
        m_tabStops.resize(size_t(m_cols), false);
        for (int c = ((oldCols + 7) / 8) * 8; c < m_cols; c += 8) {
            if (c > 0)
                m_tabStops[size_t(c)] = true;
        }
    }
    clampCursor();
}

void TerminalBuffer::clearAll()
{
    m_scrollback.clear();
    for (int r = 0; r < m_rows; ++r)
        m_screen[size_t(r)] = makeBlankLine(m_cols);
    m_lineAttrs.assign(size_t(m_rows), TerminalLineAttr::Single);
    m_cursorRow = 0;
    m_cursorCol = 0;
    m_pendingWrap = false;
}

void TerminalBuffer::softReset()
{
    // VT220 DECSTR (CSI ! p)
    m_cursorVisible = true;
    m_screenReverse = false;
    m_insertMode = false;
    m_originMode = false;
    m_autoWrap = true;
    m_appCursorKeys = false;
    m_fg = TerminalColor::defaultColor();
    m_bg = TerminalColor::defaultColor();
    m_attrs = 0;
    m_g0 = Charset::Ascii;
    m_g1 = Charset::Ascii;
    m_useG1 = false;
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    m_pendingWrap = false;
    m_savedCursor = {};
}

void TerminalBuffer::reset()
{
    m_altScreen = false;
    m_savedPrimaryScreen.clear();
    softReset();
    m_state = ParseState::Ground;
    m_csiParams.clear();
    m_csiPrefix = QChar();
    m_csiIntermediate = QChar();
    m_utf8Decoder.resetState();
    resetTabStops();
    clearAll();
}

void TerminalBuffer::processChar(QChar ch)
{
    const ushort code = ch.unicode();

    // OSC 文字列中（BEL または ESC \ で終了）
    if (m_state == ParseState::OscString) {
        if (code == 0x07)
            m_state = ParseState::Ground;
        else if (code == 0x1B)
            m_state = ParseState::OscEsc;
        return;
    }
    if (m_state == ParseState::OscEsc) {
        if (code == '\\') {
            m_state = ParseState::Ground;
            return;
        }
        m_state = ParseState::Ground;
        handleEscape(ch);
        return;
    }

    // VT220 DCS 文字列中（ESC \ で終了）
    if (m_state == ParseState::DcsString) {
        if (code == 0x1B)
            m_state = ParseState::DcsEsc;
        return;
    }
    if (m_state == ParseState::DcsEsc) {
        if (code == '\\') {
            m_state = ParseState::Ground;
            return;
        }
        m_state = ParseState::Ground;
        handleEscape(ch);
        return;
    }

    // CAN (0x18) / SUB (0x1A) はエスケープシーケンスを中断する
    if (code == 0x18 || code == 0x1A) {
        m_state = ParseState::Ground;
        return;
    }

    // ESC 開始
    if (code == 0x1B) {
        m_state = ParseState::Escape;
        return;
    }

    switch (m_state) {
    case ParseState::Ground:
        if (code < 0x20 || code == 0x7F)
            executeControl(code);
        else
            putPrintable(ch);
        break;

    case ParseState::Escape:
        handleEscape(ch);
        break;

    case ParseState::EscapeCharset: {
        const Charset cs = (ch == QLatin1Char('0')) ? Charset::DecSpecialGraphics : Charset::Ascii;
        if (m_charsetTarget == QLatin1Char('('))
            m_g0 = cs;
        else if (m_charsetTarget == QLatin1Char(')'))
            m_g1 = cs;
        m_state = ParseState::Ground;
        break;
    }

    case ParseState::EscapeHash: {
        // VT220 ESC # 3/4/5/6 (DECDHL / DECDWL) と ESC # 8 (DECALN)
        if (ch == QLatin1Char('8')) {
            TerminalCell eCell;
            eCell.ch = QLatin1Char('E');
            for (int r = 0; r < m_rows; ++r) {
                std::fill(m_screen[size_t(r)].begin(), m_screen[size_t(r)].end(), eCell);
                m_lineAttrs[size_t(r)] = TerminalLineAttr::Single;
            }
            m_scrollTop = 0;
            m_scrollBottom = m_rows - 1;
            m_cursorRow = 0;
            m_cursorCol = 0;
            m_pendingWrap = false;
        } else if (ch == QLatin1Char('3')) {
            m_lineAttrs[size_t(m_cursorRow)] = TerminalLineAttr::DoubleHeightTop;
        } else if (ch == QLatin1Char('4')) {
            m_lineAttrs[size_t(m_cursorRow)] = TerminalLineAttr::DoubleHeightBottom;
        } else if (ch == QLatin1Char('5')) {
            m_lineAttrs[size_t(m_cursorRow)] = TerminalLineAttr::Single;
        } else if (ch == QLatin1Char('6')) {
            m_lineAttrs[size_t(m_cursorRow)] = TerminalLineAttr::DoubleWidth;
        }
        m_state = ParseState::Ground;
        break;
    }

    case ParseState::CsiEntry:
        if (code < 0x20) {
            executeControl(code);
            return;
        }
        if ((code == '?' || code == '>' || code == '=' || code == '<')
            && m_csiParams.isEmpty() && m_csiPrefix.isNull()) {
            m_csiPrefix = ch;
            return;
        }
        if ((code >= '0' && code <= '9') || code == ';') {
            if (m_csiParams.size() < 64)
                m_csiParams.append(ch);
            return;
        }
        if (code >= 0x20 && code <= 0x2F) {
            // VT220 の中間バイト（! や " など）を保持する
            m_csiIntermediate = ch;
            return;
        }
        if (code >= 0x40 && code <= 0x7E) {
            handleCsi(ch);
            m_state = ParseState::Ground;
            return;
        }
        m_state = ParseState::Ground;
        break;

    case ParseState::OscString:
    case ParseState::OscEsc:
    case ParseState::DcsString:
    case ParseState::DcsEsc:
        break;
    }
}

void TerminalBuffer::executeControl(ushort code)
{
    switch (code) {
    case 0x07: // BEL
        break;
    case 0x08: // BS
        m_pendingWrap = false;
        if (m_cursorCol > 0)
            --m_cursorCol;
        break;
    case 0x09: // HT
        moveToNextTab(1);
        break;
    case 0x0A: // LF
    case 0x0B: // VT
    case 0x0C: // FF
        lineFeed();
        if (m_implicitCrOnLf)
            m_cursorCol = 0;
        break;
    case 0x0D: // CR
        m_pendingWrap = false;
        m_cursorCol = 0;
        break;
    case 0x0E: // SO (Shift Out -> G1)
        m_useG1 = true;
        break;
    case 0x0F: // SI (Shift In -> G0)
        m_useG1 = false;
        break;
    default:
        break;
    }
}

void TerminalBuffer::putPrintable(QChar ch)
{
    ch = mapCharset(ch);
    m_lastGraphic = ch;
    const int baseW = charWidth(ch);
    const bool isDw = (m_attrs & TerminalCell::DoubleW) != 0;
    const bool isDh = (m_attrs & TerminalCell::DoubleH) != 0;
    const int w = isDw ? (baseW * 2) : baseW;

    if (m_pendingWrap) {
        if (m_autoWrap) {
            m_pendingWrap = false;
            m_cursorCol = 0;
            lineFeed();
        } else {
            m_pendingWrap = false;
        }
    }

    // 幅 w の文字が行末に入り切らない場合は折り返す
    if (w > 1 && m_cursorCol + w > m_cols) {
        if (m_autoWrap) {
            eraseLine(m_cursorRow, m_cursorCol, m_cols - 1);
            m_cursorCol = 0;
            lineFeed();
        } else {
            return;
        }
    }

    if (m_insertMode)
        insertChars(w);

    // 上の行の縦倍角 (DoubleH) で覆われている下半分 (DhLower) への通常空白上書きは保護する
    const uint32_t plainDrawFlags = TerminalCell::DoubleH | TerminalCell::DoubleW
                                  | TerminalCell::Reverse | TerminalCell::Underline
                                  | TerminalCell::Overline | TerminalCell::Strike
                                  | TerminalCell::LeftLine | TerminalCell::RightLine;
    if (ch == QLatin1Char(' ') && !(m_attrs & plainDrawFlags)
        && m_cursorRow > 0 && m_cursorCol < m_cols
        && (m_screen[size_t(m_cursorRow)][size_t(m_cursorCol)].attrs & TerminalCell::DhLower)
        && (m_screen[size_t(m_cursorRow - 1)][size_t(m_cursorCol)].attrs & TerminalCell::DoubleH)) {
        if (m_cursorCol + w >= m_cols) {
            m_cursorCol = m_cols - 1;
            m_pendingWrap = m_autoWrap;
        } else {
            m_cursorCol += w;
        }
        return;
    }

    auto writeSpanAt = [this, ch, baseW, isDw](int row, int col, uint32_t rowAttrs) {
        if (row < 0 || row >= m_rows)
            return;
        const int span = isDw ? (baseW * 2) : baseW;
        for (int k = 0; k < span && col + k < m_cols; ++k)
            fixWideOverwrite(row, col + k);

        auto putHalf = [this, ch, baseW, row](int c, uint32_t a) {
            if (c >= m_cols)
                return;
            TerminalCell cell;
            cell.ch = ch;
            cell.fg = m_fg;
            cell.bg = m_bg;
            cell.attrs = a;
            cell.width = uint8_t(baseW);
            m_screen[size_t(row)][size_t(c)] = cell;

            if (baseW == 2 && c + 1 < m_cols) {
                TerminalCell cont;
                cont.ch = QLatin1Char(' ');
                cont.fg = m_fg;
                cont.bg = m_bg;
                cont.attrs = a;
                cont.width = 0;
                m_screen[size_t(row)][size_t(c + 1)] = cont;
            }
        };

        putHalf(col, rowAttrs & ~TerminalCell::DwRight);
        if (isDw)
            putHalf(col + baseW, rowAttrs | TerminalCell::DwRight);
    };

    const uint32_t baseAttrs = m_attrs & ~(TerminalCell::DhLower | TerminalCell::DwRight);
    writeSpanAt(m_cursorRow, m_cursorCol, baseAttrs);
    if (isDh && m_cursorRow + 1 < m_rows)
        writeSpanAt(m_cursorRow + 1, m_cursorCol, baseAttrs | TerminalCell::DhLower);

    if (m_cursorCol + w >= m_cols) {
        m_cursorCol = m_cols - 1;
        m_pendingWrap = m_autoWrap;
    } else {
        m_cursorCol += w;
    }
}

void TerminalBuffer::handleEscape(QChar ch)
{
    switch (ch.unicode()) {
    case '[':
        m_csiParams.clear();
        m_csiPrefix = QChar();
        m_csiIntermediate = QChar();
        m_state = ParseState::CsiEntry;
        return;
    case ']':
        m_state = ParseState::OscString;
        return;
    case 'P': // VT220 DCS
        m_state = ParseState::DcsString;
        return;
    case '#': // VT220 DECDHL / DECDWL / DECALN
        m_state = ParseState::EscapeHash;
        return;
    case '(':
    case ')':
    case '*':
    case '+':
        m_charsetTarget = ch;
        m_state = ParseState::EscapeCharset;
        return;
    case '7': // DECSC
        m_savedCursor = { m_cursorRow, m_cursorCol, m_fg, m_bg, m_attrs,
                          m_pendingWrap, m_originMode, m_g0, m_g1, m_useG1 };
        break;
    case '8': // DECRC
        m_cursorRow = m_savedCursor.row;
        m_cursorCol = m_savedCursor.col;
        m_fg = m_savedCursor.fg;
        m_bg = m_savedCursor.bg;
        m_attrs = m_savedCursor.attrs;
        m_pendingWrap = m_savedCursor.pendingWrap;
        m_originMode = m_savedCursor.originMode;
        m_g0 = m_savedCursor.g0;
        m_g1 = m_savedCursor.g1;
        m_useG1 = m_savedCursor.useG1;
        clampCursor();
        break;
    case 'D': // IND
        lineFeed();
        break;
    case 'E': // NEL
        m_cursorCol = 0;
        lineFeed();
        break;
    case 'H': // HTS (Horizontal Tab Set)
        if (m_cursorCol >= 0 && m_cursorCol < int(m_tabStops.size()))
            m_tabStops[size_t(m_cursorCol)] = true;
        break;
    case 'M': // RI
        reverseIndex();
        break;
    case 'c': // RIS
        reset();
        return;
    default:
        break;
    }
    m_state = ParseState::Ground;
}

void TerminalBuffer::handleCsi(QChar finalChar)
{
    const QVector<int> params = parseCsiParams(m_csiParams);

    // VT220 DECSTR (CSI ! p)
    if (m_csiPrefix.isNull() && m_csiIntermediate == QLatin1Char('!') && finalChar == QLatin1Char('p')) {
        softReset();
        return;
    }

    // VT220 DECSCA (CSI Ps " q) — 選択消去からの文字保護
    if (m_csiPrefix.isNull() && m_csiIntermediate == QLatin1Char('"') && finalChar == QLatin1Char('q')) {
        const int mode = params.isEmpty() ? 0 : params.at(0);
        if (mode == 1)
            m_attrs |= TerminalCell::Protected;
        else if (mode == 0 || mode == 2)
            m_attrs &= ~uint32_t(TerminalCell::Protected);
        return;
    }

    // sgnano 実機拡張 (src/shell/sh_term.c): SCO 文字回転 (CSI Ps SP e) / GSM 倍角 (CSI Ph;Pw SP B)
    if (m_csiPrefix.isNull() && m_csiIntermediate == QLatin1Char(' ')) {
        if (finalChar == QLatin1Char('e')) {
            const uint32_t v = uint32_t(params.isEmpty() ? 0 : std::max(0, params.at(0)));
            const uint32_t rot = ((v / 2u) & 3u) << TerminalCell::RotShift;
            m_attrs = (m_attrs & ~TerminalCell::RotMask) | rot;
            return;
        }
        if (finalChar == QLatin1Char('B')) {
            const int h = paramOrDefault(params, 0, 100);
            const int w = paramOrDefault(params, 1, 100);
            m_attrs &= ~(TerminalCell::DoubleH | TerminalCell::DoubleW);
            if (h >= 150)
                m_attrs |= TerminalCell::DoubleH;
            if (w >= 150)
                m_attrs |= TerminalCell::DoubleW;
            return;
        }
        return;
    }

    // VT220 Secondary DA (CSI > c / CSI > 0 c)
    if (m_csiPrefix == QLatin1Char('>')) {
        if (finalChar == QLatin1Char('c')) {
            const int mode = params.isEmpty() ? 0 : params.at(0);
            if (mode == 0)
                m_responses.append("\x1b[>1;10;0c"); // VT220
        }
        return;
    }

    // DEC プライベートシーケンス (CSI ? ...)
    if (m_csiPrefix == QLatin1Char('?')) {
        if (finalChar == QLatin1Char('h')) {
            handleDecPrivateMode(params, true);
        } else if (finalChar == QLatin1Char('l')) {
            handleDecPrivateMode(params, false);
        } else if (finalChar == QLatin1Char('J')) {
            // VT220 DECSED (選択消去: Protected 文字は残す)
            eraseScreen(params.isEmpty() ? 0 : params.at(0), true);
        } else if (finalChar == QLatin1Char('K')) {
            // VT220 DECSEL
            const int mode = params.isEmpty() ? 0 : params.at(0);
            if (mode == 0)
                eraseLine(m_cursorRow, m_cursorCol, m_cols - 1, true);
            else if (mode == 1)
                eraseLine(m_cursorRow, 0, m_cursorCol, true);
            else if (mode == 2)
                eraseLine(m_cursorRow, 0, m_cols - 1, true);
        }
        return;
    }

    if (!m_csiPrefix.isNull() || !m_csiIntermediate.isNull())
        return;

    switch (finalChar.unicode()) {
    case 'A': // CUU
        m_pendingWrap = false;
        m_cursorRow = std::max(m_scrollTop, m_cursorRow - paramOrDefault(params, 0, 1));
        break;
    case 'B': // CUD
        m_pendingWrap = false;
        m_cursorRow = std::min(m_scrollBottom, m_cursorRow + paramOrDefault(params, 0, 1));
        break;
    case 'C': // CUF
        m_pendingWrap = false;
        m_cursorCol = std::min(m_cols - 1, m_cursorCol + paramOrDefault(params, 0, 1));
        break;
    case 'D': // CUB
        m_pendingWrap = false;
        m_cursorCol = std::max(0, m_cursorCol - paramOrDefault(params, 0, 1));
        break;
    case 'E': // CNL
        m_pendingWrap = false;
        m_cursorRow = std::min(m_scrollBottom, m_cursorRow + paramOrDefault(params, 0, 1));
        m_cursorCol = 0;
        break;
    case 'F': // CPL
        m_pendingWrap = false;
        m_cursorRow = std::max(m_scrollTop, m_cursorRow - paramOrDefault(params, 0, 1));
        m_cursorCol = 0;
        break;
    case 'G': // CHA
        m_pendingWrap = false;
        m_cursorCol = std::clamp(paramOrDefault(params, 0, 1) - 1, 0, m_cols - 1);
        break;
    case 'd': { // VPA
        m_pendingWrap = false;
        const int base = m_originMode ? m_scrollTop : 0;
        const int maxR = m_originMode ? m_scrollBottom : (m_rows - 1);
        m_cursorRow = std::clamp(base + paramOrDefault(params, 0, 1) - 1, base, maxR);
        break;
    }
    case 'H': // CUP
    case 'f': { // HVP
        m_pendingWrap = false;
        const int base = m_originMode ? m_scrollTop : 0;
        const int maxR = m_originMode ? m_scrollBottom : (m_rows - 1);
        m_cursorRow = std::clamp(base + paramOrDefault(params, 0, 1) - 1, base, maxR);
        m_cursorCol = std::clamp(paramOrDefault(params, 1, 1) - 1, 0, m_cols - 1);
        break;
    }
    case 'I': // CHT (Cursor Forward Tabulation)
        moveToNextTab(paramOrDefault(params, 0, 1));
        break;
    case 'Z': // CBT (Cursor Backward Tabulation)
        moveToPrevTab(paramOrDefault(params, 0, 1));
        break;
    case 'b': { // REP (Repeat preceding graphic character)
        const int count = std::min(m_cols * m_rows, paramOrDefault(params, 0, 1));
        for (int i = 0; i < count; ++i)
            putPrintable(m_lastGraphic);
        break;
    }
    case 'g': { // TBC (Tab Clear)
        const int mode = params.isEmpty() ? 0 : params.at(0);
        if (mode == 0 && m_cursorCol >= 0 && m_cursorCol < int(m_tabStops.size()))
            m_tabStops[size_t(m_cursorCol)] = false;
        else if (mode == 3)
            std::fill(m_tabStops.begin(), m_tabStops.end(), false);
        break;
    }
    case 'h': // SM (ANSI Mode Set)
        handleAnsiMode(params, true);
        break;
    case 'l': // RM (ANSI Mode Reset)
        handleAnsiMode(params, false);
        break;
    case 'J': // ED
        eraseScreen(params.isEmpty() ? 0 : params.at(0), false);
        break;
    case 'K': { // EL
        const int mode = params.isEmpty() ? 0 : params.at(0);
        if (mode == 0)
            eraseLine(m_cursorRow, m_cursorCol, m_cols - 1, false);
        else if (mode == 1)
            eraseLine(m_cursorRow, 0, m_cursorCol, false);
        else if (mode == 2)
            eraseLine(m_cursorRow, 0, m_cols - 1, false);
        break;
    }
    case 'L': // IL
        insertLines(paramOrDefault(params, 0, 1));
        break;
    case 'M': // DL
        deleteLines(paramOrDefault(params, 0, 1));
        break;
    case '@': // ICH
        insertChars(paramOrDefault(params, 0, 1));
        break;
    case 'P': // DCH
        deleteChars(paramOrDefault(params, 0, 1));
        break;
    case 'X': // ECH
        eraseChars(paramOrDefault(params, 0, 1));
        break;
    case 'S': // SU
        scrollUp(m_scrollTop, m_scrollBottom, paramOrDefault(params, 0, 1), false);
        break;
    case 'T': // SD
        scrollDown(m_scrollTop, m_scrollBottom, paramOrDefault(params, 0, 1));
        break;
    case 'r': { // DECSTBM
        const int top = std::clamp(paramOrDefault(params, 0, 1) - 1, 0, m_rows - 1);
        const int bottom = std::clamp(paramOrDefault(params, 1, m_rows) - 1, 0, m_rows - 1);
        if (top < bottom) {
            m_scrollTop = top;
            m_scrollBottom = bottom;
        } else {
            m_scrollTop = 0;
            m_scrollBottom = m_rows - 1;
        }
        m_cursorRow = m_originMode ? m_scrollTop : 0;
        m_cursorCol = 0;
        m_pendingWrap = false;
        break;
    }
    case 'm': // SGR
        handleSgr(params);
        break;
    case 's': // SCP
        m_savedCursor = { m_cursorRow, m_cursorCol, m_fg, m_bg, m_attrs,
                          m_pendingWrap, m_originMode, m_g0, m_g1, m_useG1 };
        break;
    case 'u': // RCP
        m_cursorRow = m_savedCursor.row;
        m_cursorCol = m_savedCursor.col;
        m_fg = m_savedCursor.fg;
        m_bg = m_savedCursor.bg;
        m_attrs = m_savedCursor.attrs;
        m_pendingWrap = m_savedCursor.pendingWrap;
        m_originMode = m_savedCursor.originMode;
        m_g0 = m_savedCursor.g0;
        m_g1 = m_savedCursor.g1;
        m_useG1 = m_savedCursor.useG1;
        clampCursor();
        break;
    case 'n': { // DSR
        const int mode = params.isEmpty() ? 0 : params.at(0);
        if (mode == 6) {
            // カーソル位置応答（1-origin）。sgcore の term_ask_size() がこれを使う
            const int reportedRow = m_originMode ? (m_cursorRow - m_scrollTop + 1) : (m_cursorRow + 1);
            const QByteArray reply = QStringLiteral("\x1b[%1;%2R")
                                         .arg(reportedRow)
                                         .arg(m_cursorCol + 1)
                                         .toLatin1();
            m_responses.append(reply);
        } else if (mode == 5) {
            m_responses.append("\x1b[0n");
        }
        break;
    }
    case 'c': { // Primary DA (VT220: Level 2, 132-col, selective erase, ANSI color)
        const int mode = params.isEmpty() ? 0 : params.at(0);
        if (mode == 0)
            m_responses.append("\x1b[?62;1;6;22c");
        break;
    }
    default:
        break;
    }
}

void TerminalBuffer::handleSgr(const QVector<int> &params)
{
    if (params.isEmpty()) {
        m_fg = TerminalColor::defaultColor();
        m_bg = TerminalColor::defaultColor();
        m_attrs &= TerminalCell::Protected;
        return;
    }

    constexpr uint32_t kFrameMask = TerminalCell::Overline | TerminalCell::Underline
                                  | TerminalCell::LeftLine | TerminalCell::RightLine;

    for (int i = 0; i < params.size(); ++i) {
        const int p = params.at(i);
        if (p == 0) {
            m_fg = TerminalColor::defaultColor();
            m_bg = TerminalColor::defaultColor();
            m_attrs &= TerminalCell::Protected;
        } else if (p == 1) {
            m_attrs |= TerminalCell::Bold;
        } else if (p == 2) {
            m_attrs |= TerminalCell::Dim;
        } else if (p == 3) {
            m_attrs |= TerminalCell::Italic;
        } else if (p == 4 || p == 21) {
            m_attrs |= TerminalCell::Underline;
        } else if (p == 5 || p == 6) {
            m_attrs |= TerminalCell::Blink;
        } else if (p == 7) {
            m_attrs |= TerminalCell::Reverse;
        } else if (p == 8) {
            m_attrs |= TerminalCell::Invisible;
        } else if (p == 9) {
            m_attrs |= TerminalCell::Strike;
        } else if (p == 22) {
            m_attrs &= ~(TerminalCell::Bold | TerminalCell::Dim);
        } else if (p == 23) {
            m_attrs &= ~TerminalCell::Italic;
        } else if (p == 24) {
            m_attrs &= ~TerminalCell::Underline;
        } else if (p == 25) {
            m_attrs &= ~TerminalCell::Blink;
        } else if (p == 27) {
            m_attrs &= ~TerminalCell::Reverse;
        } else if (p == 28) {
            m_attrs &= ~TerminalCell::Invisible;
        } else if (p == 29) {
            m_attrs &= ~TerminalCell::Strike;
        } else if (p == 51) {
            m_attrs |= kFrameMask;
        } else if (p == 53) {
            m_attrs |= TerminalCell::Overline;
        } else if (p == 54) {
            m_attrs &= ~kFrameMask;
        } else if (p == 55) {
            m_attrs &= ~TerminalCell::Overline;
        } else if (p == 60) {
            m_attrs |= TerminalCell::RightLine;
        } else if (p == 62) {
            m_attrs |= TerminalCell::LeftLine;
        } else if (p == 65) {
            m_attrs &= ~(TerminalCell::LeftLine | TerminalCell::RightLine);
        } else if (p >= 30 && p <= 37) {
            m_fg = TerminalColor::indexed(uint8_t(p - 30));
        } else if (p == 39) {
            m_fg = TerminalColor::defaultColor();
        } else if (p >= 40 && p <= 47) {
            m_bg = TerminalColor::indexed(uint8_t(p - 40));
        } else if (p == 49) {
            m_bg = TerminalColor::defaultColor();
        } else if (p >= 90 && p <= 97) {
            m_fg = TerminalColor::indexed(uint8_t(p - 90 + 8));
        } else if (p >= 100 && p <= 107) {
            m_bg = TerminalColor::indexed(uint8_t(p - 100 + 8));
        } else if (p == 38 || p == 48) {
            const bool isFg = (p == 38);
            if (i + 2 < params.size() && params.at(i + 1) == 5) {
                const int idx = std::clamp(params.at(i + 2), 0, 255);
                if (isFg)
                    m_fg = TerminalColor::indexed(uint8_t(idx));
                else
                    m_bg = TerminalColor::indexed(uint8_t(idx));
                i += 2;
            } else if (i + 4 < params.size() && params.at(i + 1) == 2) {
                const uint8_t r = uint8_t(std::clamp(params.at(i + 2), 0, 255));
                const uint8_t g = uint8_t(std::clamp(params.at(i + 3), 0, 255));
                const uint8_t b = uint8_t(std::clamp(params.at(i + 4), 0, 255));
                if (isFg)
                    m_fg = TerminalColor::rgb(r, g, b);
                else
                    m_bg = TerminalColor::rgb(r, g, b);
                i += 4;
            }
        }
    }
}

void TerminalBuffer::handleAnsiMode(const QVector<int> &params, bool set)
{
    for (int p : params) {
        switch (p) {
        case 4: // IRM (Insert/Replace Mode)
            m_insertMode = set;
            break;
        case 20: // LNM (Automatic Newline)
            m_implicitCrOnLf = set;
            break;
        default:
            break;
        }
    }
}

void TerminalBuffer::handleDecPrivateMode(const QVector<int> &params, bool set)
{
    for (int p : params) {
        switch (p) {
        case 1: // DECCKM
            m_appCursorKeys = set;
            break;
        case 5: // DECSCNM (画面全体反転)
            m_screenReverse = set;
            break;
        case 6: // DECOM (Origin Mode)
            m_originMode = set;
            m_cursorRow = m_originMode ? m_scrollTop : 0;
            m_cursorCol = 0;
            m_pendingWrap = false;
            break;
        case 7: // DECAWM (Auto-Wrap Mode)
            m_autoWrap = set;
            break;
        case 25: // DECTCEM
            m_cursorVisible = set;
            break;
        case 47:
        case 1047:
        case 1049:
            if (set)
                enterAltScreen();
            else
                leaveAltScreen();
            break;
        default:
            break;
        }
    }
}

void TerminalBuffer::enterAltScreen()
{
    if (m_altScreen)
        return;

    m_savedPrimaryScreen = m_screen;
    m_savedPrimaryLineAttrs = m_lineAttrs;
    m_savedPrimaryCursor = { m_cursorRow, m_cursorCol, m_fg, m_bg, m_attrs,
                             m_pendingWrap, m_originMode, m_g0, m_g1, m_useG1 };
    m_altScreen = true;
    for (int r = 0; r < m_rows; ++r)
        m_screen[size_t(r)] = makeBlankLine(m_cols);
    m_lineAttrs.assign(size_t(m_rows), TerminalLineAttr::Single);
    m_cursorRow = 0;
    m_cursorCol = 0;
    m_pendingWrap = false;
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
}

void TerminalBuffer::leaveAltScreen()
{
    if (!m_altScreen)
        return;

    m_altScreen = false;
    if (!m_savedPrimaryScreen.empty()) {
        m_screen = std::move(m_savedPrimaryScreen);
        m_savedPrimaryScreen.clear();
        for (auto &line : m_screen)
            line.resize(size_t(m_cols), blankCell());
        m_screen.resize(size_t(m_rows), makeBlankLine(m_cols));
    }
    if (!m_savedPrimaryLineAttrs.empty()) {
        m_lineAttrs = std::move(m_savedPrimaryLineAttrs);
        m_savedPrimaryLineAttrs.clear();
        m_lineAttrs.resize(size_t(m_rows), TerminalLineAttr::Single);
    }
    m_cursorRow = m_savedPrimaryCursor.row;
    m_cursorCol = m_savedPrimaryCursor.col;
    m_fg = m_savedPrimaryCursor.fg;
    m_bg = m_savedPrimaryCursor.bg;
    m_attrs = m_savedPrimaryCursor.attrs;
    m_pendingWrap = m_savedPrimaryCursor.pendingWrap;
    m_originMode = m_savedPrimaryCursor.originMode;
    m_g0 = m_savedPrimaryCursor.g0;
    m_g1 = m_savedPrimaryCursor.g1;
    m_useG1 = m_savedPrimaryCursor.useG1;
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    clampCursor();
}

void TerminalBuffer::lineFeed()
{
    m_pendingWrap = false;
    if (m_cursorRow == m_scrollBottom) {
        const bool pushSb = !m_altScreen && m_scrollTop == 0 && m_scrollBottom == m_rows - 1;
        scrollUp(m_scrollTop, m_scrollBottom, 1, pushSb);
    } else if (m_cursorRow < m_rows - 1) {
        ++m_cursorRow;
    }
}

void TerminalBuffer::reverseIndex()
{
    m_pendingWrap = false;
    if (m_cursorRow == m_scrollTop)
        scrollDown(m_scrollTop, m_scrollBottom, 1);
    else if (m_cursorRow > 0)
        --m_cursorRow;
}

void TerminalBuffer::scrollUp(int top, int bottom, int count, bool pushScrollback)
{
    top = std::clamp(top, 0, m_rows - 1);
    bottom = std::clamp(bottom, top, m_rows - 1);
    const int height = bottom - top + 1;
    count = std::clamp(count, 1, height);

    if (pushScrollback && m_maxScrollback > 0) {
        for (int i = 0; i < count; ++i) {
            m_scrollback.push_back(m_screen[size_t(top + i)]);
            while (int(m_scrollback.size()) > m_maxScrollback)
                m_scrollback.pop_front();
        }
    }

    for (int r = top; r <= bottom - count; ++r) {
        m_screen[size_t(r)] = std::move(m_screen[size_t(r + count)]);
        m_lineAttrs[size_t(r)] = m_lineAttrs[size_t(r + count)];
    }
    for (int r = bottom - count + 1; r <= bottom; ++r) {
        m_screen[size_t(r)] = makeBlankLine(m_cols);
        m_lineAttrs[size_t(r)] = TerminalLineAttr::Single;
    }
}

void TerminalBuffer::scrollDown(int top, int bottom, int count)
{
    top = std::clamp(top, 0, m_rows - 1);
    bottom = std::clamp(bottom, top, m_rows - 1);
    const int height = bottom - top + 1;
    count = std::clamp(count, 1, height);

    for (int r = bottom; r >= top + count; --r) {
        m_screen[size_t(r)] = std::move(m_screen[size_t(r - count)]);
        m_lineAttrs[size_t(r)] = m_lineAttrs[size_t(r - count)];
    }
    for (int r = top; r < top + count; ++r) {
        m_screen[size_t(r)] = makeBlankLine(m_cols);
        m_lineAttrs[size_t(r)] = TerminalLineAttr::Single;
    }
}

void TerminalBuffer::eraseLine(int row, int fromCol, int toCol, bool selective)
{
    if (row < 0 || row >= m_rows)
        return;
    fromCol = std::clamp(fromCol, 0, m_cols - 1);
    toCol = std::clamp(toCol, fromCol, m_cols - 1);
    if (!selective) {
        fixWideOverwrite(row, fromCol);
        fixWideOverwrite(row, toCol);
    }
    const TerminalCell blank = blankCell();
    auto &line = m_screen[size_t(row)];
    for (int c = fromCol; c <= toCol; ++c) {
        if (selective && (line[size_t(c)].attrs & TerminalCell::Protected))
            continue;
        line[size_t(c)] = blank;
    }
}

void TerminalBuffer::eraseScreen(int mode, bool selective)
{
    if (mode == 0) {
        eraseLine(m_cursorRow, m_cursorCol, m_cols - 1, selective);
        for (int r = m_cursorRow + 1; r < m_rows; ++r)
            eraseLine(r, 0, m_cols - 1, selective);
    } else if (mode == 1) {
        for (int r = 0; r < m_cursorRow; ++r)
            eraseLine(r, 0, m_cols - 1, selective);
        eraseLine(m_cursorRow, 0, m_cursorCol, selective);
    } else if (mode == 2) {
        for (int r = 0; r < m_rows; ++r)
            eraseLine(r, 0, m_cols - 1, selective);
    } else if (mode == 3 && !selective) {
        m_scrollback.clear();
        for (int r = 0; r < m_rows; ++r)
            m_screen[size_t(r)] = makeBlankLine(m_cols);
    }
}

void TerminalBuffer::insertChars(int count)
{
    if (m_cursorRow < 0 || m_cursorRow >= m_rows)
        return;
    count = std::clamp(count, 1, m_cols - m_cursorCol);
    auto &line = m_screen[size_t(m_cursorRow)];
    for (int c = m_cols - 1; c >= m_cursorCol + count; --c)
        line[size_t(c)] = line[size_t(c - count)];
    const TerminalCell blank = blankCell();
    for (int c = m_cursorCol; c < m_cursorCol + count; ++c)
        line[size_t(c)] = blank;
}

void TerminalBuffer::deleteChars(int count)
{
    if (m_cursorRow < 0 || m_cursorRow >= m_rows)
        return;
    count = std::clamp(count, 1, m_cols - m_cursorCol);
    auto &line = m_screen[size_t(m_cursorRow)];
    for (int c = m_cursorCol; c < m_cols - count; ++c)
        line[size_t(c)] = line[size_t(c + count)];
    const TerminalCell blank = blankCell();
    for (int c = m_cols - count; c < m_cols; ++c)
        line[size_t(c)] = blank;
}

void TerminalBuffer::eraseChars(int count)
{
    if (m_cursorRow < 0 || m_cursorRow >= m_rows)
        return;
    const int toCol = std::min(m_cols - 1, m_cursorCol + std::max(1, count) - 1);
    eraseLine(m_cursorRow, m_cursorCol, toCol, false);
}

void TerminalBuffer::insertLines(int count)
{
    if (m_cursorRow < m_scrollTop || m_cursorRow > m_scrollBottom)
        return;
    scrollDown(m_cursorRow, m_scrollBottom, count);
}

void TerminalBuffer::deleteLines(int count)
{
    if (m_cursorRow < m_scrollTop || m_cursorRow > m_scrollBottom)
        return;
    scrollUp(m_cursorRow, m_scrollBottom, count, false);
}

void TerminalBuffer::clampCursor()
{
    m_cursorRow = std::clamp(m_cursorRow, 0, m_rows - 1);
    m_cursorCol = std::clamp(m_cursorCol, 0, m_cols - 1);
}

void TerminalBuffer::fixWideOverwrite(int row, int col)
{
    if (row < 0 || row >= m_rows || col < 0 || col >= m_cols)
        return;
    auto &line = m_screen[size_t(row)];
    if (line[size_t(col)].width == 0 && col > 0) {
        line[size_t(col - 1)] = blankCell();
        line[size_t(col)] = blankCell();
    } else if (line[size_t(col)].width == 2 && col + 1 < m_cols) {
        line[size_t(col)] = blankCell();
        line[size_t(col + 1)] = blankCell();
    }
}

TerminalCell TerminalBuffer::blankCell() const
{
    TerminalCell cell;
    cell.ch = QLatin1Char(' ');
    cell.fg = m_fg;
    cell.bg = m_bg;
    cell.attrs = 0;
    cell.width = 1;
    return cell;
}

std::vector<TerminalCell> TerminalBuffer::makeBlankLine(int width) const
{
    return std::vector<TerminalCell>(size_t(width), blankCell());
}

QString TerminalBuffer::lineToString(const std::vector<TerminalCell> &line,
                                     int fromCol, int toCol, bool trimRight) const
{
    if (line.empty())
        return QString();

    const int maxCol = int(line.size()) - 1;
    fromCol = std::clamp(fromCol, 0, maxCol);
    toCol = std::clamp(toCol, fromCol, maxCol);

    QString out;
    out.reserve(toCol - fromCol + 1);
    for (int c = fromCol; c <= toCol; ++c) {
        const TerminalCell &cell = line[size_t(c)];
        if (cell.width == 0)
            continue;
        out.append(cell.ch);
    }

    if (trimRight) {
        while (out.endsWith(QLatin1Char(' ')))
            out.chop(1);
    }
    return out;
}

QString TerminalBuffer::plainText() const
{
    const int total = totalLines();
    QStringList lines;
    lines.reserve(total);
    for (int i = 0; i < total; ++i)
        lines.append(lineToString(lineAt(i), 0, m_cols - 1, true));
    while (!lines.isEmpty() && lines.last().isEmpty())
        lines.removeLast();
    return lines.join(QLatin1Char('\n'));
}

QString TerminalBuffer::textRange(int startLine, int startCol, int endLine, int endCol) const
{
    const int total = totalLines();
    if (total == 0)
        return QString();

    startLine = std::clamp(startLine, 0, total - 1);
    endLine = std::clamp(endLine, 0, total - 1);
    if (startLine > endLine || (startLine == endLine && startCol > endCol)) {
        std::swap(startLine, endLine);
        std::swap(startCol, endCol);
    }

    if (startLine == endLine)
        return lineToString(lineAt(startLine), startCol, endCol, true);

    QStringList parts;
    parts.append(lineToString(lineAt(startLine), startCol, m_cols - 1, true));
    for (int l = startLine + 1; l < endLine; ++l)
        parts.append(lineToString(lineAt(l), 0, m_cols - 1, true));
    parts.append(lineToString(lineAt(endLine), 0, endCol, true));
    return parts.join(QLatin1Char('\n'));
}

QByteArray TerminalBuffer::encodeKey(int qtKey, Qt::KeyboardModifiers mods, const QString &text,
                                     bool appCursorKeys, bool sendCrlf)
{
    const bool ctrl = mods.testFlag(Qt::ControlModifier);
    const bool alt = mods.testFlag(Qt::AltModifier);

    // 制御文字（Ctrl + A..Z, [, \, ], ^, _, Space）
    if (ctrl && !alt) {
        if (qtKey >= Qt::Key_A && qtKey <= Qt::Key_Z)
            return QByteArray(1, char(qtKey - Qt::Key_A + 1));
        if (qtKey == Qt::Key_BracketLeft)
            return QByteArray(1, '\x1b');
        if (qtKey == Qt::Key_Backslash)
            return QByteArray(1, '\x1c');
        if (qtKey == Qt::Key_BracketRight)
            return QByteArray(1, '\x1d');
        if (qtKey == Qt::Key_AsciiCircum)
            return QByteArray(1, '\x1e');
        if (qtKey == Qt::Key_Underscore)
            return QByteArray(1, '\x1f');
        if (qtKey == Qt::Key_Space || qtKey == Qt::Key_At)
            return QByteArray(1, '\x00');
    }

    const char cursorLead = appCursorKeys ? 'O' : '[';

    switch (qtKey) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return sendCrlf ? QByteArray("\r\n") : QByteArray("\r");
    case Qt::Key_Backspace:
        return QByteArray(1, '\x08');
    case Qt::Key_Tab:
        return QByteArray(1, '\t');
    case Qt::Key_Backtab:
        return QByteArray("\x1b[Z");
    case Qt::Key_Escape:
        return QByteArray(1, '\x1b');
    case Qt::Key_Up:
        return encodeCursorOrPf('A', cursorLead, mods);
    case Qt::Key_Down:
        return encodeCursorOrPf('B', cursorLead, mods);
    case Qt::Key_Right:
        return encodeCursorOrPf('C', cursorLead, mods);
    case Qt::Key_Left:
        return encodeCursorOrPf('D', cursorLead, mods);
    // VT220 編集キー群 (Find=1~, Insert=2~, Remove=3~, Select=4~, Prev=5~, Next=6~)
    case Qt::Key_Home:
        return encodeCsiTilde(1, mods);
    case Qt::Key_Insert:
        return encodeCsiTilde(2, mods);
    case Qt::Key_Delete:
        return encodeCsiTilde(3, mods);
    case Qt::Key_End:
        return encodeCsiTilde(4, mods);
    case Qt::Key_PageUp:
        return encodeCsiTilde(5, mods);
    case Qt::Key_PageDown:
        return encodeCsiTilde(6, mods);
    // VT220 ファンクションキー (PF1..PF4 + F5..F12)
    case Qt::Key_F1:
        return encodeCursorOrPf('P', 'O', mods);
    case Qt::Key_F2:
        return encodeCursorOrPf('Q', 'O', mods);
    case Qt::Key_F3:
        return encodeCursorOrPf('R', 'O', mods);
    case Qt::Key_F4:
        return encodeCursorOrPf('S', 'O', mods);
    case Qt::Key_F5:
        return encodeCsiTilde(15, mods);
    case Qt::Key_F6:
        return encodeCsiTilde(17, mods);
    case Qt::Key_F7:
        return encodeCsiTilde(18, mods);
    case Qt::Key_F8:
        return encodeCsiTilde(19, mods);
    case Qt::Key_F9:
        return encodeCsiTilde(20, mods);
    case Qt::Key_F10:
        return encodeCsiTilde(21, mods);
    case Qt::Key_F11:
        return encodeCsiTilde(23, mods);
    case Qt::Key_F12:
        return encodeCsiTilde(24, mods);
    default:
        break;
    }

    if (!text.isEmpty()) {
        QByteArray utf8 = text.toUtf8();
        if (alt && !utf8.isEmpty())
            utf8.prepend('\x1b');
        return utf8;
    }

    return QByteArray();
}
