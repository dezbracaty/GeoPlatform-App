#pragma once

#include <Foundation/SettingsBase.hpp>

namespace GeoPlatform {

class ApplicationSettingsFile final : public SettingsBase {
public:
    ApplicationSettingsFile() : SettingsBase(QStringLiteral("GeoPlatform.ini")) {}
};

class KeyboardShortcutSettingsFile final : public SettingsBase {
public:
    KeyboardShortcutSettingsFile() : SettingsBase(QStringLiteral("keyboard_shortcuts.json")) {}
};

class SlicingSettingsDirectory final : public SettingsBase {
public:
    SlicingSettingsDirectory() : SettingsBase(QStringLiteral("slicing")) {}
};

} // namespace GeoPlatform
