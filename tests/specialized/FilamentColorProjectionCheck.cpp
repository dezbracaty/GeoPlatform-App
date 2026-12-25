#include "DBRelationsRegistration.hpp"
#include <AppDBTypes.hpp>
#include "AppDBRegistration.hpp"
#include "SliceSettingsBridge.hpp"
#include "SlicerSelectionTestFile.hpp"
#include "ApplicationModuleRegistration.hpp"
#include "PrinterSwitchTestSupport.hpp"

#include <DocumentManager.hpp>
#include "TestModelGraphFixture.hpp"
#include <ModelFilamentSlotResolver.hpp>
#include <ModelRenderAppearanceResolver.hpp>
#include <ModelObjectDB.hpp>
#include <ModelSurfaceColorDB.hpp>
#include <SlicingConfigDB.hpp>
#include <TransDBSerialization.hpp>

#include <QColor>
#include <QGuiApplication>
#include <QJsonArray>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QtQml/QQmlExtensionPlugin>

#include <cstdlib>
#include <cmath>
#include <iostream>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

bool near(float lhs, float rhs) {
    return std::fabs(lhs - rhs) < 1.0e-5f;
}

bool sameColor(const Vector3& lhs, const Vector3& rhs) {
    return near(lhs.x, rhs.x) && near(lhs.y, rhs.y) && near(lhs.z, rhs.z);
}

} // namespace

