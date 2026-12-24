#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION
#endif
#import <AppKit/NSOpenGL.h>

#include <QDebug>
#include <QOpenGLContext>
#include <QPointer>
#include <QQuickWindow>
#include <QThread>
#include <memory>

namespace {

struct ContextBinding {
    QPointer<QOpenGLContext> context;
    NSOpenGLContext* native = nil;
    int expectedInterval = -1;
    bool firstSwapPending = false;
};

NSOpenGLContext* currentWindowContext(QQuickWindow* window, QOpenGLContext* context) {
    auto* renderer = window->rendererInterface();
    if (!context || !context->isValid() || context->surface() != window
        || context->thread() != QThread::currentThread()
        || renderer->graphicsApi() != QSGRendererInterface::OpenGL
        || renderer->getResource(window, QSGRendererInterface::OpenGLContextResource) != context)
        return nil;
    auto* cocoa = context->nativeInterface<QNativeInterface::QCocoaGLContext>();
    auto* native = cocoa ? cocoa->nativeContext() : nil;
    return native == [NSOpenGLContext currentContext] ? native : nil;
}

int swapInterval(NSOpenGLContext* native) {
    GLint interval = -1;
    [native getValues:&interval forParameter:NSOpenGLContextParameterSwapInterval];
    return interval;
}

}

void configureMacMainWindowSwapInterval(QQuickWindow* window, bool compatibility) {
    if (window->objectName() != QStringLiteral("geoplatform.main"))
        return;
    const auto overrideValue = qgetenv("GEOPLATFORM_MACOS_GL_SWAP_INTERVAL_ZERO");
    const bool preferZero = overrideValue.isNull() ? !compatibility : overrideValue == "1";

    // Direct scene graph connections keep the binding on the context's thread.
    const auto binding = std::make_shared<ContextBinding>();
    QObject::connect(window, &QQuickWindow::sceneGraphInvalidated, window, [binding] {
        *binding = {};
    }, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::beforeRendering, window, [window, binding, preferZero] {
        auto* context = QOpenGLContext::currentContext();
        auto* native = currentWindowContext(window, context);
        if (!native || (context == binding->context && native == binding->native))
            return;

        // Keeping the Qt format intact preserves Cocoa's DisplayLink selection.
        const int requested = window->requestedFormat().swapInterval();
        const bool useZero = preferZero && requested == 1
            && QSurfaceFormat::defaultFormat().swapInterval() != 0;
        const int before = swapInterval(native);
        if (useZero && before != 0) {
            const GLint zero = 0;
            [native setValues:&zero forParameter:NSOpenGLContextParameterSwapInterval];
        }
        const int actual = useZero && before != 0 ? swapInterval(native) : before;
        binding->context = context;
        binding->native = native;
        binding->expectedInterval = useZero ? 0 : requested;
        binding->firstSwapPending = true;
        auto log = actual == binding->expectedInterval ? qInfo() : qWarning();
        log << "[macOS OpenGL swap] main context" << static_cast<void*>(native)
            << "requested" << requested << "before" << before << "actual" << actual;
    }, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::frameSwapped, window, [window, binding] {
        if (!binding->firstSwapPending)
            return;
        binding->firstSwapPending = false;
        auto* context = QOpenGLContext::currentContext();
        if (context != binding->context || currentWindowContext(window, context) != binding->native) {
            qWarning() << "[macOS OpenGL swap] first swap context unavailable";
            return;
        }
        const int actual = swapInterval(binding->native);
        auto log = actual == binding->expectedInterval ? qInfo() : qWarning();
        log << "[macOS OpenGL swap] first swap" << static_cast<void*>(binding->native)
            << "actual" << actual << "expected" << binding->expectedInterval;
    }, Qt::DirectConnection);
}
