#include "CommandPayloadNormalizer.hpp"

namespace GeoPlatform::Parametric {

void CommandPayloadNormalizer::stripExecutionFields(QVariantMap& parameters) const {
    parameters.remove("command");
    parameters.remove("irVersion");
    parameters.remove("instanceId");
    parameters.remove("parameterPatch");
    parameters.remove("graph");
    parameters.remove("constraints");
    parameters.remove("metadata");
    parameters.remove("parameters");
    parameters.remove("options");

    parameters.remove("trace_id");
    parameters.remove("command_id");
    parameters.remove("model_id");
    parameters.remove("modelId");
    parameters.remove("expected_version");
    parameters.remove("expectedVersion");
    parameters.remove("execution_mode");

    parameters.remove("useOccKernel");
    parameters.remove("allowMeshFallback");
    parameters.remove("allowFallback");
    parameters.remove("preferredKernel");
    parameters.remove("dryRun");
    parameters.remove("dry_run");
}

QVariantMap CommandPayloadNormalizer::extractUpdatePatch(const QVariantMap& payload, QString& error) const {
    error.clear();

    QVariantMap schemaPatch = payload.value("parameterPatch").toMap();
    if (!schemaPatch.isEmpty()) {
        stripExecutionFields(schemaPatch);
        return schemaPatch;
    }

    QVariantMap parametersPatch = payload.value("parameters").toMap();
    if (!parametersPatch.isEmpty()) {
        stripExecutionFields(parametersPatch);
        return parametersPatch;
    }

    QVariantMap patch = payload.value("patch").toMap();
    if (!patch.isEmpty()) {
        stripExecutionFields(patch);
        return patch;
    }

    const QString parameterName = payload.value("parameterName").toString().trimmed();
    if (!parameterName.isEmpty() && payload.contains("value")) {
        QVariantMap singlePatch;
        singlePatch.insert(parameterName, payload.value("value"));
        return singlePatch;
    }

    error = "update_parameter expects {parameterPatch:{...}} or {parameterName,value}";
    return {};
}

} // namespace GeoPlatform::Parametric
