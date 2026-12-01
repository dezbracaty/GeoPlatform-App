#pragma once

#include "CadPointOverlay.hpp"
#include <IActionHandlerBase.hpp>
#include <TempDBScope.hpp>
#include <QTimer>
#include <QMap>

#include <array>

#include <atomic>

class TransientPolyDataActorDB;

namespace CadPointEdit { struct Capture; struct Preview; }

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

    struct Inspection {
        CadPointOverlay::PointId id;
        QString token;
        DBInstanceID instanceId;
        CadAssemblyDB::VersionPtr version;
        CadAssemblyDB::Matrix toWorld;
        Eigen::Vector3d position;
        QString partName;
        std::shared_ptr<const CadPointEdit::Capture> edit;
        std::vector<std::array<Eigen::Vector3d, 2>> relatedEdges;
    };

    struct Draft {
        QVariantMap texts;
        std::optional<QMap<QString, double>> values;
        QString error;
    };

    struct Drag {
        std::weak_ptr<ModelInstanceDB> instance;
        CadAssemblyDB::VersionPtr version;
        CadPointOverlay::PointId pointId;
        Vector3 anchor;
        std::optional<QMap<QString, double>> values;
        QPointF pressPosition;
        ViewportProjectionSnapshot projection;
        std::shared_ptr<const CadPointEdit::Capture> edit;
        bool preservesDraft{};
        bool moved{};
    };

    void attachOverlay(CadPointOverlay& overlay);
    void detachOverlay(CadPointOverlay& overlay);
    void syncView();
    void selectionChanged();
    void scheduleRefresh();
    std::optional<Target> selectedCad() const;
    std::optional<Target> refresh();
    void inspect(const Target& target, const CadPointOverlay::PointId& id);
    void clearInspection();
    void updatePresentation();
    void setPreview(std::optional<QMap<QString, double>> values);
    void setDraftText(const QString& token, const QString& id, const QString& text);
    void applyDraft(const QString& token);
    bool cancelDraft();
    bool matchesInspection(const QString& token) const;
    void publish();
    bool cancelDrag();
    bool cancelPendingEdit();
    void updateDragTarget(const QPointF& position);
    void publishDragPreview();
    void updateHover(std::optional<QPointF> position);
    void executeEdit(std::shared_ptr<const CadPointEdit::Capture> edit,
                     const QMap<QString, double>& values, bool fromPanel);
    bool isCurrentView(std::uint64_t viewId) const;
    const CadPointOverlay::Point* hitPoint(const QPointF& position) const;

    std::size_t m_changeListener{};
    std::size_t m_windowListener{};
    std::map<DBInstanceID, CadPointOverlay*> m_overlays;
    CadPointOverlay* m_overlay{};
    bool m_refreshScheduled{};
    std::optional<Inspection> m_inspection;
    std::optional<Drag> m_drag;
    std::optional<Draft> m_draft;
    std::optional<QMap<QString, double>> m_previewValues;
    std::unique_ptr<CadPointEdit::Preview> m_preview;
    qulonglong m_nextInspection{};
    std::optional<QPointF> m_hoverPosition;
    std::optional<CadPointOverlay::PointId> m_hoverPoint;
    QTimer m_previewTimer;
    TempDBScope m_previewScope;
    std::shared_ptr<TransientPolyDataActorDB> m_previewActor;
    std::shared_ptr<std::atomic_bool> m_pendingEdit;
    bool m_pendingFromPanel{};
};
