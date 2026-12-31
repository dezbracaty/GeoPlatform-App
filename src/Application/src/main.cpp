#include "AppInfo.h"
#include <AppDBTypes.hpp>
#include "StartupCoordinator.hpp"
#include "ReplayControlPlacement.hpp"
#include "ExternalOpenRequest.hpp"
#include "ExternalOpenCoordinator.hpp"
#include "LocalInstanceEndpoint.hpp"
#include <QDir>
#include "SliceSettingsBridge.hpp"
#include "SlicingPreviewBridge.hpp"
#include <QQmlContext>
#include <QQmlComponent>
#include <QScreen>
#include "SettingsHelper.h"
#include "ApplicationHelper.h"
#include "RenderViewBindingService.hpp"
#include "CrashHandler.hpp"
#include "ApplicationModuleRegistration.hpp"
#include "ScreenshotHandler.hpp"
#include "Foundation/Log.h"
#include <DocumentManager.hpp>
#include <TempDBScope.hpp>
#include <ThemeDB.hpp>
#include <SystemTypes.hpp>
#include <TransDBSerialization.hpp>
#include <QGuiApplication>
#ifdef GEOPLATFORM_DESKTOP_USES_WIDGETS
#include <QApplication>
using Application = QApplication;
#else
using Application = QGuiApplication;
#endif
#include "NotificationManager.h"
#ifdef GEOPLATFORM_DESKTOP_USES_WIDGETS
#include "QtTrayNotificationBackend.hpp"
#endif
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <QCoreApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QtQml/qqmldebug.h>
#include <InteractionRuntime.hpp>
#include <PickService.hpp>
#include <RenderingBootstrap.hpp>
#include <AppRenderingRegistration.hpp>
#include <QQuickWindow>
#include <QtQml/qqmlextensionplugin.h>
#include <QStandardPaths>
#include <QScopeGuard>

#include "ActionManager.hpp"
#include "ActionContext.hpp"
#include "MenuData.hpp"
#include "MenuGroup.hpp"
#include "MenuItem.hpp"
#include "CalibrationBridge.hpp"

#include <exception>
#include <iostream>
#include <QProcess>
#include <QTimer>

#ifdef JOURNALSYSTEM_ENABLED
#include "JournalSystem.h"
#include "JournalTutorialPresenter.hpp"
#include "SmoothUI.h"
#endif

using namespace Qt::StringLiterals;

namespace {
class LogShutdownGuard final {
public:
    ~LogShutdownGuard()
    {
        Log::shutdown();
    }

