#include "TinyAsrManager.h"
#include "FormatUtils.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#ifdef LIBRECONNECT_HAS_TINYASR
#include <tinyasr.h>
#endif

#ifdef LIBRECONNECT_HAS_ZLIB
#include <zlib.h>
#endif

namespace {

constexpr int kTransferTimeoutMs = 180000;

constexpr char kVadUrl[] =
    "https://huggingface.co/TelegramMessenger/TinyASR/resolve/main/models/silero_vad.onnx.gz";
constexpr char kVadSha256[] =
    "f6f4407b41e05e277e7f5cfd9b9ae957b1dfe763c6076a934734c0b448e09b31";

constexpr char kParaUrl[] =
    "https://huggingface.co/TelegramMessenger/TinyASR/resolve/main/models/tinypar.tpar.gz";
constexpr char kParaSha256[] =
    "0a1d94dd4580a67ba3a38946ff66681e2640bf02e411604410a12b6103896ac9";

constexpr char kEnFaUrl[] =
    "https://huggingface.co/TelegramMessenger/TinyASR/resolve/main/models/en-fa.tzf.gz";
constexpr char kEnFaSha256[] =
    "35464d05b0f542c898a1194fb7d5abcb99f2743760abcf4dc48934e08a0583c8";

constexpr char kFaUrl[] =
    "https://huggingface.co/TelegramMessenger/TinyASR/resolve/main/models/fa.tzf.gz";
constexpr char kFaSha256[] =
    "a80a02ad9ebf8d07b44ab748f7117a76406dab060b4db24d919095e4aab18d8e";


#ifndef LIBRECONNECT_HAS_ZLIB
class PureGzipDecoder
{
public:
    PureGzipDecoder(QFile &in, QSaveFile &out)
        : m_in(in)
        , m_out(out)
    {
    }

    bool decompress(QString *errorOut)
    {
        bool decodedAny = false;
        while (hasMoreInput()) {
            if (!decodeMember(errorOut)) {
                return false;
            }
            decodedAny = true;
        }
        if (!decodedAny) {
            setError(errorOut, QStringLiteral("Empty gzip stream."));
            return false;
        }
        if (!flushOut(errorOut)) {
            return false;
        }
        return true;
    }

private:
    static constexpr int kMaxBits = 15;
    static constexpr size_t kWindowSize = 32768;
    static constexpr size_t kWindowMask = kWindowSize - 1;

    struct HuffTable {
        std::array<int, kMaxBits + 1> count{};
        std::array<uint16_t, 320> symbols{};
        int maxSym = 0;

        bool build(const uint8_t *lengths, int numSymbols)
        {
            count.fill(0);
            maxSym = numSymbols;
            for (int i = 0; i < numSymbols; ++i) {
                if (lengths[i] > kMaxBits) {
                    return false;
                }
                if (lengths[i] > 0) {
                    ++count[static_cast<size_t>(lengths[i])];
                }
            }
            int left = 1;
            for (int len = 1; len <= kMaxBits; ++len) {
                left <<= 1;
                left -= count[static_cast<size_t>(len)];
                if (left < 0) {
                    return false;
                }
            }
            std::array<int, kMaxBits + 1> offsets{};
            for (int len = 1; len < kMaxBits; ++len) {
                offsets[static_cast<size_t>(len + 1)] =
                    offsets[static_cast<size_t>(len)] + count[static_cast<size_t>(len)];
            }
            for (int sym = 0; sym < numSymbols; ++sym) {
                const uint8_t len = lengths[sym];
                if (len != 0) {
                    symbols[static_cast<size_t>(offsets[len]++)] = static_cast<uint16_t>(sym);
                }
            }
            return true;
        }
    };

    static void setError(QString *errorOut, const QString &msg)
    {
        if (errorOut) {
            *errorOut = msg;
        }
    }

