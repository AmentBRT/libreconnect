#pragma once

#include <QString>
#include <QVector>

#include "ChatModel.h"
#include "SrtSubtitleWriter.h"

namespace LibreConnect {

struct StudyExportInput {
    QString classTitle;
    double totalDurationSec = 0.0;
    QVector<TranscriptSegment> segments;
    QVector<ChatEntry> chatMessages;
    bool includeTimestamps = true;
    bool includeChat = true;
    QString language = QStringLiteral("fa"); // "fa" or "en"
};

/// Formats a class transcript (and optional chat) into a clean Markdown study pack
/// ready for NotebookLM, Obsidian, or Quarto/LaTeX workflows.
QString formatStudyMarkdown(const StudyExportInput &input);

/// Builds a ready-to-paste AI study prompt wrapping the transcript (and optional chat)
/// for one of the presets: "notes", "summary", "exam", "formulas", "anki".
/// Unknown preset IDs fall back to "notes".
QString buildAiStudyPrompt(const QString &presetId, const StudyExportInput &input);

/// Formats a non-negative timestamp in seconds as MM:SS or H:MM:SS.
QString formatStudyTimestamp(double sec);

} // namespace LibreConnect
