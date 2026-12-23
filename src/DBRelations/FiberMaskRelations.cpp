#include "DBRelationsRegistration.hpp"
#include <AppDBTypes.hpp>
#include <DocumentManager.hpp>
#include <FiberMaskDB.hpp>

namespace {
void registerFiberMaskRelations() {
    auto* document = DocumentManager::instance();
    if (!document)
        return;
    document->registerOwnershipRelation(AppDBTypes::MODEL_INSTANCE_DB, AppDBTypes::FIBER_MASK_DB,
                                        FiberMaskDB::kOwnerRelation, true,
                                        DBRelationDeletePolicy::CascadeDelete);
}
} // namespace
REGISTER_DB_RELATIONS(registerFiberMaskRelations())
