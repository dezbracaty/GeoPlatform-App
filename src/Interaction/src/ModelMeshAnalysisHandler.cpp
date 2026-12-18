#include "ModelMeshAnalysisHandler.hpp"

#include "InteractionRegistration.hpp"

#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>

REGISTER_INTERACTION_ACTION(ModelMeshAnalysisHandler, "model.analyze_mesh")

bool ModelMeshAnalysisHandler::supportsEnvironment(const QString& environment) const {
    return environment == QStringLiteral("normal");
}

ActionState ModelMeshAnalysisHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);

    bool validId = false;
    const auto modelId = context->getParam(QStringLiteral("modelId")).toULongLong(&validId);
    if (!validId || modelId == 0) {
        context->setError(ActionErrorCode::TargetRequired);
    } else if (!DocumentManager::instance()->getDB<ModelInstanceDB>(DBInstanceID(modelId))) {
        context->setError(ActionErrorCode::TargetNotFound);
    }
    return ActionState::FinishedAndExit;
}