    static const std::array<uint32_t, 256> &crc32Table()
    {
        static const std::array<uint32_t, 256> table = []() {
            std::array<uint32_t, 256> t{};
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) {
                    c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
                }
                t[i] = c;
            }
            return t;
        }();
        return table;
    }

    bool refillInput()
    {
        if (m_inPos < m_inLen) {
            return true;
        }
        const qint64 n = m_in.read(reinterpret_cast<char *>(m_inBuf.data()),
                                   static_cast<qint64>(m_inBuf.size()));
        if (n <= 0) {
            m_inPos = 0;
            m_inLen = 0;
            return false;
        }
        m_inPos = 0;
        m_inLen = static_cast<size_t>(n);
        return true;
    }

    bool hasMoreInput()
    {
        if (m_bitCount >= 8) {
            return true;
        }
        return refillInput();
    }

    bool readByte(uint8_t &outByte)
    {
        if (m_bitCount >= 8) {
            outByte = static_cast<uint8_t>(m_bitBuf & 0xFFU);
            m_bitBuf >>= 8;
            m_bitCount -= 8;
            return true;
        }
        if (!refillInput()) {
            return false;
        }
        outByte = m_inBuf[m_inPos++];
        return true;
    }

    void alignToByte()
    {
        const int discard = m_bitCount & 7;
        m_bitBuf >>= discard;
        m_bitCount -= discard;
    }

    bool readBits(int count, uint32_t &outVal)
    {
        while (m_bitCount < count) {
            if (!refillInput()) {
                return false;
            }
            m_bitBuf |= (static_cast<uint64_t>(m_inBuf[m_inPos++]) << m_bitCount);
            m_bitCount += 8;
        }
        outVal = static_cast<uint32_t>(m_bitBuf & ((1ULL << count) - 1ULL));
        m_bitBuf >>= count;
        m_bitCount -= count;
        return true;
    }

    bool decodeSymbol(const HuffTable &table, int &outSym)
    {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!readBits(1, bit)) {
                return false;
            }
            code |= static_cast<int>(bit);
            const int cnt = table.count[static_cast<size_t>(len)];
            if (code - cnt < first) {
                outSym = static_cast<int>(table.symbols[static_cast<size_t>(index + (code - first))]);
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }

    bool flushOut(QString *errorOut)
    {
        if (m_outPos == 0) {
            return true;
        }
        if (m_out.write(reinterpret_cast<const char *>(m_outBuf.data()),
                        static_cast<qint64>(m_outPos)) != static_cast<qint64>(m_outPos)) {
            setError(errorOut, QStringLiteral("Failed writing decompressed file: %1").arg(m_out.errorString()));
            return false;
        }
        m_outPos = 0;
        return true;
    }

    bool emitByte(uint8_t b, QString *errorOut)
    {
        m_window[m_winPos] = b;
        m_winPos = (m_winPos + 1) & kWindowMask;
        ++m_memberOutBytes;
        m_memberCrc = crc32Table()[(m_memberCrc ^ b) & 0xFFU] ^ (m_memberCrc >> 8);
        m_outBuf[m_outPos++] = b;
        if (m_outPos == m_outBuf.size()) {
            return flushOut(errorOut);
        }
        return true;
    }

    bool readU16Le(uint16_t &val)
    {
        uint8_t lo = 0;
        uint8_t hi = 0;
        if (!readByte(lo) || !readByte(hi)) {
            return false;
        }
        val = static_cast<uint16_t>(lo | (static_cast<uint16_t>(hi) << 8));
        return true;
    }

    bool readU32Le(uint32_t &val)
    {
        uint16_t lo = 0;
        uint16_t hi = 0;
        if (!readU16Le(lo) || !readU16Le(hi)) {
            return false;
        }
        val = static_cast<uint32_t>(lo) | (static_cast<uint32_t>(hi) << 16);
        return true;
    }

    bool decodeMember(QString *errorOut)
    {
        alignToByte();
        uint8_t id1 = 0;
        uint8_t id2 = 0;
        uint8_t cm = 0;
        uint8_t flg = 0;
        if (!readByte(id1) || !readByte(id2) || !readByte(cm) || !readByte(flg)) {
            setError(errorOut, QStringLiteral("Truncated gzip header."));
            return false;
        }
        if (id1 != 0x1FU || id2 != 0x8BU || cm != 8U || (flg & 0xE0U) != 0U) {
            setError(errorOut, QStringLiteral("Invalid gzip header."));
            return false;
        }
        // Skip MTIME (4), XFL (1), OS (1)
        for (int i = 0; i < 6; ++i) {
            uint8_t dummy = 0;
            if (!readByte(dummy)) {
                setError(errorOut, QStringLiteral("Truncated gzip header fields."));
                return false;
            }
        }
        if (flg & 0x04U) { // FEXTRA
            uint16_t xlen = 0;
            if (!readU16Le(xlen)) {
                setError(errorOut, QStringLiteral("Truncated gzip FEXTRA."));
                return false;
            }
            for (uint16_t i = 0; i < xlen; ++i) {
                uint8_t dummy = 0;
                if (!readByte(dummy)) {
                    setError(errorOut, QStringLiteral("Truncated gzip FEXTRA payload."));
                    return false;
                }
            }
        }
        if (flg & 0x08U) { // FNAME
            uint8_t c = 1;
            while (c != 0) {
                if (!readByte(c)) {
                    setError(errorOut, QStringLiteral("Truncated gzip FNAME."));
                    return false;
                }
            }
        }
        if (flg & 0x10U) { // FCOMMENT
            uint8_t c = 1;
            while (c != 0) {
                if (!readByte(c)) {
                    setError(errorOut, QStringLiteral("Truncated gzip FCOMMENT."));
                    return false;
                }
            }
        }
        if (flg & 0x02U) { // FHCRC
            uint16_t hcrc = 0;
            if (!readU16Le(hcrc)) {
                setError(errorOut, QStringLiteral("Truncated gzip FHCRC."));
                return false;
            }
        }

        m_memberCrc = 0xFFFFFFFFU;
        m_memberOutBytes = 0;

        for (;;) {
            uint32_t bfinal = 0;
            uint32_t btype = 0;
            if (!readBits(1, bfinal) || !readBits(2, btype)) {
                setError(errorOut, QStringLiteral("Unexpected end of deflate stream."));
                return false;
            }
            if (btype == 0U) {
                if (!decodeStoredBlock(errorOut)) {
                    return false;
                }
            } else if (btype == 1U) {
                HuffTable litLen;
                HuffTable dist;
                buildFixedTables(litLen, dist);
                if (!decodeHuffmanBlock(litLen, dist, errorOut)) {
                    return false;
                }
            } else if (btype == 2U) {
                HuffTable litLen;
                HuffTable dist;
                if (!readDynamicTables(litLen, dist, errorOut)
                    || !decodeHuffmanBlock(litLen, dist, errorOut)) {
                    return false;
                }
            } else {
                setError(errorOut, QStringLiteral("Invalid deflate block type."));
                return false;
            }
            if (bfinal != 0U) {
                break;
            }
        }

        alignToByte();
        uint32_t expectedCrc = 0;
        uint32_t expectedIsize = 0;
        if (!readU32Le(expectedCrc) || !readU32Le(expectedIsize)) {
            setError(errorOut, QStringLiteral("Truncated gzip trailer."));
            return false;
        }
        const uint32_t actualCrc = m_memberCrc ^ 0xFFFFFFFFU;
        const uint32_t actualIsize = static_cast<uint32_t>(m_memberOutBytes & 0xFFFFFFFFULL);
        if (actualCrc != expectedCrc || actualIsize != expectedIsize) {
            setError(errorOut, QStringLiteral("Gzip CRC32 or size mismatch."));
            return false;
        }
        return true;
    }

    bool decodeStoredBlock(QString *errorOut)
    {
        alignToByte();
        uint16_t len = 0;
        uint16_t nlen = 0;
        if (!readU16Le(len) || !readU16Le(nlen)) {
            setError(errorOut, QStringLiteral("Truncated stored deflate block."));
            return false;
        }
        if (static_cast<uint16_t>(len ^ nlen) != 0xFFFFU) {
            setError(errorOut, QStringLiteral("Corrupted stored deflate block length."));
            return false;
        }
        for (uint16_t i = 0; i < len; ++i) {
            uint8_t b = 0;
            if (!readByte(b)) {
                setError(errorOut, QStringLiteral("Unexpected EOF in stored deflate block."));
                return false;
            }
            if (!emitByte(b, errorOut)) {
                return false;
            }
        }
        return true;
    }

    static void buildFixedTables(HuffTable &litLen, HuffTable &dist)
    {
        std::array<uint8_t, 288> litLengths{};
        for (int i = 0; i <= 143; ++i) litLengths[static_cast<size_t>(i)] = 8;
        for (int i = 144; i <= 255; ++i) litLengths[static_cast<size_t>(i)] = 9;
        for (int i = 256; i <= 279; ++i) litLengths[static_cast<size_t>(i)] = 7;
        for (int i = 280; i <= 287; ++i) litLengths[static_cast<size_t>(i)] = 8;
        litLen.build(litLengths.data(), 288);

        std::array<uint8_t, 32> distLengths{};
        distLengths.fill(5);
        dist.build(distLengths.data(), 32);
    }

    bool readDynamicTables(HuffTable &litLen, HuffTable &dist, QString *errorOut)
    {
        uint32_t hlitRaw = 0;
        uint32_t hdistRaw = 0;
        uint32_t hclenRaw = 0;
        if (!readBits(5, hlitRaw) || !readBits(5, hdistRaw) || !readBits(4, hclenRaw)) {
            setError(errorOut, QStringLiteral("Truncated dynamic Huffman header."));
            return false;
        }
        const int hlit = static_cast<int>(hlitRaw) + 257;
        const int hdist = static_cast<int>(hdistRaw) + 1;
        const int hclen = static_cast<int>(hclenRaw) + 4;
        if (hlit > 286 || hdist > 30) {
            setError(errorOut, QStringLiteral("Invalid dynamic Huffman table counts."));
            return false;
        }

        static constexpr std::array<int, 19> kOrder = {
            16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
        };
        std::array<uint8_t, 19> clLengths{};
        for (int i = 0; i < hclen; ++i) {
            uint32_t v = 0;
            if (!readBits(3, v)) {
                setError(errorOut, QStringLiteral("Truncated code-length alphabet."));
                return false;
            }
            clLengths[static_cast<size_t>(kOrder[static_cast<size_t>(i)])] = static_cast<uint8_t>(v);
        }

        HuffTable clTable;
        if (!clTable.build(clLengths.data(), 19)) {
            setError(errorOut, QStringLiteral("Invalid code-length Huffman table."));
            return false;
        }

        const int totalCodes = hlit + hdist;
        std::array<uint8_t, 320> allLengths{};
        int idx = 0;
        while (idx < totalCodes) {
            int sym = 0;
            if (!decodeSymbol(clTable, sym)) {
                setError(errorOut, QStringLiteral("Failed decoding dynamic code lengths."));
                return false;
            }
            if (sym < 16) {
                allLengths[static_cast<size_t>(idx++)] = static_cast<uint8_t>(sym);
            } else if (sym == 16) {
                if (idx == 0) {
                    setError(errorOut, QStringLiteral("Invalid repeat-previous code at start."));
                    return false;
                }
                uint32_t extra = 0;
                if (!readBits(2, extra)) {
                    setError(errorOut, QStringLiteral("Truncated repeat-previous count."));
                    return false;
                }
                const int rep = 3 + static_cast<int>(extra);
                if (idx + rep > totalCodes) {
                    setError(errorOut, QStringLiteral("Dynamic code-length table overflow."));
                    return false;
                }
                const uint8_t prev = allLengths[static_cast<size_t>(idx - 1)];
                for (int r = 0; r < rep; ++r) {
                    allLengths[static_cast<size_t>(idx++)] = prev;
                }
            } else if (sym == 17 || sym == 18) {
                uint32_t extra = 0;
                const int bits = (sym == 17) ? 3 : 7;
                const int base = (sym == 17) ? 3 : 11;
                if (!readBits(bits, extra)) {
                    setError(errorOut, QStringLiteral("Truncated zero-repeat count."));
                    return false;
                }
                const int rep = base + static_cast<int>(extra);
                if (idx + rep > totalCodes) {
                    setError(errorOut, QStringLiteral("Dynamic zero-repeat overflow."));
                    return false;
                }
                for (int r = 0; r < rep; ++r) {
                    allLengths[static_cast<size_t>(idx++)] = 0;
                }
            } else {
                setError(errorOut, QStringLiteral("Invalid code-length symbol."));
                return false;
            }
        }

        if (allLengths[256] == 0
            || !litLen.build(allLengths.data(), hlit)
            || !dist.build(allLengths.data() + hlit, hdist)) {
            setError(errorOut, QStringLiteral("Invalid dynamic Huffman tables."));
            return false;
        }
        return true;
    }

    bool decodeHuffmanBlock(const HuffTable &litLen, const HuffTable &dist, QString *errorOut)
    {
        static constexpr std::array<uint16_t, 29> kLenBase = {
            3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
            35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
        };
        static constexpr std::array<uint8_t, 29> kLenExtra = {
            0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
            3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
        };
        static constexpr std::array<uint16_t, 30> kDistBase = {
            1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
            257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
        };
        static constexpr std::array<uint8_t, 30> kDistExtra = {
            0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
            7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
        };

        for (;;) {
            int sym = 0;
            if (!decodeSymbol(litLen, sym)) {
                setError(errorOut, QStringLiteral("Corrupted deflate literal/length symbol."));
                return false;
            }
            if (sym < 256) {
                if (!emitByte(static_cast<uint8_t>(sym), errorOut)) {
                    return false;
                }
            } else if (sym == 256) {
                return true;
            } else if (sym <= 285) {
                const size_t lenIdx = static_cast<size_t>(sym - 257);
                uint32_t extra = 0;
                if (kLenExtra[lenIdx] > 0 && !readBits(kLenExtra[lenIdx], extra)) {
                    setError(errorOut, QStringLiteral("Truncated length extra bits."));
                    return false;
                }
                const uint32_t matchLen = kLenBase[lenIdx] + extra;

                int distSym = 0;
                if (!decodeSymbol(dist, distSym) || distSym >= 30) {
                    setError(errorOut, QStringLiteral("Corrupted deflate distance symbol."));
                    return false;
                }
                const size_t distIdx = static_cast<size_t>(distSym);
                uint32_t distExtra = 0;
                if (kDistExtra[distIdx] > 0 && !readBits(kDistExtra[distIdx], distExtra)) {
                    setError(errorOut, QStringLiteral("Truncated distance extra bits."));
                    return false;
                }
                const uint32_t distance = kDistBase[distIdx] + distExtra;
                if (distance == 0U || distance > kWindowSize || static_cast<uint64_t>(distance) > m_memberOutBytes) {
                    setError(errorOut, QStringLiteral("Invalid deflate back-reference distance."));
                    return false;
                }
                for (uint32_t i = 0; i < matchLen; ++i) {
                    const size_t srcPos = (m_winPos - distance) & kWindowMask;
                    if (!emitByte(m_window[srcPos], errorOut)) {
                        return false;
                    }
                }
            } else {
                setError(errorOut, QStringLiteral("Invalid deflate symbol (> 285)."));
                return false;
            }
        }
    }

    QFile &m_in;
    QSaveFile &m_out;
    std::array<uint8_t, 65536> m_inBuf{};
    size_t m_inPos = 0;
    size_t m_inLen = 0;
    uint64_t m_bitBuf = 0;
    int m_bitCount = 0;

    std::array<uint8_t, 65536> m_outBuf{};
    size_t m_outPos = 0;
    std::array<uint8_t, kWindowSize> m_window{};
    size_t m_winPos = 0;
    uint32_t m_memberCrc = 0xFFFFFFFFU;
    uint64_t m_memberOutBytes = 0;
};
#endif

} // namespace

