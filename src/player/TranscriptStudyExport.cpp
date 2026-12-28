#include "TranscriptStudyExport.h"

#include <QStringList>

#include <algorithm>
#include <cmath>

namespace LibreConnect {

namespace {

bool isEnglishLanguage(const QString &lang)
{
    const QString l = lang.trimmed().toLower();
    return l == QLatin1String("en") || l.startsWith(QLatin1String("en_")) || l.startsWith(QLatin1String("en-"));
}

QString formatTranscriptBody(const QVector<TranscriptSegment> &segments, bool includeTimestamps)
{
    if (segments.isEmpty()) {
        return {};
    }

    QString out;
    out.reserve(segments.size() * 96);
    for (qsizetype i = 0; i < segments.size(); ++i) {
        const TranscriptSegment &seg = segments.at(i);
        const QString text = seg.text.trimmed();
        if (text.isEmpty()) {
            continue;
        }
        if (!out.isEmpty()) {
            out.append(seg.paragraphStart ? QStringLiteral("\n\n") : QStringLiteral("\n"));
        }
        if (includeTimestamps) {
            out.append(QLatin1Char('['));
            out.append(formatStudyTimestamp(seg.startSec));
            out.append(QStringLiteral("] "));
        }
        out.append(text);
    }
    return out;
}

QString formatChatBody(const QVector<ChatEntry> &chatMessages, bool includeTimestamps)
{
    if (chatMessages.isEmpty()) {
        return {};
    }

    QVector<ChatEntry> sorted = chatMessages;
    std::stable_sort(sorted.begin(), sorted.end(), [](const ChatEntry &a, const ChatEntry &b) {
        const double ta = std::isfinite(a.recordingTimeSec) ? a.recordingTimeSec : 0.0;
        const double tb = std::isfinite(b.recordingTimeSec) ? b.recordingTimeSec : 0.0;
        return ta < tb;
    });

    QString out;
    out.reserve(sorted.size() * 64);
    for (const ChatEntry &entry : sorted) {
        const QString msg = entry.text.trimmed();
        if (msg.isEmpty()) {
            continue;
        }
        if (!out.isEmpty()) {
            out.append(QLatin1Char('\n'));
        }
        out.append(QStringLiteral("- "));
        if (includeTimestamps) {
            out.append(QLatin1Char('['));
            out.append(formatStudyTimestamp(entry.recordingTimeSec));
            out.append(QStringLiteral("] "));
        }
        const QString sender = entry.sender.trimmed();
        if (!sender.isEmpty()) {
            out.append(QStringLiteral("**"));
            out.append(sender);
            out.append(QStringLiteral(":** "));
        }
        out.append(msg);
    }
    return out;
}

QString promptInstructionFa(const QString &presetId, bool includeTimestamps, bool hasChat)
{
    const QString tsNote = includeTimestamps
        ? QStringLiteral("در کنار هر سرفصل یا نکتهٔ کلیدی، زمان دقیق آن را به شکل `[MM:SS]` از روی متن ذکر کن.")
        : QStringLiteral("مطالب را با نظم منطقی و پیوستگی آموزشی تنظیم کن.");
    const QString chatNote = hasChat
        ? QStringLiteral("سوالات، نکات تکمیلی، ددلاین‌ها و پاسخ‌های موجود در بخش «چت کلاس» را هم در جای مناسب ادغام کن.")
        : QString();

    if (presetId == QLatin1String("summary")) {
        return QStringLiteral(
            "تو یک دستیار آموزشی دقیق هستی. بر اساس متن تبدیل‌شدهٔ گفتار کلاس زیر:\n"
            "۱. یک خلاصهٔ اجرایی یک‌صفحه‌ای و شفاف از هدف و مباحث اصلی جلسه بنویس.\n"
            "۲. فهرست موضوعی کامل جلسه را به ترتیب زمانی استخراج کن تا برای مرور سریع و پرش به هر بخش کلاس کاربردی باشد. %1\n"
            "۳. تمام تکالیف، ددلاین‌ها، منابع معرفی‌شده و نکات اجرایی استاد را در یک بخش جداگانه فهرست کن.\n"
            "۴. خطاهای احتمالی تبدیل گفتار به متن (ASR) را اصلاح کن و اصطلاحات تخصصی انگلیسی را با املای صحیح لاتین بنویس. %2")
            .arg(tsNote, chatNote).trimmed();
    }

    if (presetId == QLatin1String("exam")) {
        return QStringLiteral(
            "تو یک طراح سوال و مدرس دانشگاهی هستی. بر اساس متن گفتار کلاس زیر:\n"
            "۱. تمام بخش‌هایی را که استاد رویشان تأکید کرده (تله‌های امتحانی، مقایسه‌ها، شروط برقراری روابط و مثال‌های حل‌شده) استخراج کن. %1\n"
            "۲. ۵ سوال مفهومی/تشریحی و ۳ سوال محاسباتی یا تحلیلی استاندارد در سطح امتحان میان‌ترم/پایان‌ترم همراه با پاسخ کوتاه و کلیدی طراحی کن.\n"
            "۳. اگر خطای گفتار به متن در اصطلاحات علمی وجود دارد، آن را اصلاح کن و معادل دقیق انگلیسی اصطلاحات را بیاور. %2")
            .arg(tsNote, chatNote).trimmed();
    }

    if (presetId == QLatin1String("formulas")) {
        return QStringLiteral(
            "تو یک مهندس و تدوین‌گر جزوهٔ فنی هستی. از متن گفتار کلاس زیر یک «فرمول‌نامه و واژه‌نامهٔ دوزبانه» استخراج کن:\n"
            "۱. تمام روابط، معادلات و قواعد مطرح‌شده را با نگارش استاندارد LaTeX (`$...$` و `$$...$$`) همراه با تعریف هر نماد، واحد اندازه‌گیری و شرط اعتبار بنویس. %1\n"
            "۲. یک جدول واژه‌نامهٔ دوزبانه (اصطلاح فارسی | معادل دقیق انگلیسی | توضیح کوتاه یک‌خطی) از مفاهیم کلیدی جلسه بساز.\n"
            "۳. غلط‌های تبدیل گفتار به متن را بر اساس بافت علمی اصلاح کن و هیچ فرمولی را که در کلاس مطرح نشده اختراع نکن. %2")
            .arg(tsNote, chatNote).trimmed();
    }

    if (presetId == QLatin1String("anki")) {
        return QStringLiteral(
            "تو متخصص طراحی فلش‌کارت یادگیری فعال (Anki) هستی. بر اساس متن گفتار کلاس زیر:\n"
            "۱. بین ۱۵ تا ۲۵ فلش‌کارت اتمی، دقیق و بدون ابهام (هر کارت فقط یک مفهوم، مقایسه، شرط یا فرمول) تولید کن.\n"
            "۲. خروجی را در یک بلوک کد با فرمت Tab-Separated (`Front<TAB>Back`) بنویس تا مستقیماً قابل Import در Anki باشد.\n"
            "۳. فرمول‌ها را با سینتکس MathJax (`\\(...\\)`) بنویس و اصطلاحات تخصصی انگلیسی را با املای صحیح لاتین اصلاح کن. %1 %2")
            .arg(tsNote, chatNote).trimmed();
    }

    // Default: "notes" (Structured Lecture Notes)
    return QStringLiteral(
        "تو یک نویسندهٔ حرفه‌ای جزوهٔ دانشگاهی هستی. متن زیر خروجی آفلاین تبدیل گفتار به متن (ASR) یک کلاس درسی است و ممکن است خطاهای جزئی شنیداری یا شکسته شدن جملات داشته باشد. لطفاً بر اساس آن یک **جزوهٔ کامل، منسجم و استاندارد** به فارسی روان و علمی بنویس:\n"
        "۱. متن را به سرفصل‌ها و زیربخش‌های منطقی تقسیم کن و لحن محاوره‌ای را به نثر علمی دقیق و خوانا تبدیل کن بدون اینکه هیچ نکتهٔ علمی یا مثالی حذف شود.\n"
        "۲. خطاهای ASR را با توجه به بافت درس اصلاح کن و اصطلاحات تخصصی انگلیسی را با املای صحیح لاتین (مثلاً `Common Emitter` به جای «کامان امیتر») بیاور.\n"
        "۳. تمام فرمول‌ها و روابط را با نگارش تمیز LaTeX (`$...$` و `$$...$$`) بنویس و مثال‌های کلاس را گام‌به‌گام مرتب کن.\n"
        "۴. %1 %2")
        .arg(tsNote, chatNote).trimmed();
}

QString promptInstructionEn(const QString &presetId, bool includeTimestamps, bool hasChat)
{
    const QString tsNote = includeTimestamps
        ? QStringLiteral("Include exact `[MM:SS]` timestamp references from the transcript next to major headings and key points.")
        : QStringLiteral("Organize the content in a clear, logical study order.");
    const QString chatNote = hasChat
        ? QStringLiteral("Integrate relevant student questions, instructor clarifications, and deadlines from the Class Chat section.")
        : QString();

    if (presetId == QLatin1String("summary")) {
        return QStringLiteral(
            "You are a precise academic assistant. Based on the lecture transcript below:\n"
            "1. Write a concise one-page executive summary of the session's main goals and conclusions.\n"
            "2. Build a chronological topic outline for fast review and navigation. %1\n"
            "3. List all homework assignments, deadlines, references, and administrative announcements separately.\n"
            "4. Silently fix minor ASR transcription errors and preserve exact technical terminology. %2")
            .arg(tsNote, chatNote).trimmed();
    }

    if (presetId == QLatin1String("exam")) {
        return QStringLiteral(
            "You are a university instructor and exam writer. Based on the lecture transcript below:\n"
            "1. Extract every concept the instructor emphasized (exam traps, comparisons, assumptions, and worked examples). %1\n"
            "2. Create 5 conceptual questions and 3 analytical/problem-solving exam questions with concise answer keys.\n"
            "3. Fix minor ASR typos in technical terms using the surrounding context. %2")
            .arg(tsNote, chatNote).trimmed();
    }

    if (presetId == QLatin1String("formulas")) {
        return QStringLiteral(
            "You are a technical note editor. Extract a clean Formula Sheet & Glossary from the lecture transcript below:\n"
            "1. List all equations, laws, and design rules in clean LaTeX (`$...$` / `$$...$$`) with symbol definitions, units, and validity conditions. %1\n"
            "2. Build a concise glossary table (Term | Exact Technical Spelling | One-line Definition).\n"
            "3. Fix minor ASR misrecognitions from context without inventing equations not covered in class. %2")
            .arg(tsNote, chatNote).trimmed();
    }

    if (presetId == QLatin1String("anki")) {
        return QStringLiteral(
            "You are an expert in spaced-repetition active recall (Anki). Based on the lecture transcript below:\n"
            "1. Generate 15 to 25 atomic, unambiguous flashcards (one concept, comparison, condition, or formula per card).\n"
            "2. Output them inside a single code block in Tab-Separated (`Front<TAB>Back`) format ready for direct Anki import.\n"
            "3. Use MathJax (`\\(...\\)`) for formulas and correct any ASR typos in technical terms. %1 %2")
            .arg(tsNote, chatNote).trimmed();
    }

    // Default: "notes"
    return QStringLiteral(
        "You are an expert university lecture-note writer. The text below is an offline ASR transcript of a class and may contain minor speech-recognition typos or spoken filler. Turn it into **complete, structured, publication-grade lecture notes**:\n"
        "1. Organize into clear headings and subheadings, converting spoken delivery into crisp academic prose without dropping any technical detail or worked example.\n"
        "2. Fix ASR misrecognitions using technical context and preserve exact terminology.\n"
        "3. Format all equations cleanly in LaTeX (`$...$` / `$$...$$`) and structure class examples step-by-step.\n"
        "4. %1 %2")
        .arg(tsNote, chatNote).trimmed();
}

} // namespace

QString formatStudyTimestamp(double sec)
{
    if (!std::isfinite(sec) || sec < 0.0) {
        sec = 0.0;
    }
    const int total = static_cast<int>(std::floor(sec));
    const int h = total / 3600;
    const int m = (total % 3600) / 60;
    const int s = total % 60;
    if (h > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

QString formatStudyMarkdown(const StudyExportInput &input)
{
    const QString transcriptBody = formatTranscriptBody(input.segments, input.includeTimestamps);
    const QString chatBody = input.includeChat
        ? formatChatBody(input.chatMessages, input.includeTimestamps)
        : QString();

    if (transcriptBody.isEmpty() && chatBody.isEmpty()) {
        return {};
    }

    const bool en = isEnglishLanguage(input.language);
    const QString title = input.classTitle.trimmed().isEmpty()
        ? (en ? QStringLiteral("Class Transcript") : QStringLiteral("متن جلسهٔ کلاس"))
        : input.classTitle.trimmed();

    QString out;
    out.reserve(transcriptBody.size() + chatBody.size() + 256);

    out.append(QStringLiteral("# "));
    out.append(title);
    out.append(QStringLiteral("\n\n"));

    if (std::isfinite(input.totalDurationSec) && input.totalDurationSec > 0.0) {
        out.append(en ? QStringLiteral("- **Duration:** ") : QStringLiteral("- **مدت جلسه:** "));
        out.append(formatStudyTimestamp(input.totalDurationSec));
        out.append(QLatin1Char('\n'));
    }
    out.append(en ? QStringLiteral("- **Transcript segments:** ") : QStringLiteral("- **تعداد بخش‌های گفتار:** "));
    out.append(QString::number(input.segments.size()));
    out.append(QLatin1Char('\n'));
    if (input.includeChat && !chatBody.isEmpty()) {
        out.append(en ? QStringLiteral("- **Class chat messages:** ") : QStringLiteral("- **تعداد پیام‌های چت کلاس:** "));
        out.append(QString::number(input.chatMessages.size()));
        out.append(QLatin1Char('\n'));
    }

    if (!transcriptBody.isEmpty()) {
        out.append(en ? QStringLiteral("\n## Transcript\n\n") : QStringLiteral("\n## متن گفتار کلاس\n\n"));
        out.append(transcriptBody);
        out.append(QLatin1Char('\n'));
    }

    if (!chatBody.isEmpty()) {
        out.append(en ? QStringLiteral("\n## Class Chat\n\n") : QStringLiteral("\n## چت کلاس\n\n"));
        out.append(chatBody);
        out.append(QLatin1Char('\n'));
    }

    return out;
}

QString buildAiStudyPrompt(const QString &presetId, const StudyExportInput &input)
{
    const QString studyMarkdown = formatStudyMarkdown(input);
    if (studyMarkdown.isEmpty()) {
        return {};
    }

    const bool en = isEnglishLanguage(input.language);
    const bool hasChat = input.includeChat && !input.chatMessages.isEmpty();
    const QString normPreset = presetId.trimmed().toLower();
    const QString instruction = en
        ? promptInstructionEn(normPreset, input.includeTimestamps, hasChat)
        : promptInstructionFa(normPreset, input.includeTimestamps, hasChat);

    QString out;
    out.reserve(instruction.size() + studyMarkdown.size() + 32);
    out.append(instruction);
    out.append(QStringLiteral("\n\n---\n\n"));
    out.append(studyMarkdown);
    return out;
}

} // namespace LibreConnect
