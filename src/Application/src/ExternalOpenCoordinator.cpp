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
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QFile>
#include <QSettings>
#include <QDirIterator>
#include <SettingsHelper.h>
#include <QJsonObject>
#include <QKeyEvent>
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
    if (tutorialCompletionScreenEnabled()) {
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) m_tutorialCompletionKey.reset();
        });
    }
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
    if (!tutorialPlaybackInProgress() && m_startup && m_startup->ready()) m_startup->activateMainWindow();
}

bool ExternalOpenCoordinator::eventFilter(QObject* object, QEvent* event) {
    const auto type = event->type();
    if (m_tutorialCompletion && m_tutorialCompletion->isVisible()) {
        auto* window = m_tutorialCompletion->window();
        if (object == window && (type == QEvent::FocusOut || type == QEvent::WindowDeactivate))
            m_tutorialCompletionKey.reset();
        // Intercept at the application boundary before a modal Qt Quick
        // popup or its window shortcut consumes the key. This isolated child
        // may report a business popup as its focus window.
        if (window && QGuiApplication::applicationState() == Qt::ApplicationActive &&
            (type == QEvent::ShortcutOverride || type == QEvent::Shortcut ||
             type == QEvent::KeyPress || type == QEvent::KeyRelease)) {
            event->accept();
            if (type == QEvent::KeyPress || type == QEvent::KeyRelease) {
                const auto* key = static_cast<QKeyEvent*>(event);
                if (!key->isAutoRepeat()) {
                    if (type == QEvent::KeyPress && !m_tutorialCompletionKey) {
                        m_tutorialCompletionKey = key->key();
                    } else if (type == QEvent::KeyRelease && m_tutorialCompletionKey == key->key()) {
                        m_tutorialCompletionKey.reset();
                        QTimer::singleShot(0, this, &ExternalOpenCoordinator::closeTutorialPlayback);
                    }
                }
            }
            return true;
        }
    }
    if (object != qApp || event->type() != QEvent::FileOpen) return false;
    if (m_stopped) return true;
    const auto* open = static_cast<QFileOpenEvent*>(event);
    ExternalOpenRequest request; QString error;
    const auto url = open->url();
    const bool ok = url.scheme() == "geoplatform" ? parseExternalUrl(url, request, error)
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
    environment.remove("GEOPLATFORM_JOURNAL_SESSION");
    environment.remove("GEOPLATFORM_JOURNAL_USE_DESKTOP_SLICER_CONFIG");
    environment.remove("GEOPLATFORM_JOURNAL_PRINTER_FIXTURE");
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
    if (m_stopped || m_dedicated || tutorialPlaybackInProgress() ||
        !m_startup || !m_startup->ready() || m_current || m_queue.isEmpty()) return;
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
    if (receipt.value("accepted").toBool() && receipt.value("pending").toBool()) {
        m_invocation = receipt.value("invocationId").toString();
    } else {
        finish(receipt.value("success").toBool() || receipt.value("status") == "cancelled"
            ? QString() : receipt.value("error").toString());
    }
}

bool ExternalOpenCoordinator::tutorialAvailable() const {
#ifdef JOURNALSYSTEM_ENABLED
    return !m_dedicated && !m_stopped && m_journal && m_startup && m_startup->ready() && !m_nativeReplay;
#else
    return false;
#endif
}

bool ExternalOpenCoordinator::tutorialCompletionScreenEnabled() const {
    return m_dedicated && m_tutorial &&
        qEnvironmentVariableIntValue("GEOPLATFORM_TUTORIAL_COMPLETION_SCREEN") == 1;
}

void ExternalOpenCoordinator::registerTutorialCompletionInput(QObject* completion) {
    if (!tutorialCompletionScreenEnabled() || !m_startup) return;
    auto* item = qobject_cast<QQuickItem*>(completion);
    if (item && item->window() && item->window() == m_startup->mainWindow())
        m_tutorialCompletion = item;
}

