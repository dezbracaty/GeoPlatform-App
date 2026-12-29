#include "ParametricOrchestrator.hpp"

#include "ParametricCommandNames.hpp"
#include "ParametricErrors.hpp"
#include "ParametricResult.hpp"

#include <QRegularExpression>
#include <QSet>
#include <functional>
#include <algorithm>
#include <cmath>

namespace {

void appendDiagnostics(QVector<GeoPlatform::Parametric::CommandDiagnostics>& target,
                       const QVector<GeoPlatform::Parametric::CommandDiagnostics>& source) {
    for (const auto& diagnostic : source) {
        target.push_back(diagnostic);
    }
}

QVariantList toVariantList(const QVector<QString>& values) {
    QVariantList list;
    list.reserve(values.size());
    for (const auto& value : values) {
        list.push_back(value);
    }
    return list;
}

const QSet<QString>& allowedCommands() {
    static const QSet<QString> kCommands = {
        "parametric.graph.create",
        "parametric.graph.update_parameter",
        "parametric.graph.undo",
        "parametric.graph.redo",
        "parametric.graph.history",
        "parametric.graph.preview",
        "parametric.ir.validate",
    };
    return kCommands;
}

const QSet<QString>& blockedOperatorPrefixes() {
    static const QSet<QString> kPrefixes = {
        "debug.",
        "internal.",
        "experimental.",
    };
    return kPrefixes;
}

const QSet<QString>& blockedOperators() {
    static const QSet<QString> kOperators = {
        "boolean.self_intersect",
        "utility.exec_script",
        "utility.file_io",
    };
    return kOperators;
}

const QSet<QString>& supportedOperatorSet() {
    static const QSet<QString> kSupported = []() {
        QSet<QString> out;
        const QStringList supported = GeoPlatform::Parametric::GraphMeshExecutor::supportedOperators();
        for (const auto& op : supported) {
            out.insert(op);
        }
        return out;
    }();
    return kSupported;
}

QVariantList supportedOperatorsVariantList() {
    QVariantList list;
    const QStringList supported = GeoPlatform::Parametric::GraphMeshExecutor::supportedOperators();
    list.reserve(supported.size());
    for (const auto& op : supported) {
        list.push_back(op);
    }
    return list;
}

QVariantList supportedOperatorPrefixList() {
    QSet<QString> prefixes;
    const QStringList supported = GeoPlatform::Parametric::GraphMeshExecutor::supportedOperators();
    for (const auto& op : supported) {
        const int split = op.indexOf('.');
        if (split > 0) {
            prefixes.insert(op.left(split + 1));
        }
    }
    QVariantList out;
    out.reserve(prefixes.size());
    for (const auto& prefix : prefixes) {
        out.push_back(prefix);
    }
    return out;
}

constexpr int kMaxNodes = 120;
constexpr int kMaxGraphDepth = 40;
constexpr int kMaxBooleanOps = 30;
constexpr int kMaxConstraints = 64;
constexpr int kMaxOutputs = 8;
constexpr int kMaxTriangles = 200000;
constexpr int kMaxTimeoutMs = 5000;
constexpr double kMaxAbsNumericValue = 1000000.0;
constexpr double kMinPositiveThicknessMm = 0.1;
constexpr double kMinPositiveRadiusMm = 0.1;

struct NumericArgRule {
    QString canonicalKey;
    QStringList aliases;
    bool required = false;
};

struct OperatorRule {
    QString op;
    QVector<NumericArgRule> numericArgs;
    int minInputs = 0;
    int maxInputs = 0; // < 0 means unbounded
    bool allowUnknownArgs = false;
};

bool isNumericPrimitive(const QVariant& value) {
    return value.canConvert<double>() &&
           (value.typeId() == QMetaType::Double ||
            value.typeId() == QMetaType::Float ||
            value.typeId() == QMetaType::Int ||
            value.typeId() == QMetaType::LongLong ||
            value.typeId() == QMetaType::UInt ||
            value.typeId() == QMetaType::ULongLong);
}

bool resolveNumericLike(const QVariant& raw,
                        const QVariantMap& parameters,
                        QString& error) {
    error.clear();

    if (isNumericPrimitive(raw)) {
        return true;
    }

    const QString text = raw.toString().trimmed();
    if (text.startsWith("$") && text.size() > 1) {
        const QString key = text.sliced(1);
        if (!parameters.contains(key)) {
            error = QString("parameter placeholder '$%1' was not found").arg(key);
            return false;
        }

        const QVariant parameterValue = parameters.value(key);
        if (isNumericPrimitive(parameterValue)) {
            return true;
        }

        bool ok = false;
        parameterValue.toString().trimmed().toDouble(&ok);
        if (ok) {
            return true;
        }

        error = QString("parameter '%1' is not numeric").arg(key);
        return false;
    }

    bool ok = false;
    text.toDouble(&ok);
    if (ok) {
        return true;
    }

    error = QString("value '%1' is not numeric").arg(text);
    return false;
}

const QMap<QString, OperatorRule>& operatorRules() {
    static const QMap<QString, OperatorRule> kRules = {
        {"primitive.box",
         OperatorRule{
             "primitive.box",
             {
                 NumericArgRule{"width", {"w"}, true},
                 NumericArgRule{"depth", {"d"}, true},
                 NumericArgRule{"height", {"h"}, true},
                 NumericArgRule{"centerX", {}, false},
                 NumericArgRule{"centerY", {}, false},
                 NumericArgRule{"centerZ", {}, false},
             },
             0,
             0,
             false,
         }},
        {"primitive.cylinder",
         OperatorRule{
             "primitive.cylinder",
             {
                 NumericArgRule{"radius", {"r"}, true},
                 NumericArgRule{"height", {"h"}, true},
                 NumericArgRule{"centerX", {}, false},
                 NumericArgRule{"centerY", {}, false},
                 NumericArgRule{"centerZ", {}, false},
             },
             0,
             0,
             false,
         }},
        {"primitive.rounded_box",
         OperatorRule{
             "primitive.rounded_box",
             {
                 NumericArgRule{"width", {"w"}, true},
                 NumericArgRule{"depth", {"d"}, true},
                 NumericArgRule{"height", {"h"}, true},
                 NumericArgRule{"radius", {"r"}, true},
                 NumericArgRule{"centerX", {}, false},
                 NumericArgRule{"centerY", {}, false},
                 NumericArgRule{"centerZ", {}, false},
             },
             0,
             0,
             false,
         }},
        {"transform.translate",
         OperatorRule{
             "transform.translate",
             {
                 NumericArgRule{"x", {}, false},
                 NumericArgRule{"y", {}, false},
                 NumericArgRule{"z", {}, false},
             },
             1,
             1,
             false,
         }},
        {"boolean.fuse",
         OperatorRule{
             "boolean.fuse",
             {},
             2,
             -1,
             false,
         }},
        {"boolean.cut",
         OperatorRule{
             "boolean.cut",
             {},
             2,
             -1,
             false,
         }},
    };
    return kRules;
}

QVariantMap buildOperatorSchemasVariant() {
    QVariantMap schemas;
    const auto& rules = operatorRules();
    for (auto it = rules.constBegin(); it != rules.constEnd(); ++it) {
        const OperatorRule& rule = it.value();

        QVariantMap schema;
        schema.insert("allowUnknownArgs", rule.allowUnknownArgs);
        schema.insert("inputs", QVariantMap{
                             {"min", rule.minInputs},
                             {"max", rule.maxInputs},
                         });

        QVariantMap args;
        for (const auto& argRule : rule.numericArgs) {
            QVariantMap argMeta;
            argMeta.insert("type", "number");
            argMeta.insert("required", argRule.required);
            argMeta.insert("allowPlaceholder", true);
            if (!argRule.aliases.isEmpty()) {
                QVariantList aliases;
                aliases.reserve(argRule.aliases.size());
                for (const auto& alias : argRule.aliases) {
                    aliases.push_back(alias);
                }
                argMeta.insert("aliases", aliases);
            }
            args.insert(argRule.canonicalKey, argMeta);
        }
        schema.insert("args", args);
        schemas.insert(it.key(), schema);
    }
    return schemas;
}

bool resolveArgValueByRule(const QVariantMap& args,
                           const NumericArgRule& rule,
                           QVariant& outValue,
                           QString& outMatchedKey) {
    if (args.contains(rule.canonicalKey)) {
        outMatchedKey = rule.canonicalKey;
        outValue = args.value(rule.canonicalKey);
        return true;
    }

    for (const auto& alias : rule.aliases) {
        if (args.contains(alias)) {
            outMatchedKey = alias;
            outValue = args.value(alias);
            return true;
        }
    }
    return false;
}

QStringList allowedArgKeys(const OperatorRule& rule) {
    QStringList keys;
    for (const auto& argRule : rule.numericArgs) {
        keys.push_back(argRule.canonicalKey);
        for (const auto& alias : argRule.aliases) {
            keys.push_back(alias);
        }
    }
    return keys;
}

QStringList listNodeIds(const QVariantList& nodes) {
    QStringList ids;
    ids.reserve(nodes.size());
    for (const auto& nodeValue : nodes) {
        ids.push_back(nodeValue.toMap().value("id").toString());
    }
    return ids;
}

void collectPlaceholders(const QVariant& value, QSet<QString>& placeholders) {
    if (value.typeId() == QMetaType::QVariantMap) {
        const QVariantMap map = value.toMap();
        for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
            collectPlaceholders(it.value(), placeholders);
        }
        return;
    }
    if (value.typeId() == QMetaType::QVariantList) {
        const QVariantList list = value.toList();
        for (const auto& item : list) {
            collectPlaceholders(item, placeholders);
        }
        return;
    }
    if (value.typeId() == QMetaType::QString) {
        const QString text = value.toString().trimmed();
        if (text.startsWith("$") && text.size() > 1) {
            placeholders.insert(text.sliced(1));
        }
    }
}

