#include "StartupCoordinator.hpp"
#include "ActionManager.hpp"
#include "ApplicationHelper.h"
#include "SliceSettingsBridge.hpp"
#include "SettingsHelper.h"
#include <DocumentManager.hpp>
#include <PrintBedDB.hpp>
#include <WindowDB.hpp>
#include <CameraDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include <QGuiApplication>
#include <QPalette>
#include <QQuickWindow>
#include <QScreen>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQuickItem>
#include <QDesktopServices>
#include <QStandardPaths>
#include <QFileInfo>
#include <QUrl>
#include <QSet>
#include <QFutureWatcher>
#include <QPropertyAnimation>
#include <Foundation/Log.h>
#include <exception>
#include <iostream>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#endif

namespace {
constexpr QSize defaultMainWindowSize(1440, 960);
constexpr QSize minimumMainWindowSize(1200, 700);
constexpr int exitFadeDurationMs = 180;
#ifdef Q_OS_WIN
constexpr int workAreaInset = 16;
#endif

bool prefersReducedMotion() {
#ifdef Q_OS_WIN
    BOOL animate = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) && !animate;
#else
    return false;
#endif
}

QSize availableClientSize(const QRect& workArea, const QMargins& frame) {
    // Extended client hit-test regions can report negative frame margins on Windows.
    // They never increase the area available for the rendered client.
    return workArea.size().shrunkBy(frame | QMargins()).expandedTo(QSize(0, 0));
}

QRect tutorialWindowGeometry() {
    const auto values = QJsonDocument::fromJson(qgetenv("GEOPLATFORM_TUTORIAL_WINDOW_GEOMETRY")).array();
    if (values.size() != 4 || values.at(2).toInt() <= 0 || values.at(3).toInt() <= 0) return {};
    return {values.at(0).toInt(), values.at(1).toInt(), values.at(2).toInt(), values.at(3).toInt()};
}
}

#ifdef Q_OS_MACOS
void configureMacMainWindowSwapInterval(QQuickWindow* window, bool compatibility);
void activateMacReplayApplication();
#endif

StartupCoordinator::StartupCoordinator(bool replayMode, QSize windowSize, bool builtInTutorial, QObject* parent)
    : QObject(parent)
    , m_requestedWindowSize(windowSize)
    , m_tutorialGeometry(builtInTutorial ? tutorialWindowGeometry() : QRect{})
#ifdef Q_OS_MACOS
    , m_displaySyncCompatibility(SettingsHelper::getInstance()->displaySyncCompatibility())
#endif
    , m_replayMode(replayMode) {
    qGuiApp->installEventFilter(this);
    using DarkMode = SettingsHelper::DarkMode;
    const auto themeMode = static_cast<DarkMode>(SettingsHelper::getInstance()->getDarkMode());
    const auto windowColor = QGuiApplication::palette().color(QPalette::Window);
    const double luminance =
        windowColor.red() * 0.2126 + windowColor.green() * 0.7152 + windowColor.blue() * 0.0722;
    m_loadingDark = themeMode == DarkMode::Dark ||
        (themeMode != DarkMode::Light && luminance <= 255.0 / 2);
    m_reduceMotion = prefersReducedMotion();
    m_clock.start();
    LOG_INFO("[STARTUP STATE] applicationState={} elapsedMs={}",
             int(qGuiApp->applicationState()), elapsedMs());
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this,
        [this](Qt::ApplicationState state) {
            if (state == Qt::ApplicationActive) {
                const bool reduceMotion = prefersReducedMotion();
                if (m_reduceMotion != reduceMotion) {
                    m_reduceMotion = reduceMotion;
                    emit reduceMotionChanged();
                }
            }
            if (!ready() && !stopped())
                LOG_INFO("[STARTUP STATE] applicationState={} elapsedMs={}",
                         int(state), elapsedMs());
        });
    m_text = tr("Starting GeoPlatform…");
    m_timer.setInterval(250);
    connect(&m_timer, &QTimer::timeout, this, &StartupCoordinator::tick);
    m_timer.start();
}

StartupCoordinator::~StartupCoordinator() {
    beginShutdown();
    // Library::open has no cancellation API. Drain pure data work while the
    // application and logger still exist; no late callback may create QObjects.
    try { if (m_presetsScheduled) m_presetTask.waitForFinished(); } catch (...) {}
}
bool StartupCoordinator::backgroundReplay() const {
    return m_replayMode && !m_tutorialGeometry.isValid();
}