int main(int argc, char** argv) {
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication application(argc, argv);
    QTemporaryDir preferences;
    if (!preferences.isValid()) return fail("unable to isolate remembered printer settings");
    qputenv("GEOPLATFORM_CONFIG_ROOT", preferences.path().toUtf8());
    registerApplicationModules();

    auto* settings = SliceSettingsBridge::instance();
    auto* document = DocumentManager::instance();
    if (!settings || !document) return fail("filament projection infrastructure is unavailable");

    const auto configs = document->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
    if (configs.size() != 1) return fail("active slicing config is not a singleton");
    const auto config = std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(
        configs.front());
    if (!config) return fail("active slicing config has the wrong type");

    const auto modelGraph = createTestModelGraph();
    auto mesh = modelGraph.instance;
    auto part = modelGraph.part;
    auto colors = trans::TransDB::create<ModelSurfaceColorDB>();
    if (part && colors) {
        document->attachOwnedChild(
            part->getDBInstanceID(), colors->getDBInstanceID(),
            ModelPartDB::kSurfaceColorsRelation);
    }
    if (!mesh || !part || !colors ||
        part->surfaceColors() != colors) {
        return fail("failed to create a surface-colored model");
    }
    mesh->setSlicingConfigDBId(config->getDBInstanceID());
    part->setDefaultFilamentSlot(2);
    const auto material = part->getMaterial();
    if (!material) return fail("model part material is unavailable");
    const Vector3 originalDiffuse = material->getDiffuseColor();
    const auto sourceBytes = std::make_shared<const GlbAssetData::Bytes>(
        GlbAssetData::Bytes{0x67, 0x6c, 0x54, 0x46});
    const auto sourceAsset = std::make_shared<const GlbAssetData>(
        sourceBytes, GlbAssetMetadata{});
    if (!modelGraph.object ||
        !modelGraph.object->publishGlbSourceAsset(sourceAsset)) {
        return fail("model object did not retain its authored GLB source");
    }
    const std::vector<std::shared_ptr<const ModelPartDB>> modelParts{part};

    const QColor firstColor(QStringLiteral("#E53935"));
    const QColor secondColor(QStringLiteral("#2474D8"));
    int instancePaletteInvalidations = 0;
    const auto listenerId = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.id == mesh->getDBInstanceID() &&
                change.changeType == ChangeType::PROPERTY_CHANGED &&
                change.propertyName ==
                    ModelInstanceDB::kSlicingConfigRelation) {
                ++instancePaletteInvalidations;
            }
        });
    if (!settings->setFilamentSlotCount(2) ||
        !settings->setFilamentColor(0, firstColor) ||
        !settings->setFilamentColor(1, secondColor)) {
        document->removeChangeListener(listenerId);
        return fail("libslicer rejected the filament color projection setup");
    }
    document->removeChangeListener(listenerId);

    const auto filaments = config->getFilaments();
    if (config->getActiveRevision() == 0 || filaments.size() != 2 ||
        filaments[1].color != secondColor || filaments[1].index != 1) {
        return fail("libslicer colors did not propagate to the typed slicing config");
    }

    if (material->getDiffuseColor() != originalDiffuse) {
        return fail("instance palette polluted the shared part material");
    }

    config->setDefaultFilamentSlot(2);
    const Vector3 inheritedColor =
        GeoPlatform::Rendering::resolveModelDisplayColor(
        *part, material.get(), config.get());
    const auto inheritedSlot = GeoPlatform::Slicing::resolveModelFilamentSlot(
        *part, config.get());
    const auto inheritedSourceAppearance =
        GeoPlatform::Rendering::resolveModelSourceAppearance(
            *modelGraph.object, modelParts);
    if (inheritedSlot.explicitlyBound ||
        inheritedSlot.effectiveSlot != 2 ||
        !sameColor(inheritedColor, originalDiffuse) ||
        !inheritedSourceAppearance ||
        inheritedSourceAppearance->asset != sourceAsset) {
        return fail("unbound model did not retain authored appearance and project default slot");
    }

    part->setFilamentBindingMode(
        static_cast<int>(ModelFilamentBindingMode::ExplicitSlot));
    const Vector3 explicitlyBoundColor =
        GeoPlatform::Rendering::resolveModelDisplayColor(
        *part, material.get(), config.get());
    const auto explicitlyBoundSlot =
        GeoPlatform::Slicing::resolveModelFilamentSlot(*part, config.get());
    const Vector3 expectedFilamentColor(
        secondColor.redF(), secondColor.greenF(), secondColor.blueF());
    if (!explicitlyBoundSlot.explicitlyBound ||
        explicitlyBoundSlot.effectiveSlot != 2 ||
        !sameColor(explicitlyBoundColor, expectedFilamentColor) ||
        GeoPlatform::Rendering::resolveModelSourceAppearance(
            *modelGraph.object, modelParts)) {
        return fail("explicit model binding did not project its filament color and slot");
    }

    part->setDefaultFilamentSlot(3);
    const Vector3 invalidBindingColor =
        GeoPlatform::Rendering::resolveModelDisplayColor(
        *part, material.get(), config.get());
    const auto invalidBindingSlot =
        GeoPlatform::Slicing::resolveModelFilamentSlot(*part, config.get());
    if (invalidBindingSlot.requestedSlotValid ||
        invalidBindingSlot.effectiveSlot != 2 ||
        !sameColor(invalidBindingColor, originalDiffuse)) {
        return fail("invalid explicit slot did not safely fall back to project defaults");
    }

    part->setFilamentBindingMode(static_cast<int>(
        ModelFilamentBindingMode::InheritProjectDefault));
    modelGraph.object->setUseSourceAppearance(false);
    if (GeoPlatform::Rendering::resolveModelSourceAppearance(
            *modelGraph.object, modelParts)) {
        return fail("authored GLB source remained active after a model appearance edit");
    }

    if (mesh->getSlicingConfigDBId() != config->getDBInstanceID()) {
        return fail("model instance did not retain its slicing config DBID");
    }
    bool configDependencyFound = false;
    for (const auto& edge : document->getDependencyRelationEdges()) {
        if (edge.sourceId == colors->getDBInstanceID() &&
            edge.targetId == mesh->getDBInstanceID()) {
            return fail("surface color DB created a reverse dependency to its model");
        }
        if (edge.sourceId == config->getDBInstanceID() &&
            edge.targetId == mesh->getDBInstanceID() &&
            edge.relationName == ModelInstanceDB::kSlicingConfigRelation) {
            configDependencyFound = true;
        }
    }
    if (!configDependencyFound || instancePaletteInvalidations == 0) {
        return fail("slicing config change did not invalidate its model instance");
    }

    const PropertyMap persisted = config->serialize();
    auto restored = GeoPlatform::SlicingConfigDB::createDefault();
    if (!restored || !restored->deserialize(persisted) ||
        restored->getActiveRevision() != config->getActiveRevision() ||
        restored->getFilaments() != filaments ||
        restored->getDefaultFilamentSlot() != 2) {
        return fail("typed slicing config did not survive document serialization");
    }

    const trans::SerializedState cerealState = trans::serializeState(*config);
    auto cerealRestored = GeoPlatform::SlicingConfigDB::createDefault();
    if (!cerealRestored) {
        return fail("failed to create slicing config for cereal restoration");
    }
    trans::deserializeState(*cerealRestored, cerealState);
    if (cerealRestored->getActiveRevision() != config->getActiveRevision() ||
        cerealRestored->getFilaments() != filaments ||
        cerealRestored->getDefaultFilamentSlot() != 2 ||
        trans::serializeState(*cerealRestored) != cerealState) {
        return fail("typed slicing config did not survive TransDB cereal round-trip");
    }

    const QStringList savedMaterials{
        QStringLiteral("Generic PLA @P3"), QStringLiteral("Generic PLA @P3"),
        QStringLiteral("Generic PLA @P3"), QStringLiteral("CFSYS TPU 95A"),
        QStringLiteral("CFSYS PA-CF"), QStringLiteral("CFSYS CCF")};
    const auto palette = QStringLiteral("#F2754E;#F2754E;#F2754E;#F2754E;#F2754E;#F2754E");
    const auto bed = QStringLiteral("High Temp Plate");
    const auto multiplier = QStringLiteral("0.4,1,1,1,1,1");
    QStringList oldMatrix;
    for (int head = 0; head < 6; ++head)
        for (int from = 0; from < 4; ++from)
            for (int to = 0; to < 4; ++to)
                oldMatrix.append(from == to ? QStringLiteral("0") : QString::number(123 + head + from));
    const QJsonObject rememberedSettings{
        {"filament_colour", palette}, {"curr_bed_type", bed}, {"flush_multiplier", multiplier},
        {"flush_volumes_matrix", oldMatrix.join(QLatin1Char(','))}
    };
    const auto rememberP3 = [&](const QString& process, const QStringList& materials) {
        auto stored = readSlicerSelectionTestFile();
        auto printers = stored.value("printers").toObject();
        const QJsonObject record{
            {"process", process}, {"filament", QJsonArray::fromStringList(materials)},
            {"physical_tools", QJsonArray{0, 1, 2, 3, 4, 98}}, {"settings", rememberedSettings}
        };
        printers["P3"] = QJsonObject{{"0.4", QJsonObject{{"P3 0.4 nozzle", record}}}};
        stored["printers"] = printers;
        stored["active"] = QJsonObject{{"model", "P3"}, {"variant", "0.4"}, {"machine", "P3 0.4 nozzle"}};
        return writeSlicerSelectionTestFile(stored);
    };
    if (!rememberP3("0.20mm Standard @P3", savedMaterials))
        return fail("unable to write initial printer memory");

    QObject::connect(settings, &SliceSettingsBridge::settingRejected, settings,
        [](const QString&, const QString& reason) { std::cerr << reason.toStdString() << '\n'; });
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral(PRINTER_TEST_IMPORTS));
    auto window = PrinterSwitchTestSupport::ensureWindow(engine);
    const auto decisions = PrinterSwitchTestSupport::observeDecisions(&application,
        [](const QVariantMap&) { PrinterSwitchTestSupport::resolvePrinterSwitch("discard"); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(decisions); });
    const auto selectMachineAndWait = [settings](const QString& model) {
        const auto variant = QStringLiteral("0.4");
        return PrinterSwitchTestSupport::selectMachine(model, variant) &&
            QTest::qWaitFor([settings] { return !settings->machinePreparationPending(); }, 15000) &&
            settings->selectedMachineModelId() == model &&
            settings->selectedMachineVariantId() == variant;
    };
    const auto matchesRememberedP3 = [&] {
        const auto p3Slots = settings->filamentSlots();
        const auto config = GeoPlatform::SlicingBackend::instance().configSnapshot();
        const auto matrix = config ? QString::fromStdString(config->value("flush_volumes_matrix").value_or(""))
                                          .split(QLatin1Char(',')) : QStringList{};
        const bool matches = settings->selectedMachineModelId() == QStringLiteral("P3") && config &&
            p3Slots.size() == 6 &&
            p3Slots.front().toMap().value(QStringLiteral("presetId")).toString() == savedMaterials.front() &&
            config->value("filament_colour") == palette.toStdString() &&
            config->value("curr_bed_type") == bed.toStdString() &&
            config->value("flush_multiplier") == multiplier.toStdString() &&
            config->value("filament_map") == "1,2,3,4,5,6" &&
            matrix.size() == 216 && matrix.value(1) == QStringLiteral("123");
        if (!matches && config)
            std::cerr << "machine=" << settings->selectedMachineModelId().toStdString()
                      << " colour=" << config->value("filament_colour").value_or("")
                      << " bed=" << config->value("curr_bed_type").value_or("")
                      << " multiplier=" << config->value("flush_multiplier").value_or("") << '\n';
        return matches;
    };
    if (!selectMachineAndWait(QStringLiteral("P3")))
        return fail("unable to restore the remembered P3 printer");
    if (!matchesRememberedP3())
        return fail("unable to restore the remembered P3 palette, plate and flush multiplier");

    if (!selectMachineAndWait(QStringLiteral("Flashforge AD5X")))
        return fail("unable to leave P3");
    if (!selectMachineAndWait(QStringLiteral("P3")) || !matchesRememberedP3())
        return fail("remembered P3 settings were replaced on the round trip");

    auto partiallyStaleMaterials = savedMaterials;
    partiallyStaleMaterials[1] = QStringLiteral("Removed filament");
    partiallyStaleMaterials[2].clear();
    if (!rememberP3("Removed process", partiallyStaleMaterials))
        return fail("unable to write stale printer memory");
    auto startupConfig = SliceSettingsBridge::prepareStartupConfiguration();
    startupConfig.waitForFinished();
    const auto restoredConfig = GeoPlatform::SlicingBackend::instance().configSnapshot();
    const auto startupResult = startupConfig.result();
    const auto& restoredView = startupResult.view;
    if (!startupResult || !restoredConfig || restoredView.selection.machine_model_id != "P3" ||
        restoredView.selection.process_preset_id == "Removed process" ||
        restoredView.selection.filament_preset_ids.size() != 6 ||
        restoredView.selection.filament_preset_ids[1] == "Removed filament" ||
        restoredView.selection.filament_preset_ids[2].empty() ||
        restoredView.selection.filament_preset_ids[3] != savedMaterials[3].toStdString() ||
        restoredView.selection.filament_preset_ids[5] != savedMaterials[5].toStdString() ||
        restoredConfig->value("filament_colour") != palette.toStdString() ||
        restoredConfig->value("curr_bed_type") != bed.toStdString() ||
        restoredConfig->value("flush_multiplier") != multiplier.toStdString() ||
        restoredConfig->value("filament_map") != "1,2,3,4,5,6") {
        return fail("startup fallback discarded valid remembered printer settings");
    }

    return EXIT_SUCCESS;
}