    LogShutdownGuard() = default;
    LogShutdownGuard(const LogShutdownGuard&) = delete;
    LogShutdownGuard& operator=(const LogShutdownGuard&) = delete;
};

#ifdef JOURNALSYSTEM_ENABLED
void installJournalEventSources(JournalSystem& journal, QGuiApplication& app,
                                StartupCoordinator& startup)
{
    journal.setMainWindowHandlers(
        [&startup] { return startup.mainWindow(); },
        [&startup](QSize size, QString& error) {
            return startup.applyJournalWindowSize(size, error);
        });
    journal.setRenderFrameRequester([](QObject* lifetime,
                                      std::function<void(const QString&)> completion,
                                      QString& error) {
        auto* document = DocumentManager::instance();
        if (!document || !lifetime || !completion) {
            error = QStringLiteral("No active document render view");
            return false;
        }
        const auto windowId = document->getActiveWindowId();
        const auto viewId = RenderViewBindingService::getInstance()->renderViewIdForWindow(windowId);
        if (!viewId) {
            error = QStringLiteral("No active document render view");
            return false;
        }
        const auto switched = std::make_shared<std::atomic_bool>(false);
        const auto listener = document->addActiveWindowListener(
            [switched, windowId](const DBInstanceID&, const DBInstanceID& next) {
                if (next != windowId) switched->store(true, std::memory_order_release);
            });
        if (!GeoPlatform::Rendering::requestViewFrame(
                viewId, lifetime, [switched, windowId, completion = std::move(completion)](const QString& failure) {
                    const bool changed = switched->load(std::memory_order_acquire) ||
                        DocumentManager::instance()->getActiveWindowId() != windowId;
                    completion(failure.isEmpty() && changed
                        ? QStringLiteral("Active document view changed before synchronized output")
                        : failure);
                }, error)) {
            document->removeActiveWindowListener(listener);
            return false;
        }
        QObject::connect(lifetime, &QObject::destroyed, [listener] {
            DocumentManager::instance()->removeActiveWindowListener(listener);
        });
        return true;
    });
    const auto reportComponent = [journal = QPointer<JournalSystem>(&journal)](
        const QString& source, const QString& event) {
        // The control tool is not part of the business signal stream.
        if (journal && source != QStringLiteral("geoplatform.journal.control.pause") &&
            source != QStringLiteral("geoplatform.journal.control.step") &&
            source != QStringLiteral("geoplatform.journal.control.stop"))
            journal->reportEvent(source, event);
    };
    GeoPlatform::Rendering::configureRenderDbRefreshReporter([reportComponent, &app] {
        QMetaObject::invokeMethod(&app, [reportComponent] {
            reportComponent(QStringLiteral("render.db"), QStringLiteral("refreshed"));
        }, Qt::QueuedConnection);
    });
    SmoothUI::setComponentEventReporter(reportComponent);

    ActionManager::getInstance()->setActionEventFactory(
        [journal = QPointer<JournalSystem>(&journal)](const QString& source) -> ActionContext::EventReporter {
            return [journal, source](const QString& event) {
                if (journal) journal->reportEvent(source, event);
            };
        });
}

void clearJournalEventSources()
{
    GeoPlatform::Rendering::configureRenderDbRefreshReporter({});
    SmoothUI::setComponentEventReporter({});
    ActionManager::getInstance()->setActionEventFactory({});
}

void installJournalProviders(JournalSystem& journal)
{
    // AI TESTING POLICY: AI agents MUST NOT directly call
    // journal.entry.execute / JournalSystem.execute_entry to test the app.
    // Author complete events/Journal.gpjournal files and use the shared
    // journal_runner.py --run .gpjournal interface instead.
    // Test replay submits complete files to the native script service.
    // Single-entry dispatch is retained for recording and non-replay diagnostics.
    journal.setActionInvoker(
        [](const QString& actionCode, const QVariantMap& params,
           const QString& sourceDirectory, QString& error) {
            const auto receipt = ActionManager::getInstance()->invokeActionWithReceipt(
                actionCode, params, {{u"sourceDirectory"_s, sourceDirectory}});
            if (receipt.value("accepted").toBool() && receipt.value("success").toBool())
                return true;
            error = QStringLiteral("Action failed: %1 [%2]: %3")
                .arg(actionCode, receipt.value("error_code").toString(),
                     receipt.value("error").toString());
            return false;
        });
    journal.setDbStateProvider(
        QString::fromLatin1(trans::SerializedStateFormat),
        [](const QString& dbInstanceId,
           QByteArray& serialized,
           QString& error) {
            const QString normalizedId = dbInstanceId.trimmed();
            bool parsed = false;
            const qlonglong rawId = normalizedId.toLongLong(&parsed);
            if (!parsed || rawId == 0 || QString::number(rawId) != normalizedId) {
                error = QStringLiteral("Invalid DBInstanceID: %1")
                            .arg(dbInstanceId);
                return false;
            }

            auto* document = DocumentManager::instance();
            if (!document) {
                error = QStringLiteral("DocumentManager is unavailable");
                return false;
            }
            const auto object = document->getDBInstance(DBInstanceID(rawId));
            if (!object) {
                error = QStringLiteral("DBInstanceID does not exist: %1")
                            .arg(normalizedId);
                return false;
            }
            if (object->getTypeID() == AppDBTypes::THEME_DB) {
                error = QStringLiteral("ThemeDB is runtime-only and cannot be snapshotted");
                return false;
            }

            try {
                const trans::SerializedState state = trans::serializeState(*object);
                serialized = QByteArray(
                    reinterpret_cast<const char*>(state.data()),
                    static_cast<qsizetype>(state.size()));
                return true;
            } catch (const std::exception& exception) {
                error = QStringLiteral("Cannot serialize DB %1: %2")
                            .arg(normalizedId,
                                 QString::fromUtf8(exception.what()));
                return false;
            }
        });
    journal.setScreenshotProvider([] {
        return ScreenshotHandler::captureApplicationWindow();
    });
}
#endif
}