bool StartupCoordinator::precomposeMainWindow() const {
#if defined(Q_OS_WIN)
    return QGuiApplication::platformName() == QStringLiteral("windows");
#elif defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    return QGuiApplication::platformName() == QStringLiteral("cocoa");
#else
    return false;
#endif
}

QString StartupCoordinator::version() const { return QCoreApplication::applicationVersion(); }

QRect StartupCoordinator::splashWorkArea() const {
    auto* screen = m_splash ? m_splash->screen() : QGuiApplication::primaryScreen();
    return screen ? screen->availableGeometry() : QRect{};
}

QRect StartupCoordinator::splashGeometry() const {
    return m_splash ? QRect(m_splash->mapToGlobal(QPoint{}), m_splash->size()) : QRect{};
}

void StartupCoordinator::watchSplashScreen(QScreen* screen) {
    disconnect(m_splashWorkAreaConnection);
    if (screen)
        m_splashWorkAreaConnection = connect(screen, &QScreen::availableGeometryChanged,
                                             this, &StartupCoordinator::splashWorkAreaChanged);
    emit splashWorkAreaChanged();
}

void StartupCoordinator::setStage(const QString& stage, const QString& text) {
    if (stopped()) return;
    m_stage = stage;
    m_text = text;
    m_waitMs = 0;
    m_lastTick = elapsedMs();
    LOG_INFO("[STARTUP] stage={} elapsedMs={} text={}", stage.toStdString(), elapsedMs(), text.toStdString());
    emit changed();
}

void StartupCoordinator::enqueue(const QString& stage, const QString& text,
                                  std::function<void()> work) {
    const auto epoch = m_epoch;
    QTimer::singleShot(0, this, [this, epoch, stage, text, work=std::move(work)] {
        if (epoch != m_epoch || stopped()) return;
        setStage(stage, text);
        try { work(); }
        catch (const std::exception& e) { fail(QString::fromUtf8(e.what())); }
        catch (...) { fail(tr("Unexpected startup error")); }
    });
}

void StartupCoordinator::startPresetPreparation() {
    if (stopped() || m_presetsScheduled) return;
    m_presetsScheduled = true;
    LOG_INFO("[STARTUP] presetPreparationStarted elapsedMs={}", elapsedMs());
    // Pure configuration data can load while the GUI creates the splash.
    // Its result is consumed only by preparePresets, after the splash barrier.
    m_presetTask = SliceSettingsBridge::prepareStartupConfiguration();
}

void StartupCoordinator::preparePresets(std::function<void()> continuation) {
    if (stopped()) return;
    startPresetPreparation();
    setStage("Presets", tr("Loading printer and filament presets…"));
    const auto epoch = m_epoch;
    auto* watcher = new QFutureWatcher<GeoPlatform::SlicingConfigActivationResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
        [this, watcher, epoch, continuation=std::move(continuation)] {
            watcher->deleteLater();
            if (stopped() || epoch != m_epoch) return;
            try {
                auto result = watcher->future().result();
                if (!result) {
                    const auto error = result.diagnostics.empty() ? tr("Unknown preset error")
                        : QString::fromStdString(result.diagnostics.front().message);
                    fail(error);
                    return;
                }
                SliceSettingsBridge::supplyStartupConfiguration(std::move(result));
                continuation();
            } catch (const std::exception& e) { fail(QString::fromUtf8(e.what())); }
            catch (...) { fail(tr("Cannot load the slicing presets")); }
        });
    watcher->setFuture(m_presetTask);
}

void StartupCoordinator::setSplash(QQuickWindow* window) {
    m_splash = window;
    if (!window) { fail(tr("Cannot create the startup window")); return; }
    connect(window, &QWindow::screenChanged, this, &StartupCoordinator::watchSplashScreen);
    connect(window, &QWindow::xChanged, this, &StartupCoordinator::splashGeometryChanged);
    connect(window, &QWindow::yChanged, this, &StartupCoordinator::splashGeometryChanged);
    connect(window, &QWindow::widthChanged, this, &StartupCoordinator::splashGeometryChanged);
    connect(window, &QWindow::heightChanged, this, &StartupCoordinator::splashGeometryChanged);
    watchSplashScreen(window->screen());
    emit splashGeometryChanged();
    if (!window->flags().testFlag(Qt::WindowDoesNotAcceptFocus)) {
        window->raise();
        window->requestActivate();
    }
    window->update();
    connect(window, &QQuickWindow::sceneGraphError, this,
        [this](QQuickWindow::SceneGraphError, const QString& message) {
            fail(message);
            // The graphics system itself cannot draw a reliable failure page.
            QCoreApplication::exit(1);
        }, Qt::QueuedConnection);
    connect(window, &QQuickWindow::frameSwapped, this, [this] {
        if (m_bootPresented || stopped()) return;
        m_bootPresented = true;
        LOG_INFO("[STARTUP] splashPresented elapsedMs={}", elapsedMs());
        emit bootstrapPresented();
    }, Qt::QueuedConnection);
}

