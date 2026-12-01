#pragma once

#include <CadAssemblyDB.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <QObject>
#include <QPointer>
#include <QVariantList>

#include <map>

class CadPointControlHandler;
class ModelInstanceDB;
class ModelObjectDB;

class CadPointOverlay : public QObject {
    Q_OBJECT
    Q_PROPERTY(qulonglong viewId READ viewId WRITE setViewId NOTIFY viewIdChanged)
    Q_PROPERTY(QVariantList markers READ markers NOTIFY markersChanged)
    Q_PROPERTY(QVariantMap inspection READ inspection NOTIFY inspectionChanged)
    Q_PROPERTY(QVariantMap hover READ hover NOTIFY hoverChanged)
    Q_PROPERTY(QVariantList editFields READ editFields NOTIFY editFieldsChanged)
    Q_PROPERTY(qreal markerDiameter READ markerDiameter CONSTANT)

public:
    explicit CadPointOverlay(QObject* parent = nullptr);
    ~CadPointOverlay() override;

    qulonglong viewId() const { return m_viewId.getValue(); }
    void setViewId(qulonglong id);
    QVariantList markers() const { return m_markers; }
    QVariantMap inspection() const { return m_inspection; }
    QVariantMap hover() const { return m_hover; }
    QVariantList editFields() const { return m_editFields; }

    Q_INVOKABLE void setDraftText(const QString& token, const QString& id, const QString& text);
    Q_INVOKABLE void applyDraft(const QString& token);
    Q_INVOKABLE void cancelDraft(const QString& token);
    qreal markerDiameter() const { return 9.0; }

signals:
    void viewIdChanged();
    void markersChanged();
    void inspectionChanged();
    void hoverChanged();
    void editFieldsChanged();
    void coordinateFocusRequested(const QString& token);

private:
    friend class CadPointControlHandler;

    struct PointId {
        std::string occurrenceId;
        std::size_t solidIndex{};
        int sourceVertex{};

        bool operator==(const PointId& other) const {
            return occurrenceId == other.occurrenceId && solidIndex == other.solidIndex &&
                sourceVertex == other.sourceVertex;
        }
    };

    struct Point {
        PointId id;
        Vector3 world;
        QPointF position;
        std::array<double, 3> localMm;
        QString partName;
    };

    struct MeshFingerprint {
        std::weak_ptr<ModelGeometryDB> geometry;
        std::uint64_t revision{};
        QByteArray value;
    };

    void project(const ModelInstanceDB& instance, const ModelObjectDB& object,
                 const CadAssemblyDB::Version& version);
    void publish(const PointId* selected = nullptr, const PointId* hovered = nullptr,
                 bool drawingDragMarker = false);
    void publishInspection(QVariantMap inspection, QVariantList fields = {});
    void publishHover(const Point* point);
    void clear();

    QPointer<CadPointControlHandler> m_handler;
    DBInstanceID m_viewId;
    ViewportProjectionSnapshot m_projection;
    std::vector<Point> m_points;
    QVariantList m_markers;
    QVariantMap m_inspection;
    QVariantMap m_hover;
    QVariantList m_editFields;
    std::map<DBInstanceID, MeshFingerprint> m_fingerprints;
};
