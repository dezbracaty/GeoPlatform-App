#include "TransactionAdapter.hpp"
#include "ParametricErrors.hpp"
#include "ParametricResult.hpp"

#include "transdb.h"
#include "Foundation/Log.h"

namespace GeoPlatform::Parametric {

CommandResult TransactionAdapter::executeTopLevelCommand(const QString& description,
                                                         const CommandExecutor& executor) const {
    if (!executor) {
        return makeErrorResult(ParametricErrors::kUnknownCommand, "TransactionAdapter executor is null");
    }

    if (TransactionManager::instance().isInTransaction()) {
        LOG_ERROR("[Parametric] Nested top-level transaction rejected: {}", description.toStdString());
        return makeErrorResult(ParametricErrors::kNestedTransactionNotAllowed,
                               "Nested top-level transaction is not allowed in parametric gateway");
    }

    LOG_INFO("[Parametric] TransactionAdapter begin top-level transaction: {}", description.toStdString());
    TransactionGuard guard(description.toStdString());

    CommandResult result = executor();
    if (!result.success) {
        guard.rollback();
        LOG_ERROR("[Parametric] TransactionAdapter rollback: {} ({})",
                  description.toStdString(), result.errorCode.toStdString());
        return result;
    }

    guard.commit();
    LOG_INFO("[Parametric] TransactionAdapter committed transaction: {}", description.toStdString());
    return result;
}

} // namespace GeoPlatform::Parametric