QString StartupCoordinator::admissionError(const QString& code, bool ai) const {
    if (ready()) return {};
    if (!stopped() && !ai) {
        static const QSet<QString> bootstrap{
            "scene.init", "scene.theme.set", "camera.panRotate",
            "interaction.model", "preview.inspect", "screenshot.capture"};
        if (bootstrap.contains(code)) return {};
    }
    return tr("Application is not ready (%1): %2").arg(m_stage, m_text);
}

void StartupCoordinator::attachMainWindow(QObject* object) {
    const bool profile = qEnvironmentVariableIntValue("GEOPLATFORM_STARTUP_PROFILE") == 1;
    QElapsedTimer profileTimer;
    if (profile) profileTimer.start();
    qint64 previousUs = 0;
    const auto profilePhase = [&](const char* phase) {
        if (!profile) return;
        const auto nowUs = profileTimer.nsecsElapsed() / 1000;
        LOG_INFO("[STARTUP DETAIL] function=StartupCoordinator::attachMainWindow phase={} detail=none durationUs={} totalUs={}",
                 phase, nowUs - previousUs, nowUs);
        previousUs = profileTimer.nsecsElapsed() / 1000;
    };
    auto* window = qobject_cast<QQuickWindow*>(object);
    if (!window || stopped() || m_main) return;
#ifdef Q_OS_MACOS
    if (SettingsHelper::getInstance()->displaySyncCompatibilityAvailable())
        configureMacMainWindowSwapInterval(window, m_displaySyncCompatibility);
#endif
    if (precomposeMainWindow()) {
        // The scene graph renders on the native surface before it becomes visible.
        window->setOpacity(0.0);
        auto flags = window->flags() | Qt::WindowTransparentForInput;
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        // Preserve the frameless window's full-size content area when restoring input.
        flags |= Qt::ExpandedClientAreaHint | Qt::NoTitleBarBackgroundHint;
#elif defined(Q_OS_WIN)
        // Leave activation with the splash until the prepared main window is revealed.
        flags |= Qt::WindowDoesNotAcceptFocus;
#endif
        window->setFlags(flags);
    }
    if (!configureMainWindowGeometry(window)) return;
    m_main = window;
#ifdef Q_OS_WIN
    connect(window, &QWindow::screenChanged, this, [this](QScreen* screen) {
        watchMainScreen(screen);
        constrainMainWindowToWorkArea();
    });
    connect(window, &QWindow::windowStateChanged, this, [this](Qt::WindowState state) {
        if (state == Qt::WindowNoState)
            QTimer::singleShot(0, this, &StartupCoordinator::constrainMainWindowToWorkArea);
    });
    watchMainScreen(window->screen());
#endif
    profilePhase("bind-main-window");
    connect(window, &QQuickWindow::sceneGraphError, this,
        [this](QQuickWindow::SceneGraphError, const QString& error) { fail(error); },
        Qt::QueuedConnection);
    profilePhase("connect-scenegraph-error");
    emit changed();
    if (!precomposeMainWindow() && !stopped()) window->show();
}

