#include "embfont16loader.h"
#include "terminalbuffer.h"

#include <QByteArray>
#include <QFileInfo>
#include <QString>

#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void check(bool cond, const char *expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL (line %d): %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testBasicTextAndWrap()
{
    TerminalBuffer buf(10, 4, 20);
    buf.feed("hello\r\nworld");
    CHECK(buf.cursorRow() == 1);
    CHECK(buf.cursorCol() == 5);
    CHECK(buf.plainText() == QStringLiteral("hello\nworld"));

    // 10文字ちょうど書いて折り返しを確かめる
    buf.clearAll();
    buf.feed("0123456789AB");
    CHECK(buf.plainText() == QStringLiteral("0123456789\nAB"));
    CHECK(buf.cursorRow() == 1);
    CHECK(buf.cursorCol() == 2);
}

void testUtf8StreamingAndWideChars()
{
    TerminalBuffer buf(12, 4, 20);
    const QByteArray jp = QStringLiteral("日本語OK").toUtf8();
    // 1 バイトずつ流しても UTF-8 が壊れないこと
    for (int i = 0; i < jp.size(); ++i)
        buf.feed(jp.mid(i, 1));

    CHECK(buf.plainText() == QStringLiteral("日本語OK"));
    // 全角3文字(6セル) + 半角2文字(2セル) = 列8
    CHECK(buf.cursorCol() == 8);
    CHECK(buf.screenLine(0)[0].width == 2);
    CHECK(buf.screenLine(0)[1].width == 0);
}

void testCsiAndSgr()
{
    TerminalBuffer buf(20, 6, 20);
    buf.feed("\x1b[1;31;44mRED\x1b[0m\x1b[3;5HXY");
    CHECK(buf.screenLine(0)[0].ch == QLatin1Char('R'));
    CHECK(buf.screenLine(0)[0].fg == TerminalColor::indexed(1));
    CHECK(buf.screenLine(0)[0].bg == TerminalColor::indexed(4));
    CHECK((buf.screenLine(0)[0].attrs & TerminalCell::Bold) != 0);

    CHECK(buf.screenLine(2)[4].ch == QLatin1Char('X'));
    CHECK(buf.screenLine(2)[5].ch == QLatin1Char('Y'));
    CHECK(buf.screenLine(2)[4].fg == TerminalColor::defaultColor());

    // 256色と24bit RGB
    buf.feed("\x1b[38;5;208;48;2;10;20;30mZ");
    CHECK(buf.screenLine(2)[6].ch == QLatin1Char('Z'));
    CHECK(buf.screenLine(2)[6].fg == TerminalColor::indexed(208));
    CHECK(buf.screenLine(2)[6].bg == TerminalColor::rgb(10, 20, 30));

    // 行末消去
    buf.feed("\x1b[3;6H\x1b[K");
    CHECK(buf.screenLine(2)[4].ch == QLatin1Char('X'));
    CHECK(buf.screenLine(2)[5].ch == QLatin1Char(' '));
    CHECK(buf.screenLine(2)[6].ch == QLatin1Char(' '));
}

void testAltScreenAndDsr()
{
    TerminalBuffer buf(80, 24, 50);
    buf.feed("prompt> ");
    CHECK(buf.cursorRow() == 0);
    CHECK(buf.cursorCol() == 8);

    // sgcore の term_ask_size() と同じシーケンス
    buf.feed("\x1b[s\x1b[999;999H\x1b[6n\x1b[u");
    CHECK(buf.takeResponses() == QByteArray("\x1b[24;80R"));
    CHECK(buf.cursorRow() == 0);
    CHECK(buf.cursorCol() == 8);

    // 代替画面へ切り替えて書き込み、戻ったら主画面が残っていること
    buf.feed("\x1b[?1049h\x1b[2J\x1b[1;1HALT SCREEN");
    CHECK(buf.altScreenActive());
    CHECK(buf.plainText() == QStringLiteral("ALT SCREEN"));

    buf.feed("\x1b[?1049l");
    CHECK(!buf.altScreenActive());
    CHECK(buf.plainText() == QStringLiteral("prompt>"));
    CHECK(buf.cursorRow() == 0);
    CHECK(buf.cursorCol() == 8);
}

void testScrollbackAndSelection()
{
    TerminalBuffer buf(20, 4, 10);
    for (int i = 1; i <= 7; ++i) {
        buf.feed(QStringLiteral("line%1\r\n").arg(i).toUtf8());
    }
    CHECK(buf.scrollbackCount() == 4);
    CHECK(buf.totalLines() == 8);
    CHECK(buf.textRange(0, 0, 1, 4) == QStringLiteral("line1\nline2"));
}