TinyAsrManager::TinyAsrManager(QObject *parent)
    : QObject(parent)
{
    refreshStatus();
}

TinyAsrManager::~TinyAsrManager()
{
    cancelInstallInternal(false);
}

bool TinyAsrManager::supported() const
{
#ifdef LIBRECONNECT_HAS_TINYASR
    return true;
#else
    return false;
#endif
}

int TinyAsrManager::apiVersion() const
{
#ifdef LIBRECONNECT_HAS_TINYASR
    return static_cast<int>(tinyasr_version());
#else
    return 0;
#endif
}

QString TinyAsrManager::normalizeModelId(const QString &modelId)
{
    const QString trimmed = modelId.trimmed().toLower();
    if (trimmed == QStringLiteral("fa")) {
        return QStringLiteral("fa");
    }
    return QStringLiteral("en-fa");
}

void TinyAsrManager::setSelectedModel(const QString &modelId)
{
    const QString normalized = normalizeModelId(modelId);
    if (m_selectedModel == normalized) {
        return;
    }
    if (m_downloading) {
        cancelInstallInternal(true);
    }
    m_selectedModel = normalized;
    emit selectedModelChanged();
    refreshStatus();
}

QString TinyAsrManager::installBaseDir() const
{
    if (!m_overrideInstallDir.isEmpty()) {
        return m_overrideInstallDir;
    }
    const QString appLocalData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (appLocalData.isEmpty()) {
        return {};
    }
    return QDir(QDir(appLocalData).filePath(QStringLiteral("models"))).filePath(QStringLiteral("tinyasr"));
}

