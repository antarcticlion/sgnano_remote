#pragma once

#include <QByteArray>
#include <QString>

#include <cstdint>

// EmbFont16 の 4MB バイナリ ROM (EmbFont16Uni.bin / EmbFont16.bin / EmbFont16JP.bin) を
// メモリに読み込んで O(1) で 8x16 / 16x16 グリフを取り出すローダー。
class EmbFont16Loader
{
public:
    struct Glyph {
        bool isHalf = true;
        uint8_t startLine = 0;
        uint8_t lineCount = 0;
        uint8_t bitmap[32] = {};
    };

    EmbFont16Loader() = default;

    bool load(const QString &filePath, QString *error = nullptr);
    bool isLoaded() const { return !m_data.isEmpty(); }
    QString loadedPath() const { return m_path; }
    QString fontName() const { return m_fontName; }

    bool getGlyph(uint32_t cp, Glyph *out) const;

    // 実行ファイルの周辺・兄弟リポジトリから EmbFont16 バイナリを探す
    static QString findDefaultFontPath(const QString &appDir);

private:
    static constexpr uint32_t kFormatVersion = 0x00020000u;
    static constexpr uint32_t kTableOffset = 0x002000u;
    static constexpr uint32_t kGlyphAreaOffset = 0x008000u;
    static constexpr uint32_t kInvalidOffset = 0xFFFFFFFFu;
    static constexpr uint32_t kMaxCodepoint = 0x3FFFFu;
    static constexpr uint32_t kRecordSize = 36u;

    QByteArray m_data;
    QString m_path;
    QString m_fontName;
};