bool collectNumericLimitViolation(const QVariant& value, QString& violation) {
    if (value.canConvert<double>() && (value.typeId() == QMetaType::Double ||
                                       value.typeId() == QMetaType::Float ||
                                       value.typeId() == QMetaType::Int ||
                                       value.typeId() == QMetaType::LongLong ||
                                       value.typeId() == QMetaType::UInt ||
                                       value.typeId() == QMetaType::ULongLong)) {
        const double numeric = value.toDouble();
        if (std::fabs(numeric) > kMaxAbsNumericValue) {
            violation = QString("numeric value exceeds max abs limit (%1)").arg(kMaxAbsNumericValue);
            return true;
        }
    }
    if (value.typeId() == QMetaType::QVariantMap) {
        const QVariantMap map = value.toMap();
        for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
            if (collectNumericLimitViolation(it.value(), violation)) {
                return true;
            }
        }
    } else if (value.typeId() == QMetaType::QVariantList) {
        const QVariantList list = value.toList();
        for (const auto& item : list) {
            if (collectNumericLimitViolation(item, violation)) {
                return true;
            }
        }
    }
    return false;
}

QVariantMap extractGraphRouteParameters(const QVariantMap& payload) {
    return payload.value("parameters").toMap();
}

QMap<QString, double> collectEvaluatedNumericParameters(const QVariantMap& parameters) {
    QMap<QString, double> numericParameters;
    for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
        if (it.value().canConvert<double>() &&
            (it.value().typeId() == QMetaType::Double ||
             it.value().typeId() == QMetaType::Float ||
             it.value().typeId() == QMetaType::Int ||
             it.value().typeId() == QMetaType::LongLong ||
             it.value().typeId() == QMetaType::UInt ||
             it.value().typeId() == QMetaType::ULongLong)) {
            numericParameters.insert(it.key(), it.value().toDouble());
        }
    }
    return numericParameters;
}