QVector<TinyAsrManager::ArtifactSpec> TinyAsrManager::plannedArtifacts(const QString &modelId) const
{
    if (!m_overrideArtifacts.isEmpty()) {
        return m_overrideArtifacts;
    }

    const QString normalized = normalizeModelId(modelId);
    QVector<ArtifactSpec> list;
    list.reserve(3);

    list.append(ArtifactSpec{
        tr("Silero VAD model"),
        QUrl(QString::fromLatin1(kVadUrl)),
        QStringLiteral("silero_vad.onnx"),
        QByteArray::fromRawData(kVadSha256, sizeof(kVadSha256) - 1),
        true,
        2204103
    });
    list.append(ArtifactSpec{
        tr("TinyASR paragraph formatter"),
        QUrl(QString::fromLatin1(kParaUrl)),
        QStringLiteral("tinypar.tpar"),
        QByteArray::fromRawData(kParaSha256, sizeof(kParaSha256) - 1),
        true,
        809036
    });

    if (normalized == QStringLiteral("fa")) {
        list.append(ArtifactSpec{
            tr("Persian speech model (fa)"),
            QUrl(QString::fromLatin1(kFaUrl)),
            QStringLiteral("fa.tzf"),
            QByteArray::fromRawData(kFaSha256, sizeof(kFaSha256) - 1),
            true,
            40114515
        });
    } else {
        list.append(ArtifactSpec{
            tr("Persian + English speech model (en-fa)"),
            QUrl(QString::fromLatin1(kEnFaUrl)),
            QStringLiteral("en-fa.tzf"),
            QByteArray::fromRawData(kEnFaSha256, sizeof(kEnFaSha256) - 1),
            true,
            34619127
        });
    }

    return list;
}