bool StartupCoordinator::configureMainWindowGeometry(QQuickWindow* window) {
    auto* tutorialScreen = m_tutorialGeometry.isValid()
        ? QGuiApplication::screenAt(m_tutorialGeometry.center()) : nullptr;
    auto* targetScreen = tutorialScreen ? tutorialScreen : (m_splash ? m_splash->screen() : nullptr);
    if (targetScreen && window->screen() != targetScreen) window->setScreen(targetScreen);
    window->create();
    const auto* screen = window->screen();
    const QRect workArea = screen ? screen->availableGeometry() : QRect();
    const QMargins frame = window->frameMargins();
    const QSize capacity = availableClientSize(workArea, frame);
    const bool explicitSize = m_requestedWindowSize.isValid();
    const QSize requested = explicitSize ? m_requestedWindowSize :
        (m_tutorialGeometry.isValid() ? m_tutorialGeometry.size() : defaultMainWindowSize);
    if (explicitSize && requested.boundedTo(capacity) != requested) {
        const auto message = tr("--window-size requires a %1x%2 logical client area. "
                                "The screen work area is %3x%4 and fits %5x%6 after the native frame.")
            .arg(requested.width()).arg(requested.height())
            .arg(workArea.width()).arg(workArea.height()).arg(capacity.width()).arg(capacity.height());
        std::cerr << message.toStdString() << '\n';
        fail(message);
        QCoreApplication::exit(1);
        return false;
    }

    const auto size = workArea.isEmpty() ? requested : requested.boundedTo(capacity.expandedTo(QSize(1, 1)));
    // QWindow size is the complete Qt client, including the in-app AppBar.
    // Platform frame margins matter only for fitting and positioning it.
    window->resize(size);
    const QSize minimum = minimumMainWindowSize.boundedTo(requested);
    window->setMinimumSize(minimum.boundedTo(window->size()));
#ifdef Q_OS_WIN
    m_mainMinimumSize = minimum;
#endif
    // Creating the native window can auto-position it using a temporary size.
    // Center the final window before its first show.
    if (tutorialScreen && size == m_tutorialGeometry.size()) {
        window->setPosition(m_tutorialGeometry.topLeft());
    } else if (!workArea.isEmpty()) {
        const QMargins outerMargins = frame | QMargins();
        const QSize outer = size.grownBy(outerMargins);
        window->setPosition(workArea.topLeft() + QPoint((workArea.width() - outer.width()) / 2 + outerMargins.left(),
                                                        (workArea.height() - outer.height()) / 2 + outerMargins.top()));
    }
    LOG_INFO("[STARTUP WINDOW] explicit={} requested={}x{} client={}x{} workArea={}x{} frameMargins=({},{},{},{}) dpr={}",
             explicitSize, requested.width(), requested.height(), window->width(), window->height(),
             workArea.width(), workArea.height(), frame.left(), frame.top(), frame.right(), frame.bottom(),
             window->devicePixelRatio());
    return true;
}

bool StartupCoordinator::applyJournalWindowSize(QSize recordedSize, QString& error) {
    auto* window = mainWindow();
    if (!ready() || !window || window->visibility() != QWindow::Windowed || !window->screen()) {
        error = tr("Journal requires a ready main window in its normal window state.");
        return false;
    }
    if (m_tutorialGeometry.isValid() && !recordedSize.isValid()) return true;
    const QRect workArea = window->screen()->availableGeometry();
    const QSize capacity = availableClientSize(workArea, window->frameMargins());
    const QSize target = recordedSize.isValid() ? recordedSize :
        (workArea.isEmpty() ? defaultMainWindowSize
                            : defaultMainWindowSize.boundedTo(capacity.expandedTo(QSize(1, 1))));
    if (recordedSize.isValid() && target.boundedTo(capacity) != target) {
        error = tr("Journal requires a %1x%2 logical client area; the work area fits %3x%4 after the native frame.")
                    .arg(target.width()).arg(target.height()).arg(capacity.width()).arg(capacity.height());
        return false;
    }
    if (window->size() == target) return true;
    if (target.expandedTo(window->minimumSize()) != target || target.boundedTo(window->maximumSize()) != target) {
        error = tr("Journal window size %1x%2 is outside the main window's size limits.")
                    .arg(target.width()).arg(target.height());
        return false;
    }
    window->resize(target);
    if (window->size() == target) return true;
    error = tr("Journal requires a %1x%2 logical client area; the current size is %3x%4.")
                .arg(target.width()).arg(target.height()).arg(window->width()).arg(window->height());
    return false;
}

#ifdef Q_OS_WIN
void StartupCoordinator::watchMainScreen(QScreen* screen) {
    disconnect(m_workAreaConnection);
    if (screen) {
        m_workAreaConnection = connect(screen, &QScreen::availableGeometryChanged,
                this, &StartupCoordinator::constrainMainWindowToWorkArea);
    }
}