GeoPlatform::Parametric::CommandResult makeGateError(const GeoPlatform::Parametric::CommandEnvelope& command,
                                                   const QString& stage,
                                                   const QString& code,
                                                   const QString& message) {
    auto result = GeoPlatform::Parametric::makeErrorResult(code, message, command.modelId);
    GeoPlatform::Parametric::appendDiagnostic(result, "error", code, QString("[%1] %2").arg(stage, message));
    result.delta.insert("stage", stage);
    result.delta.insert("traceId", command.traceId);
    return result;
}

} // namespace

namespace GeoPlatform::Parametric {

CommandResult ParametricOrchestrator::runPreExecutionGates(const CommandEnvelope& command,
                                                           const QString& canonicalCommandType) const {
    const QVariantMap payload = command.payload;

    const QString payloadCommand = payload.value("command").toString().trimmed();
    if (payloadCommand.isEmpty() || payloadCommand != canonicalCommandType) {
        return makeGateError(command,
                             "schema",
                             ParametricErrors::kSchemaValidationFailed,
                             "payload.command must equal action command type");
    }

    if (!allowedCommands().contains(canonicalCommandType)) {
        return makeGateError(command,
                             "schema",
                             ParametricErrors::kSchemaValidationFailed,
                             QString("command '%1' is not allowed by schema").arg(canonicalCommandType));
    }

    const QString irVersion = payload.value("irVersion").toString().trimmed();
    const QRegularExpression versionRegex("^1\\.[0-9]+$");
    if (!versionRegex.match(irVersion).hasMatch()) {
        return makeGateError(command,
                             "schema",
                             ParametricErrors::kSchemaValidationFailed,
                             "irVersion must match 1.x");
    }

    const QVariantMap metadata = payload.value("metadata").toMap();
    if (metadata.value("traceId").toString().trimmed().isEmpty() ||
        metadata.value("promptId").toString().trimmed().isEmpty()) {
        return makeGateError(command,
                             "schema",
                             ParametricErrors::kSchemaValidationFailed,
                             "metadata.traceId and metadata.promptId are required");
    }

    if (metadata.value("capabilityProfile").toString().trimmed() != "capability_profile_v1") {
        return makeGateError(command,
                             "schema",
                             ParametricErrors::kSchemaValidationFailed,
                             "metadata.capabilityProfile must be capability_profile_v1");
    }

    const QString instanceId = payload.value("instanceId").toString().trimmed();
    const QString effectiveModelId = !command.modelId.trimmed().isEmpty() ? command.modelId.trimmed() : instanceId;

    const bool isCreate = canonicalCommandType == CommandNames::graphCreate();
    const bool isUpdate = canonicalCommandType == CommandNames::graphUpdateParameter();
    const bool isPreview = canonicalCommandType == CommandNames::graphPreview();
    const bool isUndo = canonicalCommandType == CommandNames::graphUndo();
    const bool isRedo = canonicalCommandType == CommandNames::graphRedo();
    const bool isHistory = canonicalCommandType == CommandNames::graphHistory();
    const bool isIrValidate = canonicalCommandType == CommandNames::irValidate();

    if (isCreate || isPreview) {
        const bool hasGraphRoute = payload.contains("graph");
        if (!hasGraphRoute) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "graph.create/graph.preview requires graph");
        }
        if (!payload.contains("parameters")) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "parameters is required for graph.create/graph.preview");
        }
        if (!payload.contains("options")) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "options is required for graph.create/graph.preview");
        }
    }

    if (isUpdate) {
        if (effectiveModelId.isEmpty()) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "instanceId/modelId is required for graph.update_parameter");
        }
        const bool hasPatchObject = payload.contains("parameterPatch") ||
                                    payload.contains("parameters") ||
                                    payload.contains("patch");
        const bool hasNameValuePair =
            !payload.value("parameterName").toString().trimmed().isEmpty() && payload.contains("value");
        if (!hasPatchObject && !hasNameValuePair) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "update_parameter requires parameterPatch/parameters/patch or {parameterName,value}");
        }
        if (!payload.contains("options")) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "options is required for graph.update_parameter");
        }
    }

    if (isUndo || isRedo || isHistory) {
        if (effectiveModelId.isEmpty()) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "instanceId/modelId is required for graph undo/redo/history");
        }
    }

    if (isPreview) {
        const QVariantMap options = payload.value("options").toMap();
        if (!options.value("dryRun").toBool()) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "graph.preview requires options.dryRun=true");
        }
    }

    if (isIrValidate) {
        const bool hasGraphRoute = payload.contains("graph") && payload.contains("parameters");
        if (!hasGraphRoute) {
            return makeGateError(command,
                                 "schema",
                                 ParametricErrors::kSchemaValidationFailed,
                                 "ir.validate requires {graph,parameters}");
        }
    }

    const QVariantMap parameters = payload.value("parameters").toMap();
    const QVariantMap parameterPatch = payload.value("parameterPatch").toMap();
    const QVariantMap graph = payload.value("graph").toMap();
    if (!graph.isEmpty()) {
        const QVariantList nodes = graph.value("nodes").toList();
        const QVariantList outputs = graph.value("outputs").toList();

        if (nodes.isEmpty()) {
            return makeGateError(command,
                                 "semantic",
                                 ParametricErrors::kSemanticValidationFailed,
                                 "graph.nodes must not be empty");
        }
        if (outputs.isEmpty()) {
            return makeGateError(command,
                                 "semantic",
                                 ParametricErrors::kSemanticValidationFailed,
                                 "graph.outputs must not be empty");
        }

        QSet<QString> nodeIdSet;
        for (const auto& nodeValue : nodes) {
            const QString nodeId = nodeValue.toMap().value("id").toString().trimmed();
            if (nodeId.isEmpty()) {
                return makeGateError(command,
                                     "semantic",
                                     ParametricErrors::kSemanticValidationFailed,
                                     "graph node id must not be empty");
            }
            if (nodeIdSet.contains(nodeId)) {
                return makeGateError(command,
                                     "semantic",
                                     ParametricErrors::kSemanticValidationFailed,
                                     QString("duplicated graph node id '%1'").arg(nodeId));
            }
            nodeIdSet.insert(nodeId);
        }

        QMap<QString, QStringList> dependencies;
        for (const auto& nodeValue : nodes) {
            const QVariantMap node = nodeValue.toMap();
            const QString nodeId = node.value("id").toString().trimmed();
            const QVariantList inputs = node.value("inputs").toList();
            QStringList refs;
            refs.reserve(inputs.size());
            for (const auto& inputValue : inputs) {
                const QString refId = inputValue.toString().trimmed();
                if (refId.isEmpty() || !nodeIdSet.contains(refId)) {
                    return makeGateError(command,
                                         "semantic",
                                         ParametricErrors::kSemanticValidationFailed,
                                         QString("graph input '%1' must reference existing node id").arg(refId));
                }
                refs.push_back(refId);
            }
            dependencies.insert(nodeId, refs);
        }

        for (const auto& outputValue : outputs) {
            const QString outputId = outputValue.toString().trimmed();
            if (outputId.isEmpty() || !nodeIdSet.contains(outputId)) {
                return makeGateError(command,
                                     "semantic",
                                     ParametricErrors::kSemanticValidationFailed,
                                     QString("graph output '%1' must reference existing node id").arg(outputId));
            }
        }

        QMap<QString, int> state;
        std::function<bool(const QString&)> visit = [&](const QString& nodeId) {
            const int nodeState = state.value(nodeId, 0);
            if (nodeState == 1) {
                return false;
            }
            if (nodeState == 2) {
                return true;
            }
            state.insert(nodeId, 1);
            for (const auto& dep : dependencies.value(nodeId)) {
                if (!visit(dep)) {
                    return false;
                }
            }
            state.insert(nodeId, 2);
            return true;
        };
        for (const auto& nodeId : nodeIdSet) {
            if (!visit(nodeId)) {
                return makeGateError(command,
                                     "semantic",
                                     ParametricErrors::kSemanticValidationFailed,
                                     "graph must be DAG (cycle detected)");
            }
        }

        QSet<QString> placeholders;
        for (const auto& nodeValue : nodes) {
            collectPlaceholders(nodeValue.toMap().value("args"), placeholders);
        }
        for (const auto& placeholder : placeholders) {
            if (!parameters.contains(placeholder)) {
                return makeGateError(command,
                                     "semantic",
                                     ParametricErrors::kSemanticValidationFailed,
                                     QString("parameter placeholder '$%1' not found in parameters").arg(placeholder));
            }
        }

        const auto& rules = operatorRules();
        for (const auto& nodeValue : nodes) {
            const QVariantMap node = nodeValue.toMap();
            const QString nodeId = node.value("id").toString().trimmed();
            const QString op = node.value("op").toString().trimmed();
            const QVariantMap args = node.value("args").toMap();
            const int inputCount = node.value("inputs").toList().size();

            if (op.isEmpty()) {
                continue;
            }

            auto ruleIt = rules.find(op);
            if (ruleIt == rules.end()) {
                continue;
            }
            const OperatorRule& rule = ruleIt.value();

            if (inputCount < rule.minInputs) {
                return makeGateError(command,
                                     "semantic",
                                     ParametricErrors::kValidationFailed,
                                     QString("graph node '%1' (op=%2) expects at least %3 input(s), got %4")
                                         .arg(nodeId, op)
                                         .arg(rule.minInputs)
                                         .arg(inputCount));
            }
            if (rule.maxInputs >= 0 && inputCount > rule.maxInputs) {
                return makeGateError(command,
                                     "semantic",
                                     ParametricErrors::kValidationFailed,
                                     QString("graph node '%1' (op=%2) expects at most %3 input(s), got %4")
                                         .arg(nodeId, op)
                                         .arg(rule.maxInputs)
                                         .arg(inputCount));
            }

            if (!rule.allowUnknownArgs) {
                const QStringList allowedKeys = allowedArgKeys(rule);
                for (auto argIt = args.constBegin(); argIt != args.constEnd(); ++argIt) {
                    if (allowedKeys.contains(argIt.key())) {
                        continue;
                    }
                    return makeGateError(command,
                                         "semantic",
                                         ParametricErrors::kValidationFailed,
                                         QString("graph node '%1' (op=%2) contains unsupported arg '%3'")
                                             .arg(nodeId, op, argIt.key()));
                }
            }

            for (const auto& argRule : rule.numericArgs) {
                QVariant rawValue;
                QString matchedKey;
                const bool found = resolveArgValueByRule(args, argRule, rawValue, matchedKey);
                if (!found) {
                    if (argRule.required) {
                        return makeGateError(command,
                                             "semantic",
                                             ParametricErrors::kValidationFailed,
                                             QString("graph node '%1' (op=%2) missing required numeric arg '%3'")
                                                 .arg(nodeId, op, argRule.canonicalKey));
                    }
                    continue;
                }

                QString numericError;
                if (!resolveNumericLike(rawValue, parameters, numericError)) {
                    return makeGateError(command,
                                         "semantic",
                                         ParametricErrors::kValidationFailed,
                                         QString("graph node '%1' (op=%2) arg '%3' invalid: %4")
                                             .arg(nodeId, op, matchedKey, numericError));
                }
            }
        }
    }

    QString numericViolation;
    if (collectNumericLimitViolation(parameters, numericViolation) ||
        collectNumericLimitViolation(parameterPatch, numericViolation)) {
        return makeGateError(command,
                             "semantic",
                             ParametricErrors::kSemanticValidationFailed,
                             numericViolation);
    }

    for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
        const QString key = it.key().toLower();
        if (!key.contains("thickness") && !key.contains("radius")) {
            continue;
        }
        if (!it.value().canConvert<double>()) {
            continue;
        }
        const double numeric = it.value().toDouble();
        if (key.contains("thickness") && numeric > 0.0 && numeric < kMinPositiveThicknessMm) {
            return makeGateError(command,
                                 "semantic",
                                 ParametricErrors::kSemanticValidationFailed,
                                 QString("parameter '%1' must be >= %2 mm")
                                     .arg(it.key())
                                     .arg(kMinPositiveThicknessMm));
        }
        if (key.contains("radius") && numeric > 0.0 && numeric < kMinPositiveRadiusMm) {
            return makeGateError(command,
                                 "semantic",
                                 ParametricErrors::kSemanticValidationFailed,
                                 QString("parameter '%1' must be >= %2 mm")
                                     .arg(it.key())
                                     .arg(kMinPositiveRadiusMm));
        }
    }

    if (!allowedCommands().contains(canonicalCommandType)) {
        return makeGateError(command,
                             "capability",
                             ParametricErrors::kCapabilityValidationFailed,
                             QString("command '%1' is not in capability profile").arg(canonicalCommandType));
    }

    if (!graph.isEmpty()) {
        const QVariantList nodes = graph.value("nodes").toList();
        const QSet<QString>& supported = supportedOperatorSet();
        for (const auto& nodeValue : nodes) {
            const QVariantMap node = nodeValue.toMap();
            const QString op = node.value("op").toString().trimmed();
            if (op.isEmpty()) {
                return makeGateError(command,
                                     "capability",
                                     ParametricErrors::kCapabilityValidationFailed,
                                     "graph node op must not be empty");
            }
            if (blockedOperators().contains(op)) {
                return makeGateError(command,
                                     "capability",
                                     ParametricErrors::kCapabilityValidationFailed,
                                     QString("operator '%1' is blocked by capability profile").arg(op));
            }

            for (const auto& blockedPrefix : blockedOperatorPrefixes()) {
                if (op.startsWith(blockedPrefix)) {
                    return makeGateError(command,
                                         "capability",
                                         ParametricErrors::kCapabilityValidationFailed,
                                         QString("operator '%1' uses blocked prefix '%2'").arg(op, blockedPrefix));
                }
            }

            if (!supported.contains(op)) {
                return makeGateError(command,
                                     "capability",
                                     ParametricErrors::kCapabilityValidationFailed,
                                     QString("operator '%1' is not implemented by GraphMeshExecutor").arg(op));
            }
        }
    }

    if (!graph.isEmpty()) {
        const QVariantList nodes = graph.value("nodes").toList();
        const QVariantList outputs = graph.value("outputs").toList();
        const QVariantList constraints = payload.value("constraints").toList();
        if (nodes.size() > kMaxNodes) {
            return makeGateError(command,
                                 "policy",
                                 ParametricErrors::kPolicyValidationFailed,
                                 QString("node budget exceeded: %1 > %2").arg(nodes.size()).arg(kMaxNodes));
        }
        if (outputs.size() > kMaxOutputs) {
            return makeGateError(command,
                                 "policy",
                                 ParametricErrors::kPolicyValidationFailed,
                                 QString("output budget exceeded: %1 > %2").arg(outputs.size()).arg(kMaxOutputs));
        }
        if (constraints.size() > kMaxConstraints) {
            return makeGateError(command,
                                 "policy",
                                 ParametricErrors::kPolicyValidationFailed,
                                 QString("constraint budget exceeded: %1 > %2")
                                     .arg(constraints.size())
                                     .arg(kMaxConstraints));
        }

        int booleanOps = 0;
        QMap<QString, QStringList> deps;
        for (const auto& nodeValue : nodes) {
            const QVariantMap node = nodeValue.toMap();
            const QString op = node.value("op").toString();
            if (op.startsWith("boolean.")) {
                ++booleanOps;
            }
            QStringList refs;
            for (const auto& input : node.value("inputs").toList()) {
                refs.push_back(input.toString());
            }
            deps.insert(node.value("id").toString(), refs);
        }
        if (booleanOps > kMaxBooleanOps) {
            return makeGateError(command,
                                 "policy",
                                 ParametricErrors::kPolicyValidationFailed,
                                 QString("boolean op budget exceeded: %1 > %2")
                                     .arg(booleanOps)
                                     .arg(kMaxBooleanOps));
        }

        QMap<QString, int> memoDepth;
        std::function<int(const QString&)> depth = [&](const QString& nodeId) {
            if (memoDepth.contains(nodeId)) {
                return memoDepth.value(nodeId);
            }
            int maxInputDepth = 0;
            for (const auto& dep : deps.value(nodeId)) {
                maxInputDepth = std::max(maxInputDepth, depth(dep));
            }
            const int nodeDepth = maxInputDepth + 1;
            memoDepth.insert(nodeId, nodeDepth);
            return nodeDepth;
        };
        int graphDepth = 0;
        for (const auto& nodeId : listNodeIds(nodes)) {
            graphDepth = std::max(graphDepth, depth(nodeId));
        }
        if (graphDepth > kMaxGraphDepth) {
            return makeGateError(command,
                                 "policy",
                                 ParametricErrors::kPolicyValidationFailed,
                                 QString("graph depth budget exceeded: %1 > %2")
                                     .arg(graphDepth)
                                     .arg(kMaxGraphDepth));
        }
    }

    const QVariantMap options = payload.value("options").toMap();
    const int timeoutMs = options.value("timeoutMs", kMaxTimeoutMs).toInt();
    if (timeoutMs > kMaxTimeoutMs) {
        return makeGateError(command,
                             "policy",
                             ParametricErrors::kPolicyValidationFailed,
                             QString("timeoutMs exceeds profile limit: %1 > %2")
                                 .arg(timeoutMs)
                                 .arg(kMaxTimeoutMs));
    }
    const int maxTriangles = options.value("maxTriangles", kMaxTriangles).toInt();
    if (maxTriangles > kMaxTriangles) {
        return makeGateError(command,
                             "policy",
                             ParametricErrors::kPolicyValidationFailed,
                             QString("maxTriangles exceeds profile limit: %1 > %2")
                                 .arg(maxTriangles)
                                 .arg(kMaxTriangles));
    }

    return makeSuccessResult(command.modelId, -1, -1, "pre-execution gates passed");
}

