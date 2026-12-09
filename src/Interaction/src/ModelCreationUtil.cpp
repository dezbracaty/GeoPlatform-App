#include "ModelCreationUtil.hpp"

#include <DocumentManager.hpp>
#include <MaterialDB.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPositionUtil.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <PrintBedTemplateDB.hpp>
#include <TransactionManager.hpp>
#include <SlicingConfigDB.hpp>
#include <algorithm>
#include <QColor>
#include <QPainterPath>
#include <QCoreApplication>

#include <cmath>
#include <exception>

namespace {
Vector3 calculatePosition(
    const Vector3& modelSize, const std::shared_ptr<PrintBedDB>& bed) {
    const Vector3 center = PrintBedPlacementUtil::plateToScene(*bed, bed->getCenter());
    Vector3 position(center.x, center.y, PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).z);
    if (modelSize.x > bed->getWidth() || modelSize.y > bed->getHeight())
        return position;

    std::vector<ModelPositionUtil::ExistingObject> existing;
    for (const auto& object : DocumentManager::instance()->getDBInstancesByType(
             TypeID::MODEL_INSTANCE_DB)) {
        const auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(object);
        if (!instance || instance->getParentPrintBedDBId() != bed->getDBInstanceID())
            continue;
        const auto bounds = instance->worldBounds();
        if (!bounds.valid) continue;
        const Vector3 size = bounds.max - bounds.min;
        if (size.x <= 0.01f || size.y <= 0.01f || size.z <= 0.01f) continue;
        existing.push_back({(bounds.min + bounds.max) * 0.5f, size});
    }
    position = ModelPositionUtil::findAvailablePosition(
        modelSize, existing,
        ModelPositionUtil::PlacementArea{bed->getWidth(), bed->getHeight(), center},
        10.0f);
    position.z = PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).z;
    return position;
}

bool finite(const Vector3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}
}

std::shared_ptr<PrintBedDB> ModelCreationUtil::resolvePrintBed(const QVariant& requestedId) {
    auto* document = DocumentManager::instance();
    if (!document) return {};
    const auto usable = [](const std::shared_ptr<PrintBedDB>& bed) {
        return bed && bed->getTemplateDBId().isValid() &&
            bed->getWidth() > 0.0f && bed->getHeight() > 0.0f;
    };
    if (requestedId.isValid()) {
        auto bed = document->getDB<PrintBedDB>(DBInstanceID(requestedId.toULongLong()));
        return usable(bed) ? bed : nullptr;
    }
    const auto config = document->getDB<GPlatform::SlicingConfigDB>(activeSlicingConfigId());
    if (config && config->getActivePrintBedDBId().isValid()) {
        const auto bed = document->getDB<PrintBedDB>(config->getActivePrintBedDBId());
        if (usable(bed)) return bed;
        return {};
    }
    for (const auto& bed : PrintBedPlacementUtil::physicalOrder(*document)) {
        if (usable(bed)) return bed;
    }
    return {};
}

DBInstanceID ModelCreationUtil::activeSlicingConfigId() {
    auto* document = DocumentManager::instance();
    if (!document) return DBInstanceID();
    const auto configs = document->getDBInstancesByType(TypeID::SLICING_CONFIG_DB);
    return configs.empty() ? DBInstanceID{} : configs.front()->getDBInstanceID();
}

