#include <SnapService.hpp>
#include <AppDBTypes.hpp>
#include <InteractionRuntime.hpp>
#include <SnapTypes.hpp>
#include <SnapPreviewHandler.hpp>
#include <SnapPreviewDB.hpp>
#include <DocumentManager.hpp>
#include <AutoRegisterDB.hpp>
#include <CameraDB.hpp>

#include <QCoreApplication>

#include <atomic>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using namespace GeoPlatform::Interaction;

namespace {
    void check(bool condition, const char* message) {
        if (!condition)
            throw std::runtime_error(message);
    }
    bool near(const Vector3& a, const Vector3& b) {
        return std::abs(a.x - b.x) < 1.0e-4f &&
               std::abs(a.y - b.y) < 1.0e-4f && std::abs(a.z - b.z) < 1.0e-4f;
    }

    // An explicit provider for the framework contract. Production DBs remain
    // opt-in; the query must never invent features for an existing object.
    class AuthoredSnapDB final : public AutoRegisterDB {
    public:
        trans::TypeID getTypeID() const override {
            return trans::TypeID{};
        }
        using AutoRegisterDB::publishSnapGeometry;
        void setAnchor(float x) {
            setProperty(anchorProperty(), x);
        }

    protected:
        bool shouldAutoRegister() const override {
            return false;
        }
        void setPropertyImpl(const trans::Prop& prop, const std::any& value) override {
            // One data-write path, including transaction replay, publishes before
            // notifying observers. A getter never constructs the snapshot.
            if (prop.nameView() == "Anchor") {
                trans::TransDB::setPropertyImpl(prop, value);
                const auto* x = std::any_cast<float>(&value);
                publishSnapGeometry(x ? SnapGeometry{{{1, SnapFeatureKind::Point, {*x, 0, 0}}}}
                                      : SnapGeometry{});
                notifyPropertyChanged(prop);
            } else {
                AutoRegisterDB::setPropertyImpl(prop, value);
            }
        }

    private:
        static const trans::Prop& anchorProperty() {
            static const trans::Prop prop(typeid(AuthoredSnapDB), "Anchor");
            return prop;
        }
    };

    SnapQuery worldQuery(Vector3 point, double distance = 0.25) {
        SnapQuery query;
        query.worldPosition = point;
        query.distance = SnapQuery::Distance::World;
        query.acquireDistance = distance;
        query.releaseDistance = distance * 1.5;
        return query;
    }

    void snapshotContract() {
        auto db = trans::TransDB::create<AuthoredSnapDB>();
        check(!db->snapGeometry(), "Non-participating DB must start empty");
        check(!interactionSnapService().query(worldQuery({0, 0, 0}), {{db}}), "Query invented a DB feature");
        db->setAnchor(1);
        const auto first = db->snapGeometry();
        check(first && first == db->snapGeometry(), "DB getter did not reuse its snapshot");
        const float nan = std::numeric_limits<float>::quiet_NaN();
        check(!db->publishSnapGeometry({{{1, SnapFeatureKind::Point, {nan, 0, 0}}}}),
              "Invalid coordinates were accepted");
        check(!db->publishSnapGeometry({
                  {{1, SnapFeatureKind::Point, {}},
                   {1, SnapFeatureKind::Line, {}, {1, 0, 0}}}
        }),
              "Duplicate feature IDs were accepted");
        check(first == db->snapGeometry(), "Invalid publication replaced current data");

        auto& transactions = DocumentManager::instance()->transactionDocument();
        transactions.clearHistory();
        {
            auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("Edit authored snap anchor").value();
            db->setAnchor(2);
            guard.commit();
        }
        check(transactions.getUndoStackSize() == 1, "Snapshot added its own transaction");
        check(transactions.undo() && db->snapGeometry()->features[0].first.x == 1,
              "Provider did not restore snapshot on undo");
        check(transactions.redo() && db->snapGeometry()->features[0].first.x == 2,
              "Provider did not restore snapshot on redo");
        check(first->features[0].first.x == 1, "Published data mutated through an old reader");
        transactions.clearHistory();

        std::atomic<bool> done{false};
        std::atomic<bool> failed{false};
        std::thread reader([&] {
            while (!done.load()) {
                const auto snapshot = db->snapGeometry();
                if (!snapshot || snapshot->features.size() != 1 ||
                    snapshot->features[0].id != 1)
                    failed.store(true);
            }
        });
        for (int i = 0; i < 500; ++i)
            db->publishSnapGeometry({{{1, SnapFeatureKind::Point, {float(i), 0, 0}}}});
        done.store(true);
        reader.join();
        check(!failed.load(), "Concurrent reader observed a partial snapshot");
        check(db->publishSnapGeometry({}) && !db->snapGeometry(), "Clearing data failed");
    }

