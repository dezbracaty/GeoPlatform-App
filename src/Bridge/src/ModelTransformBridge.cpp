#include "ModelTransformBridge.hpp"
#include "BridgeRegistration.hpp"
#include "SelectionBridge.hpp"

#include <QQmlEngine>
#include <cmath>

ModelTransformBridge::ModelTransformBridge() {
    connect(SelectionBridge::instance(), &SelectionBridge::selectionChanged, this, [this] {
        if (m_mode == None) return;
        if (!isEditableSelection(m_actor)) {
            cancel();
            return;
        }
        ++m_revision;
        emit valuesChanged();
    });
}

bool ModelTransformBridge::isEditableSelection(DBInstanceID actor) const {
    const auto* selection = SelectionBridge::instance();
    return selection->selectedId() == actor && !selection->modifierTarget();
}

ModelTransformBridge* ModelTransformBridge::instance() {
    static auto* bridge = new ModelTransformBridge();
    return bridge;
}

ModelTransformBridge* ModelTransformBridge::create(QQmlEngine*, QJSEngine*) {
    auto* bridge = instance();
    QQmlEngine::setObjectOwnership(bridge, QQmlEngine::CppOwnership);
    return bridge;
}

void ModelTransformBridge::openSession(Mode mode, DBInstanceID actor) {
    if (!isEditableSelection(actor)) return;
    if (m_mode == None) initialize();
    clearListeningIds();
    listenToId(actor);
    m_actor = actor;
    m_mode = mode;
    m_values = {};
    m_dimensions = {};
    ++m_revision;
    emit refreshRequested(mode);
    emit valuesChanged();
    emit sessionChanged();
}

void ModelTransformBridge::closeSession(Mode mode) {
    if (m_mode != mode) return;
    cleanup();
    m_mode = None;
    m_actor = DBInstanceID{};
    ++m_revision;
    emit valuesChanged();
    emit sessionChanged();
}

void ModelTransformBridge::projectValues(const QVector3D& values, const QVector3D& dimensions) {
    if (m_values == values && m_dimensions == dimensions) return;
    m_values = values;
    m_dimensions = dimensions;
    ++m_revision;
    emit valuesChanged();
}

bool ModelTransformBridge::apply(int revision, int axes, const QVector3D& values,
                                 bool dimensions, int lockedAxis) {
    if (m_mode == None || revision != m_revision || axes < 1 || axes > 7 ||
        !isEditableSelection(m_actor) ||
        !std::isfinite(values.x()) || !std::isfinite(values.y()) || !std::isfinite(values.z())) {
        return false;
    }
    if (lockedAxis < -1 || lockedAxis > 2 ||
        (lockedAxis >= 0 && !(axes & (1 << lockedAxis)))) {
        return false;
    }
    bool accepted = false;
    emit editRequested(m_mode, axes, values, dimensions, lockedAxis, accepted);
    return accepted;
}

void ModelTransformBridge::cancel() {
    if (m_mode != None) emit cancelRequested(m_mode);
}

void ModelTransformBridge::handleDatabaseChange(const DocumentManager::ChangeNotification& notification) {
    QMetaObject::invokeMethod(this, [this, id = notification.id] {
        if (m_mode == None || id != m_actor) return;
        if (!DocumentManager::instance()->getDBInstance(id)) {
            cancel();
            return;
        }
        emit refreshRequested(m_mode);
    }, Qt::AutoConnection);
}

REGISTER_BRIDGE_QML_SINGLETON_CUSTOM(
    ModelTransformBridge, "ModelTransformBridge", &ModelTransformBridge::create)