ModelCreationUtil::ImportPlacement ModelCreationUtil::evaluateImportPlacement(
    const Vector3& minimum, const Vector3& maximum, const QVariantMap& params) {
    ImportPlacement result;
    try {
        const auto bed = resolvePrintBed(params.value("printBedId"));
        const auto size = maximum - minimum;
        if (!bed || !finite(minimum) || !finite(maximum) || !finite(size) ||
            size.x <= 0 || size.y <= 0 || size.z < 0 ||
            !std::isfinite(bed->getPrintHeight()) || bed->getPrintHeight() <= 0)
            throw std::invalid_argument("No valid model bounds or printable volume is available.");
        const auto polygon = bed->getPrintableArea();
        if (polygon.size() < 3) throw std::invalid_argument("The print bed has no usable printable outline.");
        QPainterPath area;
        QVariantList outline;
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            const auto& p = polygon[i];
            if (!std::isfinite(p.x) || !std::isfinite(p.y))
                throw std::invalid_argument("The printable outline is not finite.");
            if (i == 0) area.moveTo(p.x, p.y); else area.lineTo(p.x, p.y);
            outline.push_back(QVariantList{p.x, p.y});
        }
        area.closeSubpath();
        const auto envelope = area.boundingRect();
        if (envelope.width() <= 0 || envelope.height() <= 0 || area.isEmpty())
            throw std::invalid_argument("The printable outline is empty.");
        const auto center = PrintBedPlacementUtil::plateToScene(*bed, bed->getCenter());
        const auto origin = PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin());
        const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
        if (!finite(center) || !finite(origin)) throw std::invalid_argument("The print bed origin is not finite.");
        const auto transformFor = [&](float factor) {
            Transform transform;
            transform.setScale({factor, factor, factor});
            transform.setPosition({center.x - (minimum.x * .5f + maximum.x * .5f) * factor,
                                   center.y - (minimum.y * .5f + maximum.y * .5f) * factor,
                                   origin.z - minimum.z * factor});
            return transform;
        };
        // Test the actual float instance transform, including the bed's scene
        // offset. A bounding rectangle contained by the complete polygon is a
        // conservative placement guarantee even for concave/round outlines.
        const auto fits = [&](float factor) {
            if (!std::isfinite(factor) || factor <= 0 || factor > 1) return false;
            const auto transform = transformFor(factor);
            if (!transform.getMatrix().allFinite()) return false;
            const auto position = transform.getPosition();
            const Vector3 low = minimum * factor + position - offset;
            const Vector3 high = maximum * factor + position - offset;
            if (!finite(low) || !finite(high) || low.z < bed->getOrigin().z - .0001f ||
                high.z > bed->getOrigin().z + bed->getPrintHeight()) return false;
            QPainterPath rectangle;
            rectangle.addRect(QRectF(QPointF(low.x, low.y), QPointF(high.x, high.y)));
            return rectangle.subtracted(area).isEmpty();
        };
        result.originalSize = result.fittedSize = size;
        result.platformSize = {float(envelope.width()), float(envelope.height()), bed->getPrintHeight()};
        result.platform = QString::fromStdString(bed->getPlateName());
        if (result.platform.isEmpty()) {
            const auto beds = PrintBedPlacementUtil::physicalOrder(*DocumentManager::instance());
            const auto index = std::find(beds.begin(), beds.end(), bed) - beds.begin();
            result.platform = QCoreApplication::translate("UnifiedModelImportHandler", "Print bed %1").arg(index + 1);
        }
        const auto definition = bed->getTemplateDB();
        if (!definition) throw std::invalid_argument("The print bed template is no longer available.");
        result.printBedTemplate = definition;
        const auto machine = definition->getPrinterModel();
        if (!machine.empty()) result.platform += QStringLiteral(" — ") + QString::fromStdString(machine);
        result.printBedId = bed->getDBInstanceID();
        result.printBed = bed;
        result.originalTransform = transformFor(1.0f);
        if (!result.originalTransform.getMatrix().allFinite())
            throw std::invalid_argument("The original model placement is not finite.");
        QVariantList matrix;
        const auto bedMatrix = bed->getTransformMatrix();
        for (int row = 0; row < 4; ++row)
            for (int column = 0; column < 4; ++column) matrix.push_back(bedMatrix(row, column));
        const auto bedOrigin = bed->getOrigin();
        auto* document = DocumentManager::instance();
        const auto config = document->getDB<GPlatform::SlicingConfigDB>(activeSlicingConfigId());
        result.targetSnapshot = {
            {"bed", QVariant::fromValue(bed->getDBInstanceID().getValue())},
            {"template", QVariant::fromValue(bed->getTemplateDBId().getValue())},
            {"config", QVariant::fromValue(activeSlicingConfigId().getValue())},
            {"activeBed", QVariant::fromValue(config ? config->getActivePrintBedDBId().getValue() : 0)},
            {"width", bed->getWidth()}, {"height", bed->getHeight()}, {"printHeight", bed->getPrintHeight()},
            {"origin", QVariantList{bedOrigin.x, bedOrigin.y, bedOrigin.z}}, {"outline", outline},
            {"matrix", matrix}, {"machine", QString::fromStdString(machine)},
            {"modelId", QString::fromStdString(definition->getModelId())},
            {"variantId", QString::fromStdString(definition->getVariantId())}};
        result.oversized = !fits(1.0f);
        if (result.oversized) {
            if (size.x > result.platformSize.x) result.exceededAxes.push_back("X");
            if (size.y > result.platformSize.y) result.exceededAxes.push_back("Y");
            if (size.z > result.platformSize.z) result.exceededAxes.push_back("Z");
            if (result.exceededAxes.isEmpty() ||
                (!result.exceededAxes.contains("X") && !result.exceededAxes.contains("Y"))) {
                const auto plateCenter = PrintBedPlacementUtil::sceneToPlate(*bed, center);
                QPainterPath xy;
                xy.addRect(plateCenter.x-size.x*.5, plateCenter.y-size.y*.5, size.x, size.y);
                if (!xy.subtracted(area).isEmpty()) result.exceededAxes.push_back("XY outline");
            }
            // Nested centered rectangles permit a conservative binary search.
            // If the center lies outside the printable outline no fit is offered.
            const auto plateCenter = PrintBedPlacementUtil::sceneToPlate(*bed, center);
            if (area.contains(QPointF(plateCenter.x, plateCenter.y))) {
                float low = 0, high = 1;
                for (int i = 0; i < 48; ++i) {
                    const float middle = (low + high) * .5f;
                    if (fits(middle)) low = middle; else high = middle;
                }
                const float factor = low * .9999f;
                if (factor > 0 && factor < 1 && fits(factor)) {
                    result.canFit = true;
                    result.factor = factor;
                    result.fittedSize = size * factor;
                    result.fittedTransform = transformFor(factor);
                }
            }
        }
        result.valid = true;
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
    }
    return result;
}

