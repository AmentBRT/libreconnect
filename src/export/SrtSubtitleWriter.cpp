#include "SrtSubtitleWriter.h"

#include <QFile>
#include <QSaveFile>
#include <QStringConverter>
#include <QStringList>
#include <QTextStream>

#include <algorithm>
#include <cmath>

namespace LibreConnect {

namespace {

constexpr qint64 kBurstWindowMs = 1500;
constexpr int kMaxLinesPerCue = 4;
constexpr qint64 kDefaultDurationMs = 5000;
constexpr qint64 kMinReadableMs = 1500;
constexpr qint64 kCueGapMs = 100;
constexpr qint64 kTailReserveMs = 500;
constexpr qint64 kMinTailCueMs = 250;

constexpr int kSpeechCueMaxChars = 84;
constexpr int kSpeechCueLineWrapChars = 42;
constexpr double kSpeechCueMaxDurationSec = 6.0;
constexpr double kSpeechCueSilenceBreakSec = 1.0;

constexpr int kSegmentMaxChars = 220;
constexpr double kSegmentMaxDurationSec = 12.0;
constexpr double kSegmentSilenceBreakSec = 2.0;

struct SanitizedMsg {
    qint64 timeMs = 0;
    QStringList lines;
};

struct CueGroup {
    qint64 anchorMs = 0;
    qint64 startMs = 0;
    qint64 endMs = 0;
    QStringList lines;
};

bool endsWithSentencePunctuation(const QString &token)
{
    qsizetype idx = token.size() - 1;
    while (idx >= 0) {
        const QChar ch = token.at(idx);
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'') || ch == QLatin1Char(')')
            || ch == QLatin1Char(']') || ch == QChar(0x00BB) || ch == QChar(0x201D)) {
            --idx;
            continue;
        }
        break;
    }
    if (idx < 0) {
        return false;
    }
    const QChar last = token.at(idx);
    return last == QLatin1Char('.')
        || last == QLatin1Char('?')
        || last == QLatin1Char('!')
        || last == QChar(0x061F) // Arabic/Persian question mark ؟
        || last == QChar(0x061B) // Arabic/Persian semicolon ؛
        || last == QChar(0x2026); // Ellipsis …
}

bool endsWithClausePunctuation(const QString &token)
{
    if (token.isEmpty()) {
        return false;
    }
    const QChar last = token.at(token.size() - 1);
    return last == QLatin1Char(',')
        || last == QChar(0x060C) // Arabic/Persian comma ،
        || last == QLatin1Char(':')
        || last == QLatin1Char(';');
}

QString wrapSubtitleTwoLines(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.size() <= kSpeechCueLineWrapChars) {
        return trimmed;
    }

    const qsizetype target = trimmed.size() / 2;
    qsizetype bestSplit = -1;
    qsizetype bestDist = trimmed.size();
    for (qsizetype i = 1; i < trimmed.size() - 1; ++i) {
        if (trimmed.at(i) == QLatin1Char(' ')) {
            const qsizetype dist = std::abs(i - target);
            if (dist < bestDist) {
                bestDist = dist;
                bestSplit = i;
            }
        }
    }

    if (bestSplit <= 0) {
        return trimmed;
    }
    return trimmed.left(bestSplit).trimmed() + QLatin1Char('\n') + trimmed.mid(bestSplit + 1).trimmed();
}

QStringList sanitizeCueLines(const QString &raw)
{
    QString normalized = raw;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const QStringList rawLines = normalized.split(QLatin1Char('\n'));
    QStringList nonEmptyLines;
    nonEmptyLines.reserve(rawLines.size());
    for (const QString &line : rawLines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            nonEmptyLines.append(trimmed);
        }
    }
    return nonEmptyLines;
}

QString sanitizeSender(const QString &raw)
{
    QString normalized = raw;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    normalized.replace(QLatin1Char('\r'), QLatin1Char(' '));
    normalized.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return normalized.trimmed();
}

QString formatSrtTimeMs(qint64 totalMs)
{
    const qint64 clampedMs = (std::max)(qint64{0}, totalMs);
    const qint64 ms = clampedMs % 1000;
    const qint64 totalSec = clampedMs / 1000;
    const qint64 s = totalSec % 60;
    const qint64 m = (totalSec / 60) % 60;
    const qint64 h = totalSec / 3600;
    return QStringLiteral("%1:%2:%3,%4")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'))
        .arg(ms, 3, 10, QLatin1Char('0'));
}