void ExternalOpenCoordinator::closeTutorialPlayback() {
    if (m_stopped || !tutorialCompletionScreenEnabled()) return;
#ifdef JOURNALSYSTEM_ENABLED
    if (m_nativeReplay && m_journal) {
        m_journal->cancelFileReplay();
        return;
    }
#endif
    if (m_startup) m_startup->requestExit();
}

namespace {
const QString tutorialRoot = QStringLiteral(":/qt/qml/GeoPlatform/resources/tutorials/");
}

QVariantList ExternalOpenCoordinator::tutorialCatalog() const {
    QFile catalog(tutorialRoot + "catalog.json");
    if (!catalog.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(catalog.readAll()).array().toVariantList();
}

bool ExternalOpenCoordinator::launchTutorialScene(const QString& id) {
    if (tutorialPlaybackInProgress() || !tutorialAvailable() || m_current) return false;
#ifdef JOURNALSYSTEM_ENABLED
    if (m_journal->isRecording() || m_journal->isReplaying()) return false;
#endif
    for (const auto& value : tutorialCatalog()) {
        const auto entry = value.toMap();
        if (entry.value("id").toString() != id) continue;
        const QString file = entry.value("file").toString();
        const auto request = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
        QDir session(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                               .filePath("Tutorials/" + request));
        const auto config = session.filePath("config");
        QString error;
        bool copied = QDir().mkpath(config);
        // Copy the packaged content with its relative paths.
        QDirIterator resources(tutorialRoot, QDir::Files, QDirIterator::Subdirectories);
        while (copied && resources.hasNext()) {
            const auto path = resources.next();
            const auto relativePath = QDir(tutorialRoot).relativeFilePath(path);
            if (relativePath.startsWith("covers/")) continue;
            const auto destination = session.filePath("content/" + relativePath);
            copied = QDir().mkpath(QFileInfo(destination).absolutePath()) && QFile::copy(path, destination);
        }
        const auto journal = session.filePath("content/" + file);
        if (copied && QFileInfo(journal).isFile() && isJournalFile(journal)) {
            // Keep the demo's settings separate from the user's preferences.
            QSettings settings(QDir(config).filePath("GeoPlatform.ini"), QSettings::IniFormat);
            settings.setValue("locale", SettingsHelper::getInstance()->getLocale());
            const auto models = session.filePath("content/models");
            if (QFileInfo(models).isDir())
                settings.setValue("importFile/currentFolder", QUrl::fromLocalFile(models));
            settings.sync();
            if (launchDesktopReplay(journal, request, true, error, config)) return true;
        }
        session.removeRecursively();
        NotificationManager::instance()->showError(tr("Operation Guide"),
            error.isEmpty() ? tr("The demonstration could not be opened.") : error);
        return false;
    }
    return false;
}

bool ExternalOpenCoordinator::launchTutorialJournal(const QUrl& url) {
    if (tutorialPlaybackInProgress() || !tutorialAvailable()) return false;
    ExternalOpenRequest request;
    QString error;
    if (!url.isLocalFile() || !parseExternalFile(url.toLocalFile(), QDir::currentPath(), request, error)
        || !isJournalFile(request.localPath) || !QFileInfo(request.localPath).isFile())
        error = tr("Select an existing local Journal file.");
    else if (launchDesktopReplay(request.localPath, request.id, true, error))
        return true;
    NotificationManager::instance()->showError(tr("Journal Tutorial"), error);
    return false;
}

bool ExternalOpenCoordinator::launchDesktopReplay(const QString& file, const QString& requestId,
                                                   bool tutorial, QString& error, const QString& configRoot) {
    QStringList args{"--journal-desktop-file", file, "--journal-desktop-request", requestId};
    if (tutorial) args << "--journal-tutorial";
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("GEOPLATFORM_JOURNAL_SESSION", "1");
    environment.insert("GEOPLATFORM_JOURNAL_USE_DESKTOP_SLICER_CONFIG", "1");
    environment.remove("GEOPLATFORM_JOURNAL_PRINTER_FIXTURE");
    environment.remove("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM");
    environment.remove("GEOPLATFORM_TUTORIAL_COMPLETION_SCREEN");
    environment.remove("GEOPLATFORM_TUTORIAL_WINDOW_GEOMETRY");
    if (tutorial && !configRoot.isEmpty()) {
        auto* window = m_startup ? m_startup->mainWindow() : nullptr;
        if (!window) {
            error = tr("The demonstration could not be opened.");
            return false;
        }
        const auto geometry = window->geometry();
        environment.insert("GEOPLATFORM_CONFIG_ROOT", configRoot);
        environment.insert("GEOPLATFORM_TUTORIAL_COMPLETION_SCREEN", "1");
        environment.insert("GEOPLATFORM_TUTORIAL_WINDOW_GEOMETRY", QString::fromUtf8(
            QJsonDocument(QJsonArray{geometry.x(), geometry.y(), geometry.width(), geometry.height()})
                .toJson(QJsonDocument::Compact)));
        auto* process = new QProcess(this);
        process->setProgram(QCoreApplication::applicationFilePath());
        process->setArguments(args);
        process->setProcessEnvironment(environment);
        process->setProcessChannelMode(QProcess::ForwardedChannels);
        connect(process, &QProcess::started, this, [process, requestId] {
            LOG_INFO("[EXTERNAL OPEN] Journal native window request={} playbackPid={} started=true",
                     requestId.toStdString(), process->processId());
        });
        connect(process, &QProcess::errorOccurred, this, [this, process, configRoot](QProcess::ProcessError failure) {
            if (failure != QProcess::FailedToStart) return;
            QDir(QFileInfo(configRoot).absolutePath()).removeRecursively();
            finishTutorialProcess(process, process->errorString());
        });
        connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus status) {
            finishTutorialProcess(process, code == 0 && status == QProcess::NormalExit ? QString() :
                                         tr("The demonstration did not complete."));
        });
        m_tutorialProcess = process;
#ifdef JOURNALSYSTEM_ENABLED
        m_journal->setTutorialInputBlocked(true);
#endif
        emit tutorialPlaybackInProgressChanged();
        process->start();
        return true;
    }

    // A normal warm Journal owns an independent GUI and keeps it after playback.
    QProcess desktop;
    desktop.setProgram(QCoreApplication::applicationFilePath());
    desktop.setArguments(args);
    desktop.setProcessEnvironment(environment);
    qint64 pid = 0;
    const bool started = desktop.startDetached(&pid);
    LOG_INFO("[EXTERNAL OPEN] Journal native window request={} playbackPid={} started={}",
        requestId.toStdString(), pid, started);
    if (!started) error = desktop.errorString();
    return started;
}