ParametricOrchestrator::ParametricOrchestrator(ParametricModelRepository& repository)
    : m_repository(repository),
      m_versionCommitCoordinator(repository) {}

CommandResult ParametricOrchestrator::executeCommand(const CommandEnvelope& command) {
    const QString commandType = CommandNames::canonicalActionType(command.commandType);
    if (!allowedCommands().contains(commandType)) {
        return makeErrorResult(ParametricErrors::kUnknownCommand,
                               QString("Unsupported command type: %1").arg(command.commandType),
                               command.modelId);
    }

    const CommandResult gateResult = runPreExecutionGates(command, commandType);
    if (!gateResult.success) {
        return gateResult;
    }

    if (commandType == CommandNames::graphCreate()) {
        return handleModelCreate(command);
    }
    if (commandType == CommandNames::graphUpdateParameter()) {
        return handleModelUpdateParameter(command);
    }
    if (commandType == CommandNames::graphUndo()) {
        return handleModelUndo(command);
    }
    if (commandType == CommandNames::graphRedo()) {
        return handleModelRedo(command);
    }
    if (commandType == CommandNames::graphPreview()) {
        return handleGraphPreview(command);
    }
    if (commandType == CommandNames::graphHistory()) {
        QueryEnvelope historyQuery;
        historyQuery.queryType = CommandNames::graphHistory();
        historyQuery.modelId = command.modelId;
        historyQuery.payload = command.payload;
        return handleModelHistoryQuery(historyQuery);
    }
    if (commandType == CommandNames::irValidate()) {
        return handleIrValidate(command);
    }

    return makeErrorResult(ParametricErrors::kUnknownCommand,
                           QString("Unsupported command type: %1").arg(command.commandType),
                           command.modelId);
}

