#pragma once

#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QTimer>
#include <QSize>
#include <QRect>
#include <functional>
#include <QFuture>
#include <SlicingBackend.hpp>

class QQuickWindow;
class QQuickItem;
class QScreen;

// Application-owned startup state. Both QML engines observe this C++ object;
// neither engine owns it and neither can set ready.
class StartupCoordinator final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString stage READ stage NOTIFY changed)
    Q_PROPERTY(QString stageText READ stageText NOTIFY changed)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY changed)
    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(bool stopped READ stopped NOTIFY changed)
    Q_PROPERTY(bool sceneReady READ sceneReady NOTIFY changed)
    Q_PROPERTY(bool replayMode READ replayMode CONSTANT)
    Q_PROPERTY(bool backgroundReplay READ backgroundReplay CONSTANT)
    Q_PROPERTY(bool loadingDark READ loadingDark CONSTANT)
    Q_PROPERTY(bool reduceMotion READ reduceMotion NOTIFY reduceMotionChanged)
    Q_PROPERTY(bool precomposeMainWindow READ precomposeMainWindow CONSTANT)
    Q_PROPERTY(bool mainWindowAttached READ mainWindowAttached NOTIFY changed)
    Q_PROPERTY(bool mainLoadingPresented READ mainLoadingPresented NOTIFY changed)
    Q_PROPERTY(QRect splashWorkArea READ splashWorkArea NOTIFY splashWorkAreaChanged)
    Q_PROPERTY(QRect splashGeometry READ splashGeometry NOTIFY splashGeometryChanged)
    Q_PROPERTY(qint64 elapsedMs READ elapsedMs NOTIFY changed)
public:
    explicit StartupCoordinator(bool replayMode, QSize windowSize = {}, bool builtInTutorial = false,
                                QObject* parent = nullptr);
    ~StartupCoordinator() override;
    QString stage() const { return m_stage; }
    QString stageText() const { return m_text; }
    QString errorMessage() const { return m_error; }
    QString version() const;
    bool ready() const { return m_stage == "Ready"; }
    bool sceneReady() const { return m_sceneReady; }
    bool replayMode() const { return m_replayMode; }
    bool backgroundReplay() const;
    bool loadingDark() const { return m_loadingDark; }
    bool reduceMotion() const { return m_reduceMotion; }
    bool precomposeMainWindow() const;
    bool mainWindowAttached() const { return !m_main.isNull(); }
    bool mainLoadingPresented() const { return m_mainLoadingPresented; }
    QRect splashWorkArea() const;
    QRect splashGeometry() const;
    qint64 elapsedMs() const { return m_clock.elapsed(); }
    bool stopped() const { return m_stage == "Failed" || m_stage == "ShuttingDown"; }
    void setStage(const QString& stage, const QString& text);
    void enqueue(const QString& stage, const QString& text, std::function<void()> work);
    void setSplash(QQuickWindow* window);
    void startPresetPreparation();
    void preparePresets(std::function<void()> continuation);
    QString admissionError(const QString& code, bool ai) const;
    void fail(const QString& message);
    void beginShutdown();
    QQuickWindow* mainWindow() const;
    bool applyJournalWindowSize(QSize recordedSize, QString& error);
    void activateMainWindow();
    void activateMainWindowFromReplayControl();
    Q_INVOKABLE void attachMainWindow(QObject* window);
    Q_INVOKABLE void attachWorkspace(QObject* renderer);
    Q_INVOKABLE void mainLoadingFramePresented();
    Q_INVOKABLE void requestExit();
    Q_INVOKABLE void requestRestart();
    Q_INVOKABLE void showLogs();
signals:
    void changed();
    void reduceMotionChanged();
    void splashWorkAreaChanged();
    void splashGeometryChanged();
    void bootstrapPresented();
    void startupReady();
    void restartRequested();
protected:
    bool eventFilter(QObject* object, QEvent* event) override;
private slots:
    void checkFrame();
private:
    void watchSplashScreen(QScreen* screen);
    void initializeScene();
    void enablePrepareRenderer();
    void tick();
    bool configureMainWindowGeometry(QQuickWindow* window);
    void finishExit();
#ifdef Q_OS_WIN
    void watchMainScreen(QScreen* screen);
    void constrainMainWindowToWorkArea();
    QMetaObject::Connection m_workAreaConnection;
    QSize m_mainMinimumSize;
#endif
    const QSize m_requestedWindowSize;
    const QRect m_tutorialGeometry;
#ifdef Q_OS_MACOS
    const bool m_displaySyncCompatibility;
#endif
    QString m_stage{"Bootstrap"};
    QString m_text;
    QString m_error;
    bool m_sceneReady{false};
    bool m_replayMode{false};
    bool m_loadingDark{false};
    bool m_reduceMotion{false};
    bool m_bootPresented{false};
    bool m_sceneScheduled{false};
    bool m_sceneInitialized{false};
    bool m_mainLoadingPresented{false};
    bool m_presetsScheduled{false};
    bool m_exitFadeActive{false};
    quint64 m_epoch{1};
    qulonglong m_viewId{0};
    qint64 m_waitMs{0};
    qint64 m_lastTick{0};
    QFuture<GeoPlatform::SlicingConfigActivationResult> m_presetTask;
    QElapsedTimer m_clock;
    QTimer m_timer;
    QPointer<QQuickWindow> m_splash;
    QMetaObject::Connection m_splashWorkAreaConnection;
    QPointer<QQuickWindow> m_main;
    QPointer<QQuickItem> m_renderer;
};
