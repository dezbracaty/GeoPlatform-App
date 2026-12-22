#pragma once
#include "ExternalOpenRequest.hpp"
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QVariantList>
#include <optional>
class StartupCoordinator;
class QQmlApplicationEngine;
class LocalInstanceEndpoint;
class DownloadManager;
class JournalSystem;
class QProcess;
class QQuickItem;

class ExternalOpenCoordinator final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool tutorialCompletionScreenEnabled READ tutorialCompletionScreenEnabled CONSTANT)
    Q_PROPERTY(bool tutorialPlaybackInProgress READ tutorialPlaybackInProgress NOTIFY tutorialPlaybackInProgressChanged)
public:
    explicit ExternalOpenCoordinator(bool dedicatedJournal, const ExternalOpenRequest& desktopJournal = {},
                                     QObject* parent = nullptr);
    ~ExternalOpenCoordinator() override;
    void initialize(StartupCoordinator* startup, QQmlApplicationEngine* engine,
                    LocalInstanceEndpoint* endpoint, JournalSystem* journal);
    bool enqueue(const QVector<ExternalOpenRequest>& requests, QString& error);
    bool enqueueStartup(const QVector<ExternalOpenRequest>& requests, QString& error);
    void activate();
    void setTutorial(bool tutorial) { m_tutorial = tutorial; }
    bool tutorialCompletionScreenEnabled() const;
    bool tutorialPlaybackInProgress() const { return m_tutorialProcess != nullptr; }
    Q_INVOKABLE bool tutorialAvailable() const;
    Q_INVOKABLE QVariantList tutorialCatalog() const;
    Q_INVOKABLE bool launchTutorialScene(const QString& id);
    Q_INVOKABLE bool launchTutorialJournal(const QUrl& url);
    Q_INVOKABLE void registerTutorialCompletionInput(QObject* completion);
    Q_INVOKABLE void closeTutorialPlayback();
    void stop();
signals:
    void tutorialPlaybackCompleted();
    void tutorialPlaybackInProgressChanged();
protected:
    bool eventFilter(QObject* object, QEvent* event) override;
private slots:
    void pump();
    void cancelDownload();
private:
    void importFile(const QString& file);
    void replayJournal(const QString& file, const QString& startupError = {});
#ifdef Q_OS_MACOS
    void forwardJournalFromReplay(const QString& file);
#endif
    void finish(const QString& error = {});
    void closeDialog();
    void cancelCurrentDownload(const QString& id);
    void showDownload();
    void ensureDownloads();
    bool launchDesktopReplay(const QString& file, const QString& requestId, bool tutorial, QString& error, const QString& configRoot = {});
    void finishTutorialProcess(QProcess* process, const QString& error = {});
    void exitTutorial(int exitCode);
    bool m_tutorial{false};
    bool m_dedicated;
    bool m_stopped{false};
    bool m_downloading{false};
    QPointer<StartupCoordinator> m_startup;
    QPointer<QQmlApplicationEngine> m_engine;
    QPointer<DownloadManager> m_downloads;
    QPointer<QObject> m_dialog;
    QPointer<JournalSystem> m_journal;
    QPointer<QQuickItem> m_tutorialCompletion;
    std::optional<int> m_tutorialCompletionKey;
    QProcess* m_tutorialProcess{nullptr};
    ExternalOpenRequest m_desktopJournal;
    bool m_nativeReplay{false};
    QString m_startupJournalRequest;
    LocalInstanceEndpoint* m_endpoint{nullptr};
    QQueue<ExternalOpenRequest> m_queue;
    std::optional<ExternalOpenRequest> m_current;
    QString m_invocation;
};