#ifdef SMOOTHUI_BUILD_STATIC_LIB
// Import the correct static plugin names (matching the demangled symbols)
Q_IMPORT_QML_PLUGIN(RenderPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUIDockPlugin)
#endif

static int runApplication(int argc, char* argv[], QString& restartExecutable,
                          QStringList& restartArguments) {
    // ========== 启动性能追踪 ==========
    auto startTime = std::chrono::steady_clock::now();
    auto lastTime = startTime;
    auto logElapsed = [&lastTime, &startTime](const char* stage) {
        auto now = std::chrono::steady_clock::now();
        auto sinceStart = std::chrono::duration_cast<std::chrono::milliseconds>(now - startTime).count();
        auto sinceLast = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTime).count();
        LOG_INFO("[STARTUP TIMING] {} - elapsed: {}ms, total: {}ms", stage, sinceLast, sinceStart);
        lastTime = now;
    };
    // ========== 启动性能追踪结束 ==========

    GeoPlatform::Rendering::configureGraphicsBeforeApplication();

#ifdef SMOOTHUI_BUILD_STATIC_LIB
    // Initialize static Qt resources for SmoothUI modules
    // Resources are automatically initialized by the static libraries
#endif

    qputenv("QT_QUICK_CONTROLS_STYLE", "SmoothUI");
    QGuiApplication::setOrganizationName(PROJECT_DATA_NAME);
    QGuiApplication::setOrganizationDomain(PROJECT_DOMAIN);
    QGuiApplication::setApplicationName(PROJECT_DATA_NAME);
    QGuiApplication::setApplicationDisplayName(PROJECT_APP_NAME);
    QGuiApplication::setApplicationVersion(PROJECT_VERSION);

    // Initialize the logging system (enhanced Log class with spdlog)
    Log::setup(argv, PROJECT_APP_NAME);
    // Declared before Qt application objects so reverse destruction keeps
    // spdlog alive while QML/KDDockWidgets tear down and emit final messages.
    LogShutdownGuard logShutdownGuard;
    logElapsed("Log system initialized");

    // 2. Create Qt application
    Application app(argc, argv);
#if defined(Q_OS_WIN)
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/qt/qml/GeoPlatform/res/icons/favicon/favicon.ico")));
#elif !defined(Q_OS_MACOS)
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/qt/qml/GeoPlatform/res/icons/favicon/favicon.png")));
#endif
    const auto startupInputs = parseStartupInputs(app.arguments(), QDir::currentPath());
    if (!startupInputs.windowSizeError.isEmpty()) {
        LOG_ERROR("{}", startupInputs.windowSizeError.toStdString());
        std::cerr << startupInputs.windowSizeError.toStdString() << '\n';
        return 1;
    }
    const bool nativeDesktopReplay = !startupInputs.desktopJournal.localPath.isEmpty();
    if (nativeDesktopReplay) {
        qputenv("GEOPLATFORM_JOURNAL_SESSION", "1");
        qputenv("GEOPLATFORM_JOURNAL_USE_DESKTOP_SLICER_CONFIG", "1");
    }
    LocalInstanceEndpoint desktopEndpoint;
    ExternalOpenCoordinator externalOpen(startupInputs.dedicatedJournal, startupInputs.desktopJournal);
    QString externalStartupError = startupInputs.errors.join('\n');
    externalOpen.setTutorial(startupInputs.journalTutorial);
    if ((startupInputs.dedicatedJournal || startupInputs.journalTutorial) && !externalStartupError.isEmpty()) {
        LOG_ERROR("Invalid dedicated Journal inputs: {}", externalStartupError.toStdString());
        return 1;
    }
    ApplicationHelper::getInstance()->setRestartArgumentsTemplate(startupInputs.restartArguments);
    if (!startupInputs.dedicatedJournal && externalStartupError.isEmpty()) {
        const auto result = desktopEndpoint.startOrForward(startupInputs.requests,
            [&externalOpen](const QVector<ExternalOpenRequest>& requests, QString& error) {
                return externalOpen.enqueue(requests, error);
            }, externalStartupError);
        if (result == LocalInstanceEndpoint::StartResult::Forwarded) {
            if (startupInputs.windowSize.isValid())
                LOG_INFO("--window-size applies only when launching a new main window; inputs forwarded to existing instance");
            return 0;
        }
        if (result == LocalInstanceEndpoint::StartResult::Primary)
            externalOpen.enqueueStartup(startupInputs.requests, externalStartupError);
        QObject::connect(&desktopEndpoint, &LocalInstanceEndpoint::activationRequested,
                         &externalOpen, &ExternalOpenCoordinator::activate);
    }
    bool runtimeServicesReady = false;
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [&runtimeServicesReady] {
        if (runtimeServicesReady) ApplicationHelper::getInstance()->prepareForExit();
    }, Qt::DirectConnection);
    logElapsed("QGuiApplication created");

