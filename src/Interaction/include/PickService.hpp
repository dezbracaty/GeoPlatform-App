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

using GPlatform::Rendering::PickDelivery;

struct PickSnapshot {
    std::uint64_t requestId{0};
    DBInstanceID viewId{INVALID_DB_ID};
    std::uint64_t viewGeneration{0};
    std::uint64_t viewportRevision{0};
    PickChannel channel{PickChannel::Hover};
    GPlatform::Rendering::PickDetail detail{
        GPlatform::Rendering::PickDetail::Object};
    GPlatform::Rendering::PickStatus status{
        GPlatform::Rendering::PickStatus::Miss};
    QPoint screenPosition;
    PickResult result;

    bool isReusable() const noexcept {
        return status == GPlatform::Rendering::PickStatus::Hit ||
               status == GPlatform::Rendering::PickStatus::Miss;
    }
};

Q_DECLARE_METATYPE(PickChannel)
Q_DECLARE_METATYPE(PickSnapshot)

// App picking facade. The SDK owns native routing; App owns CPU and business queries.
class PickService final : public QObject {
    Q_OBJECT

public:
    explicit PickService(QObject* parent = nullptr);

    using RenderViewLookup = std::function<GPlatform::Rendering::RenderViewId(DBInstanceID)>;
    void setRenderViewLookup(RenderViewLookup lookup);

    std::uint64_t requestForView(
        DBInstanceID viewId,
        const QPoint& screenPosition,
        PickChannel channel,
        GPlatform::Rendering::PickDetail detail,
        PickDelivery delivery = PickDelivery::OneShot);

    /**
     * Synchronous CPU Actor Pick for interactions that must decide whether
     * to consume the current input event. The call never builds or repairs
     * acceleration data; it only reads each Part's eagerly maintained BVH state.
     */
    GPlatform::Rendering::RenderPickResult pickCpuForView(
        DBInstanceID viewId,
        const QPoint& screenPosition,
        GPlatform::Rendering::PickDetail detail =
            GPlatform::Rendering::PickDetail::Object,
        const std::vector<DBInstanceID>* candidates = nullptr) const;

    /** Builds a ray from the current projection. Callers own their viewport bounds. */
    std::optional<WorldRay> cpuRayForView(
        DBInstanceID viewId, const QPointF& position,
        ViewportProjectionSnapshot* snapshot = nullptr) const;

    DBInstanceID pickPrintBedForView(DBInstanceID viewId, const QPoint& position) const;

    /** Exact-position blocking access to the existing renderer Pick path. */
    GPlatform::Rendering::RenderPickResult pickRendererForViewBlocking(
        DBInstanceID viewId,
        const QPoint& screenPosition,
        GPlatform::Rendering::PickDetail detail,
        int timeoutMilliseconds = 250);

    std::optional<PickSnapshot> cachedForView(
        DBInstanceID viewId,
        PickChannel channel,
        GPlatform::Rendering::PickDetail detail,
        const QPoint& screenPosition,
        int toleranceLogicalPixels = 0) const;

    std::optional<PickSnapshot> latestForView(
        DBInstanceID viewId,
        PickChannel channel,
        GPlatform::Rendering::PickDetail detail) const;

    GPlatform::Rendering::PickFeatures capabilitiesForView(
        DBInstanceID viewId) const;
    bool supportsFeature(
        DBInstanceID viewId,
        GPlatform::Rendering::PickFeature feature) const;
    GPlatform::Rendering::RendererRole roleForView(DBInstanceID viewId) const;
    void cancel(std::uint64_t requestId);

signals:
    void pickCompleted(const PickSnapshot& snapshot);

private:
    bool containsViewportPosition(DBInstanceID viewId, const QPoint& position) const;
    GPlatform::Rendering::RenderViewId sdkViewId(DBInstanceID viewId) const;
    std::optional<PickSnapshot> toAppSnapshot(const GPlatform::Rendering::RenderPickSnapshot& snapshot) const;

    RenderViewLookup m_lookup;
};