qint64 secToMs(double sec)
{
    const double safeSec = (std::isfinite(sec) && sec > 0.0)
                               ? (std::min)(sec, 86400.0 * 365.0)
                               : 0.0;
    return (std::max)(qint64{0}, static_cast<qint64>(std::llround(safeSec * 1000.0)));
}

} // namespace

QString formatSrtTime(double sec)
{
    return formatSrtTimeMs(secToMs(sec));
}

QString formatChatSrt(const QVector<ChatEntry> &messages, double totalDuration)
{
    if (messages.isEmpty()) {
        return {};
    }

    const bool hasPositiveDuration = std::isfinite(totalDuration) && totalDuration > 0.0;
    const qint64 totalMs = hasPositiveDuration ? (std::max)(qint64{1}, secToMs(totalDuration)) : 0;

    QVector<SanitizedMsg> sanitized;
    sanitized.reserve(messages.size());
    for (const ChatEntry &msg : messages) {
        QStringList lines = sanitizeCueLines(msg.text);
        if (lines.isEmpty()) {
            continue;
        }
        const QString sender = sanitizeSender(msg.sender);
        if (!sender.isEmpty()) {
            lines[0] = sender + QStringLiteral(": ") + lines.at(0);
        }

        qint64 timeMs = secToMs(msg.recordingTimeSec);
        if (hasPositiveDuration) {
            timeMs = (std::min)(timeMs, totalMs);
        }

        for (qsizetype off = 0; off < lines.size(); off += kMaxLinesPerCue) {
            SanitizedMsg chunk;
            chunk.timeMs = timeMs;
            chunk.lines = lines.mid(off, kMaxLinesPerCue);
            sanitized.append(std::move(chunk));
        }
    }

    if (sanitized.isEmpty()) {
        return {};
    }

    std::stable_sort(sanitized.begin(), sanitized.end(), [](const SanitizedMsg &a, const SanitizedMsg &b) {
        return a.timeMs < b.timeMs;
    });

    QVector<CueGroup> groups;
    groups.reserve(sanitized.size());
    for (const SanitizedMsg &msg : sanitized) {
        if (!groups.isEmpty()
            && (msg.timeMs - groups.last().anchorMs) < kBurstWindowMs
            && (groups.last().lines.size() + msg.lines.size()) <= kMaxLinesPerCue) {
            groups.last().lines.append(msg.lines);
        } else {
            CueGroup g;
            g.anchorMs = msg.timeMs;
            g.lines = msg.lines;
            groups.append(std::move(g));
        }
    }

    for (qsizetype i = 0; i < groups.size(); ++i) {
        const qint64 minStart = (i == 0) ? 0 : (groups.at(i - 1).endMs + kCueGapMs);
        qint64 startMs = (std::max)(groups.at(i).anchorMs, minStart);
        if (hasPositiveDuration && i == groups.size() - 1) {
            const qint64 tailAnchor = (std::max)(qint64{0}, totalMs - kTailReserveMs);
            if (startMs > tailAnchor && tailAnchor >= minStart) {
                startMs = tailAnchor;
            }
        }

        qint64 targetEnd = startMs + kDefaultDurationMs;
        if (i + 1 < groups.size()) {
            const qint64 nextAnchor = groups.at(i + 1).anchorMs;
            if (nextAnchor >= startMs + kMinReadableMs + kCueGapMs) {
                targetEnd = (std::min)(targetEnd, nextAnchor - kCueGapMs);
            } else {
                targetEnd = (std::min)(targetEnd, startMs + kMinReadableMs);
            }
        }

        groups[i].startMs = startMs;
        groups[i].endMs = (std::max)(startMs + 100, targetEnd);
    }

    if (hasPositiveDuration && groups.last().endMs > totalMs) {
        const qsizetype n = groups.size();
        qsizetype tailStart = n - 1;
        while (tailStart > 0 && groups.at(tailStart).startMs >= totalMs - kMinTailCueMs
               && groups.at(tailStart).startMs <= groups.at(tailStart - 1).endMs + kCueGapMs) {
            --tailStart;
        }
        while (tailStart > 0 && groups.at(tailStart).startMs == groups.at(tailStart - 1).endMs + kCueGapMs
               && groups.at(tailStart - 1).endMs >= totalMs - kMinTailCueMs) {
            --tailStart;
        }

        qint64 minAllowed = 0;
        if (tailStart > 0) {
            minAllowed = groups.at(tailStart - 1).endMs + kCueGapMs;
            if (totalMs - minAllowed < kMinTailCueMs) {
                const qint64 desiredMin = (std::max)(qint64{0}, totalMs - kTailReserveMs);
                if (groups.at(tailStart - 1).startMs + kMinTailCueMs <= desiredMin - kCueGapMs) {
                    groups[tailStart - 1].endMs = (std::max)(groups.at(tailStart - 1).startMs + 1, desiredMin - kCueGapMs);
                    minAllowed = groups.at(tailStart - 1).endMs + kCueGapMs;
                } else {
                    --tailStart;
                    minAllowed = (tailStart > 0) ? (groups.at(tailStart - 1).endMs + kCueGapMs) : 0;
                }
            }
        }

        qint64 windowStart = std::clamp(
            groups.at(tailStart).anchorMs,
            minAllowed,
            (std::max)(minAllowed, totalMs - kTailReserveMs));
        if (windowStart >= totalMs) {
            windowStart = (std::max)(minAllowed, totalMs - 1);
        }
        const qint64 availMs = (std::max)(qint64{1}, totalMs - windowStart);
        const qsizetype maxFit = (std::max)(qsizetype{1}, static_cast<qsizetype>(availMs / kMinTailCueMs));

        while (groups.size() - tailStart > maxFit && groups.size() - tailStart > 1) {
            CueGroup removed = groups.takeLast();
            CueGroup &prev = groups.last();
            for (const QString &line : std::as_const(removed.lines)) {
                if (prev.lines.size() >= kMaxLinesPerCue) {
                    break;
                }
                prev.lines.append(line);
            }
        }

        const qsizetype k = groups.size() - tailStart;
        if (k == 1) {
            groups[tailStart].startMs = windowStart;
            groups[tailStart].endMs = totalMs;
        } else {
            const qint64 gap = (availMs >= k * (kMinTailCueMs + 50)) ? 50 : 0;
            for (qsizetype j = 0; j < k; ++j) {
                const qint64 s = windowStart + (availMs * j) / k;
                const qint64 nextS = windowStart + (availMs * (j + 1)) / k;
                const qint64 e = (j + 1 < k) ? (std::max)(s + 1, nextS - gap) : totalMs;
                groups[tailStart + j].startMs = s;
                groups[tailStart + j].endMs = e;
            }
        }
    }

    QString result;
    QTextStream out(&result);

    for (qsizetype i = 0; i < groups.size(); ++i) {
        const CueGroup &cue = groups.at(i);
        out << (i + 1) << '\n';
        out << formatSrtTimeMs(cue.startMs) << " --> " << formatSrtTimeMs(cue.endMs) << '\n';
        out << cue.lines.join(QLatin1Char('\n')) << "\n\n";
    }

    return result;
}

