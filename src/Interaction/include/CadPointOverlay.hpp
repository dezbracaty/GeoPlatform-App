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
    Q_PROPERTY(qreal markerDiameter READ markerDiameter CONSTANT)

public:
    explicit CadPointOverlay(QObject* parent = nullptr);
    ~CadPointOverlay() override;

    qulonglong viewId() const { return m_viewId.getValue(); }
    void setViewId(qulonglong id);
    QVariantList markers() const { return m_markers; }
    qreal markerDiameter() const { return 9.0; }

signals:
    void viewIdChanged();
    void markersChanged();

private:
    friend class CadPointControlHandler;

    struct PointId {
        std::string occurrenceId;
        int sourceVertex{};

        bool operator==(const PointId& other) const {
            return occurrenceId == other.occurrenceId && sourceVertex == other.sourceVertex;
        }
    };

    struct Point {
        PointId id;
        Vector3 world;
        QPointF position;
    };

    struct MeshFingerprint {
        std::weak_ptr<ModelGeometryDB> geometry;
        std::uint64_t revision{};
        QByteArray value;
    };

    void project(const ModelInstanceDB& instance, const ModelObjectDB& object,
                 const CadAssemblyDB::Version& version);
    void publish(const PointId* previewId = nullptr, const Vector3& previewWorld = {});
    void clear();

    QPointer<CadPointControlHandler> m_handler;
    DBInstanceID m_viewId;
    ViewportProjectionSnapshot m_projection;
    std::vector<Point> m_points;
    QVariantList m_markers;
    std::map<DBInstanceID, MeshFingerprint> m_fingerprints;
};