CommandResult ParametricOrchestrator::executeQuery(const QueryEnvelope& query) {
    const QString queryType = CommandNames::canonicalQueryType(query.queryType);
    if (queryType == CommandNames::graphHistory()) {
        return handleModelHistoryQuery(query);
    }
    if (queryType == CommandNames::capabilityList() ||
        queryType == CommandNames::capabilityDescribe()) {
        return handleDescribeCapabilityQuery(query);
    }

    return makeErrorResult(ParametricErrors::kUnknownCommand,
                           QString("Unsupported query type: %1").arg(query.queryType),
                           query.modelId);
}

CommandResult ParametricOrchestrator::handleGraphCreate(const CommandEnvelope& command,
                                                        const QVariantMap& rawPayload,
                                                        bool recordHistory) {
    CommandResult versionError;
    if (!checkExpectedVersion(command, versionError)) {
        return versionError;
    }

    const QVariantMap graph = rawPayload.value("graph").toMap();
    const QVariantMap parameters = extractGraphRouteParameters(rawPayload);
    const QVariantList constraints = rawPayload.value("constraints").toList();

    GraphExecutionResult graphResult = m_graphExecutor.execute(graph, parameters, constraints);
    if (!graphResult.success) {
        CommandResult error = makeErrorResult(graphResult.errorCode, graphResult.message, command.modelId);
        appendDiagnostics(error.diagnostics, graphResult.diagnostics);
        return error;
    }

    FeatureBuildOutput buildOutput;
    buildOutput.triangles = graphResult.triangles;
    buildOutput.buildStrategy = "GraphMeshExecutor";
    buildOutput.usesOccKernel = false;

    const TessellationOutput tessellation = m_tessellationService.tessellate(buildOutput);
    const QVariantMap options = rawPayload.value("options").toMap();
    const bool dryRun = command.dryRun || options.value("dryRun", false).toBool();

    if (dryRun) {
        CommandResult dryRunResult = makeSuccessResult(command.modelId,
                                                       -1,
                                                       -1,
                                                       QString("Dry run succeeded: %1 graph evaluated and tessellated")
                                                           .arg(CommandNames::graphCreate()));
        dryRunResult.delta.insert("featureGraphHash", graphResult.graphHash);
        dryRunResult.delta.insert("meshHash", tessellation.meshHash);
        dryRunResult.delta.insert("triangleCount", static_cast<qulonglong>(tessellation.triangles.size()));
        dryRunResult.delta.insert("routeType", "graph");
        appendDiagnostics(dryRunResult.diagnostics, graphResult.diagnostics);
        return dryRunResult;
    }

    QVariantMap effectiveRawParameters = parameters;
    effectiveRawParameters.insert("graph", graph);
    const QString displayName = parameters.value("displayName", rawPayload.value("displayName")).toString().trimmed();
    if (!displayName.isEmpty()) {
        effectiveRawParameters.insert("displayName", displayName);
    }

    VersionCommitCoordinator::CommitContext commitContext;
    commitContext.requestedModelId = command.modelId;
    commitContext.displayName = displayName.isEmpty() ? "GraphModel" : displayName;
    commitContext.featureType = "GraphModel";
    commitContext.rawParameters = effectiveRawParameters;
    commitContext.evaluatedParametersMm = collectEvaluatedNumericParameters(parameters);
    commitContext.featureGraphHash = graphResult.graphHash;
    commitContext.meshHash = tessellation.meshHash;
    commitContext.brepHash.clear();
    commitContext.triangles = tessellation.triangles;

    CommandResult committed = m_versionCommitCoordinator.commitCreatedModel(commitContext);
    appendDiagnostics(committed.diagnostics, graphResult.diagnostics);
    if (!committed.success) {
        return committed;
    }

    committed.delta.insert("routeType", "graph");
    committed.delta.insert("featureType", "GraphModel");
    committed.delta.insert("kernelBackend", "GraphMeshExecutor");
    committed.delta.insert("path",
                           "GeometryCommandBridge->GeometryCommandGateway->TransactionAdapter->ParametricOrchestrator->GraphMeshExecutor");

    if (recordHistory) {
        if (!m_repository.appendCreateCommand(committed.modelId, command, effectiveRawParameters)) {
            appendDiagnostic(committed,
                             "warning",
                             ParametricErrors::kValidationFailed,
                             "History log append failed after graph create commit");
        }
    }
    attachHistorySnapshotDelta(committed);
    return committed;
}