bool TinyAsrManager::verifyFileSha256(const QString &filePath, const QByteArray &expectedHexLower)
{
    if (filePath.isEmpty() || expectedHexLower.size() != 64) {
        return false;
    }
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    if (!hasher.addData(&f)) {
        return false;
    }
    return hasher.result().toHex() == expectedHexLower.toLower();
}

bool TinyAsrManager::decompressGzipFile(const QString &gzPath, const QString &outPath, QString *errorOut)
{
    QFile inFile(gzPath);
    if (!inFile.open(QIODevice::ReadOnly)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Could not open compressed file: %1").arg(inFile.errorString());
        }
        return false;
    }

#ifdef LIBRECONNECT_HAS_ZLIB
    QSaveFile outFile(outPath);
    if (!outFile.open(QIODevice::WriteOnly)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Could not open output file: %1").arg(outFile.errorString());
        }
        return false;
    }

    z_stream zs{};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
        if (errorOut) {
            *errorOut = QStringLiteral("Failed to initialize zlib gzip decoder.");
        }
        return false;
    }

    auto cleanup = qScopeGuard([&zs]() { inflateEnd(&zs); });

    std::array<unsigned char, 65536> inBuf{};
    std::array<unsigned char, 65536> outBuf{};
    bool finishedAtLeastOneMember = false;

    for (;;) {
        if (zs.avail_in == 0) {
            const qint64 bytesRead = inFile.read(reinterpret_cast<char *>(inBuf.data()),
                                                 static_cast<qint64>(inBuf.size()));
            if (bytesRead < 0) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Error reading gzip stream: %1").arg(inFile.errorString());
                }
                outFile.cancelWriting();
                return false;
            }
            if (bytesRead == 0) {
                if (finishedAtLeastOneMember) {
                    break;
                }
                if (errorOut) {
                    *errorOut = QStringLiteral("Unexpected end of gzip stream.");
                }
                outFile.cancelWriting();
                return false;
            }
            zs.avail_in = static_cast<uInt>(bytesRead);
            zs.next_in = inBuf.data();
        }

        zs.avail_out = static_cast<uInt>(outBuf.size());
        zs.next_out = outBuf.data();
        const int ret = inflate(&zs, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            if (errorOut) {
                *errorOut = QStringLiteral("Corrupted gzip data (zlib error %1).").arg(ret);
            }
            outFile.cancelWriting();
            return false;
        }
        const qint64 produced = static_cast<qint64>(outBuf.size() - zs.avail_out);
        if (produced > 0
            && outFile.write(reinterpret_cast<const char *>(outBuf.data()), produced) != produced) {
            if (errorOut) {
                *errorOut = QStringLiteral("Failed writing decompressed file: %1").arg(outFile.errorString());
            }
            outFile.cancelWriting();
            return false;
        }

        if (ret == Z_STREAM_END) {
            finishedAtLeastOneMember = true;
            if (zs.avail_in > 0 || !inFile.atEnd()) {
                // Support concatenated multi-member gzip streams; trailing garbage fails on next inflate().
                if (inflateReset(&zs) != Z_OK) {
                    if (errorOut) {
                        *errorOut = QStringLiteral("Failed to reset zlib decoder for next gzip member.");
                    }
                    outFile.cancelWriting();
                    return false;
                }
                finishedAtLeastOneMember = false;
            } else {
                break;
            }
        }
    }

    if (!outFile.commit()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Failed committing decompressed file: %1").arg(outFile.errorString());
        }
        return false;
    }
    return true;
