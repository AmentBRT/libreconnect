#include "TinyAsrManager.h"
#include "FormatUtils.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QScopeGuard>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <memory>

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
    inFile.close();
    const QString tmpOutPath = outPath + QStringLiteral(".gunzip.tmp");
    QFile::remove(tmpOutPath);
    QProcess proc;
#ifdef Q_OS_WIN
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LR_GZ_IN"), gzPath);
    env.insert(QStringLiteral("LR_GZ_OUT"), tmpOutPath);
    proc.setProcessEnvironment(env);
    const QString script = QStringLiteral(
        "$ErrorActionPreference='Stop';"
        "try{"
        "$in=[IO.File]::OpenRead($env:LR_GZ_IN);"
        "$gz=New-Object IO.Compression.GzipStream($in,[IO.Compression.CompressionMode]::Decompress);"
        "$out=[IO.File]::Create($env:LR_GZ_OUT);"
        "try{$gz.CopyTo($out)}finally{$out.Dispose();$gz.Dispose();$in.Dispose()}"
        "}catch{Write-Error $_; exit 1}");
    proc.start(QStringLiteral("powershell"),
               {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                QStringLiteral("-Command"), script});
#else
    proc.setStandardOutputFile(tmpOutPath);
    proc.start(QStringLiteral("gzip"), {QStringLiteral("-dc"), gzPath});
#endif
    if (!proc.waitForFinished(120000) || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        QFile::remove(tmpOutPath);
        if (errorOut) {
            *errorOut = QStringLiteral("Gzip decompression failed: %1")
                            .arg(QString::fromUtf8(proc.readAllStandardError()).trimmed());
        }
        return false;
    }
    if (!QFileInfo::exists(tmpOutPath) || QFileInfo(tmpOutPath).size() <= 0) {
        QFile::remove(tmpOutPath);
        return false;
    }
    QFile::remove(outPath);
    if (!QFile::rename(tmpOutPath, outPath)) {
        QFile::remove(tmpOutPath);
        if (errorOut) {
            *errorOut = QStringLiteral("Failed moving decompressed file into place.");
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
