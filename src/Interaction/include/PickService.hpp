#pragma once

#include <RenderPickService.hpp>
#include <PickTypes.hpp>

#include <QMetaType>
#include <QObject>
#include <QPoint>
#include <QPointF>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

class ViewportProjectionSnapshot;
struct WorldRay;

enum class PickChannel : std::uint8_t {
    Hover,
    Click,
    Cell,
    ToolPreview,
    ToolStroke
};

using GeoPlatform::Rendering::PickDelivery;

struct PickSnapshot {
    std::uint64_t requestId{0};
    DBInstanceID viewId{INVALID_DB_ID};
    std::uint64_t viewGeneration{0};
    std::uint64_t viewportRevision{0};
    PickChannel channel{PickChannel::Hover};
    GeoPlatform::Rendering::PickDetail detail{
        GeoPlatform::Rendering::PickDetail::Object};
    GeoPlatform::Rendering::PickStatus status{
        GeoPlatform::Rendering::PickStatus::Miss};
    QPoint screenPosition;
    PickResult result;

    bool isReusable() const noexcept {
        return status == GeoPlatform::Rendering::PickStatus::Hit ||
               status == GeoPlatform::Rendering::PickStatus::Miss;
    }
};

Q_DECLARE_METATYPE(PickChannel)
Q_DECLARE_METATYPE(PickSnapshot)

// App picking facade. The SDK owns native routing; App owns CPU and business queries.
class PickService final : public QObject {
    Q_OBJECT

public:
    explicit PickService(QObject* parent = nullptr);

    using RenderViewLookup = std::function<GeoPlatform::Rendering::RenderViewId(DBInstanceID)>;
    void setRenderViewLookup(RenderViewLookup lookup);

    std::uint64_t requestForView(
        DBInstanceID viewId,
        const QPoint& screenPosition,
        PickChannel channel,
        GeoPlatform::Rendering::PickDetail detail,
        PickDelivery delivery = PickDelivery::OneShot);

    /**
     * Synchronous CPU Actor Pick for interactions that must decide whether
     * to consume the current input event. The call never builds or repairs
     * acceleration data; it only reads each Part's eagerly maintained BVH state.
     */
    GeoPlatform::Rendering::RenderPickResult pickCpuForView(
        DBInstanceID viewId,
        const QPoint& screenPosition,
        GeoPlatform::Rendering::PickDetail detail =
            GeoPlatform::Rendering::PickDetail::Object,
        const std::vector<DBInstanceID>* candidates = nullptr) const;

    /** Builds a ray from the current projection. Callers own their viewport bounds. */
    std::optional<WorldRay> cpuRayForView(
        DBInstanceID viewId, const QPointF& position,
        ViewportProjectionSnapshot* snapshot = nullptr) const;

    DBInstanceID pickPrintBedForView(DBInstanceID viewId, const QPoint& position) const;

    /** Exact-position blocking access to the existing renderer Pick path. */
    GeoPlatform::Rendering::RenderPickResult pickRendererForViewBlocking(
        DBInstanceID viewId,
        const QPoint& screenPosition,
        GeoPlatform::Rendering::PickDetail detail,
        int timeoutMilliseconds = 250);

    std::optional<PickSnapshot> cachedForView(
        DBInstanceID viewId,
        PickChannel channel,
        GeoPlatform::Rendering::PickDetail detail,
        const QPoint& screenPosition,
        int toleranceLogicalPixels = 0) const;

    std::optional<PickSnapshot> latestForView(
        DBInstanceID viewId,
        PickChannel channel,
        GeoPlatform::Rendering::PickDetail detail) const;

    GeoPlatform::Rendering::PickFeatures capabilitiesForView(
        DBInstanceID viewId) const;
    bool supportsFeature(
        DBInstanceID viewId,
        GeoPlatform::Rendering::PickFeature feature) const;
    GeoPlatform::Rendering::RendererRole roleForView(DBInstanceID viewId) const;
    void cancel(std::uint64_t requestId);

signals:
    void pickCompleted(const PickSnapshot& snapshot);

private:
    bool containsViewportPosition(DBInstanceID viewId, const QPoint& position) const;
    GeoPlatform::Rendering::RenderViewId sdkViewId(DBInstanceID viewId) const;
    std::optional<PickSnapshot> toAppSnapshot(const GeoPlatform::Rendering::RenderPickSnapshot& snapshot) const;

    RenderViewLookup m_lookup;
};
