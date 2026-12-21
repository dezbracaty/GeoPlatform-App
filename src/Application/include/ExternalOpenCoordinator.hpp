#pragma once
#include "ExternalOpenRequest.hpp"
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <optional>
class StartupCoordinator;
class QQmlApplicationEngine;
class LocalInstanceEndpoint;
class DownloadManager;
class JournalSystem;

class ExternalOpenCoordinator final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool tutorialCompletionScreenEnabled READ tutorialCompletionScreenEnabled CONSTANT)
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
    Q_INVOKABLE bool tutorialAvailable() const;
    Q_INVOKABLE QVariantList tutorialCatalog() const;
    Q_INVOKABLE bool launchTutorialScene(const QString& id);
    Q_INVOKABLE bool launchTutorialJournal(const QUrl& url);
    void stop();
signals:
    void tutorialPlaybackCompleted();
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
    bool m_tutorial{false};
    bool m_dedicated;
    bool m_stopped{false};
    bool m_downloading{false};
    QPointer<StartupCoordinator> m_startup;
    QPointer<QQmlApplicationEngine> m_engine;
    QPointer<DownloadManager> m_downloads;
    QPointer<QObject> m_dialog;
    QPointer<JournalSystem> m_journal;
    ExternalOpenRequest m_desktopJournal;
    bool m_nativeReplay{false};
    QString m_startupJournalRequest;
    LocalInstanceEndpoint* m_endpoint{nullptr};
    QQueue<ExternalOpenRequest> m_queue;
    std::optional<ExternalOpenRequest> m_current;
    QString m_invocation;
};