bool ModelCreationUtil::isImportPlacementCurrent(const ImportPlacement& placement,
    const Vector3& minimum, const Vector3& maximum, const QVariantMap& params) {
    const auto current = evaluateImportPlacement(minimum, maximum, params);
    return placement.valid && current.valid && placement.printBed.lock() &&
        placement.printBed.lock() == current.printBed.lock() &&
        placement.printBedTemplate.lock() == current.printBedTemplate.lock() &&
        placement.targetSnapshot == current.targetSnapshot &&
        placement.originalSize == current.originalSize &&
        placement.canFit == current.canFit && placement.factor == current.factor;
}

ModelGraphUtil::CreateResult ModelCreationUtil::createCadModel(
    const StepModelReadResult& model, ModelGraphUtil::ObjectCreateInfo object,
    const QVariantMap& params, const ImportPlacement* confirmedPlacement, bool fit) {
    ModelGraphUtil::CreateResult result;
    const auto bed = resolvePrintBed(params.value("printBedId"));
    if (!bed || !model.error.isEmpty() || model.parts.empty()) {
        result.error = "No usable CAD model or print bed is available";
        return result;
    }
    const auto placement = evaluateImportPlacement(model.minimum, model.maximum, params);
    if (!placement.valid || (placement.oversized && !confirmedPlacement) ||
        (confirmedPlacement && !isImportPlacementCurrent(*confirmedPlacement, model.minimum, model.maximum, params)) ||
        (fit && !placement.canFit)) {
        result.error = "The import target changed or requires size confirmation. Import again to recheck the printable volume.";
        return result;
    }
    const auto transform = fit ? placement.fittedTransform : placement.originalTransform;
    std::vector<ModelGraphUtil::PartCreateInfo> parts;
    parts.reserve(model.parts.size());
    for (const auto& part : model.parts) parts.push_back(part.model);
    object.printableDefault = false;
    TransactionGuard transaction("Import CAD Model");
    try {
        result = ModelGraphUtil::createObject(std::move(object), std::move(parts),
            ModelGraphUtil::InstanceCreateInfo{transform, bed->getDBInstanceID(), false, 0, activeSlicingConfigId()});
        if (!result || !result.instance) {
            transaction.rollback();
            return result;
        }
        for (std::size_t i = 0; i < result.parts.size(); ++i) {
            if (model.parts[i].color) {
                if (auto material = result.parts[i]->getMaterial()) {
                    material->setColor(*model.parts[i].color);
                    material->setDiffuseColor(*model.parts[i].color);
                }
            }
        }
        transaction.commit();
        return result;
    } catch (const std::exception& error) {
        transaction.rollback();
        result = {};
        result.error = error.what();
        return result;
    } catch (...) {
        transaction.rollback();
        result = {};
        result.error = "Failed to publish CAD model";
        return result;
    }
}

