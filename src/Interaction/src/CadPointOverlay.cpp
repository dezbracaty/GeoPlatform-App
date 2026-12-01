#include "CadPointOverlay.hpp"
#include "CadPointControlHandler.hpp"
#include "InteractionRegistration.hpp"

#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPartDB.hpp>
#include <WindowDB.hpp>

#include <QVariantMap>
#include <QVector3D>

#include <algorithm>
#include <cmath>

GPLATFORM_QML_TYPE_REGISTRATION(GPlatform::Interaction::moduleRegistrations,
    "GPlatform", 1, 0, CadPointOverlay, "CadPointOverlay")

namespace {

std::optional<QPointF> visiblePosition(const ViewportProjectionSnapshot& projection,
                                       const Vector3& world) {
    if (projection.clipFromWorld(world).w <= 0) return std::nullopt;
    const auto screen = projection.screenFromWorld(world);
    const auto size = projection.logicalSize();
    if (!(screen.z >= 0 && screen.z <= 1 && screen.x >= 0 && screen.x < size.x &&
          screen.y >= 0 && screen.y < size.y)) return std::nullopt;
    return QPointF(screen.x, screen.y);
}

bool occluded(const std::vector<std::shared_ptr<ModelInstanceDB>>& models,
        const ViewportProjectionSnapshot& projection, const Vector3& world, const QPointF& screen) {
    const auto ray = projection.rayFromScreen(screen);
    const auto delta = world - ray.origin;
    // Leave a tolerance for the STEP mesh's tessellation at a source vertex.
    const float distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z) - 0.035f;
    return distance > 0 && std::any_of(models.begin(), models.end(), [&](const auto& model) {
        return model->intersectWorldRay(ray.origin, ray.direction, distance).has_value();
    });
}

} // namespace

CadPointOverlay::CadPointOverlay(QObject* parent) : QObject(parent) {
    const auto handler = ActionHandlerRegistry::instance().getHandler("interaction.cadPoints");
    m_handler = qobject_cast<CadPointControlHandler*>(handler.get());
}

CadPointOverlay::~CadPointOverlay() {
    if (m_handler) m_handler->detachOverlay(*this);
}

void CadPointOverlay::setViewId(qulonglong id) {
    if (viewId() == id) return;
    if (m_handler) m_handler->detachOverlay(*this);
    clear();
    m_viewId = DBInstanceID(id);
    if (m_handler && m_viewId.isValid()) m_handler->attachOverlay(*this);
    emit viewIdChanged();
}

void CadPointOverlay::clear() {
    m_projection = {};
    m_points.clear();
    m_fingerprints.clear();
    publish();
    publishInspection({});
    publishHover(nullptr);
}

void CadPointOverlay::publish(const PointId* selected, const PointId* hovered, bool drawingDragMarker) {
    QVariantList markers;
    markers.reserve(m_points.size());
    for (const auto& point : m_points) {
        const bool isSelected = selected && *selected == point.id;
        if (isSelected && drawingDragMarker) continue;
        markers.append(QVariantMap{{"position", point.position}, {"selected", isSelected},
            {"hovered", hovered && *hovered == point.id}, {"sourceVertex", point.id.sourceVertex},
            {"occurrenceId", QString::fromStdString(point.id.occurrenceId)},
            {"solidIndex", static_cast<qulonglong>(point.id.solidIndex)}});
    }
    if (markers == m_markers) return;
    m_markers = std::move(markers);
    emit markersChanged();
}

void CadPointOverlay::publishInspection(QVariantMap inspection, QVariantList fields) {
    if (m_editFields != fields) {
        m_editFields = std::move(fields);
        emit editFieldsChanged();
    }
    if (m_inspection != inspection) {
        m_inspection = std::move(inspection);
        emit inspectionChanged();
    }
}

void CadPointOverlay::publishHover(const Point* point) {
    QVariantMap hover;
    if (point) {
        const auto& p = point->localMm;
        hover = {{"active", true}, {"anchor", point->position}, {"partName", point->partName},
            {"sourceVertex", point->id.sourceVertex}, {"position", QVariant::fromValue(QVector3D(p[0], p[1], p[2]))}};
    }
    if (m_hover == hover) return;
    m_hover = std::move(hover);
    emit hoverChanged();
}

void CadPointOverlay::setDraftText(const QString& token, const QString& id, const QString& text) {
    if (m_handler && m_handler->m_overlay == this) m_handler->setDraftText(token, id, text);
}

void CadPointOverlay::applyDraft(const QString& token) {
    if (m_handler && m_handler->m_overlay == this) m_handler->applyDraft(token);
}

void CadPointOverlay::cancelDraft(const QString& token) {
    if (m_handler && m_handler->m_overlay == this && m_handler->matchesInspection(token))
        m_handler->cancelDraft();
}

void CadPointOverlay::project(const ModelInstanceDB& instance, const ModelObjectDB& object,
                              const CadAssemblyDB::Version& version) {
    m_points.clear();
    auto* document = DocumentManager::instance();
    const auto window = document->getDB<WindowDB>(m_viewId);
    const auto coordinates = window ? window->getCoordinateSystem() : nullptr;
    m_projection = coordinates ? coordinates->projectionSnapshot() : ViewportProjectionSnapshot{};
    if (!m_projection.isValid()) return;

    std::vector<std::shared_ptr<ModelInstanceDB>> visibleModels;
    for (const auto& entry : document->getDBInstancesByType(TypeID::MODEL_INSTANCE_DB)) {
        const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(entry);
        if (model && model->isVisible()) visibleModels.push_back(model);
    }

    for (const auto& leaf : version.bindings) {
        if (!leaf.valid || document->getOwner(leaf.partId) != object.getDBInstanceID()) continue;
        const auto part = document->getDB<ModelPartDB>(leaf.partId);
        const auto geometry = part ? part->geometry() : nullptr;
        if (!geometry || geometry->getDBInstanceID() != leaf.geometryId) continue;
        const auto mesh = geometry->read();
        if (!mesh) continue;
        auto& fingerprint = m_fingerprints[leaf.geometryId];
        if (fingerprint.geometry.lock() != geometry || fingerprint.revision != mesh.revision()) {
            fingerprint = {geometry, mesh.revision(), CadAssemblyDB::fingerprint(mesh)};
        }
        if (fingerprint.value != leaf.meshFingerprint) continue;

        const auto* definition = version.definitionFor(leaf);
        if (!definition) continue;

        const CadAssemblyDB::Matrix toWorld = instance.getTransformMatrix().cast<double>() *
            part->getLocalTransform().getMatrix().cast<double>() * leaf.definitionToPart;
        const auto partName = QString::fromStdString(part->getDisplayName());
        for (const auto& point : definition->points) {
            const auto& xyz = point.localMm;
            const Eigen::Vector4d worldPoint = toWorld * Eigen::Vector4d(xyz[0], xyz[1], xyz[2], 1);
            if (!worldPoint.allFinite()) continue;
            const Vector3 world{static_cast<float>(worldPoint.x()), static_cast<float>(worldPoint.y()),
                                static_cast<float>(worldPoint.z())};
            const auto position = visiblePosition(m_projection, world);
            if (!position || occluded(visibleModels, m_projection, world, *position)) continue;
            m_points.push_back({{leaf.occurrenceId, leaf.solidIndex, point.sourceVertex}, world, *position, xyz, partName});
        }
    }
}
