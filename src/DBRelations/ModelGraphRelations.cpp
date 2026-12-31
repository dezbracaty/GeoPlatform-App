#include "DBRelationsRegistration.hpp"
#include <AppDBTypes.hpp>

#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelPartDB.hpp>

namespace {

void invalidateDependencyTarget(DBRelationUpdateContext& context) {
    if (auto* document = DocumentManager::instance()) {
        if (const auto target = document->getDBInstance(context.targetId)) {
            document->notifyPropertyChanged(
                target.get(),
                context.relationName);
        }
    }
}

void invalidateAttachedDependencyTarget(DBRelationAttachContext& context) {
    if (auto* document = DocumentManager::instance()) {
        if (const auto target = document->getDBInstance(context.targetId)) {
            document->notifyPropertyChanged(
                target.get(),
                context.relationName);
        }
    }
}

void invalidateDetachedDependencyTarget(DBRelationDetachContext& context) {
    if (auto* document = DocumentManager::instance()) {
        if (const auto target = document->getDBInstance(context.targetId)) {
            document->notifyPropertyChanged(
                target.get(),
                context.relationName);
        }
    }
}

void registerModelGraphRelations() {
    using GeoPlatform::Document::DBOwnershipChangePropagation;
    auto* document = DocumentManager::instance();
    if (!document) return;
    document->registerOwnershipRelation(
        AppDBTypes::MODEL_OBJECT_DB, AppDBTypes::MODEL_PART_DB,
        ModelPartDB::kObjectRelation, true,
        DBRelationDeletePolicy::CascadeDelete, DBOwnershipChangePropagation::ChildToParent);
    document->registerOwnershipRelation(
        AppDBTypes::MODEL_OBJECT_DB, AppDBTypes::MODEL_INSTANCE_DB,
        ModelInstanceDB::kObjectRelation, true,
        DBRelationDeletePolicy::CascadeDelete, DBOwnershipChangePropagation::ParentToChild);
    document->registerOwnershipRelation(
        AppDBTypes::MODEL_PART_DB, AppDBTypes::MODEL_GEOMETRY_DB,
        ModelPartDB::kGeometryRelation, false,
        DBRelationDeletePolicy::CascadeDelete, DBOwnershipChangePropagation::ChildToParent);
    document->registerOwnershipRelation(
        AppDBTypes::MODEL_PART_DB, AppDBTypes::MATERIAL_DB,
        ModelPartDB::kMaterialRelation, false,
        DBRelationDeletePolicy::CascadeDelete, DBOwnershipChangePropagation::ChildToParent);
    document->registerOwnershipRelation(
        AppDBTypes::MODEL_PART_DB, AppDBTypes::MODEL_SURFACE_COLOR_DB,
        ModelPartDB::kSurfaceColorsRelation, false,
        DBRelationDeletePolicy::CascadeDelete, DBOwnershipChangePropagation::ChildToParent);

    // SlicingConfig is shared reference data rather than an owned child. The
    // Instance stores the single reference ID; the live dependency is derived
    // from that field and projects palette changes back onto the Instance.
    document->registerDependencyRule(
        AppDBTypes::SLICING_CONFIG_DB, AppDBTypes::MODEL_INSTANCE_DB,
        ModelInstanceDB::kSlicingConfigRelation,
        "slicing-config-invalidates-instance", {},
        invalidateDependencyTarget,
        invalidateAttachedDependencyTarget,
        invalidateDetachedDependencyTarget);
    document->registerDependencyReference(
        AppDBTypes::MODEL_INSTANCE_DB, "SlicingConfigDBId",
        AppDBTypes::SLICING_CONFIG_DB,
        ModelInstanceDB::kSlicingConfigRelation);
}

} // namespace

REGISTER_DB_RELATIONS(registerModelGraphRelations())