void StartupCoordinator::constrainMainWindowToWorkArea() {
    if (!m_main || !m_main->screen() || m_main->windowState() != Qt::WindowNoState)
        return;
    const QRect available = m_main->screen()->availableGeometry();
    if (available.isEmpty()) return;
    const QRect bounds = available.adjusted(workAreaInset, workAreaInset, -workAreaInset, -workAreaInset);
    const QMargins frame = m_main->frameMargins();
    const QSize maximumClient(qMax(1, bounds.width() - frame.left() - frame.right()),
                              qMax(1, bounds.height() - frame.top() - frame.bottom()));
    // Raising the minimum must not resize the current client.
    m_main->setMinimumSize(m_mainMinimumSize.boundedTo(maximumClient).boundedTo(m_main->size()));
    const QSize frameSize = m_main->frameGeometry().size();
    const QPoint old = m_main->framePosition();
    const QPoint position(
        qBound(bounds.left(), old.x(), qMax(bounds.left(), bounds.right() - frameSize.width() + 1)),
        qBound(bounds.top(), old.y(), qMax(bounds.top(), bounds.bottom() - frameSize.height() + 1)));
    if (position != old) m_main->setFramePosition(position);
}
#endif

void StartupCoordinator::attachWorkspace(QObject* object) {
    auto* item = qobject_cast<QQuickItem*>(object);
    if (!item || m_sceneScheduled || stopped()) return;
    m_renderer = item;
    m_viewId = item->property("viewId").toULongLong();
    if (!m_viewId) { fail(tr("Prepare view has no document identity")); return; }
    m_sceneScheduled = true;
    connect(item, SIGNAL(hasPresentedFrameChanged()), this, SLOT(checkFrame()));
    connect(item, SIGNAL(renderingErrorChanged()), this, SLOT(checkFrame()));
    connect(item, &QObject::destroyed, this, [this] {
        if (!ready() && !stopped()) fail(tr("Prepare view was destroyed during startup"));
    });
    enqueue("Scene", tr("Initializing print platform…"), [this] { initializeScene(); });
}

void StartupCoordinator::initializeScene() {
    const auto view = std::dynamic_pointer_cast<WindowDB>(
        DocumentManager::instance()->getDBInstance(DBInstanceID(m_viewId)));
    if (!view || !view->getCamera()) {
        fail(tr("Prepare view has no valid camera binding"));
        return;
    }
    auto* settings = SliceSettingsBridge::instance();
    if (!settings->schemaLoaded() || !settings->configurationError().isEmpty() ||
        settings->selectedMachineModelId().isEmpty() || settings->selectedProcessPresetId().isEmpty() ||
        settings->filamentSlots().isEmpty()) {
        fail(tr("Printer, process or filament configuration is unavailable: %1")
             .arg(settings->configurationError()));
        return;
    }
    const auto machine = settings->selectedMachine();
    const auto epoch = m_epoch;
    const auto receipt = ActionManager::getInstance()->invokeActionWithReceipt(
        "scene.init", {{"printBed", machine}}, {{"startupEpoch", epoch}});
    const auto result = receipt.value("result").toMap();
    const auto bedId = result.value("printBedId").toString().toLongLong();
    const auto bed = std::dynamic_pointer_cast<PrintBedDB>(
        DocumentManager::instance()->getDBInstance(DBInstanceID(bedId)));
    const auto definition = bed ? bed->getTemplateDB() : nullptr;
    if (epoch != m_epoch || stopped()) return;
    if (receipt.value("actionCode").toString() != "scene.init" ||
        receipt.value("seq").toULongLong() == 0 ||
        receipt.value("metadata").toMap().value("startupEpoch").toULongLong() != epoch ||
        settings->selectedMachine() != machine ||
        !receipt.value("accepted").toBool() || !receipt.value("success").toBool() ||
        receipt.value("pending").toBool() || !result.value("sceneReady").toBool() ||
        !definition || definition->getModelId() != machine.value("modelId").toString().toStdString() ||
        definition->getVariantId() != machine.value("variantId").toString().toStdString()) {
        fail(tr("Print platform initialization failed: %1").arg(receipt.value("error").toString()));
        return;
    }
    m_sceneInitialized = true;
    setStage("FirstFrame", tr("Preparing 3D view…"));
    enablePrepareRenderer();
    if (m_main && !stopped()) {
        if (!m_main->isVisible()) m_main->show();
        m_main->update();
    }
}

