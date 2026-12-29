#pragma once
#include "StandardActionHandler.hpp"
#include "SnapService.hpp"
#include "SnapPreviewHandler.hpp"
#include <FiberMaskDB.hpp>
#include <vtkSmartPointer.h>
#include <TempDBScope.hpp>
#include <DocumentManager.hpp>
#include <libslicer/api/Config.hpp>
#include <QVariantMap>
#include <QSet>
#include <QFutureWatcher>
#include <ModelGeometryDB.hpp>
#include <map>

class ModelInstanceDB;
class TransientPolyDataActorDB;
class vtkPolyData;
class FiberMaskHandler final : public StandardActionHandler {
    Q_OBJECT
public:
    explicit FiberMaskHandler(QObject* parent = nullptr);
    ~FiberMaskHandler() override;
    bool isPersistent() const override {
        return true;
    }
    bool supportsEnvironment(const QString& environment) const override;
    ActionState onEnter(std::shared_ptr<ActionContext> context) override;
    void onExit() override;
    bool prepareForAction(const QString& actionCode, HandlerType incomingType) override;
    void onSuspend() override {
        emit requestExit();
    }
    bool onMousePressEvent(QMouseEvent*) override;
    bool onMouseMoveEvent(QMouseEvent*) override;
    bool onMouseReleaseEvent(QMouseEvent*) override;
    bool onKeyPressEvent(QKeyEvent*) override;
    bool onKeyReleaseEvent(QKeyEvent*) override;

private:
    enum class Stage { Place, Footprint, Depth, Review };
    FiberMaskDB::Region region() const;
    void updateRegion(const std::function<void(FiberMaskDB::Region&)>& update);
    void updatePointerScope();
    bool objectDragActive() const;
    bool isBoxCreation() const;
    std::shared_ptr<ModelInstanceDB> model() const;
    void request(const QString& operation, const QVariantMap& values);
    void startNew(int shape, bool copy = false, bool creating = false);
    void cancelCreation();
    bool selectMask(DBInstanceID id, bool reload = false);
    bool savePendingEdit();
    bool hasPendingEdit() const;
    void publish();
    QString validationError() const;
    void rebuildPreview();
    void updateReticle(std::optional<Vector3> rawWorld = std::nullopt);
    QVariantMap sectionPreview();
    bool commit();
    bool finishEdit();
    void loadConfig();
    void updateParameter(const QVariantMap& values);
    QVariantList parameterProjection() const;
    QString parameterError() const;
    Vector3 snap(Vector3 modelPoint, const GeoPlatform::Interaction::SnapConstraint&,
                 Qt::KeyboardModifiers);
    std::optional<Vector3> planePoint(const QPointF&);
    std::optional<Vector3> planePoint(const QPointF&, const ViewportProjectionSnapshot&);
    bool boxSnapActive() const;
    void prepareBoxSnap();
    void resetBoxSnap();
    void clearBoxSnapFeedback();
    void refreshBoxPointer(const QPointF&, Qt::KeyboardModifiers);
    bool handleBoxAlt(QKeyEvent*);
    std::optional<Vector3> snapBoxPoint(const QPointF&, const ViewportProjectionSnapshot&,
                                        Qt::KeyboardModifiers, std::optional<Vector3> heightBase = {});
    std::optional<Vector3> placementPoint(const QPoint&, Qt::KeyboardModifiers);
    void refreshPointer(Qt::KeyboardModifiers);
    std::optional<float> axisParameter(const QPointF&, Vector3 origin, Vector3 axis);
    void updatePointer(const QPoint&, Qt::KeyboardModifiers);
    std::optional<Vector3> updateBoxPointer(const QPointF&, Qt::KeyboardModifiers);
    Vector3 boxOppositeCorner(Vector3 dimensions) const;
    void pickBoxPoint(const QPointF&, Qt::KeyboardModifiers);
    void clearBoxGuides();
    QString boxDimensionError() const;
    void updateFromFootprint(Vector3 end);
    void applyDimensions(Vector3 dimensions);
    void updateDepth(float signedDepth);
    void setReticle(std::shared_ptr<TransientPolyDataActorDB>& actor,
                    const ViewportProjectionSnapshot& view,
                    Vector3 worldPosition, Vector3 color, bool drawOnTop);
    void rebuildSnapTargets();
    void orientTopView();
    ViewportProjectionSnapshot viewProjection() const;
    float handleLength() const;
    void synchronizePreviews(bool synchronizeAll = false);
    struct Draft {
        FiberMaskDB::Region region;
        Transform::Matrix4 ownerWorld{Transform::Matrix4::Identity()};
        std::string parameterOverrides{"{}"};
        QString name;
        bool enabled{true};
    };
    void loadDraft(const FiberMaskDB& source);
    std::shared_ptr<TransientPolyDataActorDB> createPreview();
    void loadPreview(const std::shared_ptr<TransientPolyDataActorDB>& actor,
                     const FiberMaskDB& source);
    void setPreviewGeometry(const std::shared_ptr<TransientPolyDataActorDB>& actor,
                            const FiberMaskDB::Region& region, Vector3 color);
    Draft m_draft;
    std::shared_ptr<TransientPolyDataActorDB> m_preview;
    std::map<DBInstanceID, std::shared_ptr<TransientPolyDataActorDB>> m_previews;
    struct PreviewGeometry {
        FiberMaskDB::Shape shape;
        Vector3 dimensions, color;
    };
    std::map<DBInstanceID, PreviewGeometry> m_previewGeometries;
    Stage m_stage{Stage::Place};
    DBInstanceID m_modelId{}, m_editId{}, m_viewId{}, m_cameraGestureView{}, m_creationReturnId{};
    DocumentManager::ListenerID m_listener{};
    TempDBScope m_scope;
    std::shared_ptr<TransientPolyDataActorDB> m_handle, m_reticle, m_boxAnchor;
    GeoPlatform::Interaction::SnapPreviewHandler m_snapPreview;
    GeoPlatform::Interaction::SnapService m_snapService;
    std::vector<GeoPlatform::Interaction::SnapTarget> m_targets;
    std::optional<GeoPlatform::Interaction::SnapResult> m_snapResult;
    struct SnapPart {
        DBInstanceID partId, geometryId;
        ModelGeometryDB::ReadHandle mesh;
        Transform::Matrix4 partToModel;
        bool operator==(const SnapPart& rhs) const {
            return partId == rhs.partId && geometryId == rhs.geometryId &&
                   mesh.revision() == rhs.mesh.revision() && partToModel == rhs.partToModel;
        }
    };
    struct BoxSnapSnapshot {
        std::uint64_t generation{};
        SnapGeometryPtr geometry;
    };
    std::vector<SnapPart> m_boxSnapParts;
    std::uint64_t m_boxSnapGeneration{};
    bool m_boxSnapPending{false}, m_boxSnapBuilding{false};
    BoxSnapSnapshot m_boxSnap;
    Qt::KeyboardModifiers m_boxModifiers{};
    QFutureWatcher<BoxSnapSnapshot> m_boxSnapWatcher;
    std::optional<libslicer::Config> m_config;
    std::string m_savedParameterOverrides{"{}"};
    std::vector<libslicer::SettingItem> m_parameterItems;
    QVariantList m_parameterRows;
    // Rejected input belongs to its field, independently of pointer/geometry errors.
    QVariantMap m_invalidParameterInputs;
    QMap<QString, QString> m_parameterErrors;
    Vector3 m_anchor{}, m_end{};
    Transform m_plane;
    QPoint m_pointer;
    std::optional<QPoint> m_boxPress;
    QSet<QString> m_invalidBoxDimensions;
    float m_depth{0}, m_dragStartParameter{0}, m_dragStartDepth{0};
    int m_planeIndex{0}, m_dragAxis{-1};
    bool m_dragging{false}, m_copyPlacement{false}, m_committing{false}, m_presenting{false};
    bool m_showSection{false}, m_refreshPending{false};
    bool m_reloadSelected{false};
    bool m_drawingEnabled{false}, m_maskPressed{false}, m_creating{false};
    std::uint64_t m_sessionGeneration{0};
    double m_sectionZ{0};
    std::uint64_t m_sectionRevision{0};
    vtkSmartPointer<vtkPolyData> m_sectionModel;
    QString m_error;
};
