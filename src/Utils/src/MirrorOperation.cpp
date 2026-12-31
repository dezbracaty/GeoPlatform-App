#include "MirrorOperation.hpp"
#include "transdb.h"
#include "Foundation/Log.h"
#include <DocumentManager.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <ModelGraphUtil.hpp>
#include <ModelGeometryDB.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPartDB.hpp>
#include <ModelSurfaceColorDB.hpp>

#include <vtkCell.h>
#include <vtkPolyData.h>
#include <vtkReverseSense.h>
#include <vtkSmartPointer.h>
#include <vtkTransform.h>
#include <vtkTransformPolyDataFilter.h>

#include <cstring>
#include <iomanip>
#include <sstream>

namespace {
std::string topologyFingerprint(vtkPolyData* polyData) {
    if (!polyData) return {};
    constexpr std::uint64_t kOffset = 1469598103934665603ull;
    constexpr std::uint64_t kPrime = 1099511628211ull;
    std::uint64_t hash = kOffset;
    const auto appendWord = [&hash](std::uint32_t word) {
        for (int byte = 0; byte < 4; ++byte) {
            hash ^= static_cast<std::uint8_t>(
                (word >> (byte * 8)) & 0xffu);
            hash *= kPrime;
        }
    };
    appendWord(static_cast<std::uint32_t>(polyData->GetNumberOfCells()));
    for (vtkIdType cellId = 0; cellId < polyData->GetNumberOfCells(); ++cellId) {
        vtkCell* cell = polyData->GetCell(cellId);
        if (!cell || cell->GetNumberOfPoints() != 3) return {};
        for (int corner = 0; corner < 3; ++corner) {
            double raw[3]{};
            polyData->GetPoint(cell->GetPointId(corner), raw);
            for (const double coordinate : raw) {
                const float value = static_cast<float>(coordinate);
                std::uint32_t bits = 0;
                static_assert(sizeof(bits) == sizeof(value));
                std::memcpy(&bits, &value, sizeof(bits));
                appendWord(bits);
            }
        }
    }
    std::ostringstream stream;
    stream << std::hex << std::setfill('0') << std::setw(16) << hash;
    return stream.str();
}

vtkSmartPointer<vtkPolyData> mirroredMesh(
    const ModelPartDB& part, MirrorOperation::MirrorAxis axis) {
    const auto source = part.geometry();
    if (!source || !source->isValid()) return {};
    const auto geometry = source->read();
    if (!geometry) return {};
    auto transform = vtkSmartPointer<vtkTransform>::New();
    switch (axis) {
        case MirrorOperation::MirrorAxis::X_AXIS:
            transform->Scale(-1.0, 1.0, 1.0);
            break;
        case MirrorOperation::MirrorAxis::Y_AXIS:
            transform->Scale(1.0, -1.0, 1.0);
            break;
        case MirrorOperation::MirrorAxis::Z_AXIS:
            transform->Scale(1.0, 1.0, -1.0);
            break;
    }
    auto transformed = vtkSmartPointer<vtkTransformPolyDataFilter>::New();
    transformed->SetTransform(transform);
    transformed->SetInputData(
        const_cast<vtkPolyData*>(&geometry.polyData()));
    auto reversed = vtkSmartPointer<vtkReverseSense>::New();
    reversed->SetInputConnection(transformed->GetOutputPort());
    reversed->ReverseCellsOn();
    reversed->ReverseNormalsOn();
    reversed->Update();
    auto output = vtkSmartPointer<vtkPolyData>::New();
    output->DeepCopy(reversed->GetOutput());
    return output;
}
}

void MirrorOperation::applyMirrorToActor(std::shared_ptr<ActorDB> actor, MirrorAxis axis) {
    LOG_DEBUG("MirrorOperation::applyMirrorToActor - Starting mirror operation");

    if (!actor) {
        LOG_WARN("MirrorOperation::applyMirrorToActor - Actor is null");
        return;
    }

    auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(actor);
    if (!instance) {
        LOG_WARN("MirrorOperation::applyMirrorToActor - Actor is not a ModelInstanceDB");
        return;
    }
    const auto sourceParts = instance->parts();
    auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Mirror Model Instance");
    if (!transaction) throw std::runtime_error("Document is unavailable for this edit");
    const auto unique = ModelGraphUtil::ensureUniqueObjectForInstance(
        instance->getDBInstanceID());
    if (!unique) {
        transaction->rollback();
        LOG_WARN("MirrorOperation::applyMirrorToActor - {}", unique.error);
        return;
    }
    std::vector<ModelGraphUtil::PartGeometryReplacement> replacements;
    std::vector<std::pair<DBInstanceID, std::string>> surfaceFingerprints;
    for (const auto& part : sourceParts) {
        auto mesh = part ? mirroredMesh(*part, axis) : nullptr;
        if (!part || !mesh) {
            transaction->rollback();
            LOG_WARN("MirrorOperation::applyMirrorToActor - Unable to mirror every part");
            return;
        }
        const DBInstanceID targetPartId = unique.mapPart(
            part->getDBInstanceID());
        const std::string fingerprint = topologyFingerprint(mesh);
        if (!targetPartId.isValid() || fingerprint.empty()) {
            transaction->rollback();
            LOG_WARN("MirrorOperation::applyMirrorToActor - Invalid mirrored topology");
            return;
        }
        surfaceFingerprints.emplace_back(targetPartId, fingerprint);
        replacements.push_back({targetPartId, std::move(mesh)});
    }
    std::string error;
    const bool mirrored = ModelGraphUtil::replaceInstancePartGeometries(
        instance->getDBInstanceID(), std::move(replacements), &error);
    if (!mirrored) {
        transaction->rollback();
        LOG_WARN("MirrorOperation::applyMirrorToActor - {}", error);
        return;
    }
    auto* document = DocumentManager::instance();
    for (const auto& [partId, fingerprint] : surfaceFingerprints) {
        const auto part = document
            ? document->getDB<ModelPartDB>(partId)
            : nullptr;
        const auto colors = part ? part->surfaceColors() : nullptr;
        if (!colors) continue;
        colors->setTopologyFingerprint(fingerprint);
        colors->setRevision(colors->getRevision() + 1);
    }
    transaction->commit();
    LOG_INFO("MirrorOperation::applyMirrorToActor - Mirrored {} part(s) for instance {}",
             instance->parts().size(), actor->getDBInstanceID().toString());
}

