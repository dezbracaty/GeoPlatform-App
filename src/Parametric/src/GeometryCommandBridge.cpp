#include "GeometryCommandBridge.hpp"

#include "GeometryCommandGateway.hpp"
#include "ParametricCommandNames.hpp"
#include "Foundation/Log.h"

#include <QUuid>

namespace GeoPlatform::Parametric {

GeometryCommandBridge& GeometryCommandBridge::instance() {
    static GeometryCommandBridge bridge;
    return bridge;
}

CommandResult GeometryCommandBridge::executeAction(const QString& actionCode,
                                                   const QVariantMap& params) {
    const QString canonicalActionCode = CommandNames::canonicalActionType(actionCode);
    CommandEnvelope command = toCommandEnvelope(actionCode, params);

    LOG_INFO("[Parametric] GeometryCommandBridge dispatch action='{}' canonical='{}' commandId='{}'",
             actionCode.toStdString(),
             canonicalActionCode.toStdString(),
             command.commandId.toStdString());

    CommandResult result = GeometryCommandGateway::instance().execute(command);

    if (result.success) {
        LOG_INFO("[Parametric] GeometryCommandBridge success: modelId='{}', newVersion={}, dbId='{}'",
                 result.modelId.toStdString(), result.newVersion, result.createdDbId.toStdString());
    } else {
        LOG_ERROR("[Parametric] GeometryCommandBridge failed: code='{}', message='{}'",
                  result.errorCode.toStdString(), result.message.toStdString());
    }

    return result;
}

CommandResult GeometryCommandBridge::executeQuery(const QString& queryType,
                                                  const QVariantMap& params) {
    const QString canonicalQueryType = CommandNames::canonicalQueryType(queryType);
    QueryEnvelope query = toQueryEnvelope(queryType, params);

    LOG_INFO("[Parametric] GeometryCommandBridge dispatch query='{}' canonical='{}' envelopeQuery='{}' modelId='{}'",
             queryType.toStdString(),
             canonicalQueryType.toStdString(),
             query.queryType.toStdString(),
             query.modelId.toStdString());

    CommandResult result = GeometryCommandGateway::instance().query(query);
    if (!result.success) {
        LOG_ERROR("[Parametric] GeometryCommandBridge query failed: code='{}', message='{}'",
                  result.errorCode.toStdString(),
                  result.message.toStdString());
    }
    return result;
}

CommandEnvelope GeometryCommandBridge::toCommandEnvelope(const QString& actionCode,
                                                         const QVariantMap& params) const {
    CommandEnvelope envelope;
    const QString canonicalActionCode = CommandNames::canonicalActionType(actionCode);
    QVariantMap payload = params;
    QVariantMap metadata = payload.value("metadata").toMap();
    const QVariantMap options = params.value("options").toMap();
    envelope.traceId = params.value("trace_id",
                                    metadata.value("traceId", QUuid::createUuid().toString(QUuid::WithoutBraces)))
                          .toString();
    envelope.commandId =
        params.value("command_id", metadata.value("requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)))
            .toString();
    envelope.modelId = params.value("model_id", params.value("modelId", params.value("instanceId"))).toString();
    envelope.expectedVersion = params.value("expected_version", params.value("expectedVersion", -1)).toLongLong();
    envelope.executionMode = params.value("execution_mode", "sync").toString();
    envelope.dryRun =
        params.value("dry_run", params.value("dryRun", options.value("dryRun", false))).toBool();
    envelope.commandType = canonicalActionCode;

    payload.insert("command", canonicalActionCode);
    if (!payload.contains("instanceId") && !envelope.modelId.trimmed().isEmpty()) {
        payload.insert("instanceId", envelope.modelId);
    }
    if (!payload.contains("irVersion")) {
        payload.insert("irVersion", "1.0");
    }

    if (!metadata.contains("traceId")) {
        metadata.insert("traceId", envelope.traceId);
    }
    if (!metadata.contains("promptId")) {
        metadata.insert("promptId", envelope.commandId);
    }
    if (!metadata.contains("requestId")) {
        metadata.insert("requestId", envelope.commandId);
    }
    if (!metadata.contains("capabilityProfile")) {
        metadata.insert("capabilityProfile", "capability_profile_v1");
    }
    payload.insert("metadata", metadata);
    envelope.payload = payload;
    return envelope;
}

QueryEnvelope GeometryCommandBridge::toQueryEnvelope(const QString& queryType,
                                                     const QVariantMap& params) const {
    QueryEnvelope query;
    query.queryType = CommandNames::canonicalQueryType(queryType);
    query.modelId = params.value("model_id", params.value("modelId", params.value("instanceId"))).toString();
    query.payload = params;
    return query;
}

} // namespace GeoPlatform::Parametric