#else
    QSaveFile outFile(outPath);
    if (!outFile.open(QIODevice::WriteOnly)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Could not open output file: %1").arg(outFile.errorString());
        }
        return false;
    }

    PureGzipDecoder decoder(inFile, outFile);
    if (!decoder.decompress(errorOut)) {
        outFile.cancelWriting();
        return false;
    }

    if (!outFile.commit()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Failed committing decompressed file: %1").arg(outFile.errorString());
        }
        return false;
    }
    return true;
#endif
}

void TinyAsrManager::refreshStatus()
{
    const QString baseDir = installBaseDir();
    const QVector<ArtifactSpec> artifacts = plannedArtifacts(m_selectedModel);

    bool allValid = !baseDir.isEmpty() && !artifacts.isEmpty();
    qint64 totalBytes = 0;
    QString newVadPath;
    QString newParaPath;
    QString newModelPath;

    if (!baseDir.isEmpty()) {
        const QDir dir(baseDir);
        for (const ArtifactSpec &spec : artifacts) {
            const QString path = dir.filePath(spec.targetFileName);
            const QFileInfo fi(path);
            const bool sizeOk = (spec.expectedSizeBytes > 0)
                ? (fi.size() == spec.expectedSizeBytes)
                : (fi.size() > 0);
            const bool exists = fi.exists() && fi.isFile() && sizeOk;
            if (!exists) {
                allValid = false;
                continue;
            }
            totalBytes += fi.size();
            if (spec.targetFileName.endsWith(QStringLiteral(".onnx"))) {
                newVadPath = path;
            } else if (spec.targetFileName.endsWith(QStringLiteral(".tpar"))) {
                newParaPath = path;
            } else {
                newModelPath = path;
            }
        }
    }

    const QString newSizeText = totalBytes > 0 ? LibreConnect::FormatUtils::formatBytes(totalBytes) : QString();
    const bool changed = (m_installed != allValid)
        || (m_modelPath != newModelPath)
        || (m_vadPath != newVadPath)
        || (m_paraPath != newParaPath)
        || (m_installedSizeText != newSizeText);

    m_installed = allValid;
    m_modelPath = newModelPath;
    m_vadPath = newVadPath;
    m_paraPath = newParaPath;
    m_installedSizeText = newSizeText;

    if (changed) {
        emit stateChanged();
    }
}