void testVt220Features()
{
    TerminalBuffer buf(20, 6, 20);

    // Primary / Secondary DA (VT220)
    buf.feed("\x1b[c");
    CHECK(buf.takeResponses() == QByteArray("\x1b[?62;1;6;22c"));
    buf.feed("\x1b[>c");
    CHECK(buf.takeResponses() == QByteArray("\x1b[>1;10;0c"));

    // DEC Special Graphics (ESC ( 0 -> 罫線, ESC ( B -> ASCII)
    buf.feed("\x1b(0lqk\x1b(BA");
    CHECK(buf.screenLine(0)[0].ch == QChar(0x250C)); // ┌
    CHECK(buf.screenLine(0)[1].ch == QChar(0x2500)); // ─
    CHECK(buf.screenLine(0)[2].ch == QChar(0x2510)); // ┐
    CHECK(buf.screenLine(0)[3].ch == QLatin1Char('A'));

    // IRM (Insert Mode: CSI 4 h / CSI 4 l)
    buf.clearAll();
    buf.feed("AC\x1b[1;2H\x1b[4hB\x1b[4l");
    CHECK(buf.plainText() == QStringLiteral("ABC"));

    // DECSCA + DECSED (保護文字は選択消去で消えない)
    buf.clearAll();
    buf.feed("\x1b[1\"qKEEP\x1b[0\"qDROP\x1b[?2J");
    CHECK(buf.plainText() == QStringLiteral("KEEP"));

    // DECSTR ソフトリセット (CSI ! p)
    buf.feed("\x1b[4h\x1b[?25l\x1b[!p");
    CHECK(buf.cursorVisible());

    // sgnano 実機アトリビュート (SGR 3/5/8/9/51/53/60/62, SCO 回転, GSM 倍角, DECDHL, DECSCNM)
    buf.clearAll();
    buf.feed("\x1b[3;5;9;51mF\x1b[0m\x1b[8mH\x1b[0m\x1b[2 eR\x1b[0 e\x1b[200;200 BD");
    const auto &line0 = buf.screenLine(0);
    CHECK((line0[0].attrs & TerminalCell::Italic) != 0);
    CHECK((line0[0].attrs & TerminalCell::Blink) != 0);
    CHECK((line0[0].attrs & TerminalCell::Strike) != 0);
    CHECK((line0[0].attrs & TerminalCell::Overline) != 0);
    CHECK((line0[0].attrs & TerminalCell::Underline) != 0);
    CHECK((line0[0].attrs & TerminalCell::LeftLine) != 0);
    CHECK((line0[0].attrs & TerminalCell::RightLine) != 0);
    CHECK((line0[1].attrs & TerminalCell::Invisible) != 0);
    CHECK(((line0[2].attrs & TerminalCell::RotMask) >> TerminalCell::RotShift) == 1u);
    CHECK((line0[3].attrs & TerminalCell::DoubleH) != 0);
    CHECK((line0[3].attrs & TerminalCell::DoubleW) != 0);
    CHECK((line0[4].attrs & TerminalCell::DwRight) != 0);
    CHECK((buf.screenLine(1)[3].attrs & TerminalCell::DhLower) != 0);

    // DECDHL (ESC # 3) と DECSCNM (CSI ? 5 h/l)
    buf.feed("\x1b[3;1H\x1b#3TOP\x1b[?5h");
    CHECK(buf.lineAttrAt(2) == TerminalLineAttr::DoubleHeightTop);
    CHECK(buf.screenReverse());
    buf.feed("\x1b[?5l");
    CHECK(!buf.screenReverse());
}

void testKeyEncoding()
{
    CHECK(TerminalBuffer::encodeKey(Qt::Key_C, Qt::ControlModifier, QString(), false, false)
          == QByteArray("\x03"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_Z, Qt::ControlModifier, QString(), false, false)
          == QByteArray("\x1a"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_BracketRight, Qt::ControlModifier, QString(), false, false)
          == QByteArray("\x1d"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"), false, false)
          == QByteArray("\r"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"), false, true)
          == QByteArray("\r\n"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_Backspace, Qt::NoModifier, QString(), false, false)
          == QByteArray("\x08"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_Up, Qt::NoModifier, QString(), false, false)
          == QByteArray("\x1b[A"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_Up, Qt::NoModifier, QString(), true, false)
          == QByteArray("\x1bOA"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_Home, Qt::NoModifier, QString(), false, false)
          == QByteArray("\x1b[1~"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_End, Qt::NoModifier, QString(), false, false)
          == QByteArray("\x1b[4~"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_F5, Qt::NoModifier, QString(), false, false)
          == QByteArray("\x1b[15~"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_F5, Qt::ShiftModifier, QString(), false, false)
          == QByteArray("\x1b[15;2~"));
    CHECK(TerminalBuffer::encodeKey(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"), false, false)
          == QByteArray("a"));
}

void testEmbFont16IfAvailable()
{
    const QString path = QStringLiteral("/home/antarcticlion/Project/EmbFont16/output/EmbFont16Uni.bin");
    if (!QFileInfo::exists(path))
        return;

    EmbFont16Loader loader;
    QString err;
    CHECK(loader.load(path, &err));
    CHECK(loader.isLoaded());

    EmbFont16Loader::Glyph gA;
    CHECK(loader.getGlyph('A', &gA));
    CHECK(gA.isHalf);
    CHECK(gA.lineCount > 0);

    EmbFont16Loader::Glyph gJp;
    CHECK(loader.getGlyph(0x3042, &gJp)); // 'あ'
    CHECK(!gJp.isHalf);
    CHECK(gJp.lineCount > 0);
}

} // namespace

int main()
{
    testBasicTextAndWrap();
    testUtf8StreamingAndWideChars();
    testCsiAndSgr();
    testAltScreenAndDsr();
    testScrollbackAndSelection();
    testVt220Features();
    testKeyEncoding();
    testEmbFont16IfAvailable();

    if (g_failures == 0) {
        std::printf("terminal_selftest: ALL OK\n");
        return 0;
    }
    std::fprintf(stderr, "terminal_selftest: %d FAILED\n", g_failures);
    return 1;
}