ModelGraphUtil::CreateResult ModelCreationUtil::createModel(
    const ModelLoaderUtil::LoadResult& mesh,
    ModelGraphUtil::ObjectCreateInfo object,
    const QVariantMap& params,
    std::shared_ptr<const GlbAssetData> sourceAsset) {
    const auto failure = [](const std::string& message) {
        ModelGraphUtil::CreateResult result;
        result.error = message;
        return result;
    };
    if (!mesh.success || mesh.triangles.empty())
        return failure("No usable mesh was produced");
    const auto bed = resolvePrintBed(params.value("printBedId"));
    if (!bed) return failure("No usable print bed is available");

    const bool explicitPosition = params.contains("x") || params.contains("y") ||
        params.contains("z") || params.contains("position");
    Vector3 position;
    if (explicitPosition) {
        if (params.contains("position") && !params.value("position").canConvert<QVariantMap>())
            return failure("Model position must be an object containing coordinates");
        const auto values = params.contains("position")
            ? params.value("position").toMap() : params;
        float* coordinates[] = {&position.x, &position.y, &position.z};
        const char* keys[] = {"x", "y", "z"};
        for (int index = 0; index < 3; ++index) {
            bool ok = false;
            *coordinates[index] = values.value(keys[index], 0.0).toFloat(&ok);
            if (!ok) return failure("Model position must contain numeric coordinates");
        }
    } else {
        position = calculatePosition(mesh.boundingBoxMax - mesh.boundingBoxMin, bed);
        position.z -= mesh.boundingBoxMin.z;
    }
    if (!finite(position)) return failure("Unable to place the model on the print bed");

    Vector3 color(0.8f, 0.8f, 0.8f);
    if (params.contains("color")) {
        const auto value = params.value("color");
        if (value.typeId() == QMetaType::QString) {
            const QColor selected(value.toString());
            if (!selected.isValid()) return failure("Invalid model color");
            color = Vector3(selected.redF(), selected.greenF(), selected.blueF());
        } else if (value.canConvert<QVariantMap>()) {
            const auto components = value.toMap();
            float* channels[] = {&color.x, &color.y, &color.z};
            const char* keys[] = {"r", "g", "b"};
            for (int index = 0; index < 3; ++index) {
                bool ok = false;
                *channels[index] = components.value(keys[index], 0.8).toFloat(&ok);
                if (!ok) return failure("Model color must contain numeric components");
            }
        } else {
            return failure("Invalid model color");
        }
        if (!finite(color) || color.x < 0 || color.x > 1 ||
            color.y < 0 || color.y > 1 || color.z < 0 || color.z > 1)
            return failure("Model color components must be between zero and one");
    }

    TransactionGuard transaction("Create Model");
    try {
        Transform transform;
        transform.identity();
        transform.setPosition(position);
        auto graph = ModelGraphUtil::createSinglePartObject(
            std::move(object), mesh.triangles,
            ModelGraphUtil::InstanceCreateInfo{
                transform, bed->getDBInstanceID(), true, 0, activeSlicingConfigId()});
        if (!graph || !graph.instance || graph.parts.empty()) {
            transaction.rollback();
            return failure(graph.error.empty() ? "Failed to create model graph" : graph.error);
        }
        if (sourceAsset && !graph.object->publishGlbSourceAsset(std::move(sourceAsset))) {
            transaction.rollback();
            return failure("Failed to retain the GLB source appearance");
        }
        if (auto material = graph.parts.front()->getMaterial()) {
            material->setColor(color);
            material->setDiffuseColor(color);
        }
        graph.parts.front()->setFilamentBindingMode(
            static_cast<int>(ModelFilamentBindingMode::InheritProjectDefault));
        transaction.commit();
        return graph;
    } catch (const std::exception& error) {
        transaction.rollback();
        return failure(error.what());
    } catch (...) {
        transaction.rollback();
        return failure("Failed to create model graph");
    }
}
