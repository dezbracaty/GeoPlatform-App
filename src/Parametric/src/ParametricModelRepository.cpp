#include "ParametricModelRepository.hpp"
#include "ParametricCommandNames.hpp"

#include <QUuid>

namespace GeoPlatform::Parametric {

std::optional<ParametricModelState> ParametricModelRepository::getModel(const QString& modelId) const {
    QReadLocker locker(&m_lock);
    const auto it = m_models.find(modelId);
    if (it == m_models.end()) {
        return std::nullopt;
    }
    return it.value();
}

bool ParametricModelRepository::hasModel(const QString& modelId) const {
    QReadLocker locker(&m_lock);
    return m_models.contains(modelId);
}

std::optional<QString> ParametricModelRepository::getModelIdByDbInstanceId(const QString& dbInstanceId) const {
    const QString normalizedDbId = dbInstanceId.trimmed();
    if (normalizedDbId.isEmpty()) {
        return std::nullopt;
    }

    QReadLocker locker(&m_lock);
    const auto it = m_modelIdByDbInstanceId.find(normalizedDbId);
    if (it == m_modelIdByDbInstanceId.end()) {
        return std::nullopt;
    }
    return it.value();
}

ParametricModelState ParametricModelRepository::commitVersion(const CommitInput& input, qint64* outPrevVersion) {
    QWriteLocker locker(&m_lock);

    QString modelId = input.requestedModelId.trimmed();
    if (modelId.isEmpty()) {
        modelId = allocateModelIdLocked();
    }

    auto it = m_models.find(modelId);
    if (it == m_models.end()) {
        ParametricModelState initial;
        initial.modelId = modelId;
        initial.name = input.modelName;
        initial.currentVersion = 0;
        it = m_models.insert(modelId, initial);
    }

    ParametricModelState& state = it.value();
    const qint64 previousVersion = state.currentVersion;
    state.currentVersion += 1;
    state.name = input.modelName;
    state.rawParameters = input.rawParameters;
    state.evaluatedParametersMm = input.evaluatedParametersMm;
    state.featureGraphHash = input.featureGraphHash;
    state.brepHash = input.brepHash;
    state.meshManifestHash = input.meshManifestHash;
    const QString newDbInstanceId = input.dbInstanceId.trimmed();
    const QString previousDbInstanceId = state.latestDbInstanceId.trimmed();
    if (!previousDbInstanceId.isEmpty() && previousDbInstanceId != newDbInstanceId) {
        m_modelIdByDbInstanceId.remove(previousDbInstanceId);
    }

    state.latestDbInstanceId = newDbInstanceId;
    if (!newDbInstanceId.isEmpty()) {
        m_modelIdByDbInstanceId.insert(newDbInstanceId, modelId);
    }

    if (outPrevVersion) {
        *outPrevVersion = previousVersion;
    }

    return state;
}

void ParametricModelRepository::ensureHistorySeeded(const QString& modelId,
                                                    const QVariantMap& rawParameters) {
    QWriteLocker locker(&m_lock);
    auto it = m_histories.find(modelId);
    if (it != m_histories.end()) {
        return;
    }

    ModelHistoryState history;
    HistoryEntry createEntry;
    createEntry.commandType = CommandNames::graphCreate();
    createEntry.payload = normalizeCreatePayload(rawParameters);
    appendHistoryEntry(history, createEntry);
    m_histories.insert(modelId, history);
}

bool ParametricModelRepository::appendCreateCommand(const QString& modelId,
                                                    const CommandEnvelope& command,
                                                    const QVariantMap& effectiveRawParameters) {
    if (modelId.trimmed().isEmpty()) {
        return false;
    }

    QWriteLocker locker(&m_lock);
    ModelHistoryState& history = m_histories[modelId];
    HistoryEntry entry;
    entry.commandId = command.commandId;
    entry.traceId = command.traceId;
    entry.commandType = CommandNames::graphCreate();
    entry.payload = normalizeCreatePayload(effectiveRawParameters);
    appendHistoryEntry(history, entry);
    return true;
}

bool ParametricModelRepository::appendUpdateCommand(const QString& modelId,
                                                    const CommandEnvelope& command,
                                                    const QVariantMap& updatePatch) {
    if (modelId.trimmed().isEmpty()) {
        return false;
    }

    QWriteLocker locker(&m_lock);
    ModelHistoryState& history = m_histories[modelId];
    HistoryEntry entry;
    entry.commandId = command.commandId;
    entry.traceId = command.traceId;
    entry.commandType = CommandNames::graphUpdateParameter();
    entry.payload = normalizeUpdatePatch(updatePatch);
    appendHistoryEntry(history, entry);
    return true;
}

std::optional<ParametricModelRepository::HistorySnapshot>
ParametricModelRepository::getHistorySnapshot(const QString& modelId) const {
    QReadLocker locker(&m_lock);
    const auto it = m_histories.find(modelId);
    if (it == m_histories.end()) {
        return std::nullopt;
    }

    const ModelHistoryState& history = it.value();
    const auto effective = replayPayload(history, history.cursor);
    if (!effective.has_value()) {
        return std::nullopt;
    }

    HistorySnapshot snapshot;
    snapshot.modelId = modelId;
    snapshot.cursor = history.cursor;
    snapshot.totalCommands = history.entries.size();
    snapshot.canUndo = history.cursor > 1; // First create entry is kept as base.
    snapshot.canRedo = history.cursor < history.entries.size();
    snapshot.effectiveRawParameters = *effective;

    snapshot.appliedCommandTypes.reserve(history.cursor);
    snapshot.pendingCommandTypes.reserve(history.entries.size() - history.cursor);
    for (int i = 0; i < history.entries.size(); ++i) {
        if (i < history.cursor) {
            snapshot.appliedCommandTypes.push_back(history.entries[i].commandType);
        } else {
            snapshot.pendingCommandTypes.push_back(history.entries[i].commandType);
        }
    }

    return snapshot;
}

std::optional<QVariantMap> ParametricModelRepository::resolveEffectivePayload(const QString& modelId,
                                                                              int cursor) const {
    QReadLocker locker(&m_lock);
    const auto it = m_histories.find(modelId);
    if (it == m_histories.end()) {
        return std::nullopt;
    }
    return replayPayload(it.value(), cursor);
}

bool ParametricModelRepository::setHistoryCursor(const QString& modelId, int cursor) {
    QWriteLocker locker(&m_lock);
    auto it = m_histories.find(modelId);
    if (it == m_histories.end()) {
        return false;
    }

    ModelHistoryState& history = it.value();
    if (cursor < 0 || cursor > history.entries.size()) {
        return false;
    }

    history.cursor = cursor;
    return true;
}

QString ParametricModelRepository::allocateModelIdLocked() {
    // UUID-based model id avoids collisions between auto-generated and user-provided ids.
    while (true) {
        const QString id = QString("mdl_%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!m_models.contains(id) && !m_histories.contains(id)) {
            return id;
        }
    }
}

QVariantMap ParametricModelRepository::normalizeCreatePayload(const QVariantMap& payload) {
    return payload;
}

QVariantMap ParametricModelRepository::normalizeUpdatePatch(const QVariantMap& patch) {
    return patch;
}

std::optional<QVariantMap> ParametricModelRepository::replayPayload(const ModelHistoryState& history,
                                                                    int cursor) {
    if (cursor < 0 || cursor > history.entries.size()) {
        return std::nullopt;
    }

    QVariantMap effective;
    for (int i = 0; i < cursor; ++i) {
        const HistoryEntry& entry = history.entries[i];
        if (CommandNames::canonicalActionType(entry.commandType) == CommandNames::graphCreate()) {
            effective = entry.payload;
            continue;
        }

        for (auto it = entry.payload.constBegin(); it != entry.payload.constEnd(); ++it) {
            effective.insert(it.key(), it.value());
        }
    }
    return effective;
}

void ParametricModelRepository::appendHistoryEntry(ModelHistoryState& history,
                                                   const HistoryEntry& entry) {
    if (history.cursor < history.entries.size()) {
        history.entries.resize(history.cursor);
    }
    history.entries.push_back(entry);
    history.cursor = history.entries.size();
}

} // namespace GeoPlatform::Parametric
