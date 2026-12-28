#pragma once

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QVector>
#include <QtQml/qqmlregistration.h>

class QNetworkReply;

class TinyAsrManager : public QObject
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool supported READ supported CONSTANT)
    Q_PROPERTY(int apiVersion READ apiVersion CONSTANT)
    Q_PROPERTY(QString selectedModel READ selectedModel WRITE setSelectedModel NOTIFY selectedModelChanged)
    Q_PROPERTY(bool installed READ installed NOTIFY stateChanged)
    Q_PROPERTY(bool downloading READ downloading NOTIFY stateChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY progressChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY stateChanged)
    Q_PROPERTY(QString installedSizeText READ installedSizeText NOTIFY stateChanged)
    Q_PROPERTY(QString modelPath READ modelPath NOTIFY stateChanged)
    Q_PROPERTY(QString vadPath READ vadPath NOTIFY stateChanged)
    Q_PROPERTY(QString paraPath READ paraPath NOTIFY stateChanged)

public:
    struct ArtifactSpec {
        QString label;
        QUrl url;
        QString targetFileName;
        QByteArray expectedSha256Hex;
        bool gzipped = true;
        qint64 expectedSizeBytes = 0;
    };

    explicit TinyAsrManager(QObject *parent = nullptr);
    ~TinyAsrManager() override;

    bool supported() const;
    int apiVersion() const;

    QString selectedModel() const { return m_selectedModel; }
    void setSelectedModel(const QString &modelId);

    bool installed() const { return m_installed; }
    bool downloading() const { return m_downloading; }
    double progress() const { return m_progress; }
    QString statusText() const { return m_statusText; }
    QString errorMessage() const { return m_errorMessage; }
    QString installedSizeText() const { return m_installedSizeText; }
    QString modelPath() const { return m_modelPath; }
    QString vadPath() const { return m_vadPath; }
    QString paraPath() const { return m_paraPath; }

    Q_INVOKABLE void refreshStatus();
    Q_INVOKABLE void install(const QString &modelId = QString());
    Q_INVOKABLE void cancelInstall();
    Q_INVOKABLE void uninstall();

    static QString normalizeModelId(const QString &modelId);
    static bool verifyFileSha256(const QString &filePath, const QByteArray &expectedHexLower);
    static bool decompressGzipFile(const QString &gzPath, const QString &outPath, QString *errorOut = nullptr);

    void setOverrideConfigForTest(const QString &installDir, const QVector<ArtifactSpec> &artifacts);

signals:
    void selectedModelChanged();
    void stateChanged();
    void progressChanged();
    void installCompleted();
    void installFailed(const QString &message);

private:
    QString installBaseDir() const;
    QVector<ArtifactSpec> plannedArtifacts(const QString &modelId) const;
    void startNextArtifact(int serial, int index);
    void cancelInstallInternal(bool emitSignals);

    QNetworkAccessManager m_nam;
    QPointer<QNetworkReply> m_activeReply;
    QVector<ArtifactSpec> m_pendingArtifacts;
    int m_installSerial = 0;

    QString m_selectedModel = QStringLiteral("en-fa");
    bool m_installed = false;
    bool m_downloading = false;
    double m_progress = 0.0;
    QString m_statusText;
    QString m_errorMessage;
    QString m_installedSizeText;
    QString m_modelPath;
    QString m_vadPath;
    QString m_paraPath;

    QString m_overrideInstallDir;
    QVector<ArtifactSpec> m_overrideArtifacts;
};
