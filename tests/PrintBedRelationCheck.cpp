#include <ChainUpdateSystem.hpp>
#include <DBRelationRegistry.hpp>
#include "DBRelationsRegistration.hpp"
#include <DocumentManager.hpp>
#include "TestModelGraphFixture.hpp"
#include <PrintBedDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include <SlicingConfigDB.hpp>
#include <TransactionManager.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
int fail(const char* message) {
    std::cerr << message << std::endl;
    return 1;
}

int checkPlateLock() {
    auto* document = DocumentManager::instance();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    const auto bed = trans::TransDB::create<PrintBedDB>();
    const auto peer = trans::TransDB::create<PrintBedDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    peer->setTemplateDBId(definition->getDBInstanceID());
    auto& record = static_cast<AutoRegisterDB&>(*bed);
    auto legacy = record.serialize();
    if (bed->getLocked() || bed->lockedForRendering() || legacy.remove("Locked") != 1 ||
        definition->hasProperty(PrintBedDB::PROP_Locked()))
        return fail("Locked must default to false and be stored on each real bed");

    {
        TransactionGuard edit("Rollback dynamic lock write");
        if (!bed->setPropertyAny(PrintBedDB::PROP_Locked(), true) ||
            !bed->getLocked() || !bed->lockedForRendering())
            return fail("Generic property write did not publish Locked");
        edit.rollback();
        document->flushPendingChanges();
    }
    if (bed->getLocked() || bed->lockedForRendering())
        return fail("Rollback did not restore both lock values");
    try {
        bed->setPropertyAny(PrintBedDB::PROP_Locked(), 1);
        return fail("Locked accepted a non-boolean value");
    } catch (const std::bad_any_cast&) {
        if (bed->getLocked() || bed->lockedForRendering()) return fail("Invalid write mutated Locked");
    }

    if (!record.deserialize({{"Locked", true}}) || !bed->getLocked() || !bed->lockedForRendering() ||
        !record.serialize().value("Locked").toBool())
        return fail("Deserialization did not restore both lock values");
    const auto clone = std::dynamic_pointer_cast<PrintBedDB>(bed->clone());
    if (!clone || !clone->getLocked() || !clone->lockedForRendering() ||
        peer->getLocked() || !static_cast<AutoRegisterDB&>(*peer).deserialize(legacy) || peer->lockedForRendering())
        return fail("Clone or legacy load did not preserve per-bed lock semantics");
    std::cout << "Locked default, serialization, generic writes, invalid type, rollback, clone and isolation passed\n";
    return 0;
}

int checkPlateName() {
    auto* document = DocumentManager::instance();
    const auto bed = trans::TransDB::create<PrintBedDB>();
    auto& record = static_cast<AutoRegisterDB&>(*bed);
    const auto nameIs = [&](const std::string& expected) {
        const auto snapshot = bed->plateNameForRendering();
        return snapshot && *snapshot == expected && bed->getPlateName() == expected;
    };
    auto legacy = record.serialize();
    if (!nameIs({}) || record.getDisplayName() != "Object_" + bed->getDBInstanceID().toString() ||
        !legacy.contains("displayName") || legacy.contains("PlateName"))
        return fail("Unnamed plate did not retain the legacy archive key and display fallback");
    if (!record.deserialize({{"PlateName", "internal"}, {"displayName", " raw "}, {"Locked", true}}) ||
        !nameIs(" raw ") || !bed->lockedForRendering())
        return fail("The external key did not take precedence or interfered with Locked");
    {
        TransactionGuard edit("Rollback dynamic name write");
        if (!bed->setPropertyAny(PrintBedDB::PROP_PlateName(), std::string("dynamic")) || !nameIs("dynamic"))
            return fail("Generic name write did not publish the snapshot");
        edit.rollback();
        document->flushPendingChanges();
    }
    if (!nameIs(" raw ")) return fail("Rollback did not restore the stored name and snapshot");
    try {
        bed->setPropertyAny(PrintBedDB::PROP_PlateName(), true);
        return fail("PlateName accepted a non-string value");
    } catch (const std::bad_any_cast&) {
        if (!nameIs(" raw ")) return fail("Invalid name write changed the stored name");
    }
    if (!record.deserialize({{"PlateName", "internal"}}) || !nameIs("internal") ||
        record.serialize().value("displayName").toString() != "internal" || record.serialize().contains("PlateName"))
        return fail("Internal-only archive did not round-trip under the compatible key");
    const auto clone = std::dynamic_pointer_cast<PrintBedDB>(bed->clone());
    const auto unlabelled = trans::TransDB::create<PrintBedDB>();
    legacy.remove("displayName");
    if (!clone || clone->getPlateName() != "internal" || !clone->getLocked() ||
        !static_cast<AutoRegisterDB&>(*unlabelled).deserialize(legacy) || !unlabelled->getPlateName().empty() ||
        !record.deserialize({{"displayName", ""}}) || !nameIs({}))
        return fail("Clone, missing-name archive, or empty-name archive changed name semantics");
    std::cout << "PlateName stored value and projection passed generic write, rollback, legacy migration and clone\n";
    return 0;
}
}

