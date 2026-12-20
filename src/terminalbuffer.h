#pragma once

#include <QByteArray>
#include <QChar>
#include <QString>
#include <QStringDecoder>
#include <QVector>
#include <Qt>

#include <cstdint>
#include <deque>
#include <vector>

struct TerminalColor {
    enum class Kind : uint8_t {
        Default = 0,
        Indexed = 1, // 0..255 (0..15 は標準 ANSI 16色)
        Rgb = 2
    };

    Kind kind = Kind::Default;
    uint8_t r = 0; // Indexed のときはパレット番号
    uint8_t g = 0;
    uint8_t b = 0;

    static TerminalColor defaultColor() { return {}; }
    static TerminalColor indexed(uint8_t idx)
    {
        TerminalColor c;
        c.kind = Kind::Indexed;
        c.r = idx;
        return c;
    }
    static TerminalColor rgb(uint8_t red, uint8_t green, uint8_t blue)
    {
        TerminalColor c;
        c.kind = Kind::Rgb;
        c.r = red;
        c.g = green;
        c.b = blue;
        return c;
    }

    bool operator==(const TerminalColor &o) const
    {
        return kind == o.kind && r == o.r && g == o.g && b == o.b;
    }
    bool operator!=(const TerminalColor &o) const { return !(*this == o); }
};

struct TerminalCell {
    QChar ch = QLatin1Char(' ');
    TerminalColor fg;
    TerminalColor bg;
    uint32_t attrs = 0;
    uint8_t width = 1; // 1=半角, 2=全角先頭, 0=全角の後半（続き）

    enum AttrFlag : uint32_t {
        Bold        = 1u << 0,
        Dim         = 1u << 1,
        Italic      = 1u << 2,
        Underline   = 1u << 3,
        Blink       = 1u << 4,
        Reverse     = 1u << 5,
        Invisible   = 1u << 6,
        Strike      = 1u << 7,
        Overline    = 1u << 8,
        LeftLine    = 1u << 9,
        RightLine   = 1u << 10,
        Protected   = 1u << 11, // VT220 DECSCA 保護文字
        RotShift    = 12,
        RotMask     = 3u << 12, // 0=0°, 1=90°, 2=180°, 3=270° (SCO: CSI Ps SP e)
        DoubleH     = 1u << 14, // 縦倍角 (GSM / DECDHL)
        DoubleW     = 1u << 15, // 横倍角 (GSM / DECDHL / DECDWL)
        DhLower     = 1u << 16, // 縦倍角の下半分
        DwRight     = 1u << 17  // 横倍角の右半分
    };
};

// VT220 行属性（ESC # 3/4/5/6）
enum class TerminalLineAttr : uint8_t {
    Single = 0,
    DoubleHeightTop = 3,
    DoubleHeightBottom = 4,
    DoubleWidth = 6
};

// VT220 / ANSI エスケープシーケンスを解釈して文字セル配列へ落とす画面バッファ。
// Qt6::Core のみに依存し、単体テストからそのまま検証できる。
class TerminalBuffer
{
public:
    explicit TerminalBuffer(int cols = 80, int rows = 24, int maxScrollback = 4000);

    int cols() const { return m_cols; }
    int rows() const { return m_rows; }
    int cursorRow() const { return m_cursorRow; }
    int cursorCol() const { return m_cursorCol; }
    bool cursorVisible() const { return m_cursorVisible; }
    bool screenReverse() const { return m_screenReverse; }
    bool altScreenActive() const { return m_altScreen; }
    bool appCursorKeys() const { return m_appCursorKeys; }
    bool implicitCrOnLf() const { return m_implicitCrOnLf; }
    void setImplicitCrOnLf(bool enabled) { m_implicitCrOnLf = enabled; }

    int scrollbackCount() const { return int(m_scrollback.size()); }
    int totalLines() const { return (m_altScreen ? 0 : int(m_scrollback.size())) + m_rows; }

    // 論理行（0 = 最古のスクロールバック、totalLines()-1 = 画面最下行）を返す
    const std::vector<TerminalCell> &lineAt(int logicalLine) const;

    // 画面行（0..rows()-1）を返す
    const std::vector<TerminalCell> &screenLine(int row) const;

    // 論理行の行属性（DECDHL / DECDWL）を返す
    TerminalLineAttr lineAttrAt(int logicalLine) const;

    // シリアル受信データを流し込む
    void feed(const QByteArray &bytes);

    // DSR (\x1b[6n) や DA (\x1b[c) に対する自動応答を取り出す
    QByteArray takeResponses();

    // 端末サイズ変更
    void resize(int cols, int rows);