void StartupCoordinator::mainLoadingFramePresented() {
    if (stopped() || ready() || m_mainLoadingPresented || !m_main || !m_main->isVisible()) return;
    m_mainLoadingPresented = true;
    if (m_splash) m_splash->hide();
    emit changed();
    enablePrepareRenderer();
}

void StartupCoordinator::enablePrepareRenderer() {
    if (!m_sceneInitialized || m_sceneReady ||
        (!precomposeMainWindow() && !m_mainLoadingPresented)) return;
    m_sceneReady = true;
    emit changed();
    if (m_main) m_main->update();
    checkFrame();
}

QQuickWindow* StartupCoordinator::mainWindow() const { return m_main.data(); }

void StartupCoordinator::activateMainWindow() {
    if (!ready() || !m_main) return;
    if (m_main->flags().testFlag(Qt::WindowDoesNotAcceptFocus)) return;
    if (precomposeMainWindow() && m_main->isVisible() &&
        m_main->windowState() != Qt::WindowMinimized &&
        qGuiApp->applicationState() == Qt::ApplicationActive && qGuiApp->focusWindow() == m_main)
        return;
    m_main->setWindowStates(m_main->windowStates() & ~Qt::WindowMinimized);
    m_main->show(); m_main->raise(); m_main->requestActivate();
}

void StartupCoordinator::activateMainWindowFromReplayControl() {
    if (!ready() || !m_main || m_main->objectName() != QStringLiteral("geoplatform.main")) return;
    // This is separately called only after a human click in the registered
    // control window. Never change the background startup policy otherwise.
    if (m_main->flags().testFlag(Qt::WindowDoesNotAcceptFocus))
        m_main->setFlag(Qt::WindowDoesNotAcceptFocus, false);
#ifdef Q_OS_MACOS
    activateMacReplayApplication();
#endif
    activateMainWindow();
}

