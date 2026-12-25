#include "ToolpathPreviewRelations.hpp"
#include <AppDBTypes.hpp>

#include "DBRelationsRegistration.hpp"
#include "DocumentManager.hpp"
#include <DBRelationRegistry.hpp>
#include <ModelInstanceDB.hpp>
#include <PrintBedDB.hpp>
#include <TransactionManager.hpp>
#include <QCoreApplication>
#include <QThread>
#include <set>

namespace ToolpathPreviewRelations {

bool sourceModelsAvailable(const std::vector<DBInstanceID>& ids, DBInstanceID bedId) {
    auto* document = DocumentManager::instance();
    if (ids.empty() || !document->getDB<PrintBedDB>(bedId)) return false;
    for (const auto id : ids) {
        const auto instance = document->getDB<ModelInstanceDB>(id);
        if (!instance || instance->getParentPrintBedDBId() != bedId) return false;
    }
    return true;
}

bool sourceEdgesMatch(DBInstanceID previewId, const std::vector<DBInstanceID>& expectedIds) {
    std::set<DBInstanceID> actual;
    for (const auto& edge : DocumentManager::instance()->getDependencyRelationEdges())
        if (edge.targetId == previewId && edge.relationName == SourceModelsRelation)
            actual.insert(edge.sourceId);
    return actual == std::set<DBInstanceID>(expectedIds.begin(), expectedIds.end());
}

namespace {
void sourceDetached(DBRelationDetachContext& context) {
    if (context.reason != DBRelationDetachReason::SourceDeleted) return;
    auto* application = QCoreApplication::instance();
    if (!application) return;
    const auto id = context.targetId;
    // Current document edits are synchronous and never run a nested event loop.
    // Recheck after that operation returns, so rollback can restore the source.
    QMetaObject::invokeMethod(application, [id] {
        Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
        Q_ASSERT(!TransactionManager::instance().isInTransaction());
        auto* document = DocumentManager::instance();
        const auto preview = document->getDB<GeoPlatform::ToolpathPreviewDB>(id);
        if (!preview) return;
        const auto scope = preview->getSourceScope();
        if (scope != GeoPlatform::ToolpathPreviewSourceScope::SingleModel &&
            scope != GeoPlatform::ToolpathPreviewSourceScope::Plate) return;
        if (sourceModelsAvailable(preview->getSourceModelDBIds(), document->getOwner(id))) return;
        // Both DBs must outlive queued raw-pointer notifications.
        const auto material = preview->getMaterial();
        TransientUpdateGuard derived;
        document->flushPendingChanges();
        document->unregisterDBInstance(id);
        document->flushPendingChanges();
    }, Qt::QueuedConnection);
}
}

void registerRelations() {
    // A preview is a print output for one bed, not a child of the first model
    // that happened to participate in the slice. More than one preview may
    // exist briefly while a replacement is committed.
    auto* document = DocumentManager::instance();
    if (!document) return;
    auto& registry = DBRelationRegistry::instance();
    registry.registerDependency(AppDBTypes::MODEL_INSTANCE_DB, AppDBTypes::TOOLPATH_PREVIEW_DB,
        SourceModelsRelation, "invalidate-toolpath-on-source-delete", {},
        [](DBRelationUpdateContext&) {}, nullptr, sourceDetached);
    registry.registerDependencyReference(AppDBTypes::TOOLPATH_PREVIEW_DB,
        "SourceModelDBIds", AppDBTypes::MODEL_INSTANCE_DB, SourceModelsRelation);
    document->registerOwnershipRelation(
        AppDBTypes::PRINT_BED_DB,
        AppDBTypes::TOOLPATH_PREVIEW_DB,
        PrintBedPreviewsRelation,
        true,
        DBRelationDeletePolicy::CascadeDelete);
}

} // namespace ToolpathPreviewRelations

REGISTER_DB_RELATIONS(ToolpathPreviewRelations::registerRelations())