bool writeChatSrtFile(const QVector<ChatEntry> &messages,
                      double totalDuration,
                      const QString &srtPath)
{
    const QString content = formatChatSrt(messages, totalDuration);
    if (content.isEmpty()) {
        return false;
    }

    QSaveFile file(srtPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }

    QTextStream out(&file);
    out.setEncoding(QStringConverter::Utf8);
    out << content;
    out.flush();
    if (out.status() != QTextStream::Ok) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

QVector<TranscriptSegment> groupWordsIntoSegments(const QVector<TranscriptWord> &words)
{
    QVector<TranscriptSegment> segments;
    if (words.isEmpty()) {
        return segments;
    }

    QVector<TranscriptWord> sorted = words;
    std::stable_sort(sorted.begin(), sorted.end(), [](const TranscriptWord &a, const TranscriptWord &b) {
        const double sa = (std::isfinite(a.startSec) && a.startSec >= 0.0) ? a.startSec : 0.0;
        const double sb = (std::isfinite(b.startSec) && b.startSec >= 0.0) ? b.startSec : 0.0;
        if (sa != sb) {
            return sa < sb;
        }
        const double ea = (std::isfinite(a.endSec) && a.endSec >= sa) ? a.endSec : sa;
        const double eb = (std::isfinite(b.endSec) && b.endSec >= sb) ? b.endSec : sb;
        return ea < eb;
    });

    TranscriptSegment current;
    bool hasCurrent = false;
    bool pendingParagraphBreak = false;
    double lastEndSec = 0.0;

    auto flushCurrent = [&]() {
        if (!hasCurrent) {
            return;
        }
        current.text = current.text.trimmed();
        if (!current.text.isEmpty()) {
            if (current.endSec < current.startSec) {
                current.endSec = current.startSec;
            }
            segments.append(std::move(current));
        }
        current = TranscriptSegment{};
        hasCurrent = false;
    };

    for (const TranscriptWord &w : sorted) {
        const QString token = w.text.trimmed();
        if (token.isEmpty()) {
            if (w.paragraphBreak) {
                pendingParagraphBreak = true;
            }
            continue;
        }

        const bool isParaBreak = w.paragraphBreak || pendingParagraphBreak;
        pendingParagraphBreak = false;

        const double startSec = (std::isfinite(w.startSec) && w.startSec >= 0.0) ? w.startSec : 0.0;
        const double endSec = (std::isfinite(w.endSec) && w.endSec >= startSec) ? w.endSec : startSec;

        if (hasCurrent) {
            const double gapSec = startSec - lastEndSec;
            const double spanSec = endSec - current.startSec;
            const bool shouldBreak = isParaBreak
                || gapSec >= kSegmentSilenceBreakSec
                || spanSec >= kSegmentMaxDurationSec
                || (current.text.size() + token.size() + 1) > kSegmentMaxChars;
            if (shouldBreak) {
                flushCurrent();
            }
        }

        if (!hasCurrent) {
            current.startSec = startSec;
            current.endSec = endSec;
            current.text = token;
            current.paragraphStart = isParaBreak || segments.isEmpty();
            hasCurrent = true;
        } else {
            current.text.append(QLatin1Char(' '));
            current.text.append(token);
            current.endSec = (std::max)(current.endSec, endSec);
        }

        lastEndSec = endSec;

        if (endsWithSentencePunctuation(token)
            && (current.text.size() >= 70 || (current.endSec - current.startSec) >= 5.0)) {
            flushCurrent();
        }
    }

    flushCurrent();
    return segments;
}

QString formatSpeechSrt(const QVector<TranscriptWord> &words, double totalDuration)
{
    if (words.isEmpty()) {
        return {};
    }

    struct SpeechCue {
        qint64 startMs = 0;
        qint64 endMs = 0;
        QString text;
    };

    const bool hasDuration = std::isfinite(totalDuration) && totalDuration > 0.0;
    const qint64 maxMs = hasDuration ? (std::max)(qint64{1}, secToMs(totalDuration)) : 0;

    QVector<TranscriptWord> sorted = words;
    std::stable_sort(sorted.begin(), sorted.end(), [](const TranscriptWord &a, const TranscriptWord &b) {
        const double sa = (std::isfinite(a.startSec) && a.startSec >= 0.0) ? a.startSec : 0.0;
        const double sb = (std::isfinite(b.startSec) && b.startSec >= 0.0) ? b.startSec : 0.0;
        if (sa != sb) {
            return sa < sb;
        }
        const double ea = (std::isfinite(a.endSec) && a.endSec >= sa) ? a.endSec : sa;
        const double eb = (std::isfinite(b.endSec) && b.endSec >= sb) ? b.endSec : sb;
        return ea < eb;
    });

    QVector<SpeechCue> cues;
    SpeechCue current;
    bool hasCurrent = false;
    bool pendingParagraphBreak = false;
    double currentStartSec = 0.0;
    double lastEndSec = 0.0;

    auto flushCue = [&]() {
        if (!hasCurrent) {
            return;
        }
        const QString trimmed = current.text.trimmed();
        if (!trimmed.isEmpty()) {
            current.text = wrapSubtitleTwoLines(trimmed);
            if (current.endMs <= current.startMs) {
                current.endMs = current.startMs + 300;
            }
            cues.append(std::move(current));
        }
        current = SpeechCue{};
        hasCurrent = false;
    };

    for (const TranscriptWord &w : sorted) {
        const QString token = w.text.trimmed();
        if (token.isEmpty()) {
            if (w.paragraphBreak) {
                pendingParagraphBreak = true;
            }
            continue;
        }

        const bool isParaBreak = w.paragraphBreak || pendingParagraphBreak;
        pendingParagraphBreak = false;

        const double startSec = (std::isfinite(w.startSec) && w.startSec >= 0.0) ? w.startSec : 0.0;
        const double endSec = (std::isfinite(w.endSec) && w.endSec >= startSec) ? w.endSec : (startSec + 0.25);

        if (hasCurrent) {
            const double gapSec = startSec - lastEndSec;
            const double spanSec = endSec - currentStartSec;
            const bool shouldBreak = isParaBreak
                || gapSec >= kSpeechCueSilenceBreakSec
                || spanSec >= kSpeechCueMaxDurationSec
                || (current.text.size() + token.size() + 1) > kSpeechCueMaxChars;
            if (shouldBreak) {
                flushCue();
            }
        }

        if (!hasCurrent) {
            currentStartSec = startSec;
            current.startMs = secToMs(startSec);
            current.endMs = secToMs(endSec);
            current.text = token;
            hasCurrent = true;
        } else {
            current.text.append(QLatin1Char(' '));
            current.text.append(token);
            current.endMs = (std::max)(current.endMs, secToMs(endSec));
        }

        lastEndSec = endSec;

        if ((endsWithSentencePunctuation(token) && current.text.size() >= 24)
            || (endsWithClausePunctuation(token) && current.text.size() >= 52)) {
            flushCue();
        }
    }

    flushCue();
    if (cues.isEmpty()) {
        return {};
    }

    // Ensure monotonic, non-overlapping cue timing and optional totalDuration clamp.
    QVector<SpeechCue> normalized;
    normalized.reserve(cues.size());
    for (SpeechCue cue : cues) {
        if (hasDuration) {
            if (cue.startMs >= maxMs) {
                if (!normalized.isEmpty()) {
                    const QString combined = normalized.last().text + QLatin1Char(' ') + cue.text;
                    normalized.last().text = wrapSubtitleTwoLines(combined.simplified());
                    normalized.last().endMs = maxMs;
                }
                continue;
            }
            cue.endMs = (std::min)(cue.endMs, maxMs);
        }

        if (!normalized.isEmpty() && cue.startMs < normalized.last().endMs) {
            normalized.last().endMs = (std::max)(normalized.last().startMs + 100, cue.startMs - 10);
            if (cue.startMs < normalized.last().endMs) {
                cue.startMs = normalized.last().endMs;
            }
        }

        if (hasDuration && cue.startMs >= maxMs) {
            if (!normalized.isEmpty()) {
                const QString combined = normalized.last().text + QLatin1Char(' ') + cue.text;
                normalized.last().text = wrapSubtitleTwoLines(combined.simplified());
                normalized.last().endMs = maxMs;
            }
            continue;
        }

        if (cue.endMs <= cue.startMs) {
            cue.endMs = hasDuration ? (std::min)(maxMs, cue.startMs + 250) : (cue.startMs + 250);
        }
        if (cue.endMs > cue.startMs) {
            normalized.append(std::move(cue));
        }
    }
    cues = std::move(normalized);
    if (cues.isEmpty()) {
        return {};
    }

    QString result;
    QTextStream out(&result);
    for (qsizetype i = 0; i < cues.size(); ++i) {
        out << (i + 1) << '\n';
        out << formatSrtTimeMs(cues.at(i).startMs) << " --> " << formatSrtTimeMs(cues.at(i).endMs) << '\n';
        out << cues.at(i).text << "\n\n";
    }
    return result;
}

bool writeSpeechSrtFile(const QVector<TranscriptWord> &words,
                        double totalDuration,
                        const QString &srtPath)
{
    const QString content = formatSpeechSrt(words, totalDuration);
    if (content.isEmpty()) {
        return false;
    }

    QSaveFile file(srtPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }

    QTextStream out(&file);
    out.setEncoding(QStringConverter::Utf8);
    out << content;
    out.flush();
    if (out.status() != QTextStream::Ok) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

} // namespace LibreConnect