#if QT_CONFIG(qml_debug)
    if (qEnvironmentVariableIntValue("GEOPLATFORM_STARTUP_PROFILE") == 1) {
        // Configure the connector after Qt has the real application arguments,
        // and before either QML engine is constructed. Keep only profiling
        // services; a listener requires an explicit -qmljsdebugger argument.
        QQmlDebuggingEnabler::enableDebugging(false);
        QQmlDebuggingEnabler::setServices(QQmlDebuggingEnabler::profilerServices());
    }
#endif

    // Use platform-native glyph rasterization (CoreText on macOS) for crisp
    // static UI text. SmoothUI's explicit render type is set in App.qml.
    QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);

    registerInteractionRuntime();

#ifdef Q_OS_MACOS
    // 在 macOS 上禁用原生菜单栏，让 MenuBar 在窗口内显示
    app.setAttribute(Qt::AA_DontUseNativeMenuBar, true);
#endif

#ifdef HAS_BREAKPAD
    // Initialize crash handler
    QString crashDumpPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/crashdumps";
    CrashHandler::instance().initialize(crashDumpPath.toStdString());

    // Set crash callback
    CrashHandler::instance().setCrashCallback([](const std::string& dumpPath) {
        LOG_ERROR("💥 崩溃报告已生成: {}", dumpPath);
        LOG_ERROR("请将崩溃报告文件发送给开发者进行分析");

        // TODO: 这里可以添加更多的处理，比如：
        // - 显示崩溃对话框
        // - 自动重启程序
        // - 上传崩溃报告到服务器
    });

    LOG_INFO("🛡️ 崩溃报告系统已启用，转储路径: {}", crashDumpPath.toStdString());
#else
    LOG_INFO("崩溃报告系统未启用（编译时未开启 ENABLE_BREAKPAD）");
#endif

    // Get command line arguments
    QStringList args{app.arguments().front()};
    args.append(startupInputs.restartArguments);
    const int replayIdIndex = args.indexOf(QStringLiteral("--journal-replay-id"));
    const QString startupReplayId = replayIdIndex >= 0 ? args.value(replayIdIndex + 1) : QString();
    if (replayIdIndex >= 0 && (startupReplayId.isEmpty() || startupReplayId.startsWith("--"))) {
        LOG_ERROR("--journal-replay-id requires an identifier");
        return 1;
    }

#ifdef JOURNALSYSTEM_ENABLED
    // Own replay input before any splash/main window can receive native events.
    // Providers and listening are still configured only when startup is ready.
    auto* journal = new JournalSystem(&app);
    journal->setStartupReplayId(startupReplayId);
#else
    JournalSystem* journal = nullptr;
#endif

    GeoPlatform::Rendering::configureGraphicsAfterApplication();
    const auto vtkAntialiasing = GeoPlatform::Rendering::createAppVtkAntialiasingPreferences();
    logElapsed("Graphics and interaction configured");

    // Load the saved locale and gettext catalogs before the splash engine.
    SettingsHelper::getInstance()->init();
    logElapsed("Settings and locale initialized");

    NotificationManager::initialize(app);
    auto* notificationManager = NotificationManager::instance();
    GeoPlatform::Document::BaseDocument::SubscriptionId recoveryNotice = 0;
    const auto disconnectRecoveryNotice = qScopeGuard([&] {
        if (recoveryNotice)
            DocumentManager::instance()->transactionDocument().removeTransactionSettledListener(recoveryNotice);
    });
