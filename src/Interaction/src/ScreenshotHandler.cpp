#include "ScreenshotHandler.hpp"
#include "InteractionRegistration.hpp"

REGISTER_INTERACTION_ACTION(ScreenshotHandler, "screenshot.capture")
#include "ActionHandlerRegistry.hpp"
#include "ActionContext.hpp"
#include "AIDescriptorHelper.hpp"
#include "NotificationManager.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QStandardPaths>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QQmlProperty>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QThread>
#include <QWindow>
#include <QImage>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include "Foundation/Log.h"

ScreenshotHandler::ScreenshotHandler(QObject* parent)
    : StandardActionHandler(parent) {
}

ActionState ScreenshotHandler::onEnter(std::shared_ptr<ActionContext> context) {
    // 调用父类的onEnter设置基本状态
    StandardActionHandler::activate(context);

    // 获取参数
    QString description = getParam("description", "manual_screenshot").toString();
    QString customPath = getParam("filepath").toString();
    const bool notify = getParam("notify", true).toBool();

    bool success = false;
    QString screenshotPath;

    // screenshot.capture is a product Action. Journal checkpoints use the
    // separate app.screenshot.capture data endpoint and are saved by Python.
    screenshotPath = !customPath.isEmpty() ? customPath : generateScreenshotPath(description);
    success = captureScreenshot(screenshotPath);

    // 显示结果通知
    if (notify) {
        showScreenshotNotification(success, screenshotPath);
    }
    if (context) {
        if (success) {
            context->setResult(QVariantMap{{"success", true}, {"path", screenshotPath}});
        } else if (!context->hasError()) {
            context->setError(ActionErrorCode::Internal, "Screenshot capture failed");
        }
    }

    return ActionState::FinishedAndExit;
}

const QHash<QString, QVariantMap>& ScreenshotHandler::aiDescriptorTable() const {
    static const QHash<QString, QVariantMap> table = {
        {"screenshot.capture", makeDescriptor(
            "screenshot.capture",
            "Capture Screenshot",
            "Capture a screenshot.",
            "write",
            {
                {"description", "string", false},
                {"filepath", "string", false},
                {"notify", "bool", false}
            },
            {"screenshot", "capture", "file"}
        )}
    };
    return table;
}

QString ScreenshotHandler::generateScreenshotPath(const QString& description) const {
    QString appDataPath =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (appDataPath.isEmpty()) {
        appDataPath = QGuiApplication::applicationDirPath();
    }
    const QString screenshotDir = appDataPath + "/Screenshots";
    QDir().mkpath(screenshotDir);

    // 生成文件名：使用更精确的时间戳
    QString timestamp = QDateTime::currentDateTime().toString("HHmmss_zzz");
    QString filename;

    if (!description.isEmpty() && description != "manual_screenshot") {
        filename = QString("screenshot_%1_%2.png")
                   .arg(timestamp)
                   .arg(description);
    } else {
        filename = QString("screenshot_%1.png").arg(timestamp);
    }

    return screenshotDir + "/" + filename;
}

QImage ScreenshotHandler::captureApplicationWindow() {
    Q_ASSERT(QThread::currentThread() == qApp->thread());
    // Do not let a posted capture change the presentation of a frame in flight.
    static bool capturing = false;
    if (capturing) {
        LOG_ERROR("ScreenshotHandler: reentrant capture rejected");
        return {};
    }
    const QScopedValueRollback captureGuard(capturing, true);

    // Dispatch already-ready UI updates without waiting or accepting new input
    // or Journal socket requests. Callbacks may close windows, so select below.
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents |
                                   QEventLoop::ExcludeSocketNotifiers);
    QPointer<QQuickWindow> mainWindow;
    for (QWindow* window : QGuiApplication::topLevelWindows()) {
        if (window->objectName() != QStringLiteral("geoplatform.main")) {
            continue;
        }
        auto* candidate = qobject_cast<QQuickWindow*>(window);
        if (mainWindow || !candidate) {
            LOG_ERROR("ScreenshotHandler: invalid or duplicate geoplatform.main window");
            return {};
        }
        mainWindow = candidate;
    }
    if (!mainWindow) {
        LOG_ERROR("ScreenshotHandler: geoplatform.main window not found");
        return {};
    }
    const auto mainWindowVisible = [&mainWindow] {
        return mainWindow && mainWindow->isVisible() && mainWindow->visibility() != QWindow::Minimized;
    };
    if (!mainWindowVisible()) {
        LOG_ERROR("ScreenshotHandler: geoplatform.main window is not visible");
        return {};
    }

    const bool activeBeforeCapture =
        QGuiApplication::applicationState() == Qt::ApplicationActive;
    // The main window exposes the live Journal service state, not its launch mode.
    const bool journalFrame = mainWindow->property("journalSessionActive").toBool();

