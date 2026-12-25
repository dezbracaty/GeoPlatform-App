#include "PickService.hpp"
#include <AppDBTypes.hpp>

#include <ActorDB.hpp>
#include <DocumentManager.hpp>
#include <PlatePreviewView.hpp>
#include <PrintBedDB.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <WindowDB.hpp>

#include <QPolygonF>

#include <cmath>
#include <limits>
#include <utility>

using namespace GeoPlatform::Rendering;

PickService::PickService(QObject* parent) : QObject(parent) {
    qRegisterMetaType<PickChannel>("PickChannel");
    qRegisterMetaType<PickSnapshot>("PickSnapshot");
    auto& picker = renderPickService();
    connect(&picker, &RenderPickService::pickCompleted, this, [this](const auto& snapshot) {
        if (const auto translated = toAppSnapshot(snapshot)) emit pickCompleted(*translated);
    });
}

void PickService::setRenderViewLookup(RenderViewLookup lookup) {
    m_lookup = std::move(lookup);
}

RenderViewId PickService::sdkViewId(DBInstanceID viewId) const {
    return viewId.isValid() && m_lookup ? m_lookup(viewId) : 0;
}

std::optional<PickSnapshot> PickService::toAppSnapshot(const RenderPickSnapshot& snapshot) const {
    const auto& result = snapshot.result;
    if (sdkViewId(result.windowId) != snapshot.viewId) return std::nullopt;
    return PickSnapshot{result.requestId, result.windowId, snapshot.attachmentGeneration,
                        snapshot.viewportRevision, static_cast<PickChannel>(snapshot.channel),
                        snapshot.detail, result.status, snapshot.logicalPosition, result.payload};
}

std::uint64_t PickService::requestForView(DBInstanceID viewId, const QPoint& position,
    PickChannel channel, PickDetail detail, PickDelivery delivery) {
    return renderPickService().request(sdkViewId(viewId), position,
        static_cast<PickChannelId>(channel), detail, delivery);
}

std::optional<WorldRay> PickService::cpuRayForView(
    DBInstanceID viewId, const QPointF& position,
    ViewportProjectionSnapshot* snapshot) const {
    auto* document = DocumentManager::instance();
    const auto window = document ? document->getDB<WindowDB>(viewId) : nullptr;
    const auto coordinates = window ? window->getCoordinateSystem() : nullptr;
    if (!coordinates) return {};

    auto projection = coordinates->projectionSnapshot();
    if (!projection.isValid()) return {};
    const auto ray = projection.rayFromScreen(position);
    if (snapshot) *snapshot = std::move(projection);
    return ray;
}

RenderPickResult PickService::pickCpuForView(
    DBInstanceID viewId,
    const QPoint& screenPosition,
    PickDetail detail, const std::vector<DBInstanceID>* candidates) const {
    RenderPickResult result;
    result.windowId = viewId;
    result.status = PickStatus::Miss;
    if (!containsViewportPosition(viewId, screenPosition)) {
        return result;
    }

    const auto ray = cpuRayForView(viewId, QPointF(screenPosition));
    if (!ray) {
        result.status = PickStatus::Unsupported;
        return result;
    }

    auto* document = DocumentManager::instance();
    const auto window = document->getDB<WindowDB>(viewId);
    const auto scope = window && roleForView(viewId) == RendererRole::Preview
        ? window->platePreview() : WindowDB::PlatePreview{};
    float nearest = std::numeric_limits<float>::infinity();
    const auto ids = candidates ? *candidates : document->getAllDBInstanceIds();
    for (const auto id : ids) {
        const auto actor = document->getDB<ActorDB>(id);
        if (!actor || !actor->isVisible() || !actor->isPickable() || !actor->isValid() ||
            !includesPlatePreviewObject(scope, *actor)) continue;
        const auto hit = actor->intersectPickRay(ray->origin, ray->direction, nearest);
        if (!hit || hit->worldDistance >= nearest) continue;
        // Object-only actors must not replace a triangle/surface target for richer queries.
        if (detail != PickDetail::Object && !hit->partId) continue;
        nearest = hit->worldDistance;
        result.status = PickStatus::Hit;
        result.payload.objectId = id;
        result.payload.partId = hit->partId;
        if (detail != PickDetail::Object) {
            result.payload.localPosition = hit->localPosition;
            result.payload.worldPosition = hit->worldPosition;
        }
        if (detail == PickDetail::Primitive) result.payload.primitiveIndex = hit->primitiveIndex;
    }

    return result;
}

