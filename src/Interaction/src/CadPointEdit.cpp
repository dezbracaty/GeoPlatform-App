#include "CadPointEdit.hpp"

#include <DocumentManager.hpp>
#include <ModelGraphUtil.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPartDB.hpp>
#include <PrintBedDB.hpp>
#include <ScopedTransactionContextMetadata.hpp>
#include <TransactionManager.hpp>

#include "Foundation/Log.h"
#include <vtkPolyData.h>
#include <algorithm>
#include <stdexcept>

namespace CadPointEdit {
namespace {

auto findLeaf(const CadAssemblyDB::Version& version, const std::string& occurrenceId) {
    return std::find_if(version.bindings.begin(), version.bindings.end(),
        [&](const auto& leaf) { return leaf.occurrenceId == occurrenceId && leaf.valid; });
}

QString failureMessage() {
    try { throw; }
    catch (const std::exception& error) { return QString::fromUtf8(error.what()); }
    catch (...) { return QStringLiteral("Unexpected CAD publication failure."); }
}

} // namespace

std::shared_ptr<const Capture> capture(const std::shared_ptr<ModelInstanceDB>& instance,
    CadAssemblyDB::VersionPtr version, const std::string& occurrenceId, int sourceVertex) {
    const auto leaf = findLeaf(*version, occurrenceId);
    if (leaf == version->bindings.end()) return {};
    const auto* definition = version->definitionFor(*leaf);
    if (!definition) return {};
    // Imports and their derived working definitions keep the B-Rep and mesh
    // in part-local coordinates. Reject a different binding convention.
    if (!leaf->definitionToPart.isIdentity(1e-12)) return {};
    auto* document = DocumentManager::instance();
    const auto part = document->getDB<ModelPartDB>(leaf->partId);
    const auto geometry = part ? part->geometry() : nullptr;
    const auto mesh = geometry ? geometry->read() : ModelGeometryDB::ReadHandle{};
    if (!mesh || geometry->getDBInstanceID() != leaf->geometryId ||
        CadAssemblyDB::fingerprint(mesh) != leaf->meshFingerprint) return {};
    const auto plan = CadPrismEdit::prepare(*definition, sourceVertex);
    if (!plan) return {};
    auto edit = std::make_shared<Capture>();
    edit->projectGeneration = document->projectGeneration();
    edit->instance = instance;
    edit->part = part;
    edit->instanceId = instance->getDBInstanceID();
    edit->partId = leaf->partId;
    edit->geometryId = leaf->geometryId;
    edit->bedId = instance->getParentPrintBedDBId();
    edit->geometryRevision = mesh.revision();
    edit->occurrenceId = occurrenceId;
    edit->sourceVertex = sourceVertex;
    edit->version = std::move(version);
    edit->definition = definition;
    edit->plan = *plan;
    edit->instanceTransform = instance->getTransformMatrix().cast<double>();
    edit->partTransform = part->getLocalTransform().getMatrix().cast<double>();
    edit->definitionToWorld = edit->instanceTransform * edit->partTransform * leaf->definitionToPart;
    if (!edit->definitionToWorld.allFinite() ||
        !edit->definitionToWorld.fullPivLu().isInvertible()) return {};
    edit->worldToDefinition = edit->definitionToWorld.inverse();
    return edit;
}

bool stillCurrent(const Capture& edit) {
    auto* document = DocumentManager::instance();
    if (document->projectGeneration() != edit.projectGeneration) return false;
    const auto instance = document->getDB<ModelInstanceDB>(edit.instanceId);
    if (!instance || instance != edit.instance.lock() || !instance->isVisible() ||
        instance->getParentPrintBedDBId() != edit.bedId ||
        instance->getTransformMatrix().cast<double>() != edit.instanceTransform) return false;
    const auto object = instance->object();
    const auto cad = object ? CadAssemblyDB::forObject(object->getDBInstanceID()) : nullptr;
    if (!cad || cad->read() != edit.version) return false;
    const auto part = document->getDB<ModelPartDB>(edit.partId);
    const auto geometry = part ? part->geometry() : nullptr;
    return part && part == edit.part.lock() &&
        document->getOwner(edit.partId) == object->getDBInstanceID() &&
        geometry && geometry->getDBInstanceID() == edit.geometryId &&
        geometry->read().revision() == edit.geometryRevision &&
        part->getLocalTransform().getMatrix().cast<double>() == edit.partTransform;
}

Eigen::Vector3d constrainedTarget(const Capture& edit, const Vector3& world) {
    const Eigen::Vector4d local = edit.worldToDefinition * Eigen::Vector4d(world.x, world.y, world.z, 1);
    const Eigen::Vector3d delta = local.head<3>() - edit.plan.anchor;
    return edit.plan.anchor + delta - edit.plan.normal * delta.dot(edit.plan.normal);
}

Vector3 previewWorld(const Capture& edit, const Eigen::Vector3d& target) {
    const Eigen::Vector4d world = edit.definitionToWorld * target.homogeneous();
    return {float(world.x()), float(world.y()), float(world.z())};
}

bool publish(const Capture& edit, CadPrismEdit::Result result, QString& error) {
    if (!result.definition || !result.mesh) {
        error = result.error.isEmpty() ? QStringLiteral("No valid CAD edit was prepared.") : result.error;
        return false;
    }
    if (!stillCurrent(edit)) {
        error = QStringLiteral("The CAD model changed during the edit.");
        return false;
    }

    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    std::unique_ptr<DocumentManager::ImportPublication> publication;
    const auto before = history.getUndoTransactionSummary().id;
    const auto workingId = result.definition->workingDefinitionId.toString(QUuid::WithoutBraces);
    QByteArray editedMeshFingerprint;
    bool committed = false;
    try {
        publication = std::make_unique<DocumentManager::ImportPublication>(*document);
        if (!stillCurrent(edit)) throw std::runtime_error("The CAD model changed during the edit.");
        const ScopedTransactionContextMetadata scope("edit.cadPoint", {});
        history.beginTransaction("Move CAD control point");
        if (!history.isInTransaction()) throw std::runtime_error("Cannot start the CAD edit transaction.");
        const auto unique = ModelGraphUtil::ensureUniqueObjectForInstance(edit.instanceId);
        const auto partId = unique.mapPart(edit.partId);
        const auto cad = unique ? CadAssemblyDB::forObject(unique.objectId) : nullptr;
        const auto version = cad ? cad->read() : nullptr;
        if (!version || !partId.isValid())
            throw std::runtime_error(unique.error.empty() ? "Cannot isolate the edited CAD instance." : unique.error);

        const auto leaf = findLeaf(*version, edit.occurrenceId);
        if (leaf == version->bindings.end() || leaf->partId != partId)
            throw std::runtime_error("Cannot resolve the target CAD leaf after isolation.");
        auto updated = std::make_shared<CadAssemblyDB::Version>(*version);
        auto& binding = updated->bindings[std::distance(version->bindings.begin(), leaf)];
        std::string meshError;
        if (!ModelGraphUtil::replacePartGeometry(partId, result.mesh, &meshError))
            throw std::runtime_error(meshError);
        const auto part = document->getDB<ModelPartDB>(partId);
        const auto geometry = part ? part->geometry() : nullptr;
        if (!geometry) throw std::runtime_error("The edited CAD part lost its mesh.");
        binding.geometryId = geometry->getDBInstanceID();
        binding.meshFingerprint = CadAssemblyDB::fingerprint(geometry->read());
        if (binding.meshFingerprint.isEmpty()) throw std::runtime_error("Cannot fingerprint the edited CAD mesh.");
        editedMeshFingerprint = binding.meshFingerprint;
        binding.workingDefinition = std::move(result.definition);
        cad->publish(std::move(updated));
        publication->drainNotifications();
        if (!publication->observerError().empty())
            throw std::runtime_error(publication->observerError());
        history.commitTransaction();
        committed = true;
    } catch (...) {
        error = failureMessage();
        if (publication) {
            committed = history.getUndoTransactionSummary().id != before;
            if (committed) {
                history.commitTransaction();
                try {
                    publication->refreshHistoryState();
                } catch (...) {
                    error += QStringLiteral("\n") + failureMessage();
                }
            } else {
                try {
                    history.rollbackTransaction();
                    publication->compensateRegistration();
                    publication->drainNotifications();
                    if (!publication->matchesBefore() || !stillCurrent(edit))
                        throw std::runtime_error("CAD rollback did not restore the captured data.");
                } catch (...) {
                    publication->requireRecovery();
                    error = QStringLiteral("CAD edit recovery failed. Reopen the application before editing again.");
                }
            }
        }
    }
    if (committed) {
        try {
            publication->drainNotifications();
        } catch (...) {
            publication->requireRecovery();
            error += QStringLiteral("\n") + failureMessage();
        }
        if (!error.isEmpty()) LOG_WARN("CAD edit committed with a publication warning: {}", error.toStdString());
        LOG_INFO("CAD control point committed instance={} occurrence={} sourceProduct={} sourceVertex={} workingDefinition={} meshSha256={}",
            edit.instanceId.getValue(), edit.occurrenceId, edit.definition->productDefinition,
            edit.sourceVertex, workingId.toStdString(), editedMeshFingerprint.toHex().toStdString());
    }
    return committed;
}

} // namespace CadPointEdit