#ifdef Q_OS_WIN
    const auto foregroundProcessId = [] {
        DWORD processId = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &processId);
        return static_cast<quint32>(processId);
    };
    const auto foregroundProcessBeforeCapture = foregroundProcessId();
#endif

    QImage screenshot;
    {
        const QQmlProperty presentation = journalFrame
            ? QQmlProperty(mainWindow, QStringLiteral("journalScreenshotFrame")) : QQmlProperty();
        const QVariant previousPresentation = journalFrame ? presentation.read() : QVariant();
        if (journalFrame && !presentation.write(true)) {
            LOG_ERROR("ScreenshotHandler: window cannot present a Journal frame");
            return {};
        }
        const auto restore = qScopeGuard([&] {
            if (journalFrame && mainWindow) {
                presentation.write(previousPresentation);
                if (mainWindow) {
                    mainWindow->update();
                }
            }
        });
        if (!mainWindowVisible()) {
            LOG_ERROR("ScreenshotHandler: geoplatform.main window became unavailable before capture");
            return {};
        }
        // Read the synchronized Quick frame, not the desktop. Keep the full
        // backing-store image rather than cropping to the logical window size.
        screenshot = mainWindow->grabWindow();
    }

    if (screenshot.isNull() || !mainWindowVisible()) {
        LOG_ERROR("ScreenshotHandler: geoplatform.main window capture failed");
        return {};
    }

    LOG_INFO("ScreenshotHandler: method=QQuickWindow::grabWindow window={}x{} image={}x{} dpr={} activeBefore={} activeAfter={} journalFrame={}",
             mainWindow->width(), mainWindow->height(),
             screenshot.width(), screenshot.height(), mainWindow->devicePixelRatio(),
             activeBeforeCapture,
             QGuiApplication::applicationState() == Qt::ApplicationActive, journalFrame);
#ifdef Q_OS_WIN
    LOG_INFO("ScreenshotHandler: nativeForegroundBefore={} nativeForegroundAfter={} applicationPid={}",
             foregroundProcessBeforeCapture, foregroundProcessId(),
             QCoreApplication::applicationPid());
#endif

    return screenshot;
}

bool ScreenshotHandler::captureScreenshot(const QString& filename) const {
    const QImage screenshot = captureApplicationWindow();
    if (screenshot.isNull()) {
        return false;
    }

    QFileInfo fileInfo(filename);
    QDir dir = fileInfo.dir();
    if (!dir.exists()) {
        dir.mkpath(".");
    }

    return screenshot.save(filename, "PNG");
}

void ScreenshotHandler::showScreenshotNotification(bool success, const QString& filepath) const {
    auto* notificationManager = NotificationManager::instance();
    if (!notificationManager) {
        return;
    }

    if (success) {
        QString message = tr("Screenshot saved to: %1").arg(QFileInfo(filepath).fileName());
        notificationManager->showSuccess(tr("Screenshot captured"), message);
    } else {
        notificationManager->showError(tr("Screenshot failed"), tr("Could not save the screenshot. Check your permissions."));
    }
}
