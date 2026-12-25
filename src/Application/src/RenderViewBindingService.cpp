#include "RenderViewBindingService.hpp"
#include <AppDBTypes.hpp>
#include "CoreRegistration.hpp"

#include <AppRenderingRegistration.hpp>
#include <CameraDB.hpp>
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <Transaction.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <WindowDB.hpp>
#include <WindowDBManager.hpp>

#include "Foundation/Log.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QQmlEngine>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

using GeoPlatform::Rendering::RendererRole;
using GeoPlatform::Rendering::RenderView;
using GeoPlatform::Rendering::RenderViewState;

RenderViewBindingService* RenderViewBindingService::getInstance() {
    auto* application = QCoreApplication::instance();
    Q_ASSERT(application && application->thread() == QThread::currentThread());
    static QPointer<RenderViewBindingService> instance;
    if (!instance) instance = new RenderViewBindingService(application);
    return instance.data();
}

RenderViewBindingService::RenderViewBindingService(QObject* parent) : QObject(parent) {
    QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);
    connect(&GeoPlatform::Rendering::renderViewEvents(),
            &GeoPlatform::Rendering::RenderViewEvents::viewCreated,
            this, &RenderViewBindingService::attach);
}

void RenderViewBindingService::attach(RenderView* view) {
    Binding binding;
    binding.state = view->state();
    binding.view = view;
    if (binding.state.phase != RenderViewState::Phase::Open || m_views.contains(binding.state.id)) return;

    auto* document = DocumentManager::instance();
    const auto logicalSize = binding.state.logicalGeometry.size().toSize();
    const QString name = view->objectName().isEmpty() ? QStringLiteral("ThreadRenderer") : view->objectName();
    binding.window = WindowDB::createForQmlItem(name, logicalSize.isEmpty() ? QSize(800, 600) : logicalSize);
    if (!binding.window) return;
    const auto windowId = document->registerDBInstance(binding.window, AppDBTypes::WINDOW_DB);
    if (!windowId.isValid()) return;

    std::shared_ptr<CameraDB> camera;
    const auto role = binding.state.role;
    if (role == RendererRole::Compatibility) {
        const auto candidates = document->getDBInstancesByType(AppDBTypes::CAMERA_DB);
        if (!candidates.empty()) camera = std::dynamic_pointer_cast<CameraDB>(candidates.front());
    }
    const bool createdCamera = !camera;
    if (createdCamera) {
        TransientUpdateGuard transient;
        camera = trans::TransDB::create<CameraDB>();
        camera->setName(role == RendererRole::Preview ? "PreviewCamera" :
                        role == RendererRole::Realistic ? "RealisticCamera" : "PrepareCamera");
        camera->setTarget(Vector3(0, 0, 0));
        camera->setUpVector(Vector3(-0.21850801f, 0.67249851f, 0.70710678f));
        camera->setOrbitMode(true);
        camera->setOrbitRadius(430.0f);
        camera->setHorizontalAngle(-M_PI * 0.4f);
        camera->setVerticalAngle(M_PI * 0.25f);
        camera->updatePositionFromOrbit();
    }
    binding.cameraId = camera->getDBInstanceID();
    binding.ownsCamera = createdCamera && role != RendererRole::Compatibility;

    if (!binding.window->bindCameraId(binding.cameraId)) {
        binding.ownsCamera = createdCamera;
        unregister(std::move(binding));
        return;
    }
    updateGeometry(binding);
    const auto id = binding.state.id;
    const auto cameraId = binding.cameraId;
    m_views.emplace(id, std::move(binding));
    const auto stateConnection = connect(view, &RenderView::stateChanged, this, [this, view] {
        viewChanged(view);
    });
    // The first active-window observer must already see a valid camera binding.
    if (document->getActiveWindowId() == INVALID_DB_ID) activate(view);

    if (!view->bindSource({role, windowId, cameraId},
                          GeoPlatform::Rendering::makeAppViewportFactory(
                              GeoPlatform::Rendering::appRendererBackendId(role),
                              std::make_shared<DocumentManagerReadView>(*document)))) {
        disconnect(stateConnection);
        if (auto failed = m_views.extract(id); failed) {
            failed.mapped().ownsCamera = createdCamera;
            unregister(std::move(failed.mapped()));
        }
        LOG_ERROR("Cannot bind RenderView {} to WindowDB {}", id, windowId.getValue());
        return;
    }
    LOG_INFO("RenderView {} bound to WindowDB {} and CameraDB {} (role {})",
             id, windowId.getValue(), cameraId.getValue(), static_cast<int>(role));
}

void RenderViewBindingService::viewChanged(RenderView* view) {
    auto* binding = bindingFor(view);
    if (!binding) return;
    const auto previous = binding->state;
    binding->state = view->state();
    if (binding->state.phase == RenderViewState::Phase::Closed) {
        auto retired = m_views.extract(previous.id);
        unregister(std::move(retired.mapped()));
        if (m_views.empty()) emit viewsClosed();
        return;
    }
    if (binding->state.phase != RenderViewState::Phase::Open) return;
    if (previous.logicalGeometry != binding->state.logicalGeometry ||
        previous.devicePixelRatio != binding->state.devicePixelRatio) {
        updateGeometry(*binding);
    }
    if (!previous.renderActive && binding->state.renderActive) activate(view);
}

