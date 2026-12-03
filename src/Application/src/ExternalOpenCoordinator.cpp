#include "ExternalOpenCoordinator.hpp"
#include "LocalInstanceEndpoint.hpp"
#include "StartupCoordinator.hpp"
#include <ActionManager.hpp>
#include <DownloadManager.h>
#include <NotificationManager.h>
#include <Foundation/Log.h>
#include <QCoreApplication>
#include <QDir>
#include <QFileOpenEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickWindow>
#include <QQuickItem>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#ifdef JOURNALSYSTEM_ENABLED
#include "JournalSystem.h"
#endif

ExternalOpenCoordinator::ExternalOpenCoordinator(bool dedicatedJournal, const ExternalOpenRequest& desktopJournal,
                                                 QObject* parent)
    : QObject(parent), m_dedicated(dedicatedJournal), m_desktopJournal(desktopJournal) {
    qApp->installEventFilter(this);
}
ExternalOpenCoordinator::~ExternalOpenCoordinator() { stop(); }

void ExternalOpenCoordinator::initialize(StartupCoordinator* startup, QQmlApplicationEngine* engine,
                                         LocalInstanceEndpoint* endpoint, JournalSystem* journal) {
    m_startup = startup; m_engine = engine; m_endpoint = endpoint;
#ifdef JOURNALSYSTEM_ENABLED
    m_journal = journal;
#else
    Q_UNUSED(journal);
#endif
    connect(startup, &StartupCoordinator::startupReady, this, [this] {
        activate();
        QTimer::singleShot(0, this, [this] {
            if (m_stopped) return;
            if (!m_desktopJournal.localPath.isEmpty()) {
                m_current = m_desktopJournal;
                m_desktopJournal = {};
                replayJournal(m_current->localPath);
            } else {
                pump();
            }
        });
    });
    connect(startup, &StartupCoordinator::changed, this, [this] {
        if (m_stopped || !m_startup->stopped()) return;
        if (m_startup->stage() == "Failed" && !m_desktopJournal.localPath.isEmpty()) {
            m_current = m_desktopJournal;
            m_desktopJournal = {};
            replayJournal(m_current->localPath, m_startup->errorMessage());
        }
        stop();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &ExternalOpenCoordinator::stop, Qt::DirectConnection);
    if (m_dedicated) return;
    connect(ActionManager::getInstance(), &ActionManager::invocationCompleted, this,
        [this](const QString& id, const QVariantMap& outcome) {
            if (m_stopped || !m_current || id != m_invocation) return;
            if (outcome.contains("released") && !outcome.value("released").toBool()) {
                const auto error = outcome.value("error").toString();
                finish(error); stop(); return;
            }
            LOG_INFO("[EXTERNAL OPEN] completed request={} success={} status={}",
                m_current->id.toStdString(), outcome.value("success").toBool(), outcome.value("status").toString().toStdString());
            finish(outcome.value("success").toBool() || outcome.value("status") == "cancelled"
                ? QString() : outcome.value("error").toString());
        }, Qt::QueuedConnection);
}

void ExternalOpenCoordinator::ensureDownloads() {
    if (m_downloads) return;
    m_downloads = DownloadManager::getInstance();
    connect(m_downloads, &DownloadManager::downloadCompleted, this, [this](const QString& id, const QString& file) {
        if (m_stopped || !m_current || !m_downloading || m_current->id != id) return;
        m_downloading = false; closeDialog(); importFile(file);
    }, Qt::QueuedConnection);
    connect(m_downloads, &DownloadManager::downloadFailed, this, [this](const QString& id, const QString& error) {
        if (!m_stopped && m_current && m_downloading && m_current->id == id) finish(error);
    }, Qt::QueuedConnection);
    connect(m_downloads, &DownloadManager::downloadCancelled, this, [this](const QString& id) {
        if (!m_stopped && m_current && m_downloading && m_current->id == id) finish();
    }, Qt::QueuedConnection);
}

bool ExternalOpenCoordinator::enqueue(const QVector<ExternalOpenRequest>& requests, QString& error) {
    if (m_stopped || m_dedicated) { error = tr("This application instance does not accept external files."); return false; }
    if (m_queue.size() + (m_current ? 1 : 0) + requests.size() > 32) {
        error = tr("The open-file queue is full. Try again after the current files finish."); return false;
    }
    for (const auto& r : requests) {
        m_queue.enqueue(r);
        if (isJournalFile(r.localPath))
            LOG_INFO("[EXTERNAL OPEN] queued Journal request={} path={} ready={}",
                r.id.toStdString(), r.localPath.toStdString(), m_startup && m_startup->ready());
    }
    QTimer::singleShot(0, this, &ExternalOpenCoordinator::pump);
    return true;
}

bool ExternalOpenCoordinator::enqueueStartup(const QVector<ExternalOpenRequest>& requests, QString& error) {
    const bool cold = (!m_startup || !m_startup->ready()) && m_queue.isEmpty() &&
        !requests.isEmpty() && isJournalFile(requests.first().localPath);
    if (!enqueue(requests, error)) return false;
    if (cold) m_startupJournalRequest = requests.first().id;
    return true;
}

void ExternalOpenCoordinator::activate() {
    if (m_startup && m_startup->ready()) m_startup->activateMainWindow();
}

bool ExternalOpenCoordinator::eventFilter(QObject* object, QEvent* event) {
    if (object != qApp || event->type() != QEvent::FileOpen) return false;
    if (m_stopped) return true;
    const auto* open = static_cast<QFileOpenEvent*>(event);
    ExternalOpenRequest request; QString error;
    const auto url = open->url();
    const bool ok = url.scheme() == "gplatform" ? parseExternalUrl(url, request, error)
        : parseExternalFile(url.isLocalFile() ? url.toLocalFile() : open->file(), QDir::currentPath(), request, error);
    const bool journal = ok && isJournalFile(request.localPath);
    if (journal)
        LOG_INFO("[EXTERNAL OPEN] native Journal received request={} path={} dedicated={} ready={}",
            request.id.toStdString(), request.localPath.toStdString(), m_dedicated,
            m_startup && m_startup->ready());
    if (m_dedicated) {
#ifdef Q_OS_MACOS
        if (journal) forwardJournalFromReplay(request.localPath);
#endif
        return true;
    }
    if (!ok) {
        request.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        request.inputError = error;
        request.rejectedInput = url.toString(QUrl::FullyEncoded);
    }
    if (!enqueueStartup({request}, error))
        NotificationManager::instance()->showError(tr("Cannot open file"), error);
    activate();
    return true;
}

#ifdef Q_OS_MACOS
void ExternalOpenCoordinator::forwardJournalFromReplay(const QString& file) {
    // LaunchServices can select a retained result window for this bundle.
    // Send the document through the normal instance's one-shot argv route.
    QProcess desktop;
    desktop.setProgram(QCoreApplication::applicationFilePath());
    desktop.setArguments({"--", file});
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("GPLATFORM_JOURNAL_SESSION");
    environment.remove("GPLATFORM_JOURNAL_USE_DESKTOP_SLICER_CONFIG");
    environment.remove("GPLATFORM_JOURNAL_PRINTER_FIXTURE");
    environment.remove("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM");
    desktop.setProcessEnvironment(environment);
    qint64 pid = 0;
    const bool started = desktop.startDetached(&pid);
    LOG_INFO("[EXTERNAL OPEN] native Journal relay path={} desktopPid={} started={}",
        file.toStdString(), pid, started);
    if (!started)
        NotificationManager::instance()->showError(tr("Cannot open file"), desktop.errorString());
}
#endif

void ExternalOpenCoordinator::pump() {
    if (m_stopped || m_dedicated || !m_startup || !m_startup->ready() || m_current || m_queue.isEmpty()) return;
    m_current = m_queue.dequeue();
    if (!m_current->inputError.isEmpty()) { finish(m_current->inputError); return; }
    LOG_INFO("[EXTERNAL OPEN] dispatch request={} remote={}", m_current->id.toStdString(), m_current->remote());
    if (!m_current->remote()) {
        if (isJournalFile(m_current->localPath)) replayJournal(m_current->localPath);
        else importFile(m_current->localPath);
        return;
    }
    m_downloading = true;
    ensureDownloads();
    if (m_stopped || !m_current) return;
    m_downloads->startExternalDownload(m_current->id, m_current->downloadUrl, m_current->downloadFileName);
    showDownload();
}

void ExternalOpenCoordinator::importFile(const QString& file) {
    const auto receipt = ActionManager::getInstance()->invokeActionWithReceipt("file.import", {{"filePath", file}});
    const auto imported = receipt.value("result").toMap().value("importOutcome").toMap();
    if (!receipt.value("accepted").toBool() || !receipt.value("success").toBool() || !imported.value("success").toBool()) {
        const auto error = receipt.value("error").toString();
        finish(error.isEmpty() ? imported.value("error").toString() : error);
    } else if (imported.value("pending").toBool()) {
        m_invocation = imported.value("invocationId").toString();
    } else finish();
}

void ExternalOpenCoordinator::replayJournal(const QString& file, const QString& startupError) {
#ifdef JOURNALSYSTEM_ENABLED
    const auto requestId = m_current->id;
    if (!m_dedicated && requestId != m_startupJournalRequest) {
        // A warm open owns an independent GUI and keeps it after playback.
        // Launch its explicit one-shot input, not a second file-open event.
        QProcess desktop;
        desktop.setProgram(QCoreApplication::applicationFilePath());
        desktop.setArguments({"--journal-desktop-file", file, "--journal-desktop-request", requestId});
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("GPLATFORM_JOURNAL_SESSION", "1");
        environment.insert("GPLATFORM_JOURNAL_USE_DESKTOP_SLICER_CONFIG", "1");
        environment.remove("GPLATFORM_JOURNAL_PRINTER_FIXTURE");
        environment.remove("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM");
        desktop.setProcessEnvironment(environment);
        qint64 pid = 0;
        const bool started = desktop.startDetached(&pid);
        LOG_INFO("[EXTERNAL OPEN] Journal native window request={} playbackPid={} started={}",
            requestId.toStdString(), pid, started);
        finish(started ? QString() : desktop.errorString());
        return;
    }

    const QDir data(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    const auto output = data.absoluteFilePath("Journal/playbacks/session_" + requestId);
    const QJsonObject profile{{"window", QJsonObject{{"objectName", "gplatform.main"}}},
                              {"logicalSize", QJsonArray{1382, 954}}};
    QString error;
    m_nativeReplay = true;
    LOG_INFO("[EXTERNAL OPEN] Journal native replay request={} output={}", requestId.toStdString(), output.toStdString());
    const bool accepted = m_journal && m_journal->startFileReplay(file, output, profile,
        [this, output](const QJsonObject& result) {
            m_nativeReplay = false;
            LOG_INFO("[EXTERNAL OPEN] Journal result={} output={}",
                result.value("acceptance").toString().toStdString(), output.toStdString());
            if (m_stopped) return;
            QString error;
            if (!result.value("success").toBool()) {
                error = result.value("error").toString();
                for (const auto& value : result.value("results").toArray()) {
                    const auto entry = value.toObject();
                    if (entry.value("status") == "failed") {
                        if (!entry.value("message").toString().isEmpty()) error = entry.value("message").toString();
                        break;
                    }
                }
                if (error.isEmpty()) error = tr("Journal replay failed.");
                error += '\n' + tr("Replay results: %1").arg(output);
            }
            finish(error);
        }, error, startupError);
    if (!accepted) {
        m_nativeReplay = false;
        finish(error.isEmpty() ? tr("Journal replay is unavailable.") : error);
    }
#else
    Q_UNUSED(file);
    Q_UNUSED(startupError);
    finish(tr("This application was built without Journal replay support."));
#endif
}

void ExternalOpenCoordinator::finish(const QString& error) {
    if (!m_current) return;
    if (m_current->id == m_startupJournalRequest) m_startupJournalRequest.clear();
    LOG_INFO("[EXTERNAL OPEN] finished request={} error={}", m_current->id.toStdString(), !error.isEmpty());
    if (m_endpoint) m_endpoint->markFinished(m_current->id);
    m_downloading = false; m_invocation.clear(); closeDialog(); m_current.reset();
    if (!error.isEmpty()) NotificationManager::instance()->showError(tr("Cannot open file"), error);
    QTimer::singleShot(0, this, &ExternalOpenCoordinator::pump);
}

void ExternalOpenCoordinator::showDownload() {
    if (!m_current || !m_engine || !m_startup->mainWindow()) return;
    auto* item = m_downloads->getDownload(m_current->id);
    if (!item || (item->status() != "downloading" && item->status() != "paused")) return;
    QQmlComponent component(m_engine, QUrl("qrc:/qt/qml/GPlatform/qml/dialogs/ExternalDownloadDialog.qml"));
    m_dialog = component.createWithInitialProperties({
        {"hostItem", QVariant::fromValue(m_startup->mainWindow()->contentItem())},
        {"downloadItem", QVariant::fromValue(item)}, {"fileName", m_current->downloadFileName},
        {"siteName", m_current->downloadUrl.host()}, {"requestId", m_current->id}});
    if (!m_dialog) { m_downloads->cancelDownload(m_current->id); finish(tr("Cannot show the model download.")); return; }
    connect(m_dialog, SIGNAL(cancelRequested()), this, SLOT(cancelDownload()));
    const auto id = m_current->id;
    connect(m_startup->mainWindow(), &QObject::destroyed, m_dialog, [this, id] {
        cancelCurrentDownload(id);
    });
    connect(m_startup->mainWindow(), &QQuickWindow::closing, m_dialog, [this, id] { cancelCurrentDownload(id); });
    QMetaObject::invokeMethod(m_dialog, "open");
}

void ExternalOpenCoordinator::cancelDownload() {
    if (m_current && m_downloading && m_downloads && sender() &&
        sender()->property("requestId").toString() == m_current->id)
        cancelCurrentDownload(m_current->id);
}
void ExternalOpenCoordinator::cancelCurrentDownload(const QString& requestId) {
    if (!m_current || !m_downloading || m_current->id != requestId || !m_downloads) return;
    const auto id = requestId;
    finish(); // Invalidate queued completion before cancelling the network item.
    m_downloads->cancelDownload(id);
}
void ExternalOpenCoordinator::closeDialog() {
    if (!m_dialog) return;
    m_dialog->setProperty("resolved", true);
    QMetaObject::invokeMethod(m_dialog, "close");
    m_dialog->deleteLater(); m_dialog = nullptr;
}
void ExternalOpenCoordinator::stop() {
    if (m_stopped) return;
    m_stopped = true;
#ifdef JOURNALSYSTEM_ENABLED
    if (m_nativeReplay && m_journal) m_journal->cancelFileReplay();
#endif
    if (m_current && m_downloading && m_downloads) m_downloads->cancelDownload(m_current->id);
    closeDialog();
    if (m_endpoint) {
        if (m_current) m_endpoint->markFinished(m_current->id);
        for (const auto& r : m_queue) m_endpoint->markFinished(r.id);
        m_endpoint->stop();
    }
    m_current.reset(); m_queue.clear();
}