    // 画面とスクロールバックを消す
    void clearAll();

    // 端末を初期状態へ戻す（RIS）
    void reset();

    // VT220 ソフトリセット（DECSTR: CSI ! p）
    void softReset();

    // すべての行（スクロールバック＋画面）をプレーンテキストとして取り出す
    QString plainText() const;

    // 指定範囲（論理行と列、両端含む）のテキストを取り出す
    QString textRange(int startLine, int startCol, int endLine, int endCol) const;

    // キー入力を端末送信バイト列へ変換する
    static QByteArray encodeKey(int qtKey, Qt::KeyboardModifiers mods, const QString &text,
                                bool appCursorKeys, bool sendCrlf);

    // 文字の表示幅（全角=2、半角=1）
    static int charWidth(QChar ch);

private:
    enum class ParseState {
        Ground,
        Escape,
        EscapeCharset,
        EscapeHash,
        CsiEntry,
        OscString,
        OscEsc,
        DcsString,
        DcsEsc
    };

    enum class Charset : uint8_t {
        Ascii = 0,
        DecSpecialGraphics = 1
    };

    struct SavedCursor {
        int row = 0;
        int col = 0;
        TerminalColor fg;
        TerminalColor bg;
        uint32_t attrs = 0;
        bool pendingWrap = false;
        bool originMode = false;
        Charset g0 = Charset::Ascii;
        Charset g1 = Charset::Ascii;
        bool useG1 = false;
    };

    void processChar(QChar ch);
    void putPrintable(QChar ch);
    void executeControl(ushort code);
    void handleEscape(QChar ch);
    void handleCsi(QChar finalChar);
    void handleSgr(const QVector<int> &params);
    void handleDecPrivateMode(const QVector<int> &params, bool set);
    void handleAnsiMode(const QVector<int> &params, bool set);
    void enterAltScreen();
    void leaveAltScreen();

    void resetTabStops();
    void moveToNextTab(int count);
    void moveToPrevTab(int count);
    QChar mapCharset(QChar ch) const;

    void lineFeed();
    void reverseIndex();
    void scrollUp(int top, int bottom, int count, bool pushScrollback);
    void scrollDown(int top, int bottom, int count);
    void eraseLine(int row, int fromCol, int toCol, bool selective = false);
    void eraseScreen(int mode, bool selective = false);
    void insertChars(int count);
    void deleteChars(int count);
    void eraseChars(int count);
    void insertLines(int count);
    void deleteLines(int count);
    void clampCursor();
    void fixWideOverwrite(int row, int col);
    TerminalCell blankCell() const;
    std::vector<TerminalCell> makeBlankLine(int width) const;
    QString lineToString(const std::vector<TerminalCell> &line, int fromCol, int toCol, bool trimRight) const;

    int m_cols = 80;
    int m_rows = 24;
    int m_maxScrollback = 4000;

    std::vector<std::vector<TerminalCell>> m_screen;
    std::vector<TerminalLineAttr> m_lineAttrs;
    std::vector<std::vector<TerminalCell>> m_savedPrimaryScreen;
    std::vector<TerminalLineAttr> m_savedPrimaryLineAttrs;
    std::deque<std::vector<TerminalCell>> m_scrollback;
    std::vector<TerminalCell> m_emptyLine;

    int m_cursorRow = 0;
    int m_cursorCol = 0;
    bool m_pendingWrap = false;
    bool m_cursorVisible = true;
    bool m_screenReverse = false; // DECSCNM (CSI ? 5 h/l)
    bool m_altScreen = false;
    bool m_appCursorKeys = false;
    bool m_implicitCrOnLf = false;
    bool m_insertMode = false;   // VT220 IRM (CSI 4 h/l)
    bool m_originMode = false;   // VT220 DECOM (CSI ? 6 h/l)
    bool m_autoWrap = true;      // VT220 DECAWM (CSI ? 7 h/l)

    int m_scrollTop = 0;
    int m_scrollBottom = 23;

    TerminalColor m_fg;
    TerminalColor m_bg;
    uint32_t m_attrs = 0;

    Charset m_g0 = Charset::Ascii;
    Charset m_g1 = Charset::Ascii;
    bool m_useG1 = false;
    QChar m_charsetTarget;
    QChar m_lastGraphic = QLatin1Char(' ');
    std::vector<bool> m_tabStops;

    SavedCursor m_savedCursor;
    SavedCursor m_savedPrimaryCursor;

    ParseState m_state = ParseState::Ground;
    QString m_csiParams;
    QChar m_csiPrefix;
    QChar m_csiIntermediate;
    QByteArray m_responses;
    QStringDecoder m_utf8Decoder;
};