    void geometryAndConstraints() {
        auto db = trans::TransDB::create<AuthoredSnapDB>();
        db->publishSnapGeometry({{{1, SnapFeatureKind::Segment, {0, 0, 0}, {1, 0, 0}}}});
        auto hit = interactionSnapService().query(worldQuery({0.4f, 0.1f, 0}), {{db}});
        check(hit && near(hit->worldPosition, {0.4f, 0, 0}), "Segment interior snap failed");
        check(!interactionSnapService().query(worldQuery({2, 0, 0}), {{db}}), "Segment extended beyond its endpoints");
        hit = interactionSnapService().query(worldQuery({1.1f, 0, 0}), {{db}});
        check(hit && near(hit->worldPosition, {1, 0, 0}), "Segment endpoint snap failed");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Line, {0, 0, 0}, {1, 0, 0}}}});
        hit = interactionSnapService().query(worldQuery({2, 0.1f, 0}), {{db}});
        check(hit && near(hit->worldPosition, {2, 0, 0}), "Infinite line did not extend");

        auto query = worldQuery({0.1f, 0, 0}, 0.5);
        query.constraint = {
            SnapConstraint::Kind::Plane, {},
             {0, 0, 1}
        };
        db->publishSnapGeometry({{{1, SnapFeatureKind::Point, {0, 0, 0.1f}}}});
        check(!interactionSnapService().query(query, {{db}}), "Out-of-plane point was falsely projected onto plane");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Segment, {0, 0, -1}, {0, 0, 1}}}});
        hit = interactionSnapService().query(query, {{db}});
        check(hit && near(hit->worldPosition, {}), "Line-plane intersection failed");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Segment, {0, 0, 1}, {0, 0, 2}}}});
        check(!interactionSnapService().query(query, {{db}}), "Plane intersection used segment extension");

        query.constraint = {
            SnapConstraint::Kind::Axis, {},
             {1, 0, 0}
        };
        db->publishSnapGeometry({{{1, SnapFeatureKind::Line, {0, -1, 0}, {0, 1, 0}}}});
        check(interactionSnapService().query(query, {{db}}).has_value(), "Axis-line intersection failed");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Line, {0, -1, 1}, {0, 1, 1}}}});
        check(!interactionSnapService().query(query, {{db}}), "Skew lines produced an impossible hit");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Line, {0, 1, 0}, {1, 1, 0}}}});
        check(!interactionSnapService().query(query, {{db}}), "Parallel separated lines produced a hit");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Line, {}, {1, 0, 0}}}});
        hit = interactionSnapService().query(query, {{db}});
        check(hit && near(hit->worldPosition, query.worldPosition), "Collinear lines failed");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Segment, {}, {}}}});
        check(interactionSnapService().query(query, {{db}}).has_value(), "Degenerate segment should behave as a point");
        query.featureMask = snapFeatureMask(SnapFeatureKind::Point);
        check(!interactionSnapService().query(query, {{db}}), "Feature type filter was ignored");
        query.constraint.direction = {};
        check(!interactionSnapService().query(query, {{db}}), "Invalid constraint direction was accepted");
    }

    void instanceAndLifetime() {
        auto db = trans::TransDB::create<AuthoredSnapDB>();
        db->publishSnapGeometry({{{7, SnapFeatureKind::Point, {1, 2, 0}}}});
        const auto shared = db->snapGeometry();
        SnapTarget first{db, DBInstanceID(101)};
        SnapTarget second{db, DBInstanceID(102)};
        second.localToWorld << 0, -2, 0, 10,
            3, 0, 0, -4,
            0, 0, -1, 0,
            0, 0, 0, 1;
        auto query = worldQuery({6.1f, -1, 0});
        const auto hit = interactionSnapService().query(query, {first, second});
        check(hit && hit->instanceId == second.instanceId &&
                  hit->sourceId == db->getDBInstanceID() && hit->featureId == 7 &&
                  near(hit->worldPosition, {6, -1, 0}),
              "Instance transform/identity mismatch");
        check(db->snapGeometry() == shared, "Query rebuilt local data for an instance");
        check(!interactionSnapService().query(query, {}, hit), "Removed target retained a stale hit");

        db->publishSnapGeometry({
            {{1, SnapFeatureKind::Point, {0, 0, 0}},
             {2, SnapFeatureKind::Point, {2, 0, 0}}}
        });
        query = worldQuery({0.1f, 0, 0}, 1);
        auto previous = interactionSnapService().query(query, {{db}});
        check(previous && previous->featureId == 1, "Initial target selection failed");
        query.worldPosition = {1.2f, 0, 0};
        const auto kept = interactionSnapService().query(query, {{db}}, previous);
        check(kept && kept->featureId == 1, "Hysteresis switched target too early");
        query.worldPosition = {1.6f, 0, 0};
        const auto switched = interactionSnapService().query(query, {{db}}, kept);
        check(switched && switched->featureId == 2, "Target stayed locked beyond release range");
        query.worldPosition = {1.2f, 0, 0};
        db->publishSnapGeometry({{{1, SnapFeatureKind::Point, {0, 0, 0}}}});
        check(!interactionSnapService().query(query, {{db}}, previous), "Replaced snapshot retained an old lock");

        auto other = trans::TransDB::create<AuthoredSnapDB>();
        other->publishSnapGeometry({{{1, SnapFeatureKind::Point, {0, 0, 0}}}});
        query.worldPosition = {};
        const auto forward = interactionSnapService().query(query, {{db}, {other}});
        const auto reverse = interactionSnapService().query(query, {{other}, {db}});
        check(forward && reverse && forward->sourceId == reverse->sourceId,
              "Equal-distance target changed with enumeration order");
    }

    void projectionContract() {
        auto db = trans::TransDB::create<AuthoredSnapDB>();
        db->publishSnapGeometry({{{1, SnapFeatureKind::Point, {0, 0, 0}}}});
        auto camera = trans::TransDB::create<CameraDB>();
        camera->setOrbitMode(false);
        camera->setPosition({0, 0, 100});
        camera->setTarget({0, 0, 0});
        camera->setUpVector({0, 1, 0});
        ViewportCoordinateSystem coordinates;
        coordinates.setActiveCamera(camera);
        coordinates.setLogicalViewportSize({800, 600});
        for (auto type : {CameraDB::ProjectionType::PERSPECTIVE,
                          CameraDB::ProjectionType::ORTHOGRAPHIC}) {
            camera->setProjectionTypeEnum(type);
            for (float zoom : {20.0f, 60.0f}) {
                camera->setOrthographicSize(zoom);
                camera->setFieldOfView(zoom);
                for (double dpr : {1.0, 2.0}) {
                    coordinates.setDevicePixelRatio(dpr);
                    SnapQuery query;
                    query.projection = coordinates.projectionSnapshot();
                    const auto center = query.projection.screenFromWorld({});
                    check(center.z >= 0 && center.z <= 1, "Invalid test camera");
                    query.worldPosition = query.projection.worldFromScreen(
                        {center.x + 6, center.y}, center.z);
                    check(interactionSnapService().query(query, {{db}}).has_value(), "Logical pixel snap failed at zoom/DPR");
                    query.worldPosition = query.projection.worldFromScreen(
                        {center.x + 10, center.y}, center.z);
                    check(!interactionSnapService().query(query, {{db}}), "Screen tolerance scaled with zoom/DPR");
                    SnapPointerQuery pointer;
                    pointer.projection = query.projection;
                    pointer.position = {center.x + 6, center.y};
                    auto hit = interactionSnapService().query(pointer, {{db}});
                    check(hit.has_value(), "Pointer point query failed at zoom/DPR");
                    pointer.position = {center.x + 10, center.y};
                    check(!interactionSnapService().query(pointer, {{db}}), "Pointer acquire tolerance wrong");
                    check(interactionSnapService().query(pointer, {{db}}, hit).has_value(), "Pointer hysteresis lost");
                }
            }
        }
        SnapQuery invalid;
        check(!interactionSnapService().query(invalid, {{db}}), "Screen query without projection produced a hit");
    }
    void pointerGeometry() {
        auto db = trans::TransDB::create<AuthoredSnapDB>();
        auto camera = trans::TransDB::create<CameraDB>();
        camera->setOrbitMode(false);
        camera->setPosition({0, 0, 100});
        camera->setTarget({0, 0, 0});
        camera->setUpVector({0, 1, 0});
        ViewportCoordinateSystem coordinates;
        coordinates.setActiveCamera(camera);
        coordinates.setLogicalViewportSize({800, 600});
        SnapPointerQuery query;
        query.projection = coordinates.projectionSnapshot();
        query.position = {400, 300};
        db->publishSnapGeometry({
            {{1, SnapFeatureKind::Segment, {-10, 0, 0}, {10, 0, 0}},
             {2, SnapFeatureKind::Segment, {-10, 0, 10}, {10, 0, 10}}}
        });
        auto hit = interactionSnapService().query(query, {{db}});
        check(hit && hit->featureId == 2, "Covered segment won over front segment");
        SnapTarget target{db};
        target.eligible = [](auto i, const auto&) { return i == 0; };
        hit = interactionSnapService().query(query, {target}, hit);
        check(hit && hit->featureId == 1, "Hidden feature retained hysteresis");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Line, {20, 0, 0}, {30, 0, 0}}}});
        hit = interactionSnapService().query(query, {{db}});
        check(hit && near(hit->worldPosition, {}), "Infinite line did not extend to pointer");
        check(hit->displayStart.x < 0 && hit->displayEnd.x > 0, "Infinite line display was not clipped");
        db->publishSnapGeometry({{{1, SnapFeatureKind::Point, {0, 0, 110}}}});
        check(!interactionSnapService().query(query, {{db}}), "Behind-camera point was picked");
        SnapFeature point{1, SnapFeatureKind::Point, {}};
        point.pickable = false;
        db->publishSnapGeometry({{point}});
        query.forPicking = true;
        check(!interactionSnapService().query(query, {{db}}), "Non-pickable point was picked");
        query.forPicking = false;
        check(interactionSnapService().query(query, {{db}}).has_value(), "Pick flag disabled snapping");
        SnapGeometry grid;
        for (int i = 0; i < 10000; ++i)
            grid.features.push_back({
                std::uint64_t(i + 1), SnapFeatureKind::Point, {float(i % 100 - 50) * 2, float(i / 100 - 50) * 2, 0}
            });
        db->publishSnapGeometry(std::move(grid));
        int visited = 0;
        target.eligible = [&](auto, const auto&) {++visited;return true; };
        check(interactionSnapService().query(query, {target}).has_value(), "Indexed query lost center point");
        check(visited < 500, "Pointer query scanned entire authored geometry");
    }
    void suppliedResultPresentation() {
        TransientUpdateGuard transient;
        auto db = trans::TransDB::create<AuthoredSnapDB>();
        db->publishSnapGeometry({{{1, SnapFeatureKind::Segment, {-20,0,0}, {20,0,0}}}});
        auto camera = trans::TransDB::create<CameraDB>();
        camera->setOrbitMode(false); camera->setPosition({0,0,100});
        camera->setTarget({}); camera->setUpVector({0,1,0});
        ViewportCoordinateSystem coordinates;
        coordinates.setActiveCamera(camera); coordinates.setLogicalViewportSize({800,600});
        SnapPointerQuery query;
        query.projection = coordinates.projectionSnapshot();
        query.position = {400, 300};
        SnapTarget target{db};
        int visited = 0;
        target.eligible = [&](auto, const auto&) { ++visited; return true; };
        const auto result = interactionSnapService().query(query, {target});
        check(result.has_value() && visited > 0, "Caller could not query supplied geometry");
        const int queried = visited;
        auto* document = DocumentManager::instance();
        {
            SnapPreviewHandler preview;
            preview.show(DBInstanceID(1001), query, {target}, std::nullopt);
            check(document->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB).empty(),
                  "Presentation queried a hit despite a caller-supplied miss");
            // Even when raw input is far away, presentation must use the supplied
            // result, never recompute a query or maintain its own hysteresis state.
            query.position = {790, 590};
            preview.show(DBInstanceID(1001), query, {target}, result);
            const auto overlays = document->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB);
            check(overlays.size() == 1, "Supplied hit was not presented");
            const auto overlay = std::dynamic_pointer_cast<SnapPreviewDB>(overlays.front());
            check(overlay->isVisible() && overlay->preview()->lines.size() == 25 &&
                  near(overlay->preview()->lines.front().start, result->displayStart) && visited == queried,
                  "Presentation queried geometry or changed the supplied result");
            preview.show(DBInstanceID(1002), query, {target}, result);
            check(overlay->ownerViewId() == DBInstanceID(1002), "Presentation retained the old view");
            preview.clear();
            check(!overlay->isVisible(), "Clearing presentation retained the highlight");
        }
        check(document->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB).empty(),
              "Presentation leaked its temporary DB");
    }

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        snapshotContract();
        geometryAndConstraints();
        instanceAndLifetime();
        projectionContract();
        pointerGeometry();
        suppliedResultPresentation();
        std::cout << "Snap DB snapshots, constraints, instances and projection passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