CommandResult ParametricOrchestrator::handleModelCreate(const CommandEnvelope& command,
                                                        const QVariantMap* payloadOverride,
                                                        bool recordHistory) {
    const QVariantMap rawPayload = payloadOverride ? *payloadOverride : command.payload;
    if (!rawPayload.contains("graph")) {
        return makeErrorResult(ParametricErrors::kSchemaValidationFailed,
                               "graph.create requires payload.graph",
                               command.modelId);
    }
    return handleGraphCreate(command, rawPayload, recordHistory);
}

CommandResult ParametricOrchestrator::handleModelUpdateParameter(const CommandEnvelope& command) {
    const QString modelId = command.modelId.trimmed();
    if (modelId.isEmpty()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("%1 requires model_id/modelId").arg(CommandNames::graphUpdateParameter()));
    }

    const auto state = m_repository.getModel(modelId);
    if (!state.has_value()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("model '%1' was not found").arg(modelId),
                               modelId);
    }

    CommandResult versionError;
    if (!checkExpectedVersion(command, versionError)) {
        return versionError;
    }

    m_repository.ensureHistorySeeded(modelId, state->rawParameters);
    const auto snapshot = m_repository.getHistorySnapshot(modelId);
    if (!snapshot.has_value()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("history snapshot unavailable for model '%1'").arg(modelId),
                               modelId);
    }

    QString patchError;
    const QVariantMap patch = m_payloadNormalizer.extractUpdatePatch(command.payload, patchError);
    if (!patchError.isEmpty()) {
        return makeErrorResult(ParametricErrors::kValidationFailed, patchError, modelId);
    }

    QVariantMap targetPayload = snapshot->effectiveRawParameters;
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        targetPayload.insert(it.key(), it.value());
    }

    if (!targetPayload.contains("displayName") && !state->name.isEmpty()) {
        targetPayload.insert("displayName", state->name);
    }

    CommandEnvelope replayCommand = command;
    replayCommand.commandType = CommandNames::graphCreate();
    replayCommand.payload = targetPayload;
    CommandResult rebuilt = handleModelCreate(replayCommand, &targetPayload, false);
    if (!rebuilt.success) {
        return rebuilt;
    }

    if (!m_repository.appendUpdateCommand(modelId, command, patch)) {
        appendDiagnostic(rebuilt,
                         "warning",
                         ParametricErrors::kValidationFailed,
                         QString("History log append failed for %1").arg(CommandNames::graphUpdateParameter()));
    }

    rebuilt.message = QString("%1 rebuilt model and advanced parametric history cursor")
                          .arg(CommandNames::graphUpdateParameter());
    rebuilt.delta.insert("updatedPatch", patch);
    attachHistorySnapshotDelta(rebuilt);
    return rebuilt;
}