void RenderViewBindingService::updateGeometry(const Binding& binding) const {
    const auto& rect = binding.state.logicalGeometry;
    const auto dpr = binding.state.devicePixelRatio;
    const auto& window = binding.window;
    if (!rect.size().isEmpty()) {
        const Vector2 pos(static_cast<float>(rect.x()), static_cast<float>(rect.y()));
        const Vector2 size(static_cast<float>(rect.width()), static_cast<float>(rect.height()));
        window->updateGeometry(pos, size, size);
    }
    window->setDevicePixelRatio(static_cast<float>(dpr));
    if (const auto coordinates = window->getCoordinateSystem()) {
        coordinates->setLogicalViewportSize(window->getViewportSize());
        coordinates->setDevicePixelRatio(dpr);
    }
    window->updateActiveCamera();
}

qulonglong RenderViewBindingService::renderViewIdForWindow(DBInstanceID windowId) const {
    if (!windowId.isValid()) return 0;
    const auto entry = std::find_if(m_views.begin(), m_views.end(), [windowId](const auto& entry) {
        const auto& binding = entry.second;
        return binding.state.phase == RenderViewState::Phase::Open &&
            binding.window->getDBInstanceID() == windowId;
    });
    return entry == m_views.end() ? 0 : entry->first;
}

RenderViewBindingService::Binding* RenderViewBindingService::bindingFor(RenderView* view) {
    if (!view) return nullptr;
    const auto entry = m_views.find(view->state().id);
    return entry != m_views.end() && entry->second.view == view ? &entry->second : nullptr;
}

void RenderViewBindingService::activate(RenderView* view) {
    auto* binding = bindingFor(view);
    if (!binding || binding->state.phase != RenderViewState::Phase::Open) return;
    DocumentManager::instance()->setActiveWindow(binding->window->getDBInstanceID());
    binding->window->updateActiveCamera();
}

bool RenderViewBindingService::copyCameraState(RenderView* target, RenderView* source) {
    const auto* from = bindingFor(source);
    const auto* to = bindingFor(target);
    if (!to || !from || to == from || to->state.phase != RenderViewState::Phase::Open ||
        from->state.phase != RenderViewState::Phase::Open) return false;

    const auto sourceCamera = from->window->getCamera();
    const auto targetCamera = to->window->getCamera();
    if (!sourceCamera || !targetCamera) return false;
    if (sourceCamera == targetCamera) return true;

    TransientUpdateGuard transient;
    targetCamera->setOrbitMode(sourceCamera->getOrbitMode());
    if (sourceCamera->getOrbitMode()) {
        targetCamera->updateOrbitParameters(sourceCamera->getOrbitCenter(),
            sourceCamera->getHorizontalAngle(), sourceCamera->getVerticalAngle(),
            sourceCamera->getOrbitRadius());
    } else {
        targetCamera->setPosition(sourceCamera->getPosition());
        targetCamera->setTarget(sourceCamera->getTarget());
        targetCamera->setUpVector(sourceCamera->getUpVector());
    }
    targetCamera->setProjectionType(sourceCamera->getProjectionType());
    targetCamera->setFieldOfView(sourceCamera->getFieldOfView());
    targetCamera->setOrthographicSize(sourceCamera->getOrthographicSize());
    targetCamera->setNearClippingPlane(sourceCamera->getNearClippingPlane());
    targetCamera->setFarClippingPlane(sourceCamera->getFarClippingPlane());
    to->window->updateActiveCamera();
    return true;
}

void RenderViewBindingService::unregister(Binding binding) {
    auto* document = DocumentManager::instance();
    const auto windowId = binding.window->getDBInstanceID();
    TransientUpdateGuard transient;
    document->unregisterDBInstance(windowId);
    if (binding.ownsCamera && binding.cameraId.isValid()) {
        const auto borrower = std::find_if(m_views.begin(), m_views.end(), [&](const auto& entry) {
            return entry.second.cameraId == binding.cameraId;
        });
        if (borrower == m_views.end()) document->unregisterDBInstance(binding.cameraId);
        else borrower->second.ownsCamera = true;
    }
    LOG_INFO("RenderView {} released WindowDB {} (camera {} owned={})", binding.state.id,
             windowId.getValue(), binding.cameraId.getValue(), binding.ownsCamera);
}

bool RenderViewBindingService::finishClosingViews() {
    if (m_views.empty()) return true;
    std::vector<QPointer<RenderView>> remaining;
    for (const auto& [id, binding] : m_views) remaining.push_back(binding.view);
    for (const auto& view : remaining) {
        if (view) view->close();
    }

    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    if (m_views.empty()) return true;
    QEventLoop loop;
    connect(this, &RenderViewBindingService::viewsClosed, &loop, &QEventLoop::quit);
    QTimer::singleShot(2000, &loop, &QEventLoop::quit);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (m_views.empty()) return true;
    for (const auto& [id, binding] : m_views) {
        LOG_ERROR("RenderView {} still holds WindowDB {} at application exit",
                  id, binding.window->getDBInstanceID().getValue());
    }
    return false;
}

REGISTER_CORE_QML_SINGLETON(RenderViewBindingService, "RenderViewBindings")
