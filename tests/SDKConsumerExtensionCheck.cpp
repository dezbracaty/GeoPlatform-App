#include <AutoRegisterDB.hpp>
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <RendererBackendCatalog.hpp>
#include <RenderPickService.hpp>
#include <MeshRayQuery.hpp>
#include <QCoreApplication>
#include <cmath>
#include <iostream>
#include <algorithm>
#include <QScopeGuard>

// These types exist only in the consumer, after the SDK has been built.
inline constexpr trans::TypeID kConsumerType{0xf1234567u};

class ConsumerDB final : public AutoRegisterDB {
public:
    trans::TypeID getTypeID() const override { return kConsumerType; }
    bool needsVTKSync() const override { return false; }
};

class ConsumerRendererFactory final : public GPlatform::Rendering::IRendererBackendFactory {
public:
    GPlatform::Rendering::RendererBackendDescriptor descriptor() const override {
        return {QStringLiteral("consumer-extension"), QStringLiteral("Consumer extension"),
                {GPlatform::Rendering::GraphicsApi::OpenGL}};
    }
    std::shared_ptr<GPlatform::Rendering::IRendererSession> createSession(
        const GPlatform::Rendering::RendererSessionCreateInfo&) const override {
        return {};
    }
};

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    MeshRayQuery geometry;
    if (!geometry.isAvailable() ||
        !geometry.build({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}})) {
        std::cerr << "Consumer geometry could not construct its BVH\n";
        return 3;
    }
    const auto hit = geometry.firstHit({0.25f, 0.25f, 1}, {0, 0, -1});
    if (!hit.valid || hit.facetId != 0 || std::abs(hit.distance - 1.0f) > 1e-5f) {
        std::cerr << "Consumer geometry BVH did not resolve the expected ray hit\n";
        return 4;
    }
    auto* document = DocumentManager::instance();
    const auto view = std::make_shared<DocumentManagerReadView>(*document);
    std::vector<DocumentChange> changes;
    const auto subscription = view->subscribe([&](const DocumentChange& change) {
        changes.push_back(change);
    });
    const auto unsubscribe = qScopeGuard([&] { view->unsubscribe(subscription); });
    auto db = AutoRegisterDB::create<ConsumerDB>();
    if (!db || document->getDBInstance(db->getDBInstanceID()) != db) {
        std::cerr << "Consumer-defined DB did not register with the document\n";
        return 1;
    }
    const auto id = db->getDBInstanceID();
    const auto exact = view->getDBs(kConsumerType);
    const auto all = view->getDBs(trans::TypeID{});
    const auto hasChange = [&](ChangeType type) {
        return std::any_of(changes.begin(), changes.end(), [&](const DocumentChange& change) {
            return change.id == id && change.dbType == kConsumerType && change.changeType == type;
        });
    };
    if (view->getDBType(id) != kConsumerType || exact.size() != 1 || exact.front() != db ||
        std::find(all.begin(), all.end(), db) == all.end() ||
        db->serialize().value("typeId").toUInt() != kConsumerType.getValue() ||
        !hasChange(ChangeType::OBJECT_CREATED)) {
        std::cerr << "Consumer type ID changed across registry, read view, serialization or notification\n";
        return 6;
    }
    if (!document->unregisterDBInstance(id) || view->getDBType(id).isValid() ||
        !view->getDBs(kConsumerType).empty() || !hasChange(ChangeType::OBJECT_DELETED)) {
        std::cerr << "Consumer type ID deletion contract failed\n";
        return 7;
    }
    using namespace GPlatform::Rendering;
    registerCompiledRendererBackends();
    auto& catalog = RendererBackendCatalog::instance();
    if (catalog.backendIds().isEmpty() ||
        !catalog.registerFactory(std::make_shared<ConsumerRendererFactory>()) ||
        !catalog.find(u"consumer-extension")) {
        std::cerr << "Consumer renderer extension did not coexist with SDK backends\n";
        return 2;
    }
    auto& picks = renderPickService();
    if (picks.viewport(0) || picks.request(0, {10, 10}, 0, PickDetail::Object) != 0 ||
        picks.pickBlocking(0, {10, 10}, PickDetail::Object).status != PickStatus::Unsupported) {
        std::cerr << "SDK picker admitted a request for an unattached view\n";
        return 5;
    }
    return 0;
}
