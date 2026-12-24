#pragma once

#include <IRenderViewLifecycleSink.hpp>
#include <PickTypes.hpp>

#include <QMetaType>
#include <QMutex>
#include <QObject>
#include <QPoint>
#include <QPointF>

#include <cstdint>
#include <map>
#include <memory>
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

enum class PickDelivery : std::uint8_t {
    OneShot,
    LatestOnly
};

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

/**
 * View-scoped Pick router for asynchronous renderer requests, blocking widget
 * requests, and synchronous CPU actor queries.
 *
 * Every consumer submits its own semantic detail and channel. There is no
 * process-wide aggregation of Handler requirements. The service keeps at most
 * one completed snapshot per View/channel and one outstanding request for a
 * LatestOnly channel.
 */
class PickService final
    : public QObject,
      public GeoPlatform::Rendering::IRenderViewLifecycleSink {
    Q_OBJECT

public:
    explicit PickService(QObject* parent = nullptr);

    void attachRenderView(
        GeoPlatform::Rendering::RenderViewAttachment attachment) override;
    void updateRenderViewSize(DBInstanceID viewId,
                              std::uint64_t generation,
                              const QSizeF& logicalSize) override;
    void detachRenderView(DBInstanceID viewId,
                          std::uint64_t generation) override;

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
    struct ViewRegistration {
        GeoPlatform::Rendering::RendererRole role{GeoPlatform::Rendering::RendererRole::Compatibility};
        std::uint64_t generation{0};
        std::uint64_t viewportRevision{1};
        QSizeF logicalSize;
        std::shared_ptr<GeoPlatform::Rendering::IRenderPickCapability> capability;
        QMetaObject::Connection completionConnection;
        std::map<PickChannel, std::uint64_t> latestOutstanding;
    };

    struct PendingRequest {
        DBInstanceID viewId{INVALID_DB_ID};
        std::uint64_t viewGeneration{0};
        std::uint64_t viewportRevision{0};
        PickChannel channel{PickChannel::Hover};
        GeoPlatform::Rendering::PickDetail detail{
            GeoPlatform::Rendering::PickDetail::Object};
        QPoint screenPosition;
        std::shared_ptr<GeoPlatform::Rendering::IRenderPickCapability> capability;
    };

    using CacheKey = std::pair<DBInstanceID, PickChannel>;

    static bool supports(
        GeoPlatform::Rendering::PickFeatures features,
        GeoPlatform::Rendering::PickDetail detail) noexcept;
    void completeUnsupported(const PendingRequest& pending,
                             std::uint64_t requestId);
    void onRenderPickCompleted(
        const GeoPlatform::Rendering::RenderPickResult& result);

    mutable QMutex m_mutex;
    std::map<DBInstanceID, ViewRegistration> m_views;
    std::map<std::uint64_t, PendingRequest> m_pending;
    std::map<CacheKey, PickSnapshot> m_cache;
    std::uint64_t m_nextRequestId{1};
};