CommandResult ParametricOrchestrator::handleModelUndo(const CommandEnvelope& command) {
    const QString modelId = command.modelId.trimmed();
    if (modelId.isEmpty()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("%1 requires model_id/modelId").arg(CommandNames::graphUndo()));
    }

    const auto state = m_repository.getModel(modelId);
    if (!state.has_value()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("model '%1' was not found").arg(modelId),
                               modelId);
    }

    CommandResult versionError;
    if (!checkExpectedVersion(command, versionError)) {
        return versionError;
    }

    m_repository.ensureHistorySeeded(modelId, state->rawParameters);
    const auto snapshot = m_repository.getHistorySnapshot(modelId);
    if (!snapshot.has_value() || !snapshot->canUndo) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("model '%1' has no parametric undo entry").arg(modelId),
                               modelId);
    }

    const int targetCursor = snapshot->cursor - 1;
    const auto targetPayloadOpt = m_repository.resolveEffectivePayload(modelId, targetCursor);
    if (!targetPayloadOpt.has_value()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("failed to resolve undo payload for model '%1'").arg(modelId),
                               modelId);
    }

    QVariantMap targetPayload = *targetPayloadOpt;
    if (!targetPayload.contains("displayName") && !state->name.isEmpty()) {
        targetPayload.insert("displayName", state->name);
    }

    CommandEnvelope replayCommand = command;
    replayCommand.commandType = CommandNames::graphCreate();
    replayCommand.payload = targetPayload;
    CommandResult rebuilt = handleModelCreate(replayCommand, &targetPayload, false);
    if (!rebuilt.success) {
        return rebuilt;
    }

    if (!m_repository.setHistoryCursor(modelId, targetCursor)) {
        appendDiagnostic(rebuilt,
                         "warning",
                         ParametricErrors::kValidationFailed,
                         QString("Failed to move history cursor during %1").arg(CommandNames::graphUndo()));
    }

    rebuilt.message = QString("%1 rebuilt model from command log cursor").arg(CommandNames::graphUndo());
    attachHistorySnapshotDelta(rebuilt);
    return rebuilt;
}

