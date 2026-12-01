#pragma once

#include "CadAssemblyDB.hpp"

#include <QVariantMap>

namespace StepImport {
inline std::optional<CadAssemblyDB::MeshSettings> settingsFromParams(const QVariantMap& params) {
    CadAssemblyDB::MeshSettings settings;
    const auto readNumber = [&params](const char* key, double& value) {
        const auto it = params.constFind(QLatin1String(key));
        if (it == params.cend()) return true;
        switch (it->typeId()) {
        case QMetaType::Double:
        case QMetaType::Float:
        case QMetaType::Int:
        case QMetaType::UInt:
        case QMetaType::LongLong:
        case QMetaType::ULongLong:
            value = it->toDouble();
            return true;
        default:
            return false;
        }
    };
    if (!readNumber("linearDeflectionMm", settings.linearDeflectionMm) ||
        !readNumber("angularDeflectionRad", settings.angularDeflectionRad))
        return std::nullopt;
    const auto split = params.constFind(QStringLiteral("splitCompound"));
    if (split != params.cend()) {
        if (split->typeId() != QMetaType::Bool) return std::nullopt;
        settings.splitCompound = split->toBool();
    }
    if (!settings.isValid()) return std::nullopt;
    return settings;
}

inline QVariantMap settingsParams(const CadAssemblyDB::MeshSettings& settings) {
    return {{"linearDeflectionMm", settings.linearDeflectionMm},
            {"angularDeflectionRad", settings.angularDeflectionRad},
            {"splitCompound", settings.splitCompound}};
}
}
