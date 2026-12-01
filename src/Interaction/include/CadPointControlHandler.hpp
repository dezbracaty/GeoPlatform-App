#pragma once

#include "CadPointOverlay.hpp"
#include <IActionHandlerBase.hpp>
#include <TempDBScope.hpp>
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
        std::unique_ptr<CadPointEdit::Preview> region;
    };

    struct Draft {
        QMap<QString, double> base;
        QVariantMap texts;
        QString error;
        bool fromDrag = false;
    };

    void attachOverlay(CadPointOverlay& overlay);
    void detachOverlay(CadPointOverlay& overlay);
    void syncView();
    void selectionChanged();
    void scheduleRefresh();
    std::optional<Target> selectedCad() const;
    std::optional<Target> refresh();
    void inspect(const Target& target, const CadPointOverlay::PointId& id);
    bool inspectFace(const Target& target, const QPointF& position);
    void finishFaceClick(const MouseInputEvent& input);
    void clearInspection();
    void updatePresentation();
    void setPreview(std::optional<QMap<QString, double>> values);
    void setDraftText(const QString& token, const QString& id, const QString& text);
    void startPreview();
    enum class CommitTrigger { Editor, Drag };
    void applyDraft(const QString& token);
    void applyEdit(const QString& token, CommitTrigger trigger);
    bool cancelDraft();
    bool cancelDrag();
    void updateDrag(const QPointF& position);
    bool matchesInspection(const QString& token) const;
    void publish();
    void updateHover(std::optional<QPointF> position);
    bool isCurrentView(std::uint64_t viewId) const;
    const CadPointOverlay::Point* hitPoint(const QPointF& position) const;

    std::size_t m_changeListener{};
    std::size_t m_windowListener{};
    std::map<DBInstanceID, CadPointOverlay*> m_overlays;
    CadPointOverlay* m_overlay{};
    bool m_refreshScheduled{};
    struct FaceClick {
        QPointF pressPosition;
        DBInstanceID instanceId;
    };
    std::optional<FaceClick> m_faceClick;
    std::optional<Inspection> m_inspection;
    struct Drag {
        QPointF press;
        ViewportProjectionSnapshot projection;
        Vector3 anchor;
        bool moved{};
    };
    std::optional<Drag> m_drag;
    std::shared_ptr<std::atomic_bool> m_previewJob;
    std::optional<CommitTrigger> m_pendingCommit;
    std::optional<Draft> m_draft;
    std::optional<QMap<QString, double>> m_previewValues;
    std::optional<QMap<QString, double>> m_completedValues;
    std::unique_ptr<CadPointEdit::Preview> m_preview;
    qulonglong m_nextInspection{};
    std::optional<QPointF> m_hoverPosition;
    std::optional<CadPointOverlay::PointId> m_hoverPoint;
    TempDBScope m_previewScope;
    std::shared_ptr<TransientPolyDataActorDB> m_previewActor;
};