void TinyAsrManager::install(const QString &modelId)
{
    if (!modelId.trimmed().isEmpty()) {
        setSelectedModel(modelId);
    }

    if (m_downloading) {
        return;
    }

    const QString baseDir = installBaseDir();
    if (baseDir.isEmpty() || !QDir().mkpath(baseDir)) {
        m_errorMessage = tr("Could not create TinyASR model directory.");
        emit stateChanged();
        emit installFailed(m_errorMessage);
        return;
    }

    m_pendingArtifacts = plannedArtifacts(m_selectedModel);
    if (m_pendingArtifacts.isEmpty()) {
        m_errorMessage = tr("No TinyASR model artifacts configured.");
        emit stateChanged();
        emit installFailed(m_errorMessage);
        return;
    }

    m_errorMessage.clear();
    m_downloading = true;
    m_progress = 0.0;
    m_statusText = tr("Preparing TinyASR download...");
    ++m_installSerial;
    emit stateChanged();
    emit progressChanged();

    startNextArtifact(m_installSerial, 0);
}

void TinyAsrManager::startNextArtifact(int serial, int index)
{
    if (serial != m_installSerial || !m_downloading) {
        return;
    }

    if (index >= m_pendingArtifacts.size()) {
        m_downloading = false;
        m_progress = 1.0;
        m_statusText = tr("TinyASR models installed");
        refreshStatus();
        emit stateChanged();
        emit progressChanged();
        emit installCompleted();
        return;
    }

    const ArtifactSpec spec = m_pendingArtifacts.at(index);
    const QString finalPath = QDir(installBaseDir()).filePath(spec.targetFileName);

    // Reuse already-verified shared artifacts (e.g. silero_vad.onnx / tinypar.tpar when switching models).
    if (verifyFileSha256(finalPath, spec.expectedSha256Hex)) {
        m_progress = static_cast<double>(index + 1) / static_cast<double>(m_pendingArtifacts.size());
        emit progressChanged();
        startNextArtifact(serial, index + 1);
        return;
    }

    m_statusText = tr("Downloading %1 (%2/%3)...")
                       .arg(spec.label)
                       .arg(index + 1)
                       .arg(m_pendingArtifacts.size());
    emit progressChanged();

    QNetworkRequest req(spec.url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(kTransferTimeoutMs);

    const QString partPath = finalPath + (spec.gzipped ? QStringLiteral(".gz.part") : QStringLiteral(".part"));
    auto outFile = std::make_shared<QSaveFile>(partPath);
    if (!outFile->open(QIODevice::WriteOnly)) {
        m_downloading = false;
        m_errorMessage = tr("Could not write %1: %2").arg(spec.targetFileName, outFile->errorString());
        emit stateChanged();
        emit installFailed(m_errorMessage);
        return;
    }

    QNetworkReply *reply = m_nam.get(req);
    m_activeReply = reply;

    connect(reply, &QNetworkReply::readyRead, this, [this, reply, outFile, serial]() {
        if (serial != m_installSerial || !m_downloading) {
            return;
        }
        const QByteArray chunk = reply->readAll();
        if (!chunk.isEmpty() && outFile->write(chunk) != chunk.size()) {
            m_errorMessage = tr("Disk write failed: %1").arg(outFile->errorString());
            reply->abort();
        }
    });

    connect(reply, &QNetworkReply::downloadProgress, this, [this, serial, index](qint64 rec, qint64 tot) {
        if (serial != m_installSerial || !m_downloading) {
            return;
        }
        const double stepFraction = tot > 0
            ? std::clamp(static_cast<double>(rec) / static_cast<double>(tot), 0.0, 1.0)
            : 0.0;
        m_progress = (static_cast<double>(index) + stepFraction) / static_cast<double>(m_pendingArtifacts.size());
        emit progressChanged();
    });

    connect(reply, &QNetworkReply::finished, this, [this, reply, outFile, serial, index, spec, finalPath, partPath]() {
        reply->deleteLater();
        if (m_activeReply == reply) {
            m_activeReply = nullptr;
        }

        if (serial != m_installSerial || !m_downloading) {
            outFile->cancelWriting();
            QFile::remove(partPath);
            return;
        }

        const QByteArray tail = reply->readAll();
        if (!tail.isEmpty()) {
            outFile->write(tail);
        }

        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool badHttpStatus = (httpStatus != 0 && (httpStatus < 200 || httpStatus >= 300));
        if (reply->error() != QNetworkReply::NoError || badHttpStatus) {
            outFile->cancelWriting();
            QFile::remove(partPath);
            m_downloading = false;
            if (m_errorMessage.isEmpty()) {
                m_errorMessage = badHttpStatus
                    ? tr("Download failed for %1 (HTTP %2).").arg(spec.label).arg(httpStatus)
                    : tr("Download failed for %1: %2").arg(spec.label, reply->errorString());
            }
            emit stateChanged();
            emit installFailed(m_errorMessage);
            return;
        }

        if (!outFile->commit()) {
            QFile::remove(partPath);
            m_downloading = false;
            m_errorMessage = tr("Failed to save %1: %2").arg(spec.targetFileName, outFile->errorString());
            emit stateChanged();
            emit installFailed(m_errorMessage);
            return;
        }

        if (spec.gzipped) {
            m_statusText = tr("Decompressing %1...").arg(spec.label);
            emit progressChanged();
            QString gunzipErr;
            const bool ok = decompressGzipFile(partPath, finalPath, &gunzipErr);
            QFile::remove(partPath);
            if (!ok) {
                QFile::remove(finalPath);
                m_downloading = false;
                m_errorMessage = tr("Failed to decompress %1: %2").arg(spec.label, gunzipErr);
                emit stateChanged();
                emit installFailed(m_errorMessage);
                return;
            }
        } else {
            QFile::remove(finalPath);
            if (!QFile::rename(partPath, finalPath)) {
                QFile::remove(partPath);
                m_downloading = false;
                m_errorMessage = tr("Failed to finalize %1.").arg(spec.targetFileName);
                emit stateChanged();
                emit installFailed(m_errorMessage);
                return;
            }
        }

        if (!verifyFileSha256(finalPath, spec.expectedSha256Hex)) {
            QFile::remove(finalPath);
            m_downloading = false;
            m_errorMessage = tr("Integrity check (SHA-256) failed for %1.").arg(spec.label);
            emit stateChanged();
            emit installFailed(m_errorMessage);
            return;
        }

        startNextArtifact(serial, index + 1);
    });
}

void TinyAsrManager::cancelInstall()
{
    cancelInstallInternal(true);
}

void TinyAsrManager::cancelInstallInternal(bool emitSignals)
{
    if (!m_downloading && !m_activeReply) {
        return;
    }
    ++m_installSerial;
    m_downloading = false;
    m_statusText.clear();
    if (m_activeReply) {
        m_activeReply->abort();
        m_activeReply = nullptr;
    }
    if (emitSignals) {
        emit stateChanged();
        emit progressChanged();
    }
}

void TinyAsrManager::uninstall()
{
    cancelInstallInternal(false);
    const QString baseDir = installBaseDir();
    if (!baseDir.isEmpty()) {
        QDir dir(baseDir);
        if (dir.exists()) {
            dir.removeRecursively();
        }
    }
    m_errorMessage.clear();
    m_statusText.clear();
    m_progress = 0.0;
    refreshStatus();
    emit stateChanged();
    emit progressChanged();
}

void TinyAsrManager::setOverrideConfigForTest(const QString &installDir, const QVector<ArtifactSpec> &artifacts)
{
    m_overrideInstallDir = installDir;
    m_overrideArtifacts = artifacts;
    refreshStatus();
}
