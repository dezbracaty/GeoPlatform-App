#include "FiberMaskHandler.hpp"
#include <SliceSettingsBridge.hpp>
#include <SlicingBackend.hpp>
#include <algorithm>

void FiberMaskHandler::loadConfig() {
    const auto snapshot = GeoPlatform::SlicingBackend::instance().configSnapshot();
    m_config = libslicer::Config::for_overrides(
        snapshot ? *snapshot : libslicer::Config::defaults().snapshot(),
        libslicer::ConfigScope::FiberMask);
    const auto report = [&](const libslicer::SettingsResult& result) {
        for (const auto& diagnostic : result.diagnostics)
            m_parameterErrors[QString::fromStdString(diagnostic.key)] =
                QString::fromStdString(diagnostic.message);
    };
    const auto result = m_config->load_overrides(m_draft.parameterOverrides);
    if (!result) report(result);
    else m_draft.parameterOverrides = m_config->serialize_overrides();
    m_parameterItems = m_config->settings(libslicer::ConfigScope::FiberMask);
    m_parameterRows = SliceSettingsBridge::draftProcessSettings(m_parameterItems);
}
QVariantList FiberMaskHandler::parameterProjection() const {
    if (m_parameterErrors.isEmpty())
        return m_parameterRows;
    auto parameters = m_parameterRows;
    for (auto& entry : parameters) {
        auto row = entry.toMap();
        const auto key = row.value("key").toString();
        const auto error = m_parameterErrors.value(key);
        if (error.isEmpty())
            continue;
        row.insert("error", error);
        if (m_invalidParameterInputs.contains(key))
            row.insert("value", m_invalidParameterInputs.value(key));
        entry = std::move(row);
    }
    return parameters;
}
QString FiberMaskHandler::parameterError() const {
    return m_parameterErrors.isEmpty() ? QString() : m_parameterErrors.first();
}
void FiberMaskHandler::updateParameter(const QVariantMap& values) {
    const auto key = values.value("key").toString();
    const auto name = key.toStdString();
    const auto item = std::find_if(m_parameterItems.begin(), m_parameterItems.end(),
                                  [&](const auto& option) { return option.key == name; });
    if (item == m_parameterItems.end())
        return;
    auto candidate = *m_config;
    const auto input = values.value("value");
    auto value = input.toString().trimmed();
    if (item->type == libslicer::SettingType::Boolean && input.metaType().id() == QMetaType::Bool)
        value = input.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    else if (item->type == libslicer::SettingType::Percent && !value.endsWith(QLatin1Char('%')))
        value += QLatin1Char('%');
    const bool inherit = values.value("inherit").toBool();
    const auto result = inherit ? candidate.reset(name)
        : candidate.set(libslicer::ConfigScope::FiberMask, name, value.toStdString());
    if (!result) {
        m_invalidParameterInputs[key] = input.toString();
        m_parameterErrors[key] = result.diagnostics.empty()
            ? tr("Invalid fiber parameter.")
            : QString::fromStdString(result.diagnostics.front().message);
        return;
    }
    m_draft.parameterOverrides = candidate.serialize_overrides();
    m_invalidParameterInputs.remove(key);
    m_parameterErrors.remove(key);
    loadConfig();
}
