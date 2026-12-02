#include "PrintBedRelations.hpp"
#include "DBRelationsRegistration.hpp"

#include <DBRelationRegistry.hpp>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <PrintBedCollisionDetector.hpp>
#include <PrintBedDB.hpp>
#include <SlicingConfigDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include "DBRelationMacros.hpp"
#include <TransactionManager.hpp>
#include <cstdint>

namespace GPlatform::DBRelations::PrintBedRelations {
namespace {

constexpr const char* TemplateProjectionRule = "PrintBedTemplateProjection";
void updateCollisionMask(const std::shared_ptr<PrintBedDB>& bed) {
    auto* document = DocumentManager::instance();
    if (!document || !bed) return;

    const auto volume = PrintBedCollisionDetector::buildVolume(*bed);
    std::uint32_t mask = PrintBedDB::CollisionNone;
    for (const auto& object : document->getDBInstancesByType(
             TypeID::MODEL_INSTANCE_DB)) {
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
             TypeID::PRINT_BED_DB)) {
        updateCollisionMask(std::dynamic_pointer_cast<PrintBedDB>(object));
    }
}

void observeOwnedModelPlacement(DocumentManager* document) {
    static DocumentManager::ListenerID listenerId = 0;
    if (!document || listenerId != 0) return;

    listenerId = document->addChangeListener(
        [](const DocumentManager::ChangeNotification& change) {
            if (change.dbType == TypeID::PRINT_BED_DB) {
                if (change.changeType == ChangeType::OBJECT_DELETED) {
                    auto* current = DocumentManager::instance();
                    const auto configs = current->getDBInstancesByType(TypeID::SLICING_CONFIG_DB);
                    const auto config = configs.empty() ? nullptr :
                        std::dynamic_pointer_cast<GPlatform::SlicingConfigDB>(configs.front());
                    if (!config || config->getActivePrintBedDBId().isValid()) return;
                    DBInstanceID replacement;
                    for (const auto& entry : current->getDBInstancesByType(TypeID::PRINT_BED_DB)) {
                        const auto bed = std::dynamic_pointer_cast<PrintBedDB>(entry);
                        if (bed && bed->getTemplateDBId().isValid() &&
                            (!replacement.isValid() || bed->getDBInstanceID() < replacement)) {
                            replacement = bed->getDBInstanceID();
                        }
                    }
                    if (replacement.isValid()) {
                        DerivedUpdateGuard guard;
                        config->setActivePrintBedDBId(replacement);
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
        TypeID::PRINT_BED_DB,
        "TemplateDBId",
        TypeID::PRINT_BED_TEMPLATE_DB,
        TemplateRelation);

    auto& registry = DBRelationRegistry::instance();
    registry.registerDependency(
        TypeID::PRINT_BED_TEMPLATE_DB,
        TypeID::PRINT_BED_DB,
        TemplateRelation,
        TemplateProjectionRule,
        WATCH_PROPS(),
        invalidateBedProjection,
        initializeBedProjection);

    registry.registerDependency(
        TypeID::PRINT_BED_DB, TypeID::SLICING_CONFIG_DB,
        "project.activePrintBed", "active-print-bed-reference", {},
        [](DBRelationUpdateContext&) {},
        [](DBRelationAttachContext& context) {
            const auto config = context.targetAs<GPlatform::SlicingConfigDB>();
            if (config && !config->getActivePrintBedDBId().isValid())
                config->setActivePrintBedDBId(context.sourceId);
            if (const auto bed = context.sourceAs<PrintBedDB>())
                DocumentManager::instance()->notifyChange(
                    bed.get(), ChangeType::PROPERTY_CHANGED, PrintBedDB::kActivePlateAppearance);
        },
        [](DBRelationDetachContext& context) {
            const auto config = context.targetAs<GPlatform::SlicingConfigDB>();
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
        TypeID::SLICING_CONFIG_DB, "ActivePrintBedDBId",
        TypeID::PRINT_BED_DB, "project.activePrintBed");
    observeOwnedModelPlacement(document);
}

} // namespace GPlatform::DBRelations::PrintBedRelations

REGISTER_DB_RELATIONS(GPlatform::DBRelations::PrintBedRelations::registerRelations())