void ExternalOpenCoordinator::finishTutorialProcess(QProcess* process, const QString& error) {
    if (m_tutorialProcess != process) return;
    m_tutorialProcess = nullptr;
    process->deleteLater();
#ifdef JOURNALSYSTEM_ENABLED
    if (m_journal) m_journal->setTutorialInputBlocked(false);
#endif
    emit tutorialPlaybackInProgressChanged();
    if (m_stopped) return;
    // Let the OS return focus on child exit. Do not take it from a different app.
    if (QGuiApplication::applicationState() == Qt::ApplicationActive) activate();
    if (!error.isEmpty()) NotificationManager::instance()->showError(tr("Operation Guide"), error);
    QTimer::singleShot(0, this, &ExternalOpenCoordinator::pump);
}

void ExternalOpenCoordinator::exitTutorial(int exitCode) {
    QTimer::singleShot(0, this, [this, exitCode] {
        if (m_stopped || !m_startup) return;
        m_startup->beginShutdown();
        QCoreApplication::exit(exitCode);
    });
}

void ExternalOpenCoordinator::replayJournal(const QString& file, const QString& startupError) {
#ifdef JOURNALSYSTEM_ENABLED
    const auto requestId = m_current->id;
    if (!m_dedicated && requestId != m_startupJournalRequest) {
        QString error;
        launchDesktopReplay(file, requestId, false, error);
        finish(error);
        return;
    }

    const QDir data(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    const auto output = data.absoluteFilePath("Journal/playbacks/session_" + requestId);
    QString error;
    m_nativeReplay = true;
    LOG_INFO("[EXTERNAL OPEN] Journal native replay request={} output={}", requestId.toStdString(), output.toStdString());
    const bool accepted = m_journal && m_journal->startFileReplay(file, output,
        [this, output](const QJsonObject& result) {
            m_nativeReplay = false;
            LOG_INFO("[EXTERNAL OPEN] Journal result={} output={}",
                result.value("acceptance").toString().toStdString(), output.toStdString());
            if (m_stopped) return;
            if (m_tutorial) {
                bool clean = !result.contains("controlWindowError");
                for (const auto& value : result.value("results").toArray())
                    clean &= value.toObject().value("status") != "failed";
                for (const auto& value : result.value("reviewIssues").toArray())
                    clean &= value.toObject().value("kind") == "human_replay_control";
                const bool humanOnly = clean && result.value("executionStatus") == "completed"
                    && result.value("status") == "passed" && result.value("humanIntervened").toBool()
                    && result.value("nonWaivableFailure") == "Human replay control invalidates strict acceptance"
                    && result.value("error") == result.value("nonWaivableFailure");
                const auto source = result.value("cancellationSource").toString();
                const bool cancelled = clean && result.value("status") == "cancelled" && !source.isEmpty()
                    && result.value("error").toString() == "Replay cancelled by " + source;
                if (tutorialCompletionScreenEnabled()
                    && (humanOnly || (result.value("success").toBool() && result.value("acceptance") == "passed"))) {
                    finish();
                    // The result is persisted. Let the final input dispatch unwind
                    // before the completion mask takes ownership of the window.
                    QTimer::singleShot(0, this, [this] {
                        auto* window = m_startup ? m_startup->mainWindow() : nullptr;
                        if (m_stopped || !window) return;
                        // Playback windows do not take keyboard focus. The completion
                        // screen accepts keys when the demonstration is foregrounded.
                        if (window->flags().testFlag(Qt::WindowDoesNotAcceptFocus))
                            window->setFlag(Qt::WindowDoesNotAcceptFocus, false);
                        if (QGuiApplication::applicationState() == Qt::ApplicationActive)
                            m_startup->activateMainWindow();
                        emit tutorialPlaybackCompleted();
                    });
                    return;
                }
                if (tutorialCompletionScreenEnabled()) {
                    const auto error = cancelled ? QString() : result.value("error").toString();
                    finish(!cancelled && error.isEmpty() ? tr("Journal replay failed.") : error);
                    exitTutorial(cancelled ? 0 : 1);
                    return;
                }
                if (humanOnly || cancelled) {
                    NotificationManager::instance()->showInfo(
                        cancelled ? tr("Tutorial playback ended") : tr("Tutorial playback completed"),
                        tr("Manual control invalidates strict acceptance. Replay results: %1").arg(output));
                    finish();
                    return;
                }
                if (result.value("acceptance") == "needs_review")
                    NotificationManager::instance()->showWarning(tr("Tutorial results need review"), output);
            }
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
        }, error, startupError, m_tutorial);
    if (!accepted) {
        m_nativeReplay = false;
        finish(error.isEmpty() ? tr("Journal replay is unavailable.") : error);
        if (tutorialCompletionScreenEnabled()) exitTutorial(1);
    }
#else
    Q_UNUSED(file);
    Q_UNUSED(startupError);
    finish(tr("This application was built without Journal replay support."));
#endif
}

void ExternalOpenCoordinator::finish(QString error) {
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
    QQmlComponent component(m_engine, QUrl("qrc:/qt/qml/GeoPlatform/qml/dialogs/ExternalDownloadDialog.qml"));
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
    if (m_tutorialProcess) {
        auto* process = m_tutorialProcess;
        process->terminate();
        finishTutorialProcess(process);
    }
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
