#pragma once

#include <QString>
#include <QVector>

#include "TimelineModels.h"

namespace LibreConnect {

struct TranscriptWord {
    QString text;
    double startSec = 0.0;
    double endSec = 0.0;
    bool paragraphBreak = false;
};

struct TranscriptSegment {
    double startSec = 0.0;
    double endSec = 0.0;
    QString text;
    bool paragraphStart = false;
};

QString formatSrtTime(double sec);

QString formatChatSrt(const QVector<ChatEntry> &messages, double totalDuration);

bool writeChatSrtFile(const QVector<ChatEntry> &messages,
                      double totalDuration,
                      const QString &srtPath);

QVector<TranscriptSegment> groupWordsIntoSegments(const QVector<TranscriptWord> &words);

QString formatSpeechSrt(const QVector<TranscriptWord> &words, double totalDuration = 0.0);

bool writeSpeechSrtFile(const QVector<TranscriptWord> &words,
                        double totalDuration,
                        const QString &srtPath);

} // namespace LibreConnect