int main(int argc, char** argv) {
    auto* document = DocumentManager::instance();
    auto& chain = ChainUpdateSystem::instance();
    auto& registry = DBRelationRegistry::instance();
    registry.clear();
    chain.clear();
    TransactionManager::instance().clear();
    GPlatform::DBRelations::registerModule();
    if (argc == 2 && std::string_view(argv[1]) == "--plate-lock-only") return checkPlateLock();
    if (argc == 2 && std::string_view(argv[1]) == "--plate-name-only") return checkPlateName();

    auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    auto bed = trans::TransDB::create<PrintBedDB>();
    const auto modelGraph = createTestModelGraph();
    auto mesh = modelGraph.instance;
    if (!document || !definition || !bed || !mesh) {
        return fail("failed to create print bed relation fixture");
    }

    const auto material = bed->getMaterial();
    if (!material ||
        material->getDiffuseColor() != Vector3(PrintBedViewDefaults::BED_COLOR_R,
                                               PrintBedViewDefaults::BED_COLOR_G,
                                               PrintBedViewDefaults::BED_COLOR_B) ||
        material->getAmbient() != 1.0f || material->getDiffuse() != 0.0f) {
        return fail("new print bed did not initialize its owned material");
    }

    definition->setModelId("guider-3-ultra");
    definition->setVariantId("0.4");
    definition->setWidth(300.0f);
    definition->setHeight(330.0f);
    definition->setPrintHeight(600.0f);
    definition->setOrigin(Vector3(-150.0f, -165.0f, 0.0f));

    int templateProjectionChanges = 0;
    int toolRegionChanges = 0;
    const auto listener = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.id == bed->getDBInstanceID() &&
                change.propertyName == "Width") {
                ++templateProjectionChanges;
            }
            if (change.id == bed->getDBInstanceID() &&
                change.propertyName == PrintBedTemplateDB::ToolOnlyRegionsProperty) {
                ++toolRegionChanges;
            }
        });

    bed->setTemplateDBId(definition->getDBInstanceID());
    mesh->setParentPrintBedDBId(bed->getDBInstanceID());

    if (bed->getTemplateDB() != definition ||
        std::fabs(bed->getWidth() - 300.0f) > 0.001f ||
        std::fabs(bed->getHeight() - 330.0f) > 0.001f) {
        return fail("real print bed did not resolve its template definition");
    }
    PrintBedToolRegions testRegions;
    testRegions[0].push_back({{{0, 0}, {20, 0}, {20, 20}, {0, 20}},
                              {{5, 5}, {5, 10}, {10, 10}, {10, 5}}});
    definition->setToolOnlyRegions(testRegions);
    definition->setToolOnlyRegions(testRegions);
    document->flushPendingChanges();
    if (!(bed->getTemplateDB()->getToolOnlyRegions() == testRegions) || toolRegionChanges != 1) {
        return fail("changing a tool contour did not invalidate its print bed once");
    }
    definition->setToolOnlyRegions({});
    document->flushPendingChanges();
    if (!bed->getTemplateDB()->getToolOnlyRegions()[0].empty() || toolRegionChanges != 2) {
        return fail("clearing tool contours did not invalidate their print bed");
    }
    if (document->getOwner(bed->getDBInstanceID()).isValid()) {
        return fail("template incorrectly owns the real print bed instance");
    }
    if (document->getOwner(mesh->getDBInstanceID()) !=
        modelGraph.object->getDBInstanceID()) {
        return fail("model instance lost its object owner");
    }
    if (mesh->getParentPrintBedDBId() != bed->getDBInstanceID()) {
        return fail("model did not retain its parent print bed DBID");
    }
    const auto bedEdges = document->getDependencyRelationEdges();
    if (std::any_of(bedEdges.begin(), bedEdges.end(), [&](const auto& edge) {
            return edge.sourceId == bed->getDBInstanceID() &&
                edge.targetId == mesh->getDBInstanceID();
        })) {
        return fail("print bed created a no-op dependency to its model");
    }

    mesh->setPosition(Vector3(200.0f, 0.0f, 0.0f));
    if (!bed->isWallCollisionSet(1)) {
        return fail("model transform did not update its print bed collision state");
    }
    mesh->setPosition(Vector3(0.0f, 0.0f, 0.0f));
    if (bed->getCollisionEffectsEnabled()) {
        return fail("returning a model inside the bed did not clear collision state");
    }

    // Non-printing volumes may extend outside the model or below the bed.
    // They remain part of selection bounds, but must not turn the bed red.
    auto modifier = createTestBoxModel({0, 0, -5}, {400, 400, 10});
    modifier.part->setRole(static_cast<int>(ModelPartRole::ParameterModifier));
    if (!document->detachOwnedChild(modifier.part->getDBInstanceID()) ||
        !document->attachOwnedChild(modelGraph.object->getDBInstanceID(),
            modifier.part->getDBInstanceID(), ModelPartDB::kObjectRelation)) {
        return fail("cannot attach an oversized modifier to the printable model");
    }
    for (const auto role : {ModelPartRole::ParameterModifier,
                           ModelPartRole::NegativeVolume,
                           ModelPartRole::SupportEnforcer,
                           ModelPartRole::SupportBlocker}) {
        modifier.part->setRole(static_cast<int>(role));
        document->flushPendingChanges();
        if (bed->getCollisionEffectsEnabled()) {
            return fail("non-printing volume incorrectly collides with the build volume");
        }
    }
    if (mesh->worldBounds().min.z >= 0) {
        return fail("collision filtering changed the model's selection bounds");
    }
    modifier.part->setRole(static_cast<int>(ModelPartRole::Model));
    document->flushPendingChanges();
    if (!(bed->getCollisionMask() & PrintBedDB::CollisionBottom) ||
        !(bed->getCollisionMask() & PrintBedDB::CollisionRight)) {
        return fail("out-of-volume model part did not set the collision mask");
    }
    modifier.part->setRole(static_cast<int>(ModelPartRole::ParameterModifier));
    document->flushPendingChanges();
    if (bed->getCollisionEffectsEnabled()) {
        return fail("changing a part back to modifier did not clear collision state");
    }
    mesh->setPosition({0, 0, -1});
    document->flushPendingChanges();
    if (!(bed->getCollisionMask() & PrintBedDB::CollisionBottom)) {
        return fail("actual model below the bed was not detected");
    }
    mesh->setPosition({0, 0, 0});
    document->flushPendingChanges();

    definition->setWidth(305.0f);
    if (std::fabs(bed->getWidth() - 305.0f) > 0.001f ||
        templateProjectionChanges == 0) {
        return fail("template update did not invalidate the real bed projection");
    }

    const auto serializedBed = std::static_pointer_cast<AutoRegisterDB>(bed)->serialize();
    const auto serializedMesh = std::static_pointer_cast<AutoRegisterDB>(mesh)->serialize();
    if (!serializedBed.contains("TemplateDBId") ||
        serializedBed.value("TemplateDBId").toULongLong() !=
            definition->getDBInstanceID().getValue()) {
        return fail("template relation was not serialized on the real bed");
    }
    if (!serializedMesh.contains("ParentPrintBedDBId") ||
        serializedMesh.value("ParentPrintBedDBId").toULongLong() !=
            bed->getDBInstanceID().getValue()) {
        return fail("real bed relation was not serialized on the model");
    }

    const auto bedClone = std::dynamic_pointer_cast<PrintBedDB>(bed->clone());
    const auto meshClone = std::dynamic_pointer_cast<ModelInstanceDB>(mesh->clone());
    if (!bedClone || bedClone->getTemplateDBId().isValid() ||
        !meshClone || meshClone->getParentPrintBedDBId().isValid()) {
        return fail("node clone retained relation ids before remapping");
    }

    document->removeChangeListener(listener);

    auto config = GPlatform::SlicingConfigDB::createDefault();
    auto secondBed = trans::TransDB::create<PrintBedDB>();
    if (!config || !secondBed) return fail("failed to create active plate fixture");
    secondBed->setTemplateDBId(definition->getDBInstanceID());
    if (bed->hasInactiveAppearance(DBInstanceID{}) || secondBed->hasInactiveAppearance(DBInstanceID{}))
        return fail("missing active plate changed normal bed appearance");
    config->setActivePrintBedDBId(bed->getDBInstanceID());
    if (bed->hasInactiveAppearance(config->getActivePrintBedDBId()) ||
        !secondBed->hasInactiveAppearance(config->getActivePrintBedDBId()))
        return fail("initial active plate appearance did not distinguish the two instances");
    const auto secondBedBeforeSwitch = std::static_pointer_cast<AutoRegisterDB>(secondBed)->serialize();
    std::vector<DBInstanceID> appearanceUpdates;
    const auto appearanceListener = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.propertyName == PrintBedDB::kActivePlateAppearance)
                appearanceUpdates.push_back(change.id);
        });
    config->setActivePrintBedDBId(secondBed->getDBInstanceID());
    document->removeChangeListener(appearanceListener);
    std::sort(appearanceUpdates.begin(), appearanceUpdates.end());
    if (appearanceUpdates != std::vector{bed->getDBInstanceID(), secondBed->getDBInstanceID()}) {
        return fail("switching plates did not invalidate exactly the old and new bed appearances");
    }
    if (!bed->hasInactiveAppearance(config->getActivePrintBedDBId()) ||
        secondBed->hasInactiveAppearance(config->getActivePrintBedDBId()) ||
        std::static_pointer_cast<AutoRegisterDB>(bed)->serialize() != serializedBed ||
        std::static_pointer_cast<AutoRegisterDB>(secondBed)->serialize() != secondBedBeforeSwitch) {
        return fail("switching plates did not derive appearance independently of serialized beds");
    }
    {
        TransactionGuard deletion("Remove active print plate");
        if (!document->unregisterDBInstance(secondBed->getDBInstanceID()))
            return fail("failed to remove active print plate");
    }
    document->flushPendingChanges();
    if (config->getActivePrintBedDBId() != bed->getDBInstanceID()) {
        return fail("removing the active plate did not activate the remaining usable bed");
    }
    return checkPlateLock();
}