void StartupCoordinator::checkFrame() {
    if (stopped() || ready() || !m_sceneReady || !m_renderer) return;
    const QString error = m_renderer->property("renderingError").toString();
    if (!error.isEmpty()) { fail(error); return; }
    if (!m_main || !m_main->isVisible() ||
        m_main->windowState() == Qt::WindowMinimized ||
        m_renderer->window() != m_main.data() || !m_renderer->isVisible() ||
        m_renderer->width() <= 0 || m_renderer->height() <= 0 ||
        m_renderer->property("viewId").toULongLong() != m_viewId ||
        !m_renderer->property("renderActive").toBool() ||
        !m_renderer->property("hasPresentedFrame").toBool()) return;
    if (precomposeMainWindow()) {
        if (!m_main->isExposed()) return;
        // hasPresentedFrame comes from the current TextureNode generation
        // after Qt submits the frame that sampled the completed VTK texture.
        auto flags = m_main->flags() & ~Qt::WindowTransparentForInput;
#ifdef Q_OS_WIN
        flags.setFlag(Qt::WindowDoesNotAcceptFocus, backgroundReplay());
#endif
        m_main->setFlags(flags);
        m_main->setOpacity(1.0);
#ifdef Q_OS_WIN
        if (!backgroundReplay()) {
            // The custom frame fills the normal window's client area. Opt in
            // once the transparent precomposition surface is gone, and leave
            // corner rendering for maximized and snapped windows to DWM.
            const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
            DwmSetWindowAttribute(reinterpret_cast<HWND>(m_main->winId()),
                                  DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
        }
#endif
    }
    setStage("Ready", tr("Ready"));
    m_timer.stop();
    qGuiApp->setQuitOnLastWindowClosed(true);
    if (precomposeMainWindow()) {
        // Cocoa can transfer key-window status when the startup window is hidden.
        // Avoid forcing a second transfer if the revealed workspace has focus.
        if (m_splash) m_splash->hide();
        activateMainWindow();
    } else if (!m_main->flags().testFlag(Qt::WindowDoesNotAcceptFocus)) {
        m_main->raise();
        m_main->requestActivate();
    }
    emit startupReady();
}

void StartupCoordinator::tick() {
    const auto now = elapsedMs();
    const auto delta = now - m_lastTick;
    m_lastTick = now;
    if (ready() || stopped()) return;
    if (m_stage == "FirstFrame") checkFrame();
    if (ready() || stopped()) return;
    const bool waitingForShell = m_stage == "UiShell";
    auto* window = precomposeMainWindow() || m_stage == "Bootstrap" || (waitingForShell && !m_main)
        ? m_splash.data() : m_main.data();
    if ((m_stage == "Bootstrap" || m_stage == "FirstFrame" || waitingForShell) && window &&
        window->isExposed() && window->windowState() != Qt::WindowMinimized &&
        (m_replayMode || qGuiApp->applicationState() == Qt::ApplicationActive)) {
        m_waitMs += delta;
        window->update();
        if (m_waitMs >= 30000)
            fail(waitingForShell ? tr("Timed out while creating the print workspace")
                                 : tr("Timed out while waiting for the first visible frame"));
    }
    emit changed();
}

void StartupCoordinator::fail(const QString& message) {
    if (stopped() || ready()) return;
    ++m_epoch;
    m_sceneReady = false;
    m_stage = "Failed";
    m_error = message;
    m_text = tr("Startup failed");
    LOG_ERROR("[STARTUP] failed elapsedMs={} error={}", elapsedMs(), message.toStdString());
    emit changed();
    if (m_replayMode) {
        QCoreApplication::exit(1);
    } else if (m_splash) {
        if (m_main) m_main->hide();
        if (!m_splash->isVisible()) m_splash->show();
    }
}

void StartupCoordinator::beginShutdown() {
    if (m_stage == "ShuttingDown") return;
    ++m_epoch;
    m_sceneReady = false;
    m_stage = "ShuttingDown";
    m_timer.stop();
    emit changed();
}

bool StartupCoordinator::eventFilter(QObject* object, QEvent* event) {
    const auto type = event->type();
    if (object == qGuiApp && type == QEvent::Quit &&
        (m_exitFadeActive || (ready() && m_main && m_main->isVisible() &&
                             m_main->windowState() != Qt::WindowMinimized))) {
        // Check the main window's close policy before Qt closes other windows.
        event->ignore();
        if (!m_exitFadeActive) {
            QTimer::singleShot(0, this, [this] {
                if (ready() && m_main && !m_exitFadeActive) m_main->close();
            });
        }
        return true;
    }
    if (!m_exitFadeActive) return false;
    switch (type) {
    case QEvent::Close:
    case QEvent::DragEnter:
    case QEvent::DragMove:
    case QEvent::DragLeave:
    case QEvent::Drop:
        event->ignore();
        return true;
    case QEvent::Shortcut:
    case QEvent::ShortcutOverride:
    case QEvent::InputMethod:
    case QEvent::ContextMenu:
        event->accept();
        return true;
    default:
        if (!event->isInputEvent()) return false;
        event->accept();
        return true;
    }
}

void StartupCoordinator::requestExit() {
    if (m_exitFadeActive || m_stage == "ShuttingDown") return;
    const auto platform = QGuiApplication::platformName();
    if (!ready() || !m_main || !m_main->isVisible() || !m_main->isExposed() ||
        m_main->windowState() == Qt::WindowMinimized || m_main->opacity() <= 0.0 ||
        platform == "offscreen" || platform == "minimal") {
        finishExit();
        return;
    }
    m_exitFadeActive = true;
    auto* animation = new QPropertyAnimation(m_main.data(), "opacity", this);
    animation->setStartValue(m_main->opacity());
    animation->setEndValue(0.0);
    animation->setDuration(exitFadeDurationMs);
    animation->setEasingCurve(QEasingCurve::OutCubic);
    connect(animation, &QPropertyAnimation::finished, this, &StartupCoordinator::finishExit);
    // The window or Qt's animation driver can disappear during the fade.
    QTimer::singleShot(exitFadeDurationMs + 120, this, &StartupCoordinator::finishExit);
    animation->start(QAbstractAnimation::DeleteWhenStopped);
}

void StartupCoordinator::finishExit() {
    if (m_stage == "ShuttingDown") return;
    m_exitFadeActive = false;
    const bool applicationReady = ready();
    beginShutdown();
    if (applicationReady) ApplicationHelper::getInstance()->exit(0);
    else QCoreApplication::exit(0);
}

void StartupCoordinator::requestRestart() { beginShutdown(); emit restartRequested(); }
void StartupCoordinator::showLogs() {
    const QString directory = Log::g_file_path.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/logs"
        : QFileInfo(Log::g_file_path).absolutePath();
    QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
}
