#include "GeometryCommandGateway.hpp"

#include "ParametricErrors.hpp"
#include "ParametricResult.hpp"
#include "Foundation/Log.h"

namespace GeoPlatform::Parametric {

GeometryCommandGateway& GeometryCommandGateway::instance() {
    static GeometryCommandGateway gateway;
    return gateway;
}

GeometryCommandGateway::GeometryCommandGateway()
    : m_orchestrator(m_repository) {
}

CommandResult GeometryCommandGateway::execute(const CommandEnvelope& command) {
    LOG_INFO("[Parametric] GeometryCommandGateway execute command='{}' trace='{}'",
             command.commandType.toStdString(),
             command.traceId.toStdString());

    return m_transactionAdapter.executeTopLevelCommand(
        QString("Parametric %1").arg(command.commandType),
        [this, command]() { return m_orchestrator.executeCommand(command); });
}

CommandResult GeometryCommandGateway::query(const QueryEnvelope& query) {
    return m_orchestrator.executeQuery(query);
}

} // namespace GeoPlatform::Parametric
