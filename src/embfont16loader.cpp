#include "embfont16loader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <cstring>

namespace {

uint32_t readU32LE(const uint8_t *p)
{
    return uint32_t(p[0])
         | (uint32_t(p[1]) << 8)
         | (uint32_t(p[2]) << 16)
         | (uint32_t(p[3]) << 24);
}

} // namespace

bool EmbFont16Loader::load(const QString &filePath, QString *error)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("EmbFont16 を開けません: %1 (%2)").arg(filePath, file.errorString());
        return false;
    }

    QByteArray raw = file.readAll();
    if (raw.size() < qsizetype(kGlyphAreaOffset)) {
        if (error)
            *error = QStringLiteral("EmbFont16 のサイズが小さすぎます: %1").arg(filePath);
        return false;
    }

    const auto *base = reinterpret_cast<const uint8_t *>(raw.constData());
    // ヘッダ先頭 4 バイト "FONT" (リトルエンディアン 0x544E4F46 または ASCII "FONT")
    const bool magicOk = (base[0] == 'F' && base[1] == 'O' && base[2] == 'N' && base[3] == 'T')
                      || (readU32LE(base) == 0x464F4E54u);
    const uint32_t version = readU32LE(base + 4);
    if (!magicOk || version != kFormatVersion) {
        if (error)
            *error = QStringLiteral("EmbFont16 の形式が一致しません: %1").arg(filePath);
        return false;
    }

    // フォント名（オフセット 16 から 64 バイト）
    char nameBuf[65] = {};
    std::memcpy(nameBuf, base + 16, 64);
    nameBuf[64] = '\0';

    m_data = std::move(raw);
    m_path = filePath;
    m_fontName = QString::fromUtf8(nameBuf).trimmed();
    if (m_fontName.isEmpty())
        m_fontName = QFileInfo(filePath).baseName();
    return true;
}

bool EmbFont16Loader::getGlyph(uint32_t cp, Glyph *out) const
{
    if (!out || m_data.isEmpty() || cp > kMaxCodepoint)
        return false;

    const auto *base = reinterpret_cast<const uint8_t *>(m_data.constData());
    const size_t totalSize = size_t(m_data.size());

    const uint32_t blockId = (cp >> 8) & 0x3FFu;
    const size_t entryAddr = size_t(kTableOffset) + size_t(blockId) * 8u;
    if (entryAddr + 8u > totalSize)
        return false;

    const uint32_t glyphOffset = readU32LE(base + entryAddr);
    if (glyphOffset == kInvalidOffset)
        return false;

    const uint8_t lineValue = base[entryAddr + 6];
    const uint8_t startLine = lineValue & 0x0Fu;
    const uint8_t lineCount = uint8_t(((lineValue & 0xF0u) >> 4) + 1u);

    const uint32_t charIdx = cp & 0xFFu;
    const size_t charAddr = size_t(kGlyphAreaOffset) + size_t(glyphOffset) + size_t(charIdx) * kRecordSize;
    if (charAddr + kRecordSize > totalSize)
        return false;

    if (base[charAddr] == 0)
        return false; // exists == 0

    out->isHalf = (base[charAddr + 1] == 1);
    out->startLine = startLine;
    out->lineCount = lineCount;
    std::memset(out->bitmap, 0, sizeof(out->bitmap));
    const size_t copyBytes = std::min<size_t>(size_t(lineCount) * 2u, sizeof(out->bitmap));
    std::memcpy(out->bitmap, base + charAddr + 4, copyBytes);
    return true;
}

QString EmbFont16Loader::findDefaultFontPath(const QString &appDir)
{
    const QStringList names = {
        QStringLiteral("EmbFont16Uni.bin"),
        QStringLiteral("EmbFont16.bin"),
        QStringLiteral("EmbFont16JP.bin"),
    };

    QStringList dirs;
    if (!appDir.isEmpty()) {
        const QDir d(appDir);
        dirs << d.absolutePath()
             << d.absoluteFilePath(QStringLiteral("fonts"))
             << d.absoluteFilePath(QStringLiteral("../fonts"))
             << d.absoluteFilePath(QStringLiteral("../EmbFont16/output"))
             << d.absoluteFilePath(QStringLiteral("../../EmbFont16/output"));
    }
    dirs << QStringLiteral("/usr/share/sgnano_remote")
         << QStringLiteral("/usr/local/share/sgnano_remote");

    for (const QString &dir : dirs) {
        for (const QString &name : names) {
            const QString candidate = QDir(dir).filePath(name);
            if (QFileInfo::exists(candidate))
                return QFileInfo(candidate).canonicalFilePath();
        }
    }
    return QString();
}