CommandResult ParametricOrchestrator::handleModelRedo(const CommandEnvelope& command) {
    const QString modelId = command.modelId.trimmed();
    if (modelId.isEmpty()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("%1 requires model_id/modelId").arg(CommandNames::graphRedo()));
    }

    const auto state = m_repository.getModel(modelId);
    if (!state.has_value()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("model '%1' was not found").arg(modelId),
                               modelId);
    }

    CommandResult versionError;
    if (!checkExpectedVersion(command, versionError)) {
        return versionError;
    }

    m_repository.ensureHistorySeeded(modelId, state->rawParameters);
    const auto snapshot = m_repository.getHistorySnapshot(modelId);
    if (!snapshot.has_value() || !snapshot->canRedo) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("model '%1' has no parametric redo entry").arg(modelId),
                               modelId);
    }

    const int targetCursor = snapshot->cursor + 1;
    const auto targetPayloadOpt = m_repository.resolveEffectivePayload(modelId, targetCursor);
    if (!targetPayloadOpt.has_value()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("failed to resolve redo payload for model '%1'").arg(modelId),
                               modelId);
    }

    QVariantMap targetPayload = *targetPayloadOpt;
    if (!targetPayload.contains("displayName") && !state->name.isEmpty()) {
        targetPayload.insert("displayName", state->name);
    }

    CommandEnvelope replayCommand = command;
    replayCommand.commandType = CommandNames::graphCreate();
    replayCommand.payload = targetPayload;
    CommandResult rebuilt = handleModelCreate(replayCommand, &targetPayload, false);
    if (!rebuilt.success) {
        return rebuilt;
    }

    if (!m_repository.setHistoryCursor(modelId, targetCursor)) {
        appendDiagnostic(rebuilt,
                         "warning",
                         ParametricErrors::kValidationFailed,
                         QString("Failed to move history cursor during %1").arg(CommandNames::graphRedo()));
    }

    rebuilt.message = QString("%1 rebuilt model from command log cursor").arg(CommandNames::graphRedo());
    attachHistorySnapshotDelta(rebuilt);
    return rebuilt;
}

CommandResult ParametricOrchestrator::handleGraphPreview(const CommandEnvelope& command) {
    CommandEnvelope previewCommand = command;
    previewCommand.dryRun = true;
    return handleModelCreate(previewCommand, nullptr, false);
}

CommandResult ParametricOrchestrator::handleIrValidate(const CommandEnvelope& command) const {
    CommandResult result = makeSuccessResult(command.modelId,
                                             -1,
                                             -1,
                                             QString("%1 validation passed").arg(CommandNames::irValidate()));
    result.delta.insert("validatedCommand", command.payload.value("command"));
    result.delta.insert("instanceId", command.payload.value("instanceId"));
    result.delta.insert("capabilityProfile",
                        command.payload.value("metadata").toMap().value("capabilityProfile"));
    return result;
}

CommandResult ParametricOrchestrator::handleModelHistoryQuery(const QueryEnvelope& query) {
    const QString modelId = query.modelId.trimmed();
    if (modelId.isEmpty()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("%1 query requires model_id/modelId").arg(CommandNames::graphHistory()));
    }

    const auto state = m_repository.getModel(modelId);
    if (!state.has_value()) {
        return makeErrorResult(ParametricErrors::kValidationFailed,
                               QString("model '%1' was not found").arg(modelId),
                               modelId);
    }

    m_repository.ensureHistorySeeded(modelId, state->rawParameters);
    CommandResult result = makeSuccessResult(modelId,
                                             state->currentVersion,
                                             state->currentVersion,
                                             QString("%1 snapshot ready").arg(CommandNames::graphHistory()));
    attachHistorySnapshotDelta(result);
    return result;
}

CommandResult ParametricOrchestrator::handleDescribeCapabilityQuery(const QueryEnvelope& query) const {
    CommandResult result = makeSuccessResult(query.modelId, -1, -1, "graph capability schema ready");

    const QVariantList allowedPrefixList = supportedOperatorPrefixList();
    QVariantList blockedPrefixList;
    for (const auto& prefix : blockedOperatorPrefixes()) {
        blockedPrefixList.push_back(prefix);
    }
    const QVariantList allowedOperatorList = supportedOperatorsVariantList();
    QVariantList blockedOperatorList;
    for (const auto& op : blockedOperators()) {
        blockedOperatorList.push_back(op);
    }

    QVariantMap graphRoute;
    graphRoute.insert("create", "parametric.graph.create");
    graphRoute.insert("preview", "parametric.graph.preview");
    graphRoute.insert("required", QVariantList {"graph", "parameters", "options"});
    graphRoute.insert("allowedOperatorPrefixes", allowedPrefixList);
    graphRoute.insert("blockedOperatorPrefixes", blockedPrefixList);
    graphRoute.insert("implementedOperators", allowedOperatorList);
    graphRoute.insert("allowedOperators", allowedOperatorList);
    graphRoute.insert("blockedOperators", blockedOperatorList);
    graphRoute.insert("operatorSchemas", buildOperatorSchemasVariant());

    result.delta.insert("runtimeRoute", "graph");
    result.delta.insert("graphRoute", graphRoute);
    return result;
}

void ParametricOrchestrator::attachHistorySnapshotDelta(CommandResult& result) const {
    if (result.modelId.trimmed().isEmpty()) {
        return;
    }

    const auto snapshot = m_repository.getHistorySnapshot(result.modelId);
    if (!snapshot.has_value()) {
        return;
    }

    result.delta.insert("historyCursor", snapshot->cursor);
    result.delta.insert("historyTotalCommands", snapshot->totalCommands);
    result.delta.insert("historyCanUndo", snapshot->canUndo);
    result.delta.insert("historyCanRedo", snapshot->canRedo);
    result.delta.insert("historyEffectiveRawParameters", snapshot->effectiveRawParameters);
    result.delta.insert("historyAppliedCommandTypes", toVariantList(snapshot->appliedCommandTypes));
    result.delta.insert("historyPendingCommandTypes", toVariantList(snapshot->pendingCommandTypes));
}

bool ParametricOrchestrator::checkExpectedVersion(const CommandEnvelope& command,
                                                  CommandResult& outError) const {
    if (command.expectedVersion < 0) {
        return true;
    }

    const auto state = m_repository.getModel(command.modelId);
    const qint64 currentVersion = state.has_value() ? state->currentVersion : 0;
    if (command.expectedVersion == currentVersion) {
        return true;
    }

    outError = makeErrorResult(
        ParametricErrors::kExpectedVersionMismatch,
        QString("expected_version mismatch: expected=%1 current=%2")
            .arg(command.expectedVersion)
            .arg(currentVersion),
        command.modelId);
    outError.delta.insert("current_version", currentVersion);
    return false;
}

} // namespace GeoPlatform::Parametric
