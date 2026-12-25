#include "ApplicationModuleRegistration.hpp"
#include "PrinterSwitchTestSupport.hpp"
#include "SliceSettingsBridge.hpp"
#include "SlicingBackend.hpp"

#include <QGuiApplication>
#include <QQuickStyle>
#include <QTemporaryDir>
#include <QTest>
#include <QtQml/QQmlExtensionPlugin>
#include <cstdlib>
#include <iostream>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

int main(int argc, char** argv) {
    // Do not read or change the user's persisted printer selection.
    qputenv("GEOPLATFORM_JOURNAL_SESSION", "1");
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    const auto fail = [](const char* message) { std::cerr << message << '\n'; return EXIT_FAILURE; };
    QTemporaryDir preferences;
    if (!preferences.isValid()) return fail("Could not create isolated fiber settings");
    qputenv("GEOPLATFORM_CONFIG_ROOT", preferences.path().toUtf8());
    registerApplicationModules();
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral(PRINTER_TEST_IMPORTS));
    auto window = PrinterSwitchTestSupport::ensureWindow(engine);
    auto* settings = SliceSettingsBridge::instance();
    const auto machine = QStringLiteral("CFSYS Alpha500 Printer");
    const auto variant = QStringLiteral("0.4");
    if (!PrinterSwitchTestSupport::selectMachine(machine, variant) ||
        !QTest::qWaitFor([settings] { return !settings->machinePreparationPending(); }, 15000) ||
        settings->selectedMachineModelId() != machine ||
        settings->selectedMachineVariantId() != variant)
        return fail("Could not prepare the CFSYS printer fixture");
    if (!settings->selectProcessPreset("CCF&CIRON @CFSYS"))
        return fail("Could not activate the CFSYS process fixture");
    const auto widthSchema = settings->getSettingSchema("fiber_width");
    if (widthSchema.isEmpty() || widthSchema.value("label") != "Fiber width" ||
        widthSchema.value("mode") != "basic" ||
        widthSchema.value("pageTitle") != "Continuous fiber" ||
        !settings->getSettingSchema("reinforced_perimeters_extrusion_width").isEmpty() ||
        !settings->getSettingSchema("reinforced_infill_extrusion_width").isEmpty())
        return fail("Fiber width is not the sole basic-mode fiber width control");
    settings->markCurrentAsSliced();
    settings->setSetting("fiber_width", 1.2);
    const auto widthSnapshot = GeoPlatform::SlicingBackend::instance().configSnapshot();
    if (!settings->hasPendingReslice() || !widthSnapshot || widthSnapshot->value("fiber_width") != "1.2")
        return fail("Fiber width did not reach the slicer or invalidate the previous slice");
    settings->setSetting("fiber_width", 0.0);
    if (settings->getSetting("fiber_width").toDouble() != 1.2)
        return fail("Invalid zero fiber width replaced the configured value");
    const QString key = QStringLiteral("fiber_fill_debug");
    const auto schema = settings->getSettingSchema(key);
    if (schema.isEmpty() || schema.value("control") != "switch" ||
        schema.value("mode") != "basic" || schema.value("pageTitle") != "Continuous fiber" ||
        !schema.value("visible").toBool())
        return fail("Fiber debug is not a visible basic-mode process switch");
    const auto page = settings->getPageSchema(schema.value("tab").toString(), schema.value("page").toString(), false);
    bool found = false;
    for (const auto& section : page)
        for (const auto& row : section.toMap().value("rows").toList())
            if (row.toMap().value("key") == key) found = true;
    if (!found) return fail("The real process parameter page omitted fiber debug");
    if (settings->getSetting(key).toBool()) return fail("Fiber debug must default to disabled");
    settings->setSetting("generate_reinforced_infills", true);
    settings->markCurrentAsSliced();
    settings->setSetting(key, true);
    auto captured = GeoPlatform::SlicingBackend::instance().configSnapshot();
    if (!settings->hasPendingReslice() || !captured || captured->value("fiber_fill_debug") != "1")
        return fail("Process switch did not reach the slicer configuration and invalidate the slice");
    settings->setSetting(key, false);
    const auto disabled = GeoPlatform::SlicingBackend::instance().configSnapshot();
    if (!disabled || disabled->value("fiber_fill_debug") != "0" || captured->value("fiber_fill_debug") != "1")
        return fail("Process switch failed to reset or mutated the captured slice configuration");
    std::cout << "Fiber debug process schema, configuration capture and reslice checks passed\n";
    return EXIT_SUCCESS;
}
