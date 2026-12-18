#include "CameraBridge.hpp"
#include "BridgeRegistration.hpp"
#include <CameraNavigationController.hpp>
#include <DocumentManager.hpp>
#include <QQmlEngine>
#include <cmath>

// Initialize static instance
CameraBridge* CameraBridge::s_instance = nullptr;

CameraBridge::CameraBridge(QObject* parent)
    : PropertyBridgeBase(parent) {

    // Set singleton instance
    if (!s_instance) {
        s_instance = this;
    }

    setupBindings();

    m_activeWindowListenerId = DocumentManager::instance()->addActiveWindowListener(
        [this](const DBInstanceID&, const DBInstanceID&) {
            bindToActiveCamera();
        });
}

CameraBridge::~CameraBridge() {

    if (m_activeWindowListenerId != 0) {
        DocumentManager::instance()->removeActiveWindowListener(
            m_activeWindowListenerId);
        m_activeWindowListenerId = 0;
    }

    // Clear singleton instance
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

CameraBridge* CameraBridge::instance() {
    return s_instance;
}

QObject* CameraBridge::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine) {
    Q_UNUSED(jsEngine)

    // Create or return the singleton instance
    static CameraBridge* instance = new CameraBridge(qmlEngine);

    // Set ownership to C++ to prevent QML from deleting it
    QQmlEngine::setObjectOwnership(instance, QQmlEngine::CppOwnership);

    return instance;
}

void CameraBridge::setupBindings() {
    bindToActiveCamera();
}

void CameraBridge::bindToActiveCamera() {
    const auto camera = findMainCamera();
    const DBInstanceID nextCameraId =
        camera ? camera->getDBInstanceID() : INVALID_DB_ID;
    if (nextCameraId == m_cameraId && !m_camera.expired()) {
        return;
    }

    if (m_cameraId != INVALID_DB_ID) {
        stopListeningTo(m_cameraId);
    }

    m_camera = camera;
    m_cameraId = nextCameraId;
    if (!camera) {
        return;
    }

    startListeningTo(m_cameraId);
    updateFromCamera();
    emit cameraConnected();
}

std::shared_ptr<CameraDB> CameraBridge::findMainCamera() const {
    return CameraNavigationController::currentCamera();
}

void CameraBridge::onPropertyChanged(const DBInstanceID& id,
                                     const std::string& propertyName,
                                     const std::any& newValue) {
    if (id == m_cameraId) {
        // Camera properties changed, update bound properties
        updateFromCamera();
    }
}

void CameraBridge::onObjectCreated(const DBInstanceID& id) {
    // Check if a new camera was created and we don't have one
    if (!m_camera.lock()) {
        // Try to get the created object
        auto obj = DocumentManager::instance()->getDBInstance(id);
        if (obj) {
            // Check if it's a camera
            auto camera = std::dynamic_pointer_cast<CameraDB>(obj);
            if (camera) {
                // During initial view creation CameraDB is registered before
                // WindowDB receives its immutable camera binding. Preserve the
                // legacy first-camera bootstrap; subsequent active-window
                // changes use bindToActiveCamera().
                m_camera = camera;
                m_cameraId = id;
                startListeningTo(m_cameraId);
                updateFromCamera();
                emit cameraConnected();
            }
        }
    }
}

void CameraBridge::onObjectDeleted(const DBInstanceID& id) {
    if (id == m_cameraId) {
        // Camera was deleted
        stopListeningTo(id);
        m_camera.reset();
        m_cameraId = DBInstanceID();
        bindToActiveCamera();
    }
}

void CameraBridge::updateFromCamera() {
    auto camera = m_camera.lock();
    if (!camera)
        return;

    // Update position
    Vector3 pos = camera->getPosition();
    m_cameraX = pos.x;
    m_cameraY = pos.y;
    m_cameraZ = pos.z;

    // Update focal point (Target)
    Vector3 focal = camera->getTarget();
    m_focalX = focal.x;
    m_focalY = focal.y;
    m_focalZ = focal.z;

    // Update up vector
    Vector3 up = camera->getUpVector();
    m_upX = up.x;
    m_upY = up.y;
    m_upZ = up.z;

    // Emit camera distance changed
    emit cameraDistanceChanged();
}

qreal CameraBridge::cameraDistance() const {
    // Calculate distance from camera to focal point
    qreal dx = m_cameraX - m_focalX;
    qreal dy = m_cameraY - m_focalY;
    qreal dz = m_cameraZ - m_focalZ;

    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

REGISTER_BRIDGE_QML_SINGLETON_CUSTOM(
    CameraBridge, "CameraBridge", &CameraBridge::create)