#ifdef GEOPLATFORM_DESKTOP_USES_WIDGETS
#ifdef Q_OS_MACOS
    QIcon trayIcon(QStringLiteral(":/qt/qml/GeoPlatform/res/icons/favicon/LoftTemplate.png"));
    trayIcon.setIsMask(true);
#else
    const QIcon trayIcon = QGuiApplication::windowIcon();
#endif
    notificationManager->configureDesktopNotifications(
        std::make_unique<GeoPlatform::Notifications::QtTrayNotificationBackend>(trayIcon), [] {
            if (QGuiApplication::applicationState() != Qt::ApplicationActive) return false;
            // macOS can remain active with every window minimized.
            for (auto* window : QGuiApplication::topLevelWindows()) {
                if (window->isVisible() && window->windowState() != Qt::WindowMinimized && window->isActive())
                    return true;
            }
            return false;
        });
#endif
    notificationManager->setDesktopNotificationsEnabled(SettingsHelper::getInstance()->getDesktopNotificationsEnabled());
    QObject::connect(notificationManager, &NotificationManager::desktopNotificationsEnabledChanged,
        &app, [notificationManager] {
            SettingsHelper::getInstance()->saveDesktopNotificationsEnabled(notificationManager->desktopNotificationsEnabled());
        });
    QObject::connect(&app, &QGuiApplication::applicationStateChanged,
        notificationManager, &NotificationManager::refreshDesktopStatus);
    const auto notificationCleanup = qScopeGuard([notificationManager] {
        notificationManager->closeDesktopNotifications();
    });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, notificationManager, [notificationManager] {
        notificationManager->closeDesktopNotifications();
    }, Qt::DirectConnection);

    logElapsed("Desktop notifications initialized");
    AppInfo::getInstance()->initializeTranslations();
    logElapsed("App translations initialized");

    StartupCoordinator startup(nativeDesktopReplay || !startupReplayId.isEmpty(), startupInputs.windowSize,
                               externalOpen.tutorialCompletionScreenEnabled());
#ifdef JOURNALSYSTEM_ENABLED
    const auto destroyJournal = [journal] {
        clearJournalEventSources();
        delete journal;
    };
    auto cleanupEarlyJournal = qScopeGuard(destroyJournal);
    installJournalEventSources(*journal, app, startup);
#endif
    app.setQuitOnLastWindowClosed(false);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &startup,
                     &StartupCoordinator::beginShutdown, Qt::DirectConnection);
    QObject::connect(&startup, &StartupCoordinator::restartRequested, &app, [&args] {
        auto arguments = args.mid(1);
        if (arguments.isEmpty()) arguments << "--restart";
        QString error;
        if (!ApplicationHelper::getInstance()->scheduleRestart(arguments, &error)) {
            LOG_ERROR("Cannot restart application: {}", error.toStdString());
            QCoreApplication::exit(1);
        }
    });
    startup.startPresetPreparation();
    QQmlApplicationEngine splashEngine;
    splashEngine.rootContext()->setContextProperty("StartupState", &startup);
    splashEngine.load(QUrl("qrc:/geoplatform/startup/StartupWindow.qml"));
    if (splashEngine.rootObjects().isEmpty()) return 1;
    startup.setSplash(qobject_cast<QQuickWindow*>(splashEngine.rootObjects().first()));
    logElapsed("Splash QML created");
    if (!externalStartupError.isEmpty()) {
        externalOpen.stop();
        desktopEndpoint.stop();
        startup.fail(externalStartupError);
        const int result = app.exec();
        restartArguments = ApplicationHelper::getInstance()->takeRestartArguments();
        if (!restartArguments.isEmpty() && result == 0)
            restartExecutable = QCoreApplication::applicationFilePath();
        return result;
    }

    TempDBScope applicationTheme;
    bool themeCreated = false;
    const auto cleanupTheme = qScopeGuard([&] {
        if (themeCreated) {
            TransientUpdateGuard transientUpdate;
            applicationTheme.clear();
        }
    });
    QQmlApplicationEngine engine;
    RenderViewBindingService* renderViewBindings = nullptr;
    std::optional<bool> qmlDrainResult;
    const auto drainQmlWindows = [&] {
        if (qmlDrainResult.has_value()) return *qmlDrainResult;
        ApplicationHelper::releaseQmlWindows(engine);
        qmlDrainResult = !renderViewBindings || renderViewBindings->finishClosingViews();
        interactionPickService().setRenderViewLookup({});
        return *qmlDrainResult;
    };
    const auto cleanupQmlWindows = qScopeGuard([&] { drainQmlWindows(); });
