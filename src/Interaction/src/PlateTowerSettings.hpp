#pragma once

#include <libslicer/api/Library.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>

namespace PlateTowerSettings {
inline constexpr std::array<std::string_view, 3> keys{
    "wipe_tower_x", "wipe_tower_y", "wipe_tower_position_mode"};
using Row = std::array<std::string, keys.size()>;

// These SDK options serialize homogeneous scalar vectors separated by commas.
inline std::string at(std::string_view values, std::size_t row) {
    const auto first = values.substr(0, values.find(','));
    for (std::size_t i = 0; i < row; ++i) {
        const auto separator = values.find(',');
        if (separator == std::string_view::npos) return std::string(first);
        values.remove_prefix(separator + 1);
    }
    return std::string(values.substr(0, values.find(',')));
}

inline Row capture(const libslicer::ConfigSnapshot& config, libslicer::ProjectPlate& plate) {
    if (plate.native_plate_index < 0) throw std::invalid_argument("Invalid native plate index");
    const auto source = static_cast<std::size_t>(plate.native_plate_index);
    static const auto defaults = libslicer::Config::defaults().snapshot();
    Row row;
    std::array<bool, keys.size()> overridden{};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto entry = std::find_if(plate.settings.begin(), plate.settings.end(), [&](const auto& setting) {
            return setting.first == keys[i];
        });
        overridden[i] = entry != plate.settings.end();
        const auto inherited = config.value(keys[i]);
        const auto& values = overridden[i] ? entry->second : inherited.value_or("");
        row[i] = at(values, source);
        if (row[i].empty()) row[i] = defaults.value(keys[i]).value_or("");
    }
    const auto hasCoordinates = [&](std::string_view key) {
        const auto value = config.value(key);
        return value && !value->empty();
    };
    if (!overridden[2] &&
        (overridden[0] || overridden[1] ||
         (!config.value(keys[2]) && (hasCoordinates(keys[0]) || hasCoordinates(keys[1])))))
        row[2] = "manual";
    plate.settings.erase(std::remove_if(plate.settings.begin(), plate.settings.end(), [](const auto& setting) {
        return std::find(keys.begin(), keys.end(), setting.first) != keys.end();
    }), plate.settings.end());
    return row;
}

inline libslicer::ConfigSnapshot project(const libslicer::ConfigSnapshot& source, const std::vector<Row>& rows) {
    if (rows.empty()) return source;
    std::vector<std::pair<std::string, std::string>> patch;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        std::string values;
        for (const auto& row : rows) {
            if (!values.empty()) values += ',';
            values += row[i];
        }
        patch.emplace_back(keys[i], std::move(values));
    }
    auto config = libslicer::Config::for_overrides(source, libslicer::ConfigScope::Full);
    const auto applied = config.apply_patch(patch);
    if (!applied) throw std::runtime_error(applied.diagnostics.front().message);
    return config.snapshot();
}
}
