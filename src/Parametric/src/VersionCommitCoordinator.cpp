#include "VersionCommitCoordinator.hpp"
#include <AppDBTypes.hpp>
#include "ParametricErrors.hpp"
#include "ParametricResult.hpp"

#include <DocumentManager.hpp>
#include "Foundation/Log.h"
#include "ActorDB.hpp"
#include "ModelGraphUtil.hpp"
#include "ModelInstanceDB.hpp"
#include "ModelPartDB.hpp"
#include "ModelPositionUtil.hpp"
#include "Transform.hpp"
#include "transdb.h"

#include <cmath>
#include <algorithm>

namespace GeoPlatform::Parametric {

VersionCommitCoordinator::VersionCommitCoordinator(ParametricModelRepository& repository)
    : m_repository(repository) {
}

CommandResult VersionCommitCoordinator::commitCreatedModel(const CommitContext& context) const {
    const QString featureType = context.featureType.trimmed().isEmpty()
                                    ? QString("GraphModel")
                                    : context.featureType.trimmed();
    const QString dataSource = QString("parametric:%1").arg(featureType);

    std::shared_ptr<ActorDB> previousPublishedActor;
    DBInstanceID previousPublishedId;
    const QString requestedModelId = context.requestedModelId.trimmed();
    if (!requestedModelId.isEmpty()) {
        const auto previousState = m_repository.getModel(requestedModelId);
        if (previousState.has_value() && !previousState->latestDbInstanceId.trimmed().isEmpty()) {
            bool idOk = false;
            const qulonglong previousDbValue =
                previousState->latestDbInstanceId.trimmed().toULongLong(&idOk);
            if (idOk && previousDbValue > 0) {
                auto* manager = DocumentManager::instance();
                if (manager) {
                    previousPublishedId = DBInstanceID(static_cast<uint64_t>(previousDbValue));
                    previousPublishedActor =
                        std::dynamic_pointer_cast<ActorDB>(manager->getDBInstance(previousPublishedId));
                }
            }
        }
    }

    if (context.triangles.empty()) {
        return makeErrorResult(ParametricErrors::kVersionCommitFailed,
                               "Failed to build parametric part mesh");
    }
    Vector3 meshMin = context.triangles.front().vertex1;
    Vector3 meshMax = meshMin;
    const auto expand = [&](const Vector3& point) {
        meshMin.x = std::min(meshMin.x, point.x);
        meshMin.y = std::min(meshMin.y, point.y);
        meshMin.z = std::min(meshMin.z, point.z);
        meshMax.x = std::max(meshMax.x, point.x);
        meshMax.y = std::max(meshMax.y, point.y);
        meshMax.z = std::max(meshMax.z, point.z);
    };
    for (const auto& triangle : context.triangles) {
        expand(triangle.vertex1);
        expand(triangle.vertex2);
        expand(triangle.vertex3);
    }
    const Vector3 meshSize = meshMax - meshMin;

    Transform publishedTransform;
    publishedTransform.identity();
    if (previousPublishedActor) {
        // Preserve transform when replacing an existing published parametric object.
        publishedTransform = previousPublishedActor->getTransform();
    } else {
        const auto existingObjects = collectExistingMeshObjects();
        Vector3 targetPosition = ModelPositionUtil::findAvailablePosition(meshSize, existingObjects, 10.0f);

        if (std::isnan(targetPosition.x) || std::isnan(targetPosition.y) || std::isnan(targetPosition.z)) {
            targetPosition = Vector3(0.0f, 0.0f, meshSize.z * 0.5f);
        }

        publishedTransform.setPosition(targetPosition);
    }

    auto graph = ModelGraphUtil::createSinglePartObject(
        {context.displayName.toStdString(), dataSource.toStdString(),
         "PARAMETRIC", true},
        context.triangles,
        ModelGraphUtil::InstanceCreateInfo{
            publishedTransform, DBInstanceID(), true, 0});
    if (!graph || !graph.instance) {
        return makeErrorResult(ParametricErrors::kVersionCommitFailed,
                               QString::fromStdString(graph.error));
    }
    if (auto material = graph.parts.front()->getMaterial()) {
        material->setDiffuseColor(Vector3(0.84f, 0.48f, 0.20f));
        material->setSpecular(0.05f);
        material->setSpecularPower(8.0f);
    }

    ParametricModelRepository::CommitInput commitInput;
    commitInput.requestedModelId = context.requestedModelId;
    commitInput.modelName = context.displayName;
    commitInput.rawParameters = context.rawParameters;
    commitInput.evaluatedParametersMm = context.evaluatedParametersMm;
    commitInput.featureGraphHash = context.featureGraphHash;
    commitInput.brepHash = context.brepHash;
    commitInput.meshManifestHash = context.meshHash;
    commitInput.dbInstanceId = QString::number(graph.instance->getDBInstanceID().getValue());

    qint64 prevVersion = -1;
    const ParametricModelState state = m_repository.commitVersion(commitInput, &prevVersion);

    QString retiredDbId;
    bool retiredPreviousMesh = false;
    if (previousPublishedActor) {
        const DBInstanceID newDbId = graph.instance->getDBInstanceID();
        if (previousPublishedId != newDbId) {
            if (auto* manager = DocumentManager::instance()) {
                if (auto previousInstance =
                        manager->getDB<ModelInstanceDB>(previousPublishedId)) {
                    retiredPreviousMesh = ModelGraphUtil::removeInstance(
                        previousInstance->getDBInstanceID());
                } else {
                    retiredPreviousMesh = manager->unregisterDBInstance(
                        previousPublishedId);
                }
                if (retiredPreviousMesh) {
                    retiredDbId = QString::number(previousPublishedId.getValue());
                } else {
                    LOG_WARN("[Parametric] Failed to retire previous published mesh dbId={} for modelId={}",
                             previousPublishedId.toString(),
                             state.modelId.toStdString());
                }
            }
        }
    }

    CommandResult result = makeSuccessResult(
        state.modelId,
        prevVersion,
        state.currentVersion,
        "Parametric model committed and published to model graph");
    result.createdDbId = QString::number(graph.instance->getDBInstanceID().getValue());
    result.delta.insert("dbInstanceId", result.createdDbId);
    result.delta.insert("triangleCount", static_cast<qulonglong>(context.triangles.size()));
    result.delta.insert("meshHash", context.meshHash);
    result.delta.insert("featureGraphHash", context.featureGraphHash);
    if (!retiredDbId.isEmpty()) {
        result.delta.insert("retiredDbId", retiredDbId);
    }

    LOG_INFO("[Parametric] VersionCommitCoordinator committed modelId={}, version {} -> {}, dbId={}, retiredPrevious={}",
             state.modelId.toStdString(),
             prevVersion,
             state.currentVersion,
             result.createdDbId.toStdString(),
             retiredPreviousMesh ? "true" : "false");

    return result;
}

std::vector<ModelPositionUtil::ExistingObject> VersionCommitCoordinator::collectExistingMeshObjects() const {
    std::vector<ModelPositionUtil::ExistingObject> objects;

    auto* manager = DocumentManager::instance();
    if (!manager) {
        return objects;
    }

    const auto appendFromType = [&objects, manager](trans::TypeID typeId) {
        for (const auto& base : manager->getDBInstancesByType(typeId)) {
            auto actor = std::dynamic_pointer_cast<ActorDB>(base);
            if (!actor || !actor->isVisible()) {
                continue;
            }

            const auto bounds = actor->localBounds();
            if (!bounds.valid) {
                continue;
            }

            ModelPositionUtil::ExistingObject obj;
            obj.position = actor->getPosition();
            obj.size = bounds.getSize();
            objects.push_back(obj);
        }
    };

    appendFromType(AppDBTypes::MODEL_INSTANCE_DB);

    return objects;
}

} // namespace GeoPlatform::Parametric
