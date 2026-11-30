#pragma once

#include "CadPointOverlay.hpp"
#include <IActionHandlerBase.hpp>

#include <atomic>

namespace CadPointEdit { struct Capture; }

class CadPointControlHandler final : public IActionHandlerBase {
    Q_OBJECT

public:
    explicit CadPointControlHandler(QObject* parent = nullptr);
    ~CadPointControlHandler() override;

    HandlerType getHandlerType() const override { return HandlerType::Middleware; }
    bool isPersistent() const override { return true; }
    bool supportsEnvironment(const QString& environment) const override;

    void onEnter(std::shared_ptr<ActionContext>) override;
    void onExit() override;
    void onSuspend() override;
    void onResume() override;

    bool onMousePressEvent(const MouseInputEvent& input) override;
    bool onMouseMoveEvent(const MouseInputEvent& input) override;
    bool onMouseReleaseEvent(const MouseInputEvent& input) override;
    bool onKeyPressEvent(const KeyInputEvent& input) override;
    bool onWheelEvent(const WheelInputEvent& input) override;

private:
    friend class CadPointOverlay;

    struct Target {
        std::shared_ptr<ModelInstanceDB> instance;
        std::shared_ptr<ModelObjectDB> object;
        CadAssemblyDB::VersionPtr version;
    };

    struct Drag {
        std::weak_ptr<ModelInstanceDB> instance;
        CadAssemblyDB::VersionPtr version;
        CadPointOverlay::PointId pointId;
        Vector3 anchor;
        Vector3 preview;
        QPointF pressPosition;
        ViewportProjectionSnapshot projection;
        std::shared_ptr<const CadPointEdit::Capture> edit;
        bool moved{};
    };

    void attachOverlay(CadPointOverlay& overlay);
    void detachOverlay(CadPointOverlay& overlay);
    void syncView();
    void selectionChanged();
    void scheduleRefresh();
    std::optional<Target> selectedCad() const;
    std::optional<Target> refresh();
    void publish();
    bool cancelDrag();
    bool cancelPendingEdit();
    void updateDragPreview(const QPointF& position);
    void executeEdit(Drag drag);
    bool isCurrentView(std::uint64_t viewId) const;
    const CadPointOverlay::Point* hitPoint(const QPointF& position) const;

    std::size_t m_changeListener{};
    std::size_t m_windowListener{};
    std::map<DBInstanceID, CadPointOverlay*> m_overlays;
    CadPointOverlay* m_overlay{};
    bool m_refreshScheduled{};
    std::optional<Drag> m_drag;
    std::shared_ptr<std::atomic_bool> m_pendingEdit;
};
