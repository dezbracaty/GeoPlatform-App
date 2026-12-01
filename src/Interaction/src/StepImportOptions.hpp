#pragma once

#include "CadAssemblyDB.hpp"

#include <QVariantMap>

namespace StepImport {
struct Options {
    CadAssemblyDB::MeshSettings mesh;
    bool closedSolidsOnly{};
};

inline std::optional<Options> optionsFromParams(const QVariantMap& params) {
    Options options;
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
    const auto readBool = [&params](const char* key, bool& value) {
        const auto it = params.constFind(QLatin1String(key));
        if (it == params.cend()) return true;
        if (it->typeId() != QMetaType::Bool) return false;
        value = it->toBool();
        return true;
    };
    if (!readNumber("linearDeflectionMm", options.mesh.linearDeflectionMm) ||
        !readNumber("angularDeflectionRad", options.mesh.angularDeflectionRad) ||
        !readBool("splitCompound", options.mesh.splitCompound) ||
        !readBool("closedSolidsOnly", options.closedSolidsOnly) || !options.mesh.isValid())
        return std::nullopt;
    return options;
}

inline QVariantMap optionsParams(const Options& options) {
    const auto& settings = options.mesh;
    return {{"linearDeflectionMm", settings.linearDeflectionMm},
            {"angularDeflectionRad", settings.angularDeflectionRad},
            {"splitCompound", settings.splitCompound},
            {"closedSolidsOnly", options.closedSolidsOnly}};
}
}
