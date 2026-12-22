#include "DBRelationsRegistration.hpp"
#include "ToolpathPreviewRelations.hpp"

#include <ChainUpdateSystem.hpp>
#include <DBCopyService.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <ModelInstanceDB.hpp>
#include <DBRelationRegistry.hpp>
#include <DocumentManager.hpp>
#include <ToolpathPreviewDB.hpp>
#include <PrintBedDB.hpp>
#include <TransactionManager.hpp>

#include <QCoreApplication>

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);

    auto* document = DocumentManager::instance();
    auto& registry = DBRelationRegistry::instance();
    auto& chain = ChainUpdateSystem::instance();
    auto& transactions = TransactionManager::instance();
    if (!document) return fail("document manager is unavailable");

    registry.clear();
    chain.clear();
    transactions.clear();
    GeoPlatform::DBRelations::registerModule();

    auto bed = trans::TransDB::create<PrintBedDB>();
    auto preview = trans::TransDB::create<GeoPlatform::ToolpathPreviewDB>();
    if (!bed || !preview) return fail("failed to create preview aggregate");

    if (!document->attachOwnedChild(
            bed->getDBInstanceID(), preview->getDBInstanceID(),
            ToolpathPreviewRelations::PrintBedPreviewsRelation)) {
        return fail("failed to attach toolpath preview ownership");
    }
    preview->setSourceModelName("relation-check-bed");

    if (document->getOwner(preview->getDBInstanceID()) != bed->getDBInstanceID()) {
        return fail("toolpath preview was not owned by its print bed");
    }
    const auto children = document->getOwnedChildren(
        bed->getDBInstanceID(),
        ToolpathPreviewRelations::PrintBedPreviewsRelation);
    if (children.size() != 1 || children.front() != preview->getDBInstanceID()) {
        return fail("print-bed-to-preview ownership edge is missing");
    }
    const auto dependencyEdges = document->getDependencyRelationEdges();
    if (std::any_of(dependencyEdges.begin(), dependencyEdges.end(),
                    [&](const auto& edge) {
                        return edge.relationName ==
                                ToolpathPreviewRelations::PrintBedPreviewsRelation &&
                            (edge.sourceId == preview->getDBInstanceID() ||
                             edge.targetId == preview->getDBInstanceID());
                    })) {
        return fail("toolpath preview ownership created a reverse data dependency");
    }
    std::vector<DBInstanceID> sources;
    for (int i = 0; i < 3; ++i) {
        auto model = trans::TransDB::create<ModelInstanceDB>();
        ImmediateNotifyGuard immediate;
        model->setParentPrintBedDBId(bed->getDBInstanceID());
        sources.push_back(model->getDBInstanceID());
    }
    preview->setSourceScope(GeoPlatform::ToolpathPreviewSourceScope::Plate);
    {
        ImmediateNotifyGuard immediate;
        preview->setSourceModelDBIds({sources[0], sources[1]});
        if (!ToolpathPreviewRelations::sourceEdgesMatch(preview->getDBInstanceID(), {sources[0], sources[1]}))
            return fail("initial vector dependency edges are incomplete");
        preview->setSourceModelDBIds({sources[1], sources[2], sources[2]});
        if (!ToolpathPreviewRelations::sourceEdgesMatch(preview->getDBInstanceID(), {sources[1], sources[2]}))
            return fail("vector reconciliation retained old source or lost a new source");
    }
    const auto clone = std::dynamic_pointer_cast<GeoPlatform::ToolpathPreviewDB>(preview->clone());
    if (!clone || !clone->getSourceModelDBIds().empty() || clone->getSourceModelDBId().isValid())
        return fail("clone inherited unmapped source references");
    const auto cloneMaterial = clone->getMaterial();
    document->flushPendingChanges();
    document->unregisterDBInstance(clone->getDBInstanceID());
    document->flushPendingChanges();
    {
        TransactionGuard transaction("copy bed with multi-source preview");
        const auto copied = DBCopyService(*document).copy({bed->getDBInstanceID(), sources[0], sources[1], sources[2]});
        if (!copied.success) { std::cerr << copied.error << '\n'; return fail("copy multi-source bed failed"); }
        const auto copiedPreview = document->getDB<GeoPlatform::ToolpathPreviewDB>(copied.idMap.at(preview->getDBInstanceID()));
        if (!copiedPreview || !ToolpathPreviewRelations::sourceEdgesMatch(copiedPreview->getDBInstanceID(),
                {copied.idMap.at(sources[1]), copied.idMap.at(sources[2])}) ||
                !ToolpathPreviewRelations::sourceModelsAvailable(copiedPreview->getSourceModelDBIds(), copied.idMap.at(bed->getDBInstanceID())))
            return fail("copied preview sources were not remapped to copied models");
        // Copy rollback destroys newly created nodes. Deliver their field
        // notifications while the transaction still owns their lifetimes.
        ImmediateNotifyGuard immediate;
        document->flushPendingChanges();
        transaction.rollback();
        document->flushPendingChanges();
    }
    transactions.clear();
    transactions.beginTransaction("delete print bed with preview");
    if (!document->unregisterDBInstance(bed->getDBInstanceID())) {
        return fail("failed to delete print bed");
    }
    transactions.commitTransaction();

    if (document->getDBInstance(preview->getDBInstanceID())) {
        return fail("toolpath preview survived cascade print-bed deletion");
    }
    if (!transactions.undo()) return fail("failed to undo aggregate deletion");
    if (!document->getDBInstance(bed->getDBInstanceID()) ||
        !document->getDBInstance(preview->getDBInstanceID()) ||
        document->getOwner(preview->getDBInstanceID()) != bed->getDBInstanceID()) {
        return fail("undo did not restore the bed-preview ownership aggregate");
    }
    return EXIT_SUCCESS;
}
