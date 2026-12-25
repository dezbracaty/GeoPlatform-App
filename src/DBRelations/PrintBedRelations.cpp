#include "PrintBedRelations.hpp"
#include <AppDBTypes.hpp>
#include "DBRelationsRegistration.hpp"

#include <DBRelationRegistry.hpp>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <PrintBedCollisionDetector.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <SlicingConfigDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include "DBRelationMacros.hpp"
#include <TransactionManager.hpp>
#include <cstdint>

namespace GeoPlatform::DBRelations::PrintBedRelations {
namespace {

constexpr const char* TemplateProjectionRule = "PrintBedTemplateProjection";
void updateCollisionMask(const std::shared_ptr<PrintBedDB>& bed) {
    auto* document = DocumentManager::instance();
    if (!document || !bed) return;

    const auto volume = PrintBedCollisionDetector::buildVolume(*bed);
    std::uint32_t mask = PrintBedDB::CollisionNone;
    for (const auto& object : document->getDBInstancesByType(
             AppDBTypes::MODEL_INSTANCE_DB)) {
        const auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(object);
        if (!instance || instance->getParentPrintBedDBId() !=
                             bed->getDBInstanceID()) continue;
        mask |= PrintBedCollisionDetector::detect(
            *instance, instance->getTransform(), volume);
    }
    bed->setCollisionMask(mask);
}

void updateAllCollisionMasks(DocumentManager& document) {
    for (const auto& object : document.getDBInstancesByType(
             AppDBTypes::PRINT_BED_DB)) {
        updateCollisionMask(std::dynamic_pointer_cast<PrintBedDB>(object));
    }
}

void observeOwnedModelPlacement(DocumentManager* document) {
    static DocumentManager::ListenerID listenerId = 0;
    if (!document || listenerId != 0) return;

    listenerId = document->addChangeListener(
        [](const DocumentManager::ChangeNotification& change) {
            if (change.dbType == AppDBTypes::PRINT_BED_DB) {
                if (change.changeType == ChangeType::OBJECT_DELETED) {
                    auto* current = DocumentManager::instance();
                    const auto configs = current->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
                    const auto config = configs.empty() ? nullptr :
                        std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(configs.front());
                    if (!config || config->getActivePrintBedDBId().isValid()) return;
                    const auto beds = PrintBedPlacementUtil::physicalOrder(*current);
                    if (!beds.empty()) {
                        DerivedUpdateGuard guard;
                        config->setActivePrintBedDBId(beds.front()->getDBInstanceID());
                    }
                    return;
                }
                const bool relevantBedChange =
                    change.changeType == ChangeType::OBJECT_CREATED ||
                    (change.changeType == ChangeType::PROPERTY_CHANGED &&
                     (change.propertyName == "Width" ||
                      change.propertyName == "Height" ||
                      change.propertyName == "PrintHeight" ||
                      change.propertyName == "Origin" ||
                      change.propertyName == "TemplateDBId" ||
                      change.propertyName == "Transform"));
                if (relevantBedChange) {
                    auto* current = DocumentManager::instance();
                    updateCollisionMask(current
                        ? current->getDB<PrintBedDB>(change.id)
                        : nullptr);
                }
                return;
            }
            auto* currentDocument = DocumentManager::instance();
            if (!currentDocument) return;

            if (!isPrintableModelType(change.dbType)) return;
            const bool relevant =
                change.changeType == ChangeType::OBJECT_CREATED ||
                change.changeType == ChangeType::OBJECT_DELETED ||
                (change.changeType == ChangeType::PROPERTY_CHANGED &&
                 (change.propertyName == "Transform" ||
                  change.propertyName == "ParentPrintBedDBId" ||
                  change.propertyName == ModelInstanceDB::kObjectRelation));
            if (!relevant) return;

            if (change.changeType == ChangeType::OBJECT_DELETED ||
                change.propertyName == "ParentPrintBedDBId") {
                updateAllCollisionMasks(*currentDocument);
                return;
            }

            const auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(
                currentDocument->getDBInstance(change.id));
            const DBInstanceID bedId = instance
                ? instance->getParentPrintBedDBId()
                : DBInstanceID{};
            if (!bedId.isValid()) return;
            updateCollisionMask(std::dynamic_pointer_cast<PrintBedDB>(
                currentDocument->getDBInstance(bedId)));
        });
}

void invalidateBedProjection(DBRelationUpdateContext& context) {
    if (const auto bed = context.targetAs<PrintBedDB>()) {
        std::string propertyName = context.propertyName;
        if (propertyName == "Vendor") propertyName = "BedVendor";
        if (propertyName == "PrinterModel") propertyName = "BedPrinterModel";
        if (propertyName == "ModelId" || propertyName == "VariantId") {
            propertyName = "Template";
        }
        bed->notifyTemplateChanged(propertyName);
    }
}

void initializeBedProjection(DBRelationAttachContext& context) {
    if (const auto bed = context.targetAs<PrintBedDB>()) {
        bed->notifyTemplateChanged("TemplateDBId");
    }
}

} // namespace

void registerRelations() {
    auto* document = DocumentManager::instance();

    DBRelationRegistry::instance().registerDependencyReference(
        AppDBTypes::PRINT_BED_DB,
        "TemplateDBId",
        AppDBTypes::PRINT_BED_TEMPLATE_DB,
        TemplateRelation);

    auto& registry = DBRelationRegistry::instance();
    registry.registerDependency(
        AppDBTypes::PRINT_BED_TEMPLATE_DB,
        AppDBTypes::PRINT_BED_DB,
        TemplateRelation,
        TemplateProjectionRule,
        WATCH_PROPS(),
        invalidateBedProjection,
        initializeBedProjection);

    registry.registerDependency(
        AppDBTypes::PRINT_BED_DB, AppDBTypes::SLICING_CONFIG_DB,
        "project.activePrintBed", "active-print-bed-reference", {},
        [](DBRelationUpdateContext&) {},
        [](DBRelationAttachContext& context) {
            const auto config = context.targetAs<GeoPlatform::SlicingConfigDB>();
            if (config && !config->getActivePrintBedDBId().isValid())
                config->setActivePrintBedDBId(context.sourceId);
            if (const auto bed = context.sourceAs<PrintBedDB>())
                DocumentManager::instance()->notifyChange(
                    bed.get(), ChangeType::PROPERTY_CHANGED, PrintBedDB::kActivePlateAppearance);
        },
        [](DBRelationDetachContext& context) {
            const auto config = context.targetAs<GeoPlatform::SlicingConfigDB>();
            if (config && context.reason == DBRelationDetachReason::SourceDeleted &&
                config->getActivePrintBedDBId() == context.sourceId)
                config->setActivePrintBedDBId(DBInstanceID{});
            if (context.reason == DBRelationDetachReason::ExplicitDetach) {
                if (const auto bed = context.sourceAs<PrintBedDB>())
                    DocumentManager::instance()->notifyChange(
                        bed.get(), ChangeType::PROPERTY_CHANGED, PrintBedDB::kActivePlateAppearance);
            }
        });
    registry.registerDependencyReference(
        AppDBTypes::SLICING_CONFIG_DB, "ActivePrintBedDBId",
        AppDBTypes::PRINT_BED_DB, "project.activePrintBed");
    observeOwnedModelPlacement(document);
}

} // namespace GeoPlatform::DBRelations::PrintBedRelations

REGISTER_DB_RELATIONS(GeoPlatform::DBRelations::PrintBedRelations::registerRelations())