void MirrorOperation::applyMirrorToActors(const std::vector<std::shared_ptr<ActorDB>>& actors, MirrorAxis axis) {
    for (const auto& actor : actors) {
        applyMirrorToActor(actor, axis);
    }
    LOG_DEBUG("MirrorOperation::applyMirrorToActors - Applied mirror to {} actors", actors.size());
}

std::shared_ptr<ActorDB> MirrorOperation::createMirroredCopy(std::shared_ptr<ActorDB> actor, MirrorAxis axis) {
    if (!actor) {
        LOG_WARN("MirrorOperation::createMirroredCopy - Actor is null");
        return nullptr;
    }

    auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(actor);
    const auto object = instance ? instance->object() : nullptr;
    if (!instance || !object) {
        LOG_WARN("MirrorOperation::createMirroredCopy - Actor is not a valid ModelInstanceDB");
        return nullptr;
    }
    auto* document = DocumentManager::instance();
    if (!document) return nullptr;
    auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Create Mirrored Model Copy");
    if (!transaction) throw std::runtime_error("Document is unavailable for this edit");
    std::vector<ModelGraphUtil::PartCreateInfo> partInfos;
    for (const auto& part : instance->parts()) {
        auto mesh = part ? mirroredMesh(*part, axis) : nullptr;
        if (!part || !mesh) {
            transaction->rollback();
            return nullptr;
        }
        partInfos.push_back({part->getDisplayName(), mesh,
                             part->getLocalTransform(),
                             static_cast<ModelPartRole>(part->getRole()),
                             part->getOrderIndex(),
                             part->getDefaultFilamentSlot(),
                             static_cast<ModelFilamentBindingMode>(
                                 part->getFilamentBindingMode())});
    }
    auto result = ModelGraphUtil::createObject(
        {object->getDisplayName() + " (Mirrored Copy)",
         object->getSourceFile(), object->getFileFormat(),
         object->getPrintableDefault()},
        std::move(partInfos),
        ModelGraphUtil::InstanceCreateInfo{
            instance->getTransform(), instance->getParentPrintBedDBId(),
            instance->getPrintable(), instance->getArrangeOrder(),
            instance->getSlicingConfigDBId()});
    if (!result) {
        transaction->rollback();
        return nullptr;
    }
    const auto sourceParts = instance->parts();
    for (std::size_t i = 0; i < sourceParts.size(); ++i) {
        if (sourceParts[i] && result.parts[i] && sourceParts[i]->getMaterial()) {
            result.parts[i]->getMaterial()->copyValuesFrom(
                *sourceParts[i]->getMaterial());
        }
        const auto sourceColors = sourceParts[i]
            ? sourceParts[i]->surfaceColors()
            : nullptr;
        const auto targetGeometry = result.parts[i]
            ? result.parts[i]->geometry()
            : nullptr;
        const auto targetRead = targetGeometry
            ? targetGeometry->read()
            : ModelGeometryDB::ReadHandle{};
        if (sourceColors && result.parts[i] && targetRead) {
            auto targetColors = std::dynamic_pointer_cast<ModelSurfaceColorDB>(
                sourceColors->clone());
            const std::string fingerprint = topologyFingerprint(
                const_cast<vtkPolyData*>(&targetRead.polyData()));
            if (!targetColors || fingerprint.empty()) {
                LOG_WARN("MirrorOperation::createMirroredCopy - Unable to copy surface colors");
                transaction->rollback();
                return nullptr;
            }
            document->attachOwnedChild(
                result.parts[i]->getDBInstanceID(),
                targetColors->getDBInstanceID(),
                ModelPartDB::kSurfaceColorsRelation);
            if (document->getOwner(targetColors->getDBInstanceID()) !=
                result.parts[i]->getDBInstanceID()) {
                LOG_WARN("MirrorOperation::createMirroredCopy - Unable to own copied surface colors");
                transaction->rollback();
                return nullptr;
            }
            targetColors->setTopologyFingerprint(fingerprint);
            targetColors->setRevision(sourceColors->getRevision() + 1);
        }
    }
    result.instance->setVisible(instance->getVisible());
    result.instance->setPickable(instance->getPickable());
    result.instance->setDragable(instance->getDragable());
    result.instance->setOpacity(instance->getOpacity());
    transaction->commit();
    return result.instance;
}