bool PickService::containsViewportPosition(DBInstanceID viewId, const QPoint& position) const {
    const auto view = renderPickService().viewport(sdkViewId(viewId));
    return view && position.x() >= 0 && position.y() >= 0 &&
        position.x() < view->logicalSize.width() &&
        position.y() < view->logicalSize.height();
}

DBInstanceID PickService::pickPrintBedForView(DBInstanceID viewId, const QPoint& position) const {
    const auto role = roleForView(viewId);
    if ((role != RendererRole::Prepare && role != RendererRole::Preview) ||
        !containsViewportPosition(viewId, position))
        return INVALID_DB_ID;
    const auto ray = cpuRayForView(viewId, QPointF(position));
    if (!ray) return INVALID_DB_ID;

    auto* document = DocumentManager::instance();
    const auto window = document->getDB<WindowDB>(viewId);
    const auto scope = window && role == RendererRole::Preview ? window->platePreview() : WindowDB::PlatePreview{};
    if (role == RendererRole::Preview && scope.scope != WindowDB::PlatePreviewScope::All) return INVALID_DB_ID;
    float nearest = std::numeric_limits<float>::infinity();
    DBInstanceID hit;
    for (const auto& entry : document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB)) {
        const auto bed = std::dynamic_pointer_cast<PrintBedDB>(entry);
        if (!bed || !bed->isVisible() || !bed->getTemplateDBId().isValid() ||
            !includesPlatePreviewObject(scope, *bed)) continue;
        // Plate display transforms are translations. Intersect the print surface
        // in its local coordinates and use the configured bed outline.
        const auto transform = bed->getTransformMatrix();
        const Vector3 origin = ray->origin - Vector3(transform(0, 3), transform(1, 3), transform(2, 3));
        if (std::abs(ray->direction.z) < 1e-6f) continue;
        const auto bedOrigin = bed->getOrigin();
        const float distance = (bedOrigin.z - origin.z) / ray->direction.z;
        if (!(distance >= 0.0f && distance < nearest)) continue;
        const auto point = origin + ray->direction * distance;
        const auto area = bed->getPrintableArea();
        bool contains = false;
        if (area.size() >= 3) {
            QPolygonF polygon;
            polygon.reserve(static_cast<qsizetype>(area.size()));
            for (const auto& vertex : area) polygon << QPointF(vertex.x, vertex.y);
            contains = polygon.containsPoint(QPointF(point.x, point.y), Qt::OddEvenFill);
        } else {
            contains = point.x >= bedOrigin.x && point.x <= bedOrigin.x + bed->getWidth() &&
                       point.y >= bedOrigin.y && point.y <= bedOrigin.y + bed->getHeight();
        }
        if (contains) {
            nearest = distance;
            hit = bed->getDBInstanceID();
        }
    }
    return hit;
}

RenderPickResult PickService::pickRendererForViewBlocking(DBInstanceID viewId,
    const QPoint& position, PickDetail detail, int timeoutMilliseconds) {
    auto result = renderPickService().pickBlocking(sdkViewId(viewId), position, detail, timeoutMilliseconds);
    result.windowId = viewId;
    return result;
}

std::optional<PickSnapshot> PickService::cachedForView(DBInstanceID viewId, PickChannel channel,
    PickDetail detail, const QPoint& position, int toleranceLogicalPixels) const {
    const auto result = renderPickService().cached(sdkViewId(viewId), static_cast<PickChannelId>(channel),
        detail, position, toleranceLogicalPixels);
    return result ? toAppSnapshot(*result) : std::nullopt;
}

std::optional<PickSnapshot> PickService::latestForView(DBInstanceID viewId, PickChannel channel,
    PickDetail detail) const {
    const auto result = renderPickService().latest(sdkViewId(viewId), static_cast<PickChannelId>(channel), detail);
    return result ? toAppSnapshot(*result) : std::nullopt;
}

PickFeatures PickService::capabilitiesForView(DBInstanceID viewId) const {
    const auto view = renderPickService().viewport(sdkViewId(viewId));
    return view ? view->features : PickFeatures{};
}

bool PickService::supportsFeature(DBInstanceID viewId, PickFeature feature) const {
    return (capabilitiesForView(viewId) & pickFeature(feature)) != 0;
}

void PickService::cancel(std::uint64_t requestId) {
    renderPickService().cancel(requestId);
}

RendererRole PickService::roleForView(DBInstanceID viewId) const {
    const auto view = renderPickService().viewport(sdkViewId(viewId));
    return view ? view->role : RendererRole::None;
}