#ifdef JOURNALSYSTEM_ENABLED
    JournalTutorialPresenter tutorialPresenter(engine);
    QPointer<QQuickWindow> replayControlWindow;
    QPointer<ReplayControlPlacement> replayControlPlacement;
    QMetaObject::Connection journalActivate;
    QMetaObject::Connection journalListen;
#endif
    // Stop request producers and release Journal callbacks while Qt windows still exist.
    const auto cleanupExternalServices = qScopeGuard([&] {
        startup.beginShutdown();
        externalOpen.stop();
#ifdef JOURNALSYSTEM_ENABLED
        QObject::disconnect(journalListen);
        QObject::disconnect(journalActivate);
        destroyJournal();
        delete replayControlWindow.data();
        tutorialPresenter.clear();
#endif
    });
#ifdef JOURNALSYSTEM_ENABLED
    // The engine scope now tears down the service before releasing its UI dependencies.
    cleanupEarlyJournal.dismiss();
#endif
    externalOpen.initialize(&startup, &engine,
                            startupInputs.dedicatedJournal ? nullptr : &desktopEndpoint, journal);
    engine.addImportPath(":/qt/qml");
    engine.rootContext()->setContextProperty("StartupState", &startup);
    engine.rootContext()->setContextProperty("ExternalOpenService", &externalOpen);
    engine.rootContext()->setContextProperty("TutorialPlayback", startupInputs.journalTutorial);
#ifdef JOURNALSYSTEM_ENABLED
    if (startupInputs.journalTutorial)
        journal->setTutorialPresentation(
            [&tutorialPresenter](const JournalSystem::ReplayCue& cue) { return tutorialPresenter.show(cue); },
            [&tutorialPresenter] { tutorialPresenter.clear(); });
    journalActivate = QObject::connect(journal, &JournalSystem::replayControlActivationRequested, &startup, [&] {
        startup.activateMainWindowFromReplayControl();
        if (replayControlWindow && replayControlWindow->isVisible()) replayControlWindow->raise();
    });
    // Both file and RPC scripts prepare the hidden tool before the native clock starts.
    journal->setReplayControlPreparer([&](QString& reason) {
        if (replayControlWindow) {
            if (replayControlPlacement) replayControlPlacement->reset();
            return true;
        }
        QQmlComponent component(&engine,
            QUrl("qrc:/qt/qml/GeoPlatform/qml/window/JournalReplayControl.qml"), QQmlComponent::PreferSynchronous);
        auto* object = component.isReady() ? component.createWithInitialProperties(
            {{"journalControlService", QVariant::fromValue(journal)}}) : nullptr;
        auto* control = qobject_cast<QQuickWindow*>(object);
        if (!control) {
            reason = QStringLiteral("Journal replay control QML creation failed (status %1): %2")
                .arg(int(component.status())).arg(component.errorString());
        } else if (!journal->registerReplayControlWindow(control)) {
            reason = QStringLiteral("Journal replay control window registration rejected");
        }
        if (!reason.isEmpty()) {
            LOG_ERROR("{}", reason.toStdString());
            delete object;
            return false;
        }
        QQmlEngine::setObjectOwnership(control, QQmlEngine::CppOwnership);
        replayControlWindow = control;
        auto* main = startup.mainWindow();
        if (!main) {
            reason = QStringLiteral("Journal main window unavailable for control placement");
            delete control;
            return false;
        }
        replayControlPlacement = new ReplayControlPlacement(main, control);
        if (!control->setProperty("registered", true) || control->isVisible()) {
            reason = QStringLiteral("Journal replay control hidden registration failed");
            LOG_ERROR("{}", reason.toStdString());
            delete control;
            return false;
        }
        return true;
    });
#endif
    ActionManager::getInstance()->setAdmissionPolicy(
        [&startup, &externalOpen, &runtimeServicesReady](const QString& code, bool ai) -> QString {
            const auto startupError = startup.admissionError(code, ai);
            if (!startupError.isEmpty()) return startupError;
            if (externalOpen.tutorialPlaybackInProgress())
                return QCoreApplication::translate("ExternalOpenCoordinator", "Tutorial playing");
            if (runtimeServicesReady && SliceSettingsBridge::instance()->machinePreparationPending() &&
                code != "screenshot.capture" && code != "camera.panRotate")
                return QCoreApplication::translate("SliceSettingsBridge", "Printer presets are being prepared. Please wait.");
            return {};
        });
    const auto clearAdmission = qScopeGuard([] { ActionManager::getInstance()->setAdmissionPolicy({}); });
    QObject::connect(&startup, &StartupCoordinator::bootstrapPresented, &app, [&] {
        logElapsed("Splash first frame presented");
        startup.enqueue("Configuration", StartupCoordinator::tr("Reading configuration…"), [&] {
            startup.preparePresets([&] {
            startup.enqueue("Modules", StartupCoordinator::tr("Loading application modules…"), [&] {
                registerApplicationModules();
                recoveryNotice = DocumentManager::instance()->transactionDocument().addTransactionSettledListener(
                    [notificationManager](const auto& event) {
                        if (event.outcome != GeoPlatform::Document::TransactionOutcome::RecoveryRequired) return;
                        QMetaObject::invokeMethod(notificationManager, [notificationManager] {
                            if (DocumentManager::instance()->transactionDocument().transactionState() !=
                                GeoPlatform::Document::TransactionState::RecoveryRequired) return;
                            notificationManager->showError(QObject::tr("Document recovery failed"),
                                QObject::tr("Quit the application and reopen the project before continuing."));
                        }, Qt::QueuedConnection);
                    });
                if (const auto& error = GeoPlatform::Rendering::registerAppRendererFactories(); !error.isEmpty()) {
                    startup.fail(error);
                    return;
                }
                renderViewBindings = RenderViewBindingService::getInstance();
                interactionPickService().setRenderViewLookup(
                    [bindings = QPointer(renderViewBindings)](DBInstanceID windowId) {
                        return bindings ? bindings->renderViewIdForWindow(windowId) : 0;
                    });
                logElapsed("Application modules registered");
                {
                    TransientUpdateGuard transientUpdate;
                    applicationTheme.create<ThemeDB>();
                    themeCreated = true;
                }
                startup.enqueue("Services", StartupCoordinator::tr("Preparing workspace services…"), [&] {
                    SliceSettingsBridge::instance();
                    SlicingPreviewBridge::instance();
                    runtimeServicesReady = true;
                    if (!startDefaultInteractionHandlers()) {
                        startup.fail(StartupCoordinator::tr("Cannot activate default interaction handlers"));
                        return;
                    }
                    startup.enqueue("UiShell", StartupCoordinator::tr("Creating workspace…"), [&] {
                        // Set the engine reference in ApplicationHelper for QML engine restart functionality
                        ApplicationHelper::getInstance()->setEngine(&engine);

                        // Module QML types are registered before the engine loads components.

                        AppInfo::getInstance()->init(&engine);
                        logElapsed("AppInfo initialized");

                        const QUrl url(u"qrc:/qt/qml/GeoPlatform/qml/global/App.qml"_s);
                        QObject::connect(
                            &engine, &QQmlApplicationEngine::objectCreated, &app,
                            [url, &startup](QObject* obj, const QUrl& objUrl) {
                                if (!obj && url == objUrl)
                                    startup.fail(StartupCoordinator::tr("Cannot load the application interface"));
                                else if (obj && url == objUrl)
                                    LOG_INFO("[STARTUP TIMING] QML App.qml loaded");
                            },
                            Qt::QueuedConnection);
                        // Load application menus before QML captures groups from MenuData.
                        LOG_INFO("Loading application menu configuration...");
                        MenuData::getInstance()->loadMenusFromFile(":/qt/qml/GeoPlatform/config/app_menus.json");
                        if (const auto* menu = MenuData::getInstance()->getGroup("Menu", "normal")) {
                            for (auto* group : menu->items())
                                for (auto* item : group->getItems())
                                    if (item->actionCode() == "ui.guide.start") {
                                        item->text(QCoreApplication::translate("TutorialCatalog", "User Guide"));
                                    } else if (item->actionCode() == "ui.journal.tutorial") {
                                        item->text(QCoreApplication::translate("ExternalOpenCoordinator", "Journal Tutorial…"));
#ifdef JOURNALSYSTEM_ENABLED
                                        item->enabled(!startupInputs.dedicatedJournal);
#else
                                        item->enabled(false);
#endif
                                    }
                        }
                        CalibrationBridge::installMenu();
                        LOG_INFO("Application menu configuration loaded successfully");
                        logElapsed("Menu configuration loaded");

                        engine.load(url);
                        logElapsed("QML engine load completed");

#ifdef JOURNALSYSTEM_ENABLED
                        AppInfo::getInstance()->setJournalService(journal);
                        installJournalProviders(*journal);

                        int ghostPort = 9999;
                        const bool explicitGhostPort = args.contains(QStringLiteral("--ghost-port"));

                        // Check for custom port
                        for (int i = 0; i < args.size(); i++) {
                            if (args[i] == "--ghost-port") {
                                bool parsed = false;
                                ghostPort = args.value(i + 1).toInt(&parsed);
                                if (!parsed) ghostPort = -1;
                                break;
                            }
                        }

                        // The shared JSON-file runner owns timing/validation; the application owns its restart.
                        if (ghostPort < 1 || ghostPort > 65535) {
                            LOG_ERROR("Invalid Journal port: {}", ghostPort);
                            startup.fail(StartupCoordinator::tr("Invalid Journal port"));
                            return;
                        }
                        if (engine.rootObjects().isEmpty()) {
                            startup.fail(StartupCoordinator::tr("The application QML did not load"));
                            return;
                        }
                        // Transport becomes available only after the real scene and Prepare frame.

                        const auto startJournal = [journal, ghostPort, explicitGhostPort, startupReplayId] {
                            int result = journal->init(static_cast<quint16>(ghostPort));
                            if (result != 0 && !explicitGhostPort) {
                                LOG_WARN("Default Journal port {} is unavailable; requesting an OS-assigned port", ghostPort);
                                result = journal->init(0);
                            }
                            if (result != 0) {
                                LOG_ERROR("Journal could not listen on port {}", ghostPort);
                                QCoreApplication::exit(1);
                            } else {
                                LOG_INFO("Journal service ready; pid={} port={} startup replay={}",
                                         QCoreApplication::applicationPid(), journal->serverPort(),
                                         startupReplayId.toStdString());
                            }
                        };
                        if (!nativeDesktopReplay)
                            journalListen = QObject::connect(&startup, &StartupCoordinator::startupReady,
                                                             journal, startJournal, Qt::SingleShotConnection);
#endif
                    });
                });
            });
            });
        });
    });

    QObject::connect(&startup, &StartupCoordinator::startupReady, &app, [&] {
        logElapsed("Application ready");
    });
    logElapsed("Entering application event loop");
    int exec = QGuiApplication::exec();
    const bool drained = drainQmlWindows();
    if (!drained && exec == 0) exec = 1;

    LOG_INFO("Application event loop exited with code {}", exec);

    restartArguments = ApplicationHelper::getInstance()->takeRestartArguments();
    if (!restartArguments.isEmpty() && exec == 0) {
        restartExecutable = QCoreApplication::applicationFilePath();
    }

    return exec;
}

int main(int argc, char* argv[]) {
    QString executable;
    QStringList arguments;
    const int result = runApplication(argc, argv, executable, arguments);
    // runApplication has destroyed the old Journal server, QML engine and app.
    if (result == 0 && !executable.isEmpty()) {
        if (!QProcess::startDetached(executable, arguments)) {
            std::cerr << "Journal application restart failed: " << executable.toStdString() << '\n';
            return 1;
        }
    }
    return result;
}
