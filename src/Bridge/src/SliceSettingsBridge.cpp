#include <ModelGraphUtil.hpp>
#include <AppDBTypes.hpp>
#include "SliceSettingsBridge.hpp"
#include "BridgeRegistration.hpp"

#include "Foundation/Log.h"
#include "DocumentManager.hpp"
#include "SlicingConfigDB.hpp"
#include "PrintBedDB.hpp"
#include <PrintBedAttachedActors.hpp>
#include <PrintBedDefinition.hpp>
#include <CameraNavigationController.hpp>
#include "ModelInstanceDB.hpp"
#include "ModelPartDB.hpp"
#include "ModelObjectDB.hpp"
#include "ModelSurfaceColorCodec.hpp"
#include "ModelSurfaceColorDB.hpp"
#include "SelectionBridge.hpp"
#include "SlicingBackend.hpp"
#include "TaskStateNotifier.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QLocale>
#include <QPointer>
#include <QSet>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>
#include <QThread>

#include <algorithm>
#include <unordered_map>
#include <functional>
#include <limits>
#include <utility>

namespace {
    QVariantList toolCapacityVariant(const libslicer::MachineVariantOption& variant) {
        QVariantList result;
        for (int capacity : variant.toolhead_filament_capacity) result.push_back(capacity);
        return result;
    }

    QVariantList areaPointsVariant(const std::vector<libslicer::PrintableAreaPoint>& area) {
        QVariantList points;
        points.reserve(static_cast<qsizetype>(area.size()));
        for (const auto& point : area) {
            points.push_back(QVariantMap{
                {QStringLiteral("x"), point.x},
                {QStringLiteral("y"), point.y}
            });
        }
        return points;
    }

    QVariantList printableAreaVariant(const libslicer::MachineVariantOption& variant) {
        return areaPointsVariant(variant.printable_area);
    }

    bool toolAreaSettingsChanged(const std::vector<libslicer::SettingItem>& changed) {
        return std::any_of(changed.begin(), changed.end(), [](const auto& item) {
            return item.key == "extruder_printable_area" || item.key == "printable_area" ||
                item.key == "bed_exclude_area" || item.key == "nozzle_diameter";
        });
    }

    QVariantList toolOnlyRegionsVariant(const libslicer::MachineVariantOption& variant) {
        QVariantList tools;
        if (variant.tool_only_regions[0].empty() && variant.tool_only_regions[1].empty())
            return tools;
        for (const auto& tool : variant.tool_only_regions) {
            QVariantList regions;
            for (const auto& region : tool) {
                QVariantList holes;
                for (const auto& hole : region.holes)
                    holes.push_back(QVariant(areaPointsVariant(hole)));
                regions.push_back(QVariantMap{{"outline", areaPointsVariant(region.outline)}, {"holes", holes}});
            }
            tools.push_back(QVariant(regions));
        }
        return tools;
    }

    std::pair<double, double> printableAreaOrigin(
        const libslicer::MachineVariantOption& variant) {
        if (variant.printable_area.empty()) {
            return {0.0, 0.0};
        }
        double minX = std::numeric_limits<double>::max();
        double minY = std::numeric_limits<double>::max();
        for (const auto& point : variant.printable_area) {
            minX = std::min(minX, point.x);
            minY = std::min(minY, point.y);
        }
        return {minX, minY};
    }

    QString translatedSettingText(const QString& source) {
        const QByteArray utf8 = source.toUtf8();
        return QCoreApplication::translate("LibSlicerSettings", utf8.constData());
    }

    QString groupTab(libslicer::SettingGroup group) {
        switch (group) {
            case libslicer::SettingGroup::Filament:
                return QStringLiteral("filament");
            case libslicer::SettingGroup::Printer:
                return QStringLiteral("printer");
            default:
                return QStringLiteral("process");
        }
    }

    QString modeName(libslicer::SettingLevel level) {
        switch (level) {
            case libslicer::SettingLevel::Advanced:
                return QStringLiteral("advanced");
            case libslicer::SettingLevel::Expert:
            case libslicer::SettingLevel::Developer:
                return QStringLiteral("expert");
            default:
                return QStringLiteral("basic");
        }
    }

    int tabOrder(const QString& tab) {
        if (tab == QStringLiteral("process"))
            return 0;
        if (tab == QStringLiteral("filament"))
            return 1;
        if (tab == QStringLiteral("printer"))
            return 2;
        return 100;
    }

    QString typeName(libslicer::SettingType type) {
        switch (type) {
            case libslicer::SettingType::Boolean:
                return QStringLiteral("bool");
            case libslicer::SettingType::Integer:
                return QStringLiteral("int");
            case libslicer::SettingType::Float:
            case libslicer::SettingType::Percent:
                return QStringLiteral("float");
            case libslicer::SettingType::Enum:
                return QStringLiteral("enum");
            default:
                return QStringLiteral("string");
        }
    }

    QString controlName(const libslicer::SettingItem& item) {
        if (item.multiline)
            return QStringLiteral("multiline");
        switch (item.type) {
            case libslicer::SettingType::Boolean:
                return QStringLiteral("switch");
            case libslicer::SettingType::Integer:
            case libslicer::SettingType::Float:
            case libslicer::SettingType::Percent:
                return QStringLiteral("number");
            case libslicer::SettingType::Enum:
                return QStringLiteral("combo");
            default:
                return QStringLiteral("text");
        }
    }

    GeoPlatform::SlicingConfigActivationResult bridgeActivationResult(
        libslicer::ActiveConfigView&& view) {
        return {view.valid(), std::move(view), {}};
    }

    QStringList settingKeys(const std::vector<std::string>& keys) {
        QStringList result;
        result.reserve(static_cast<qsizetype>(keys.size()));
        for (const auto& key : keys)
            result.push_back(QString::fromStdString(key));
        return result;
    }

    std::vector<GeoPlatform::SlicingConfigDB::Filament> convertDocumentFilaments(
        const std::vector<libslicer::FilamentSlotInfo>& filamentSlots) {
        std::vector<GeoPlatform::SlicingConfigDB::Filament> result;
        result.reserve(filamentSlots.size());
        for (const auto& slot : filamentSlots) {
            result.push_back({
                slot.index,
                slot.preset_id,
                slot.preset_name,
                slot.vendor,
                slot.material_type,
                QColor(slot.color.red,
                       slot.color.green,
                       slot.color.blue,
                       slot.color.alpha),
                slot.diameter_mm
            });
        }
        return result;
    }

    std::shared_ptr<GeoPlatform::SlicingConfigDB> activeSlicingConfigDB() {
        auto* document = DocumentManager::instance();
        if (!document) return {};
        for (const auto& object :
             document->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB)) {
            if (auto config =
                    std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(object)) {
                return config;
            }
        }
        return GeoPlatform::SlicingConfigDB::createDefault();
    }

    void publishActiveSlicingConfig(
        std::uint64_t revision,
        const std::vector<libslicer::FilamentSlotInfo>& filamentSlots) {
        if (filamentSlots.empty()) return;
        // The configuration projection includes its initial object creation;
        // neither creation nor refresh belongs in document Undo/Redo.
        TransientUpdateGuard guard;
        const auto config = activeSlicingConfigDB();
        if (!config) return;

        config->setFilaments(convertDocumentFilaments(filamentSlots));
        config->setActiveRevision(revision);
    }
} // namespace

namespace {
struct SchemaProjection { QVariantList settings, pages; QHash<QString, QVariantMap> byKey; };
QVariant displaySettingValue(const libslicer::SettingItem& item,
                                                 const std::string& serialized) {
    QString value = QString::fromStdString(serialized);
    switch (item.type) {
        case libslicer::SettingType::Boolean:
            return value == QStringLiteral("1") || value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
        case libslicer::SettingType::Integer:
            return value.toInt();
        case libslicer::SettingType::Float:
            return value.toDouble();
        case libslicer::SettingType::Percent:
            value.remove(QLatin1Char('%'));
            return value.toDouble();
        default:
            return value;
    }
}

QVariantMap schemaRow(const libslicer::SettingItem& itemDefinition, const QString& key) {
    const QString mode = modeName(itemDefinition.level);
    QVariantMap item{
        {QStringLiteral("key"), key},
        {QStringLiteral("label"), itemDefinition.label.empty() ? key : QString::fromStdString(itemDefinition.label)},
        {QStringLiteral("description"), QString::fromStdString(itemDefinition.description)},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("type"), typeName(itemDefinition.type)},
        {QStringLiteral("elementType"), typeName(itemDefinition.element_type)},
        {QStringLiteral("control"), controlName(itemDefinition)},
        {QStringLiteral("unit"), QString::fromStdString(itemDefinition.unit)},
        {QStringLiteral("decimals"), itemDefinition.precision.value_or(
                                         itemDefinition.type == libslicer::SettingType::Integer ? 0 : 3)},
        {QStringLiteral("visible"), itemDefinition.visible},
        {QStringLiteral("enabled"), itemDefinition.enabled},
        {QStringLiteral("internal"), false},
        {QStringLiteral("default"), displaySettingValue(itemDefinition, itemDefinition.default_value)},
        {QStringLiteral("autoInit"), true}
    };
    if (itemDefinition.minimum)
        item.insert(QStringLiteral("min"), *itemDefinition.minimum);
    if (itemDefinition.maximum)
        item.insert(QStringLiteral("max"), *itemDefinition.maximum);
    if (itemDefinition.fixed_size)
        item.insert(QStringLiteral("fixedSize"),
                    static_cast<qulonglong>(*itemDefinition.fixed_size));
    if (itemDefinition.step)
        item.insert(QStringLiteral("step"), *itemDefinition.step);
    QVariantList options;
    for (const auto& enumItem : itemDefinition.enum_items) {
        options.push_back(QVariantMap{{QStringLiteral("value"), QString::fromStdString(enumItem.value)},
                                      {QStringLiteral("label"), QString::fromStdString(enumItem.label)}});
    }
    item.insert(QStringLiteral("options"), options);
    return item;
}

SchemaProjection prepareSchema(const std::vector<libslicer::SettingItem>& items,
                               bool includeLocalValues = false, bool includeHidden = false) {
    SchemaProjection projection;
    std::unordered_map<std::string_view, const libslicer::SettingItem*> definitions;
    for (const auto& item : items) {
        if ((item.visible || includeHidden) && !item.read_only)
            definitions.emplace(item.key, &item);
    }

    int pageOrder = 0;
    for (const auto& page : libslicer::preset_settings_layout()) {
        const QString tab = groupTab(page.group);
        const QString pageId = QString::fromStdString(page.id);
        const QString pageTitle = QString::fromStdString(page.title);
        const auto firstRow = projection.settings.size();
        bool hasBasicRow = false;
        int sectionOrder = 0;
        for (const auto& section : page.sections) {
            const QString sectionId = QString::fromStdString(section.id);
            const QString sectionTitle = QString::fromStdString(section.title);
            int rowOrder = 0;
            for (const auto& name : section.keys) {
                const auto found = definitions.find(name);
                if (found == definitions.end())
                    continue;
                const auto& definition = *found->second;
                const QString key = QString::fromStdString(name);
                auto row = schemaRow(definition, key);
                row.insert(QStringLiteral("tab"), tab);
                row.insert(QStringLiteral("page"), pageId);
                row.insert(QStringLiteral("pageTitle"), pageTitle);
                row.insert(QStringLiteral("pageOrder"), pageOrder);
                row.insert(QStringLiteral("section"), sectionId);
                row.insert(QStringLiteral("sectionTitle"), sectionTitle);
                row.insert(QStringLiteral("sectionOrder"), sectionOrder);
                row.insert(QStringLiteral("rowOrder"), rowOrder++);
                if (includeLocalValues) {
                    row.insert(QStringLiteral("value"), displaySettingValue(definition, definition.value));
                    row.insert(QStringLiteral("overridden"), definition.overridden);
                }
                projection.settings.push_back(row);
                projection.byKey.insert(key, row);
                hasBasicRow |= definition.level == libslicer::SettingLevel::Simple;
            }
            ++sectionOrder;
        }
        if (firstRow != projection.settings.size()) {
            projection.pages.push_back(QVariantMap{
                {QStringLiteral("tab"), tab},
                {QStringLiteral("page"), pageId},
                {QStringLiteral("title"), pageTitle},
                {QStringLiteral("mode"), hasBasicRow ? QStringLiteral("basic") : QStringLiteral("advanced")},
                {QStringLiteral("order"), pageOrder}
            });
        }
        ++pageOrder;
    }
    return projection;
}
}


std::vector<GeoPlatform::SlicingConfigDB::Filament> SliceSettingsBridge::documentFilaments(
    const std::vector<libslicer::FilamentSlotInfo>& filamentSlots) { return convertDocumentFilaments(filamentSlots); }

SliceSettingsBridge::PreparedConfiguration SliceSettingsBridge::prepareConfiguration(
    libslicer::ActiveConfigView view, const std::optional<libslicer::ProjectMachine>& machine) {
    PreparedConfiguration prepared;
    prepared.view = std::move(view);
    for (std::size_t index = 0; index < prepared.view.settings.size(); ++index) {
        const auto& item = prepared.view.settings[index];
        prepared.itemIndex.emplace(item.key, index);

    }
    prepared.modifiedProcessKeys = settingKeys(prepared.view.modified_process_keys);
    prepared.modifiedPrinterKeys = settingKeys(prepared.view.modified_printer_keys);
    prepared.filamentSlots = filamentSlotItems(prepared.view);
    auto schema = prepareSchema(prepared.view.settings);
    prepared.schemaSettings = std::move(schema.settings);
    prepared.schemaPages = std::move(schema.pages);
    prepared.schemaByKey = std::move(schema.byKey);
    if (machine) {
        const auto& model = machine->model;
        const auto& variant = machine->variant;
        const auto origin = printableAreaOrigin(variant);
        prepared.projectLocal = machine->project_local;
        prepared.machine = {
            {"modelId", QString::fromStdString(model.id)}, {"variantId", QString::fromStdString(variant.id)},
            {"printerPresetId", QString::fromStdString(prepared.view.selection.printer_preset_id)},
            {"printerModel", QString::fromStdString(model.name)}, {"bedVendor", QString::fromStdString(model.vendor_id)},
            {"width", variant.printable_width}, {"height", variant.printable_depth},
            {"printHeight", variant.printable_height}, {"nozzleDiameter", variant.nozzle_diameter},
            {"x", origin.first}, {"y", origin.second}, {"printableArea", printableAreaVariant(variant)},
            {"toolOnlyRegions", toolOnlyRegionsVariant(variant)},
            {"physicalToolCount", QVariant::fromValue<qulonglong>(variant.physical_tool_count)},
            {"variableFilamentSlots", variant.variable_filament_slots},
            {"filamentSlotsBoundToPhysicalTools", variant.filament_slots_bound_to_physical_tools},
            {"maxFilamentSlots", QVariant::fromValue<qulonglong>(variant.max_filament_slots)},
            {"toolMaterialCapacities", toolCapacityVariant(variant)},
            {"bedModelPath", QString::fromStdString(model.bed_model_path)},
            {"bedTexturePath", QString::fromStdString(model.bed_texture_path)}, {"projectLocal", machine->project_local}
        };
    }
    return prepared;
}

void SliceSettingsBridge::installCommittedConfiguration(
    PreparedConfiguration&& prepared, std::optional<bool> projectPalette) noexcept {
    swapCommittedConfiguration(prepared, projectPalette);
}

void SliceSettingsBridge::swapCommittedConfiguration(
    PreparedConfiguration& prepared, std::optional<bool> projectPalette) noexcept {
    QWriteLocker locker(&m_lock);
    using std::swap;
    swap(m_selection, prepared.view.selection);
    m_compatibleProcesses.swap(prepared.view.compatible_processes);
    m_compatibleFilaments.swap(prepared.view.compatible_filaments);
    m_items.swap(prepared.view.settings);
    m_modifiedProcessKeys.swap(prepared.modifiedProcessKeys);
    m_modifiedPrinterKeys.swap(prepared.modifiedPrinterKeys);
    m_itemIndex.swap(prepared.itemIndex);
    m_schemaSettings.swap(prepared.schemaSettings);
    m_schemaPages.swap(prepared.schemaPages);
    m_schemaByKey.swap(prepared.schemaByKey);
    m_filamentSlots.swap(prepared.filamentSlots);
    m_projectMachine.swap(prepared.machine);
    ConfigurationPublicationState previous{m_projectPalette, m_schemaLoaded, m_schemaRevision,
                                           m_hasPendingReslice, std::move(m_configurationError)};
    if (prepared.previousPublication) {
        auto& state = *prepared.previousPublication;
        m_projectPalette = state.projectPalette;
        m_schemaLoaded = state.schemaLoaded;
        m_schemaRevision = state.schemaRevision;
        m_hasPendingReslice = state.pendingReslice;
        m_configurationError.swap(state.error);
    } else {
        if (projectPalette) m_projectPalette = *projectPalette;
        m_schemaLoaded = !m_schemaSettings.isEmpty();
        ++m_schemaRevision;
        m_hasPendingReslice = true;
    }
    prepared.previousPublication.emplace(std::move(previous));
}

void SliceSettingsBridge::publishCommittedConfiguration(bool machineChanged) {
    emit settingsChanged(); emit schemaChanged();
    if (machineChanged) emit machineSelectionChanged();
    emit presetSelectionChanged(); emit filamentSlotsChanged(); emit hasPendingResliceChanged();
    emit configurationErrorChanged();
}

namespace {
std::optional<GeoPlatform::SlicingConfigActivationResult> startupConfiguration;

GeoPlatform::SlicingConfigActivationResult loadStartupConfiguration() {
    GeoPlatform::SlicingConfigActivationResult result;
    QElapsedTimer timer;
    timer.start();
    auto& backend = GeoPlatform::SlicingBackend::instance();
    if (!backend.available()) {
        result.diagnostics.push_back({"initialization", "Slicing backend is unavailable"});
        return result;
    }
    libslicer::ConfigSelection fallback;
    fallback.machine_model_id = "Flashforge AD5X";
    fallback.machine_variant_id = "0.4";
    const auto revision = backend.configurationRevision();
    auto prepared = backend.prepareStartupConfiguration(fallback);
    result.diagnostics = std::move(prepared.diagnostics);
    if (!prepared) return result;
    for (const auto& diagnostic : result.diagnostics)
        LOG_WARN("SliceSettingsBridge: {}: {}", diagnostic.key, diagnostic.message);

    auto lease = backend.beginProjectCommit(revision);
    if (!lease) {
        result.diagnostics.push_back({"selection", "The configuration changed during startup"});
        return result;
    }
    const auto installed = lease.install(prepared.configuration);
    if (!installed) {
        result.diagnostics.insert(result.diagnostics.end(), installed.diagnostics.begin(), installed.diagnostics.end());
        return result;
    }
    result.view = prepared.configuration.view();
    result.view.revision = installed.revision;
    result.success = true;
    LOG_INFO("[STARTUP PRESETS] configuration restored totalMs={}", timer.elapsed());
    return result;
}

}

QFuture<GeoPlatform::SlicingConfigActivationResult> SliceSettingsBridge::prepareStartupConfiguration() {
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    // Prime the cached Qt path before entering the startup worker.
    QCoreApplication::applicationDirPath();
    return QtConcurrent::run([] { return loadStartupConfiguration(); });
}

void SliceSettingsBridge::supplyStartupConfiguration(GeoPlatform::SlicingConfigActivationResult result) {
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    startupConfiguration = std::move(result);
}

SliceSettingsBridge::SliceSettingsBridge(QObject* parent)
    : bridge::BridgeBase(parent) {
    auto result = startupConfiguration ? std::move(*startupConfiguration) : loadStartupConfiguration();
    startupConfiguration.reset();
    if (!replaceConfig(std::move(result), false))
        LOG_ERROR("SliceSettingsBridge: failed to restore or select fallback machine");
    const QPointer<SliceSettingsBridge> self(this);
    m_documentListenerId = DocumentManager::instance()->addChangeListener([self](const auto& change) {
        if (!self || change.changeType != ChangeType::PROPERTY_CHANGED)
            return;
        const bool modelSetting = change.propertyName == "ProjectSemantics" &&
            (change.dbType == AppDBTypes::MODEL_OBJECT_DB || change.dbType == AppDBTypes::MODEL_PART_DB);
        const bool baselineChanged = (change.dbType == AppDBTypes::PRINT_BED_DB &&
            change.propertyName == "ProjectSemantics") || (change.dbType == AppDBTypes::MODEL_INSTANCE_DB &&
            change.propertyName == "ParentPrintBedDBId");
        if (modelSetting) ++self->m_localProcessRevision;
        if (modelSetting || baselineChanged)
            QMetaObject::invokeMethod(self.data(), [self, modelSetting] {
                if (!self) return;
                if (modelSetting) self->markNeedsReslice();
                emit self->localProcessSettingsChanged();
            }, Qt::QueuedConnection);
    });
}

SliceSettingsBridge::~SliceSettingsBridge() {
    m_stopping = true;
    if (m_documentListenerId)
        DocumentManager::instance()->removeChangeListener(m_documentListenerId);
}

bool SliceSettingsBridge::configurationMutationBlocked(const char* operation) const {
    if (!m_stopping && !machinePreparationPending() &&
        GeoPlatform::SlicingBackend::instance().configurationChangesAllowed()) return false;
    LOG_WARN("SliceSettingsBridge: rejected {} while the slicing backend is busy", operation);
    return true;
}

SliceSettingsBridge* SliceSettingsBridge::instance() {
    static SliceSettingsBridge* bridge = new SliceSettingsBridge();
    return bridge;
}

SliceSettingsBridge* SliceSettingsBridge::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine) {
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    auto* bridge = instance();
    QJSEngine::setObjectOwnership(bridge, QJSEngine::CppOwnership);
    return bridge;
}

QVariantMap SliceSettingsBridge::settings() const {
    QReadLocker locker(&m_lock);
    QVariantMap result;
    for (const auto& item : m_items) {
        if (item.visible) {
            result.insert(QString::fromStdString(item.key), displayValueLocked(item, item.value));
        }
    }
    return result;
}

QStringList SliceSettingsBridge::modifiedSettingKeys() const {
    QReadLocker locker(&m_lock);
    return m_modifiedProcessKeys;
}

QStringList SliceSettingsBridge::modifiedPrinterSettingKeys() const {
    QReadLocker locker(&m_lock);
    return m_modifiedPrinterKeys;
}

bool SliceSettingsBridge::printerPresetModified() const {
    QReadLocker locker(&m_lock);
    return !m_modifiedPrinterKeys.isEmpty();
}

void SliceSettingsBridge::refreshPresetState(bool refreshToolAreas) {
    if (machinePreparationPending() || m_stopping) return;
    const auto active = GeoPlatform::SlicingBackend::instance().activeConfigView();
    if (!active) return;
    const auto machine = refreshToolAreas ? GeoPlatform::SlicingBackend::instance().activeProjectMachine()
                                          : std::optional<libslicer::ProjectMachine>{};
    bool areasChanged = false;
    bool slotsChanged = false;
    bool selectionChanged = false;
    bool schemaChanged = false;
    {
        QWriteLocker locker(&m_lock);
        if (machine && !m_projectMachine.isEmpty()) {
            const auto areas = toolOnlyRegionsVariant(machine->variant);
            areasChanged = m_projectMachine.value("toolOnlyRegions").toList() != areas;
            if (areasChanged)
                m_projectMachine.insert("toolOnlyRegions", areas);
        }
        schemaChanged = applyChangedItemsLocked(active->settings);
        m_modifiedProcessKeys = settingKeys(active->modified_process_keys);
        m_modifiedPrinterKeys = settingKeys(active->modified_printer_keys);
        selectionChanged = m_selection.filament_preset_ids != active->selection.filament_preset_ids;
        m_selection = active->selection;
        m_compatibleProcesses = active->compatible_processes;
        m_compatibleFilaments = active->compatible_filaments;
        auto projectedSlots = filamentSlotItems(*active);
        slotsChanged = projectedSlots != m_filamentSlots;
        m_filamentSlots.swap(projectedSlots);
    }
    // Every accepted configuration edit advances the slicing input identity,
    // including parameter edits that retain the same preset selection.
    publishActiveSlicingConfig(active->revision, active->filament_slots);
    if (selectionChanged) emit presetSelectionChanged();
    if (areasChanged) emit machineSelectionChanged();
    if (slotsChanged) emit filamentSlotsChanged();
    if (schemaChanged) emit this->schemaChanged();
}

void SliceSettingsBridge::setSettings(const QVariantMap& settings) {
    if (configurationMutationBlocked("settings patch"))
        return;

    std::vector<std::pair<std::string, std::string>> patch;
    {
        QReadLocker locker(&m_lock);
        patch.reserve(static_cast<std::size_t>(settings.size()));
        for (auto it = settings.cbegin(); it != settings.cend(); ++it) {
            const auto key = it.key().toStdString();
            const auto* item = findItemLocked(key);
            if (item != nullptr)
                patch.emplace_back(key, serializeValueLocked(*item, it.value()));
        }
    }

    bool pendingChanged = false;
    bool schemaChanged = false;
    bool valuesChanged = false;
    bool toolAreasChanged = false;
    {
        QWriteLocker locker(&m_lock);
        const auto result = GeoPlatform::SlicingBackend::instance().applyConfigPatch(patch);
        if (!result) {
            const auto message = result.diagnostics.empty() ? std::string("invalid configuration patch")
                                                            : result.diagnostics.front().message;
            LOG_WARN("SliceSettingsBridge: rejected settings patch: {}", message);
            return;
        }
        valuesChanged = !result.changed_items.empty();
        schemaChanged = applyChangedItemsLocked(result.changed_items);
        toolAreasChanged = toolAreaSettingsChanged(result.changed_items);
        if (valuesChanged)
            setPendingLocked(&pendingChanged);
    }
    if (valuesChanged) {
        refreshPresetState(toolAreasChanged);
        emit settingsChanged();
    }
    if (schemaChanged)
        emit this->schemaChanged();
    if (pendingChanged)
        emit hasPendingResliceChanged();
}

QVariant SliceSettingsBridge::getSetting(const QString& key, const QVariant& defaultValue) const {
    QReadLocker locker(&m_lock);
    const auto* item = findItemLocked(key.toStdString());
    return item != nullptr && item->visible ? displayValueLocked(*item, item->value) : defaultValue;
}

void SliceSettingsBridge::setSetting(const QString& key, const QVariant& value) {
    if (configurationMutationBlocked("setting change")) {
        emit settingRejected(key,
            tr("Settings cannot be changed while slicing. Wait for the current task to finish."));
        return;
    }

    QVariant canonicalDisplay;
    QString rejection;
    QString settingLabel = key;
    bool pendingChanged = false;
    bool schemaChanged = false;
    bool valueChanged = false;
    bool toolAreasChanged = false;
    {
        QWriteLocker locker(&m_lock);
        const auto* item = findItemLocked(key.toStdString());
        if (item == nullptr) {
            rejection = tr("This setting is no longer available.");
        } else {
            settingLabel = translatedSettingText(QString::fromStdString(item->label));
            const auto result = GeoPlatform::SlicingBackend::instance().setConfigValue(
                item->key, serializeValueLocked(*item, value));
            if (!result) {
                QStringList reasons;
                for (const auto& diagnostic : result.diagnostics) {
                    QString message = translatedSettingText(QString::fromStdString(diagnostic.message));
                    if (!diagnostic.key.empty() && diagnostic.key != item->key) {
                        const auto* related = findItemLocked(diagnostic.key);
                        const QString label = related
                            ? translatedSettingText(QString::fromStdString(related->label))
                            : QString::fromStdString(diagnostic.key);
                        message = label + QStringLiteral(": ") + message;
                    }
                    reasons.push_back(message);
                }
                rejection = reasons.isEmpty() ? tr("Invalid value.") : reasons.join(QLatin1Char('\n'));
            } else {
                valueChanged = !result.changed_items.empty();
                schemaChanged = applyChangedItemsLocked(result.changed_items);
                toolAreasChanged = toolAreaSettingsChanged(result.changed_items);
                const auto* canonical = findItemLocked(key.toStdString());
                canonicalDisplay = canonical == nullptr ? value
                                                        : displayValueLocked(*canonical, canonical->value);
                if (valueChanged)
                    setPendingLocked(&pendingChanged);
            }
        }
    }
    // Notification observers may synchronously read settings; never notify under m_lock.
    if (!rejection.isEmpty()) {
        LOG_WARN("SliceSettingsBridge: rejected '{}': {}", key.toStdString(), rejection.toStdString());
        emit settingRejected(key, settingLabel + QStringLiteral(": ") + rejection);
        return;
    }
    if (valueChanged)
        persistSelection(GeoPlatform::SlicingBackend::instance().configurationRevision());
    if (valueChanged)
        emit settingChanged(key, canonicalDisplay);
    if (valueChanged) {
        refreshPresetState(toolAreasChanged);
        emit settingsChanged();
    }
    if (schemaChanged)
        emit this->schemaChanged();
    if (pendingChanged)
        emit hasPendingResliceChanged();
}

void SliceSettingsBridge::ensureSetting(const QString& key, const QVariant& value) {
    Q_UNUSED(value)
    if (!hasSetting(key))
        setSetting(key, value);
}

bool SliceSettingsBridge::hasSetting(const QString& key) const {
    QReadLocker locker(&m_lock);
    const auto* item = findItemLocked(key.toStdString());
    return item != nullptr && item->visible;
}

void SliceSettingsBridge::removeSetting(const QString& key) {
    if (configurationMutationBlocked("setting reset"))
        return;

    bool pendingChanged = false;
    bool schemaChanged = false;
    bool valueChanged = false;
    bool toolAreasChanged = false;
    {
        QWriteLocker locker(&m_lock);
        const auto result = GeoPlatform::SlicingBackend::instance().resetConfigValue(key.toStdString());
        if (!result)
            return;
        valueChanged = !result.changed_items.empty();
        schemaChanged = applyChangedItemsLocked(result.changed_items);
        toolAreasChanged = toolAreaSettingsChanged(result.changed_items);
        if (valueChanged)
            setPendingLocked(&pendingChanged);
    }
    if (valueChanged) {
        refreshPresetState(toolAreasChanged);
        emit settingsChanged();
    }
    if (schemaChanged)
        emit this->schemaChanged();
    if (pendingChanged)
        emit hasPendingResliceChanged();
}

void SliceSettingsBridge::restoreCurrentPreset(const QString& tab, int filamentSlot) {
    if (configurationMutationBlocked("preset restore")) return;
    if (tab != QStringLiteral("process") && tab != QStringLiteral("filament") && tab != QStringLiteral("printer")) return;
    const auto group = tab == QStringLiteral("process") ? libslicer::SettingGroup::Process
                     : tab == QStringLiteral("filament") ? libslicer::SettingGroup::Filament
                                                         : libslicer::SettingGroup::Printer;
    auto& backend = GeoPlatform::SlicingBackend::instance();
    const auto revision = backend.configurationRevision();
    auto result = backend.restorePreset(group, filamentSlot < 0 ? std::nullopt
                                                              : std::optional<std::size_t>(filamentSlot));
    if (!result) {
        QStringList reasons;
        for (const auto& diagnostic : result.diagnostics)
            reasons.push_back(translatedSettingText(QString::fromStdString(diagnostic.message)));
        emit settingRejected({}, tr("Could not restore the current preset: %1").arg(reasons.join(QLatin1Char('\n'))));
        return;
    }
    if (result.view.revision == revision) return;
    replaceConfig(std::move(result), true);
}

QVariantList SliceSettingsBridge::machineModels() const {
    if (machinePreparationPending())
        return m_printerCatalog;
    QVariantList models;
    auto& backend = GeoPlatform::SlicingBackend::instance();
    auto machines = backend.machineModels();
    for (const auto& project : backend.projectMachineModels()) {
        auto existing = std::find_if(machines.begin(), machines.end(),
            [&](const auto& machine) { return machine.id == project.id; });
        if (existing == machines.end())
            machines.push_back(project);
        else
            existing->variants.insert(existing->variants.end(), project.variants.begin(), project.variants.end());
    }
    for (const auto& machine : machines) {
        QVariantList variants;
        for (const auto& variant : machine.variants) {
            const auto [originX, originY] = printableAreaOrigin(variant);
            QVariantMap variantMap{
                {QStringLiteral("id"), QString::fromStdString(variant.id)},
                {QStringLiteral("name"), QString::fromStdString(variant.name)},
                {QStringLiteral("nozzleDiameter"), variant.nozzle_diameter},
                {QStringLiteral("printableWidth"), variant.printable_width},
                {QStringLiteral("printableDepth"), variant.printable_depth},
                {QStringLiteral("printableHeight"), variant.printable_height},
                {QStringLiteral("physicalToolCount"), static_cast<qulonglong>(variant.physical_tool_count)},
                {QStringLiteral("variableFilamentSlots"), variant.variable_filament_slots},
                {QStringLiteral("filamentSlotsBoundToPhysicalTools"), variant.filament_slots_bound_to_physical_tools},
                {QStringLiteral("maxFilamentSlots"), static_cast<qulonglong>(variant.max_filament_slots)},
                {QStringLiteral("toolMaterialCapacities"), toolCapacityVariant(variant)},
                {QStringLiteral("printableArea"), printableAreaVariant(variant)},
                {QStringLiteral("originX"), originX},
                {QStringLiteral("originY"), originY},
                {QStringLiteral("printerPresetId"), QString::fromStdString(variant.printer_preset_id)}
            };
            const auto presets = backend.printerPresets(machine.id, variant.id);
            if (presets.empty())
                variantMap.insert(QStringLiteral("projectPreset"), true);
            variants.push_back(variantMap);
            for (const auto& preset : presets) {
                if (preset.is_default) continue;
                variantMap.insert(QStringLiteral("printerPresetId"), QString::fromStdString(preset.id));
                variantMap.insert(QStringLiteral("name"), QString::fromStdString(preset.name));
                variantMap.insert(QStringLiteral("userPreset"), true);
                variants.push_back(variantMap);
            }
        }
        models.push_back(QVariantMap{
            {QStringLiteral("id"), QString::fromStdString(machine.id)},
            {QStringLiteral("vendorId"), QString::fromStdString(machine.vendor_id)},
            {QStringLiteral("name"), QString::fromStdString(machine.name)},
            {QStringLiteral("family"), QString::fromStdString(machine.family)},
            {QStringLiteral("coverImageUrl"), QUrl::fromLocalFile(QString::fromStdString(machine.cover_image_path))},
            {QStringLiteral("bedModelPath"), QString::fromStdString(machine.bed_model_path)},
            {QStringLiteral("bedTexturePath"), QString::fromStdString(machine.bed_texture_path)},
            {QStringLiteral("variants"), variants}
        });
    }
    return models;
}

QVariantList SliceSettingsBridge::buildPlateOptions() const {
    QVariantList plates;
    for (const auto& plate : GeoPlatform::SlicingBackend::instance().buildPlateOptions()) {
        plates.push_back(QVariantMap{
            {QStringLiteral("value"), QString::fromStdString(plate.value)},
            {QStringLiteral("name"), QString::fromStdString(plate.name)},
            {QStringLiteral("imageUrl"), QUrl::fromLocalFile(QString::fromStdString(plate.image_path))}
        });
    }
    return plates;
}

QVariantMap SliceSettingsBridge::savePreset(const QString& type, int filamentSlot, const QString& revision,
    bool saveAs, const QString& name, bool validateOnly, bool overwriteConfirmed)
{
    if (configurationMutationBlocked("preset save") || m_printerSwitchActive || (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle))
        return {{"valid", false}, {"message", tr("Settings cannot be changed during the current task.")}};
    using Preset = libslicer::PrinterSwitchPreset;
    Preset domain;
    if (type == QStringLiteral("printer")) domain = Preset::Printer;
    else if (type == QStringLiteral("process")) domain = Preset::Process;
    else if (type == QStringLiteral("filament")) domain = Preset::Filament;
    else return {{"valid", false}, {"message", tr("Unknown preset type")}};

    bool validRevision = false;
    const auto expected = revision.toULongLong(&validRevision);
    if (!validRevision || !expected)
        return {{"valid", false}, {"message", tr("The configuration changed before saving the preset")}};
    const auto mode = saveAs ? libslicer::PresetSaveMode::SaveAs : libslicer::PresetSaveMode::Current;
    const auto slot = filamentSlot >= 0 ? std::optional<std::size_t>(filamentSlot) : std::nullopt;
    auto result = GeoPlatform::SlicingBackend::instance().savePreset(expected, domain, mode, name.toStdString(),
        slot, validateOnly, overwriteConfirmed);
    if (!result.diagnostics.empty())
        return {{"valid", false}, {"message", tr(result.diagnostics.front().message.c_str())}};
    if (validateOnly)
        return {{"valid", true}, {"overwriteWarning", result.overwrite_warning.empty()
            ? QString{} : tr(result.overwrite_warning.c_str())}};
    if (!replaceConfig(bridgeActivationResult(std::move(result.view)), true))
        return {{"valid", false}, {"message", tr("Could not save preset")}};
    return {{"valid", true}};
}

bool SliceSettingsBridge::selectProcessPreset(const QString& presetId) {
    if (configurationMutationBlocked("process preset selection"))
        return false;

    auto& backend = GeoPlatform::SlicingBackend::instance();
    if (!backend.available())
        return false;

    libslicer::ConfigSelection selection;
    {
        QReadLocker locker(&m_lock);
        selection.machine_model_id = m_selection.machine_model_id;
        selection.machine_variant_id = m_selection.machine_variant_id;
        selection.process_preset_id = presetId.toStdString();
        selection.filament_preset_ids = m_selection.filament_preset_ids;
    }

    auto result = backend.activateConfig(selection);
    if (!result) {
        LOG_WARN("SliceSettingsBridge: current filament is not compatible with process '{}'; "
                 "selecting a compatible filament", selection.process_preset_id);
        selection.filament_preset_ids.clear();
        result = backend.activateConfig(selection);
    }
    return replaceConfig(std::move(result), true, true);
}

bool SliceSettingsBridge::selectFilamentPreset(const QString& presetId) {
    return selectFilamentPresetForSlot(0, presetId);
}

bool SliceSettingsBridge::selectFilamentPresetForSlot(
    int slotIndex, const QString& presetId) {
    if (configurationMutationBlocked("filament preset selection"))
        return false;

    auto& backend = GeoPlatform::SlicingBackend::instance();
    if (!backend.available() || slotIndex < 0)
        return false;
    return replaceConfig(
        backend.setFilamentPreset(static_cast<std::size_t>(slotIndex), presetId.toStdString()),
        true, true);
}

bool SliceSettingsBridge::setFilamentToolMapping(const QVariantList& tools, bool automatic) {
    if (configurationMutationBlocked("filament tool mapping"))
        return false;

    std::string mapping;
    for (const QVariant& tool : tools) {
        if (!mapping.empty())
            mapping += ',';
        mapping += std::to_string(tool.toInt());
    }
    const auto result = GeoPlatform::SlicingBackend::instance().applyConfigPatch({
        {"filament_map_mode", automatic ? "Auto For Flush" : "Manual"},
        {"filament_map", mapping}
    });
    if (!result) {
        const QString message = result.diagnostics.empty()
            ? tr("Unable to apply tool mapping")
            : QString::fromStdString(result.diagnostics.front().message);
        setConfigurationError(message);
        LOG_WARN("SliceSettingsBridge: rejected filament tool mapping: {}",
                 message.toStdString());
        return false;
    }
    setConfigurationError({});
    return refreshActiveConfig();
}

bool SliceSettingsBridge::setFilamentSlotCount(int slotCount) {
    if (configurationMutationBlocked("filament slot count") || slotCount < 1)
        return false;
    int previousCount = 0;
    {
        QReadLocker locker(&m_lock);
        previousCount = static_cast<int>(m_filamentSlots.size());
    }
    if (!replaceConfig(
        GeoPlatform::SlicingBackend::instance().resizeFilamentSlots(static_cast<std::size_t>(slotCount)),
        true, true)) {
        return false;
    }

    // Newly added slots receive stable, distinguishable display colors, but
    // each write still goes through libslicer and immediately returns as the
    // canonical active configuration.
    static const QColor addedSlotColors[] = {
        QColor(QStringLiteral("#F9734D")), QColor(QStringLiteral("#2474D8")),
        QColor(QStringLiteral("#43A047")), QColor(QStringLiteral("#8E24AA"))};
    for (int index = previousCount; index < slotCount; ++index) {
        if (!setFilamentColor(
                index, addedSlotColors[index % std::size(addedSlotColors)])) {
            return false;
        }
    }
    return true;
}

bool SliceSettingsBridge::addFilamentToTool(int physicalTool) {
    if (configurationMutationBlocked("add material to physical tool") || physicalTool < 0)
        return false;
    return replaceConfig(GeoPlatform::SlicingBackend::instance()
        .addFilamentToTool(static_cast<std::size_t>(physicalTool)), true, true);
}

bool SliceSettingsBridge::setFilamentColor(int slotIndex, const QColor& color,
    const QString& expectedRevision) {
    if (configurationMutationBlocked("filament color selection") ||
        slotIndex < 0 || !color.isValid()) {
        return false;
    }

    std::optional<std::uint64_t> revision;
    if (!expectedRevision.isEmpty()) {
        bool valid = false;
        revision = expectedRevision.toULongLong(&valid);
        if (!valid) return false;
    }
    auto& backend = GeoPlatform::SlicingBackend::instance();
    const auto result = backend.setFilamentColor(
        static_cast<std::size_t>(slotIndex),
        {static_cast<std::uint8_t>(color.red()),
         static_cast<std::uint8_t>(color.green()),
         static_cast<std::uint8_t>(color.blue()),
         static_cast<std::uint8_t>(color.alpha())}, revision);
    if (!result) {
        const QString message = result.diagnostics.empty()
            ? tr("Unable to change filament color")
            : QString::fromStdString(result.diagnostics.front().message);
        setConfigurationError(message);
        LOG_WARN("SliceSettingsBridge: rejected filament slot {} color: {}",
                 slotIndex, message.toStdString());
        return false;
    }
    const auto active = backend.activeConfigView();
    if (!active) {
        setConfigurationError(tr("The active filament configuration is unavailable"));
        return false;
    }

    bool pendingChanged = false;
    bool schemaChanged = false;
    {
        QWriteLocker locker(&m_lock);
        schemaChanged = applyChangedItemsLocked(result.changed_items);
        m_filamentSlots = filamentSlotItems(*active);
        setPendingLocked(&pendingChanged);
    }
    publishActiveSlicingConfig(active->revision, active->filament_slots);
    if (const auto machine = backend.activeProjectMachine(); machine && !machine->project_local)
        persistSelection(active->revision);
    setConfigurationError({});
    emit filamentSlotsChanged();
    emit settingsChanged();
    if (schemaChanged)
        emit this->schemaChanged();
    if (pendingChanged)
        emit hasPendingResliceChanged();
    return true;
}

bool SliceSettingsBridge::refreshActiveConfig() {
    if (machinePreparationPending() || m_stopping) return false;
    auto active = GeoPlatform::SlicingBackend::instance().activeConfigView();
    if (!active) {
        LOG_ERROR("SliceSettingsBridge: libslicer has no active configuration after project import");
        return false;
    }
    return replaceConfig(bridgeActivationResult(std::move(*active)), true);
}

void SliceSettingsBridge::markAsSlicedForRevision(std::uint64_t sliced, std::optional<std::uint64_t> active) {
    if (sliced && active && sliced == *active) markCurrentAsSliced();
    else markNeedsReslice();
}

void SliceSettingsBridge::markCurrentAsSliced() {
    bool changed = false;
    {
        QWriteLocker locker(&m_lock);
        changed = m_hasPendingReslice;
        m_hasPendingReslice = false;
    }
    if (changed)
        emit hasPendingResliceChanged();
}

void SliceSettingsBridge::markNeedsReslice() {
    bool changed = false;
    {
        QWriteLocker locker(&m_lock);
        setPendingLocked(&changed);
    }
    if (changed)
        emit hasPendingResliceChanged();
}

QVariantMap SliceSettingsBridge::filamentSlotSettings(int slotIndex) const {
    return openFilamentSlotEditor(slotIndex).value(QStringLiteral("settings")).toMap();
}

QString SliceSettingsBridge::configurationRevisionToken() const {
    return QString::number(GeoPlatform::SlicingBackend::instance().configurationRevision());
}

QVariantMap SliceSettingsBridge::openFilamentSlotEditor(int slotIndex) const {
    if (slotIndex < 0 || machinePreparationPending()) return {};
    const auto snapshot = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
    if (!snapshot || std::size_t(slotIndex) >= snapshot->selection.filament_preset_ids.size()) return {};
    const auto rows = libslicer::filament_slot_settings(snapshot->config, std::size_t(slotIndex));
    QReadLocker locker(&m_lock);
    QVariantMap result;
    for (const auto& row : rows) {
        const auto* item = findItemLocked(row.key);
        if (!item) continue;
        auto element = *item;
        if (element.type == libslicer::SettingType::List)
            element.type = element.element_type;
        const bool editable = row.scope == libslicer::FilamentSettingScope::Slot &&
            item->enabled && !item->read_only;
        const auto status = [&]() -> QString {
            if (row.scope == libslicer::FilamentSettingScope::Unavailable)
                return tr("Value unavailable");
            if (row.scope == libslicer::FilamentSettingScope::Shared)
                return tr("Shared · Read only");
            if (row.key == "filament_colour")
                return tr("Project color · Edit using the slot swatch");
            if (!editable)
                return tr("Read only");
            if (row.inherited)
                return tr("No explicit slot value");
            return tr("Project slot value");
        };
        const QVariant value = item->nullable ? QVariant(QString::fromStdString(row.value))
            : displaySettingValue(element, row.value);
        result.insert(QString::fromStdString(row.key), QVariantMap{
            {QStringLiteral("value"), value},
            {QStringLiteral("status"), status()},
            {QStringLiteral("available"), row.scope != libslicer::FilamentSettingScope::Unavailable},
            {QStringLiteral("editable"), editable},
            {QStringLiteral("type"), item->nullable ? QStringLiteral("string") : typeName(element.type)},
            {QStringLiteral("control"), item->nullable ? QStringLiteral("text") : controlName(element)}});
    }
    return {{QStringLiteral("revision"), QString::number(snapshot->revision)},
            {QStringLiteral("settings"), result}};
}

QString SliceSettingsBridge::saveFilamentSlotSettings(int slotIndex, const QString& revision,
    const QVariantMap& changes) {
    if (configurationMutationBlocked("filament parameters"))
        return tr("Settings cannot be changed during the current task.");
    bool validRevision = false;
    const auto expected = revision.toULongLong(&validRevision);
    if (slotIndex < 0 || !validRevision || !expected)
        return tr("The configuration changed. Reopen the filament editor.");

    std::vector<std::pair<std::string, std::string>> patch;
    {
        QReadLocker locker(&m_lock);
        for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
            const auto* item = findItemLocked(it.key().toStdString());
            if (!item || item->group != libslicer::SettingGroup::Filament ||
                !item->visible || !item->enabled || item->read_only)
                return tr("The setting %1 cannot be edited.").arg(it.key());
            auto element = *item;
            element.type = item->nullable ? libslicer::SettingType::String : item->element_type;
            patch.emplace_back(item->key, serializeValueLocked(element, it.value()));
        }
    }
    auto& backend = GeoPlatform::SlicingBackend::instance();
    const auto result = backend.applyFilamentPatch(std::size_t(slotIndex), expected, patch);
    if (!result) {
        QStringList reasons;
        for (const auto& diagnostic : result.diagnostics) {
            const auto detail = translatedSettingText(QString::fromStdString(diagnostic.message));
            const auto key = QString::fromStdString(diagnostic.key);
            const auto schema = getSettingSchema(key);
            const auto label = schema.value(QStringLiteral("label")).toString();
            reasons.push_back(label.isEmpty() ? detail
                : tr("%1: %2").arg(translatedSettingText(label), detail));
        }
        return reasons.isEmpty() ? tr("The filament changes could not be saved.") : reasons.join(QLatin1Char('\n'));
    }
    if (!result.changed_items.empty()) {
        if (const auto active = backend.activeConfigView())
            publishActiveSlicingConfig(active->revision, active->filament_slots);
        refreshPresetState();
        markNeedsReslice();
        emit settingsChanged();
    }
    return {};
}

QVariantMap SliceSettingsBridge::getSettingSchema(const QString& key) const {
    QReadLocker locker(&m_lock);
    return m_schemaByKey.value(key);
}

namespace {
std::shared_ptr<ModelInstanceDB> selectedParameterInstance(const QString& modelId) {
    bool ok = false;
    const DBInstanceID id(modelId.toULongLong(&ok));
    const auto* selection = SelectionBridge::instance();
    if (!ok || !id.isValid() || selection->activeInstanceId() != id)
        return {};
    return DocumentManager::instance()->getDB<ModelInstanceDB>(id);
}

struct LocalProcessTarget {
    std::shared_ptr<PrintBedDB> bed;
    std::shared_ptr<ModelObjectDB> object;
    std::shared_ptr<ModelPartDB> part;

    explicit operator bool() const { return bool(object); }
    std::string plateSemantics() const {
        return bed ? bed->getProjectSemantics() : std::string{};
    }
    std::string semantics() const {
        return part ? part->getProjectSemantics() : object->getProjectSemantics();
    }
    std::optional<std::string> parentSemantics() const {
        if (part) return object->getProjectSemantics();
        return std::nullopt;
    }
};

LocalProcessTarget localProcessTarget(const QString& modelId, const QString& partId) {
    const auto instance = selectedParameterInstance(modelId);
    if (!instance) return {};
    LocalProcessTarget target{
        DocumentManager::instance()->getDB<PrintBedDB>(instance->getParentPrintBedDBId()),
        instance->object(), {}};
    if (partId.isEmpty()) return target;
    for (const auto& part : instance->parts()) {
        if (part && part->getRole() == int(ModelPartRole::ParameterModifier) &&
            QString::number(part->getDBInstanceID().getValue()) == partId) {
            target.part = part;
            return target;
        }
    }
    return {};
}
}

QVariantList SliceSettingsBridge::parameterModifiers(const QString& modelId) const {
    QVariantList result;
    if (const auto instance = selectedParameterInstance(modelId)) {
        for (const auto& part : instance->parts()) {
            if (part && part->getRole() == int(ModelPartRole::ParameterModifier))
                result.push_back(QVariantMap{
                    {"id", QString::number(part->getDBInstanceID().getValue())},
                    {"name", QString::fromStdString(part->getDisplayName())}});
        }
    }
    return result;
}

QVariantList SliceSettingsBridge::localProcessSettings(const QString& modelId, const QString& partId) const {
    if (machinePreparationPending() || m_stopping) return {};
    const auto target = localProcessTarget(modelId, partId);
    if (!target) return {};
    const auto base = GeoPlatform::SlicingBackend::instance().configSnapshot();
    if (!base) return {};
    try {
        const auto config = libslicer::Config::for_project_overrides(
            *base, target.plateSemantics(), target.semantics(), target.parentSemantics());
        return prepareSchema(config.settings(), true).settings;
    } catch (const std::exception& error) {
        LOG_WARN("Cannot read model slicing settings: {}", error.what());
        return {};
    }
}

QVariantList SliceSettingsBridge::draftProcessSettings(const std::vector<libslicer::SettingItem>& items) {
    return prepareSchema(items, true, true).settings;
}

QString SliceSettingsBridge::editLocalProcessSetting(const QString& modelId, const QString& partId,
    const QString& key, const QVariant& value, bool inherit) {
    if (configurationMutationBlocked("local process edit") || (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle))
        return tr("Wait for the current task to finish.");
    const auto target = localProcessTarget(modelId, partId);
    if (!target) return tr("Select a model or modifier to edit its slicing parameters.");
    const auto base = GeoPlatform::SlicingBackend::instance().configSnapshot();
    if (!base) return tr("No active slicing profile is available.");

    const auto name = key.toStdString();
    std::string serialized;
    if (!inherit) {
        QReadLocker locker(&m_lock);
        const auto* item = findItemLocked(name);
        if (!item) return tr("Unknown slicing parameter.");
        serialized = serializeValueLocked(*item, value);
    }
    std::string changed = target.semantics();
    const auto result = libslicer::edit_project_override(*base, target.plateSemantics(), changed,
        target.parentSemantics(), name, inherit ? std::nullopt : std::optional<std::string_view>(serialized));
    if (!result)
        return result.diagnostics.empty() ? tr("Invalid slicing parameter.")
            : translatedSettingText(QString::fromStdString(result.diagnostics.front().message));
    if (changed == target.semantics()) return {};

    auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction(target.part ? "Edit modifier slicing parameter" : "Edit model slicing parameter");
    if (!transaction) throw std::runtime_error("Document is unavailable for this edit");
    const auto instance = selectedParameterInstance(modelId);
    if (!instance) {
        transaction->rollback();
        return tr("The selected model is no longer available.");
    }
    const auto unique = ModelGraphUtil::ensureUniqueObjectForInstance(instance->getDBInstanceID());
    if (!unique) {
        transaction->rollback();
        return tr("Unable to isolate the selected model for editing.");
    }
    auto* document = DocumentManager::instance();
    if (target.part) {
        const auto partId = unique.mapPart(target.part->getDBInstanceID());
        const auto part = document->getDB<ModelPartDB>(partId);
        if (!part) {
            transaction->rollback();
            return tr("The selected modifier is no longer available.");
        }
        part->setProjectSemantics(changed);
        const auto* selection = SelectionBridge::instance();
        if (selection->activeInstanceId() == instance->getDBInstanceID() &&
            selection->activePartId() == target.part->getDBInstanceID())
            SelectionBridge::instance()->setSelectedModifier(instance->getDBInstanceID(), partId);
    } else {
        document->getDB<ModelObjectDB>(unique.objectId)->setProjectSemantics(changed);
    }
    transaction->commit();
    markNeedsReslice();
    return {};
}

QVariantList SliceSettingsBridge::getTabPages(const QString& tab, bool showAdvancedMode) const {
    QReadLocker locker(&m_lock);
    QVariantList pages;
    const QString target = tab.trimmed().toLower();
    for (const QVariant& value : m_schemaPages) {
        const QVariantMap page = value.toMap();
        if (page.value(QStringLiteral("tab")).toString() != target)
            continue;
        if (!showAdvancedMode && page.value(QStringLiteral("mode")).toString() != QStringLiteral("basic"))
            continue;
        pages.push_back(QVariantMap{
            {QStringLiteral("id"),    page.value(QStringLiteral("page")) },
            {QStringLiteral("title"), page.value(QStringLiteral("title"))},
            {QStringLiteral("order"), page.value(QStringLiteral("order"))}
        });
    }
    return pages;
}

QVariantList SliceSettingsBridge::getPageSchema(const QString& tab, const QString& page,
                                                bool showAdvancedMode, const QString& searchText) const {
    QReadLocker locker(&m_lock);
    QVariantList sections;
    QVariantList rows;
    QVariantMap section;
    const QString targetTab = tab.trimmed().toLower();
    const QString targetPage = page.trimmed().toLower();
    const QString needle = searchText.trimmed().toLower();
    for (const QVariant& value : m_schemaSettings) {
        const QVariantMap definition = value.toMap();
        if (definition.value(QStringLiteral("tab")).toString() != targetTab ||
            definition.value(QStringLiteral("page")).toString() != targetPage ||
            !isVisibleInMode(definition, showAdvancedMode))
            continue;
        if (!needle.isEmpty()) {
            const QString label = definition.value(QStringLiteral("label")).toString();
            const QString description = definition.value(QStringLiteral("description")).toString();
            const QString haystack = definition.value(QStringLiteral("key")).toString() + QLatin1Char(' ') + label +
                                     QLatin1Char(' ') + description + QLatin1Char(' ') + translatedSettingText(label) +
                                     QLatin1Char(' ') + translatedSettingText(description);
            if (!haystack.toLower().contains(needle))
                continue;
        }
        const auto sectionId = definition.value(QStringLiteral("section"));
        if (section.value(QStringLiteral("id")) != sectionId) {
            if (!rows.isEmpty()) {
                section.insert(QStringLiteral("rows"), rows);
                sections.push_back(section);
                rows.clear();
            }
            section = {{QStringLiteral("id"), sectionId},
                       {QStringLiteral("title"), definition.value(QStringLiteral("sectionTitle"))},
                       {QStringLiteral("sectionOrder"), definition.value(QStringLiteral("sectionOrder"))}};
        }
        rows.push_back(rowForDefinitionLocked(definition));
    }
    if (!rows.isEmpty()) {
        section.insert(QStringLiteral("rows"), rows);
        sections.push_back(section);
    }
    return sections;
}

QList<SliceSettingsBridge::SearchEntry> SliceSettingsBridge::indexSettings(const QVariantList& definitions) const {
    QList<SearchEntry> index;
    index.reserve(definitions.size());
    for (const QVariant& value : definitions) {
        const auto definition = value.toMap();
        const QString label = definition.value(QStringLiteral("label")).toString();
        const QString description = definition.value(QStringLiteral("description")).toString();
        const QString key = definition.value(QStringLiteral("key")).toString();
        const QString localizedLabel = translatedSettingText(label);
        const QString tab = definition.value(QStringLiteral("tab")).toString();
        const QString haystack = key + QLatin1Char(' ') + label + QLatin1Char(' ') + description +
                                 QLatin1Char(' ') + localizedLabel + QLatin1Char(' ') +
                                 translatedSettingText(description);
        index.push_back({definition, key, label, localizedLabel, haystack.toLower(), tab,
                         definition.value(QStringLiteral("page")).toString(), tabOrder(tab),
                         isVisibleInMode(definition, false)});
    }
    return index;
}

QList<SliceSettingsBridge::SearchMatch> SliceSettingsBridge::matchSettings(
    const QList<SearchEntry>& index, const QString& searchText, bool showAdvancedMode,
    const QString& tab, const QString& excludedPage, const QStringList& allowedKeys) {
    const QString needle = searchText.trimmed().toLower();
    if (needle.isEmpty())
        return {};

    const QSet<QString> keys(allowedKeys.cbegin(), allowedKeys.cend());
    QList<SearchMatch> matches;
    for (const auto& entry : index) {
        if ((!showAdvancedMode && !entry.basic) || (!tab.isEmpty() && entry.tab != tab) ||
            (!excludedPage.isEmpty() && entry.page == excludedPage) ||
            (!keys.isEmpty() && !keys.contains(entry.key)) || !entry.searchableText.contains(needle))
            continue;
        const bool exactKey = entry.key.compare(needle, Qt::CaseInsensitive) == 0;
        const bool directMatch = entry.key.contains(needle, Qt::CaseInsensitive) ||
                                 entry.label.contains(needle, Qt::CaseInsensitive) ||
                                 entry.localizedLabel.contains(needle, Qt::CaseInsensitive);
        matches.push_back({&entry, exactKey ? 0 : (directMatch ? 1 : 2)});
    }
    std::sort(matches.begin(), matches.end(), [](const SearchMatch& left, const SearchMatch& right) {
        if (left.rank != right.rank)
            return left.rank < right.rank;
        if (left.entry->tabOrder != right.entry->tabOrder)
            return left.entry->tabOrder < right.entry->tabOrder;
        if (left.entry->label != right.entry->label)
            return left.entry->label < right.entry->label;
        return left.entry->key < right.entry->key;
    });
    return matches;
}

QVariant SliceSettingsBridge::indexLocalProcessSettings(const QVariantList& rows) const {
    // The view owns this snapshot of the selected object or modifier's rows,
    // including their resolved values and override state.
    return QVariant::fromValue(LocalSearchIndex{indexSettings(rows)});
}

QVariantList SliceSettingsBridge::searchLocalProcessSettings(
    const QVariant& index, const QString& searchText, bool showAdvancedMode, const QString& excludedPage) const {
    const auto localIndex = index.value<LocalSearchIndex>();
    const auto matches = matchSettings(localIndex.entries, searchText, showAdvancedMode, {}, excludedPage, {});
    QVariantList results;
    results.reserve(matches.size());
    for (const auto& match : matches)
        results.push_back(match.entry->definition);
    return results;
}

QVariantList SliceSettingsBridge::getGlobalSearchResults(const QString& searchText, bool showAdvancedMode,
                                                         const QString& tab, const QString& excludedPage,
                                                         const QStringList& allowedKeys) const {
    if (searchText.trimmed().isEmpty())
        return {};

    QWriteLocker locker(&m_lock);
    // AppInfo updates the default locale after loading the corresponding catalogs.
    const QString locale = QLocale().name();
    if (m_searchSchemaRevision != m_schemaRevision || m_searchLocale != locale) {
        m_searchIndex = indexSettings(m_schemaSettings);
        m_searchSchemaRevision = m_schemaRevision;
        m_searchLocale = locale;
    }

    const auto matches = matchSettings(m_searchIndex, searchText, showAdvancedMode, tab, excludedPage, allowedKeys);
    QVariantList results;
    results.reserve(matches.size());
    for (const auto& match : std::as_const(matches)) {
        auto row = rowForDefinitionLocked(match.entry->definition);
        row.insert(QStringLiteral("searchMatchRank"), match.rank);
        row.insert(QStringLiteral("tabOrder"), match.entry->tabOrder);
        results.push_back(row);
    }
    return results;
}

bool SliceSettingsBridge::hasPendingReslice() const {
    QReadLocker locker(&m_lock);
    return m_hasPendingReslice;
}

bool SliceSettingsBridge::schemaLoaded() const {
    QReadLocker locker(&m_lock);
    return m_schemaLoaded;
}

int SliceSettingsBridge::schemaRevision() const {
    QReadLocker locker(&m_lock);
    return m_schemaRevision;
}

QString SliceSettingsBridge::selectedMachineModelId() const {
    QReadLocker locker(&m_lock);
    return QString::fromStdString(m_selection.machine_model_id);
}

QString SliceSettingsBridge::selectedMachineVariantId() const {
    QReadLocker locker(&m_lock);
    return QString::fromStdString(m_selection.machine_variant_id);
}

PrintBedToolRegions SliceSettingsBridge::bedToolRegions(const libslicer::MachineVariantOption& variant) {
    const auto toPolygon = [](const std::vector<libslicer::PrintableAreaPoint>& points) {
        Polygon2 polygon;
        polygon.reserve(points.size());
        for (const auto& point : points)
            polygon.emplace_back(static_cast<float>(point.x), static_cast<float>(point.y));
        return polygon;
    };

    PrintBedToolRegions result;
    for (std::size_t tool = 0; tool < result.size(); ++tool) {
        for (const auto& source : variant.tool_only_regions[tool]) {
            auto& region = result[tool].emplace_back();
            region.reserve(1 + source.holes.size());
            region.push_back(toPolygon(source.outline));
            for (const auto& hole : source.holes)
                region.push_back(toPolygon(hole));
        }
    }
    return result;
}

QVariantMap SliceSettingsBridge::selectedMachine() const {
    {
        QReadLocker locker(&m_lock);
        if (!m_projectMachine.isEmpty()) return m_projectMachine;
    }
    std::string modelId;
    std::string variantId;
    {
        QReadLocker locker(&m_lock);
        modelId = m_selection.machine_model_id;
        variantId = m_selection.machine_variant_id;
    }
    for (const auto& machine : GeoPlatform::SlicingBackend::instance().machineModels()) {
        if (machine.id != modelId)
            continue;
        const auto variant = std::find_if(machine.variants.begin(), machine.variants.end(),
                                          [&variantId](const libslicer::MachineVariantOption& item) {
                                              return item.id == variantId;
                                          });
        if (variant == machine.variants.end())
            return {};
        const auto [originX, originY] = printableAreaOrigin(*variant);
        return {
            {QStringLiteral("modelId"), QString::fromStdString(machine.id)},
            {QStringLiteral("printerModel"), QString::fromStdString(machine.name)},
            {QStringLiteral("bedVendor"), QString::fromStdString(machine.vendor_id)},
            {QStringLiteral("variantId"), QString::fromStdString(variant->id)},
            {QStringLiteral("nozzleDiameter"), variant->nozzle_diameter},
            {QStringLiteral("width"), variant->printable_width},
            {QStringLiteral("height"), variant->printable_depth},
            {QStringLiteral("printHeight"), variant->printable_height},
            {QStringLiteral("physicalToolCount"), static_cast<qulonglong>(variant->physical_tool_count)},
            {QStringLiteral("variableFilamentSlots"), variant->variable_filament_slots},
            {QStringLiteral("filamentSlotsBoundToPhysicalTools"), variant->filament_slots_bound_to_physical_tools},
            {QStringLiteral("maxFilamentSlots"), static_cast<qulonglong>(variant->max_filament_slots)},
            {QStringLiteral("toolMaterialCapacities"), toolCapacityVariant(*variant)},
            {QStringLiteral("x"), originX},
            {QStringLiteral("y"), originY},
            {QStringLiteral("printableArea"), printableAreaVariant(*variant)},
            {QStringLiteral("toolOnlyRegions"), toolOnlyRegionsVariant(*variant)},
            {QStringLiteral("coverImageUrl"), QUrl::fromLocalFile(QString::fromStdString(machine.cover_image_path))},
            {QStringLiteral("bedModelPath"), QString::fromStdString(machine.bed_model_path)},
            {QStringLiteral("bedTexturePath"), QString::fromStdString(machine.bed_texture_path)}
        };
    }
    return {};
}

QString SliceSettingsBridge::selectedProcessPresetId() const {
    QReadLocker locker(&m_lock);
    return QString::fromStdString(m_selection.process_preset_id);
}

QString SliceSettingsBridge::selectedProcessPresetName() const {
    QReadLocker locker(&m_lock);
    return presetName(m_compatibleProcesses, m_selection.process_preset_id);
}

QString SliceSettingsBridge::selectedFilamentPresetId() const {
    QReadLocker locker(&m_lock);
    return m_selection.filament_preset_ids.empty()
        ? QString{}
        : QString::fromStdString(m_selection.filament_preset_ids.front());
}

QString SliceSettingsBridge::selectedFilamentPresetName() const {
    QReadLocker locker(&m_lock);
    const std::string id = m_selection.filament_preset_ids.empty()
        ? std::string{}
        : m_selection.filament_preset_ids.front();
    return presetName(m_compatibleFilaments, id);
}

QVariantList SliceSettingsBridge::compatibleProcessPresets() const {
    QReadLocker locker(&m_lock);
    return presetOptions(m_compatibleProcesses);
}

QVariantList SliceSettingsBridge::compatibleFilamentPresets() const {
    QReadLocker locker(&m_lock);
    return presetOptions(m_compatibleFilaments);
}

QVariantList SliceSettingsBridge::filamentSlots() const {
    QReadLocker locker(&m_lock);
    return m_filamentSlots;
}

QVariantMap SliceSettingsBridge::filamentSlotControls() const {
    const auto materials = filamentSlots();
    const auto machine = selectedMachine();
    const auto capacities = machine.value(QStringLiteral("toolMaterialCapacities")).toList();
    const bool variable = machine.value(QStringLiteral("variableFilamentSlots")).toBool();
    const bool canResize = capacities.empty() ? variable
        : std::any_of(capacities.begin(), capacities.end(), [](const QVariant& capacity) {
            return capacity.toInt() > 1;
        });
    int addTool = -1;
    bool canAdd = capacities.empty() && variable && !materials.empty() &&
        materials.size() < machine.value(QStringLiteral("maxFilamentSlots")).toInt();
    QVariantList removable;
    if (capacities.empty()) {
        if (variable && materials.size() > 1)
            for (qsizetype index = 0; index < materials.size(); ++index)
                removable.append(static_cast<int>(index));
    } else {
        std::vector<int> counts(capacities.size());
        for (const QVariant& item : materials) {
            const auto tool = item.toMap().value(QStringLiteral("physicalToolIndex")).toUInt();
            if (tool < counts.size()) ++counts[tool];
        }
        for (qsizetype tool = 0; tool < capacities.size(); ++tool) {
            if (counts[tool] > 0 && counts[tool] < capacities[tool].toInt()) {
                addTool = static_cast<int>(tool);
                canAdd = true;
                break;
            }
        }
        for (qsizetype index = 0; index < materials.size(); ++index) {
            const auto tool = materials[index].toMap().value(QStringLiteral("physicalToolIndex")).toUInt();
            if (tool < counts.size() && counts[tool] > 1)
                removable.append(static_cast<int>(index));
        }
    }
    return {{QStringLiteral("canResize"), canResize},
            {QStringLiteral("canAdd"), canAdd},
            {QStringLiteral("addTool"), addTool},
            {QStringLiteral("removeIndex"), removable.empty() ? -1 : removable.back().toInt()},
            {QStringLiteral("removableIndices"), removable}};
}

QString SliceSettingsBridge::configurationError() const {
    QReadLocker locker(&m_lock);
    return m_configurationError;
}

QVariantList SliceSettingsBridge::presetOptions(
    const std::vector<libslicer::PresetOption>& options) {
    QVariantList result;
    result.reserve(static_cast<qsizetype>(options.size()));
    for (const auto& option : options) {
        result.push_back(QVariantMap{
            {QStringLiteral("id"), QString::fromStdString(option.id)},
            {QStringLiteral("name"), QString::fromStdString(option.name)},
            {QStringLiteral("isDefault"), option.is_default}
        });
    }
    return result;
}

QVariantList SliceSettingsBridge::filamentSlotItems(const libslicer::ActiveConfigView& view) {
    const auto& settings = view.settings;
    const auto process = std::find_if(settings.begin(), settings.end(), [](const auto& item) {
        return item.key == "filament_process_type";
    });
    const auto processTypes = process == settings.end() ? QStringList{}
        : QString::fromStdString(process->value).split(';');
    QVariantList result;
    result.reserve(static_cast<qsizetype>(view.filament_slots.size()));
    for (const auto& slot : view.filament_slots) {
        result.push_back(QVariantMap{
            {QStringLiteral("index"), static_cast<qulonglong>(slot.index)},
            {QStringLiteral("number"), static_cast<qulonglong>(slot.index + 1)},
            {QStringLiteral("presetId"), QString::fromStdString(slot.preset_id)},
            {QStringLiteral("presetName"), QString::fromStdString(slot.preset_name)},
            {QStringLiteral("presetModified"), slot.preset_modified},
            {QStringLiteral("modifiedSettingKeys"), slot.index < view.modified_filament_keys.size()
                ? settingKeys(view.modified_filament_keys[slot.index]) : QStringList{}},
            {QStringLiteral("compatiblePresets"), presetOptions(slot.compatible_presets)},
            {QStringLiteral("vendor"), QString::fromStdString(slot.vendor)},
            {QStringLiteral("materialType"), QString::fromStdString(slot.material_type)},
            {QStringLiteral("processType"), slot.index < static_cast<std::size_t>(processTypes.size())
                ? processTypes.at(static_cast<qsizetype>(slot.index))
                : processTypes.size() == 1 ? processTypes.front() : QString::fromStdString(slot.physical_tool_role)},
            {QStringLiteral("diameter"), slot.diameter_mm},
            {QStringLiteral("physicalToolIndex"), static_cast<qulonglong>(slot.physical_tool_index)},
            {QStringLiteral("physicalToolName"), QString::fromStdString(slot.physical_tool_name)},
            {QStringLiteral("physicalToolRole"), QString::fromStdString(slot.physical_tool_role)},
            {QStringLiteral("physicalToolSide"), QString::fromStdString(slot.physical_tool_side)},
            {QStringLiteral("nozzleDiameter"), slot.nozzle_diameter_mm},
            {QStringLiteral("color"), QColor(slot.color.red, slot.color.green,
                                                slot.color.blue, slot.color.alpha)}
        });
    }
    return result;
}

QString SliceSettingsBridge::presetName(
    const std::vector<libslicer::PresetOption>& options,
    const std::string& selectedId) {
    const auto selected = std::find_if(options.begin(), options.end(),
                                       [&selectedId](const auto& option) {
                                           return option.id == selectedId;
                                       });
    return selected == options.end()
        ? QString::fromStdString(selectedId)
        : QString::fromStdString(selected->name);
}

namespace {
struct PrinterDocumentEdit {
    std::function<void()> apply;
    std::function<void()> restore;
};

template<typename Value, typename Setter>
void stagePrinterEdit(std::vector<PrinterDocumentEdit>& edits, Value oldValue, Value newValue, Setter setter)
{
    if (oldValue == newValue) return;
    edits.push_back({[setter, newValue = std::move(newValue)] { setter(newValue); },
        [setter, oldValue = std::move(oldValue)] { setter(oldValue); }});
}

bool stagePrinterBedChanges(DocumentManager& document, const QVariantMap& machine,
    std::vector<PrinterDocumentEdit>& edits, std::shared_ptr<PrintBedTemplateDB>& definition) {
    const auto beds = PrintBedPlacementUtil::physicalOrder(document);
    if (beds.size() != document.getDBInstancesByType(AppDBTypes::PRINT_BED_DB).size())
        throw std::runtime_error("A print plate has no machine definition");
    if (beds.empty()) return false;

    const auto desired = PrintBedDefinition::fromMachine(machine, beds.front()->getThickness());
    if (!desired.valid()) throw std::runtime_error("The selected printer has an invalid build volume");

    std::vector<std::shared_ptr<ModelInstanceDB>> models;
    for (const auto& entry : document.getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB)) {
        if (auto model = std::dynamic_pointer_cast<ModelInstanceDB>(entry))
            models.push_back(std::move(model));
    }

    definition = PrintBedDefinition::findTemplate(document, desired.modelId, desired.variantId);
    if (definition) {
        stagePrinterEdit(edits, PrintBedDefinition::read(*definition), desired,
            [target = definition](const auto& data) { data.apply(*target); });
    } else {
        edits.push_back({[&definition, desired] {
            definition = trans::TransDB::create<PrintBedTemplateDB>();
            if (!definition) throw std::runtime_error("Cannot create printer build volume");
            desired.apply(*definition);
        }, [&document, &definition] {
            if (definition && !document.unregisterDBInstance(definition->getDBInstanceID()))
                throw std::runtime_error("Cannot remove the unapplied printer build volume");
        }});
    }

    const auto anchor = PrintBedPlacementUtil::sceneOffset(*beds.front());
    const double pitch = double(desired.width) + PrintBedPlacementUtil::defaultGap(desired.width);
    bool fitCamera = false;
    for (std::size_t index = 0; index < beds.size(); ++index) {
        const auto& bed = beds[index];
        const auto oldTemplate = bed->getTemplateDBId();
        const auto before = PrintBedPlacementUtil::sceneOffset(*bed);
        auto after = anchor;
        const double expectedX = double(anchor.x) + double(index) * pitch;
        after.x = float(expectedX);
        if (!std::isfinite(after.x) || std::abs(double(after.x) - expectedX) >
                PrintBedAttachedActors::layoutToleranceMm)
            throw std::runtime_error("The print plate layout exceeds transform precision");
        fitCamera |= before != after || !PrintBedDefinition::read(*bed->getTemplateDB()).sameGeometry(desired);

        if (!definition || oldTemplate != definition->getDBInstanceID()) {
            edits.push_back({[bed, &definition] {
                bed->setTemplateDBId(definition->getDBInstanceID());
            }, [bed, oldTemplate] { bed->setTemplateDBId(oldTemplate); }});
        }
        const auto oldTransform = bed->getTransform();
        auto newTransform = oldTransform;
        newTransform.setPosition(after);
        stagePrinterEdit(edits, oldTransform, newTransform,
            [bed](const auto& transform) { bed->setTransform(transform); });
        if (before != after) {
            PrintBedAttachedActors::stageMove(bed->getDBInstanceID(), before, after, models,
                [&](const auto& actor, const auto& oldPlacement, const auto& newPlacement) {
                    stagePrinterEdit(edits, oldPlacement, newPlacement,
                        [actor](const auto& transform) { actor->setTransform(transform); });
                }, true);
        }
    }
    return fitCamera;
}

void stageDocumentFilamentChanges(DocumentManager& document, std::size_t count,
    std::vector<PrinterDocumentEdit>& edits, int removed = 0, int replacement = 1)
{
    const auto unavailable = [count](int slot) { return slot > 0 && std::size_t(slot) > count; };
    const auto shift = [removed](int slot, int onRemoval) {
        if (!removed || slot <= 0) return slot;
        return slot == removed ? onRemoval : slot - (slot > removed ? 1 : 0);
    };
    const auto stageDefault = [&](const auto& model) {
        const int before = model->getDefaultFilamentSlot();
        const int after = unavailable(before) && !removed ? 1 : shift(before, replacement);
        stagePrinterEdit(edits, before, after, [model](int value) { model->setDefaultFilamentSlot(value); });
    };
    const auto stageSettings = [&](const auto& model, std::string_view scope) {
        const auto before = model->getProjectSemantics();
        auto after = removed ? libslicer::remove_project_filament_references(before, scope, removed - 1)
            : libslicer::synchronize_project_model_materials(before, scope, count);
        stagePrinterEdit(edits, before, std::move(after),
            [model](const auto& value) { model->setProjectSemantics(value); });
    };
    for (const auto& node : document.getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB)) {
        if (const auto config = std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(node))
            stageDefault(config);
    }
    for (const auto& node : document.getDBInstancesByType(AppDBTypes::MODEL_OBJECT_DB)) {
        const auto object = std::dynamic_pointer_cast<ModelObjectDB>(node);
        if (!object) continue;
        stageDefault(object);
        stageSettings(object, "object");
    }
    for (const auto& node : document.getDBInstancesByType(AppDBTypes::MODEL_PART_DB)) {
        const auto part = std::dynamic_pointer_cast<ModelPartDB>(node);
        if (!part) continue;
        if (part->getFilamentBindingMode() == int(ModelFilamentBindingMode::ExplicitSlot)) {
            const int slot = part->getDefaultFilamentSlot();
            if (removed ? slot == removed : unavailable(slot))
                stagePrinterEdit(edits, part->getFilamentBindingMode(), int(ModelFilamentBindingMode::InheritObject),
                    [part](int value) { part->setFilamentBindingMode(value); });
            else if (removed)
                stageDefault(part);
        }
        stageSettings(part, "part");

        const auto colors = part->surfaceColors();
        if (!colors || colors->getSurfaceColorData().empty()) continue;
        ManualSupportOrcaScaffold::TriangleSplittingData paint;
        if (!ModelSurfaceColorCodec::decode(colors->getSurfaceColorData(), &paint))
            throw std::runtime_error("Invalid model paint data");
        if (std::none_of(paint.leafLabels.begin(), paint.leafLabels.end(),
            [&](int slot) { return removed ? slot >= removed : unavailable(slot); })) continue;
        for (auto& label : paint.leafLabels)
            label = removed ? shift(label, ManualSupportOrcaScaffold::NoLabel)
                : unavailable(label) ? ManualSupportOrcaScaffold::NoLabel : label;
        paint.update_used_states();
        std::string data;
        if (!ModelSurfaceColorCodec::encode(paint, &data))
            throw std::runtime_error("Could not update model paint data");
        stagePrinterEdit(edits, colors->getSurfaceColorData(), std::move(data),
            [colors](const auto& value) { colors->setSurfaceColorData(value); });
        stagePrinterEdit(edits, colors->getRevision(), colors->getRevision() + 1,
            [colors](auto value) { colors->setRevision(value); });
    }
}
} // namespace

bool SliceSettingsBridge::removeFilamentSlot(int slotIndex) {
    if (configurationMutationBlocked("remove material slot") || (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle))
        return false;
    const auto materials = filamentSlots();
    if (slotIndex < 0 || slotIndex >= materials.size())
        return false;
    const auto reject = [&](const QString& reason) {
        emit settingRejected(QStringLiteral("filament"), reason);
        return false;
    };
    const auto tool = materials[slotIndex].toMap().value(QStringLiteral("physicalToolIndex"));
    int replacement = 1;
    for (qsizetype index = 0; index < materials.size(); ++index) {
        if (index != slotIndex && materials[index].toMap().value(QStringLiteral("physicalToolIndex")) == tool) {
            replacement = static_cast<int>(index + (index < slotIndex ? 1 : 0));
            break;
        }
    }

    auto& backend = GeoPlatform::SlicingBackend::instance();
    const auto revision = backend.configurationRevision();
    std::vector<libslicer::ConfigDiagnostic> diagnostics;
    const auto candidate = backend.prepareFilamentRemoval(static_cast<std::size_t>(slotIndex), revision, diagnostics);
    if (!candidate.valid())
        return reject(diagnostics.empty() ? tr("Could not remove the filament slot")
            : QString::fromStdString(diagnostics.front().message));
    const auto target = candidate.snapshot();

    std::vector<PrinterDocumentEdit> edits;
    try {
        if (auto* document = DocumentManager::instance()) {
            stageDocumentFilamentChanges(*document, materials.size() - 1, edits, slotIndex + 1, replacement);
            for (const auto& node : document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB)) {
                const auto bed = std::dynamic_pointer_cast<PrintBedDB>(node);
                if (!bed || bed->getProjectSemantics().empty()) continue;
                auto before = bed->getProjectSemantics();
                auto after = libslicer::remove_project_filament_references(before, "plate", slotIndex);
                after = libslicer::synchronize_project_plate_materials(after, target);
                stagePrinterEdit(edits, std::move(before), std::move(after),
                    [bed](const auto& value) { bed->setProjectSemantics(value); });
            }
        }
    } catch (const std::exception& error) {
        return reject(QString::fromUtf8(error.what()));
    }

    auto lease = backend.beginProjectCommit(revision);
    if (!lease) return reject(tr("The configuration has changed. Try removing the slot again."));
    const auto installed = lease.install(candidate);
    if (!installed) {
        lease.release();
        return reject(installed.diagnostics.empty() ? tr("Could not remove the filament slot")
            : QString::fromStdString(installed.diagnostics.front().message));
    }

    std::size_t applied = 0;
    try {
        TransientUpdateGuard transient;
        while (applied < edits.size()) edits[applied++].apply();
    } catch (const std::exception& error) {
        TransientUpdateGuard transient;
        while (applied > 0) {
            try { edits[--applied].restore(); }
            catch (const std::exception& rollbackError) {
                LOG_ERROR("SliceSettingsBridge: material removal rollback: {}", rollbackError.what());
            }
        }
        lease.install(installed.previous);
        lease.release();
        return reject(QString::fromUtf8(error.what()));
    }
    auto view = candidate.view();
    view.revision = installed.revision;
    lease.release();
    return replaceConfig(bridgeActivationResult(std::move(view)), true);
}

bool SliceSettingsBridge::applyPrinterSwitch(PendingPrinterSwitch&& pending)
{
    if (configurationMutationBlocked("machine selection") || (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle)) {
        if (pending.completion)
            pending.completion(PrinterSwitchStatus::Failed, tr("The configuration is busy. Choose the printer again."));
        return false;
    }
    auto& backend = GeoPlatform::SlicingBackend::instance();
    const auto current = backend.activeConfigView();
    const auto machine = backend.activeProjectMachine();
    auto candidate = backend.preparePrinterSwitch(pending.target, pending.review.revision,
        pending.decisions, pending.projectOverrides);
    const auto reject = [&](const QString& message) {
        if (pending.dependentPresetSaved)
            persistSelection(backend.configurationRevision());
        const auto reason = pending.presetSaved ? tr("Preset saved. Printer switch failed. %1").arg(message) : message;
        emit settingRejected(QStringLiteral("printer"), reason);
        emit machineSelectionChanged();
        if (pending.completion) pending.completion(PrinterSwitchStatus::Failed, reason);
        return false;
    };
    if (!candidate)
        return reject(candidate.diagnostics.empty() ? tr("Could not switch printer")
            : QString::fromStdString(candidate.diagnostics.front().message));

    const auto& targetMachine = candidate.configuration.machine();
    const auto target = candidate.configuration.snapshot();
    auto prepared = prepareConfiguration(candidate.configuration.view(), targetMachine);
    auto* document = DocumentManager::instance();
    std::vector<PrinterDocumentEdit> edits;
    std::shared_ptr<GeoPlatform::SlicingConfigDB> projection;
    // Keep a newly created template alive until batched notifications drain,
    // including when it was removed during rollback.
    std::shared_ptr<PrintBedTemplateDB> targetDefinition;
    bool fitCamera = false;
    try {
        if (document) {
            fitCamera = stagePrinterBedChanges(*document, prepared.machine, edits, targetDefinition);
            const bool toolsChanged = machine &&
                machine->variant.physical_tool_count != targetMachine.variant.physical_tool_count;
            const bool updateCount = toolsChanged &&
                target.value("single_extruder_multi_material").value_or("0") == "0";
            if (updateCount)
                stageDocumentFilamentChanges(*document, prepared.view.filament_slots.size(), edits);
            for (const auto& object : document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB)) {
                const auto bed = std::dynamic_pointer_cast<PrintBedDB>(object);
                if (!bed || bed->getProjectSemantics().empty()) continue;
                auto before = bed->getProjectSemantics();
                auto after = libslicer::synchronize_project_plate_materials(before, target, nullptr, updateCount,
                    toolsChanged && targetMachine.variant.physical_tool_count == 1);
                stagePrinterEdit(edits, std::move(before), std::move(after),
                    [bed](const auto& value) { bed->setProjectSemantics(value); });
            }
            const auto configs = document->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
            if (!configs.empty()) projection = std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(configs.front());
            if (projection)
                stagePrinterEdit(edits, projection->getFilaments(), documentFilaments(prepared.view.filament_slots),
                    [projection](const auto& value) { projection->setFilaments(value); });
        }
    } catch (const std::exception& error) {
        return reject(QString::fromUtf8(error.what()));
    }

    auto lease = backend.beginProjectCommit(pending.review.revision);
    if (!lease) return reject(tr("The configuration has changed. Choose the printer again."));
    libslicer::ConfigurationInstallResult installed;
    const auto flushDocumentChanges = [&] {
        if (!document) return;
        try { document->flushPendingChanges(); }
        catch (...) { LOG_WARN("Printer switch document notification failed"); }
    };

    // Printer configuration is independent of document Undo/Redo. Use the
    // transaction to batch observers and reverse the transient writes on error.
    auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Apply Printer Configuration");
    if (!transaction) throw std::runtime_error("Document is unavailable for this edit");
    std::size_t applied = 0;
    try {
        TransientUpdateGuard transient;
        while (applied < edits.size()) edits[applied++].apply();
        installed = lease.install(candidate.configuration);
        if (!installed)
            throw std::runtime_error(installed.diagnostics.empty() ? tr("Could not switch printer").toStdString()
                : installed.diagnostics.front().message);
        if (projection) projection->setActiveRevision(installed.revision);
    } catch (...) {
        QString message = tr("Could not switch printer");
        try { throw; }
        catch (const std::exception& error) { message = QString::fromUtf8(error.what()); }
        catch (...) {}

        {
            TransientUpdateGuard transient;
            while (applied > 0) {
                try { edits[--applied].restore(); }
                catch (...) { LOG_ERROR("SliceSettingsBridge: failed to restore a printer document edit"); }
            }
            if (installed) {
                const auto restored = lease.install(installed.previous);
                if (restored && projection) projection->setActiveRevision(restored.revision);
            }
        }
        transaction->rollback();
        lease.release();
        flushDocumentChanges();
        return reject(message);
    }

    const bool rememberSourceColors = !m_projectPalette;
    prepared.view.revision = installed.revision;
    installCommittedConfiguration(std::move(prepared), false);
    transaction->commit();
    lease.release();
    flushDocumentChanges();
    if (fitCamera) {
        if (auto camera = CameraNavigationController::currentCamera())
            CameraNavigationController::fitScene(camera);
    }
    libslicer::SelectionSaveOptions saveOptions;
    if (current && machine && !machine->project_local && !pending.dependentPresetSaved) {
        saveOptions.previous = installed.previous;
        saveOptions.remember_previous_palette = rememberSourceColors;
    }
    persistSelection(installed.revision, std::move(saveOptions));
    publishCommittedConfiguration();
    if (pending.completion) pending.completion(PrinterSwitchStatus::Committed, {});
    return true;
}

bool SliceSettingsBridge::replaceConfig(GeoPlatform::SlicingConfigActivationResult&& result,
                                       bool markPending, bool synchronizePlateMaterials, bool rememberSelection) {
    if (!result) {
        const auto message = result.diagnostics.empty() ? std::string("unknown preset selection error")
            : result.diagnostics.front().key + ": " + result.diagnostics.front().message;
        setConfigurationError(QString::fromStdString(message));
        return false;
    }
    auto prepared = prepareConfiguration(std::move(result.view), GeoPlatform::SlicingBackend::instance().activeProjectMachine());
    bool machineChanged = false;
    {
        QReadLocker locker(&m_lock);
        machineChanged = m_selection.machine_model_id != prepared.view.selection.machine_model_id ||
            m_selection.machine_variant_id != prepared.view.selection.machine_variant_id ||
            m_projectMachine != prepared.machine;
        if (synchronizePlateMaterials) {
            bool domainChanged = m_selection.machine_model_id != prepared.view.selection.machine_model_id ||
                m_selection.machine_variant_id != prepared.view.selection.machine_variant_id ||
                m_selection.filament_preset_ids.size() != prepared.view.selection.filament_preset_ids.size();
            for (const char* key : {"filament_process_type", "physical_extruder_map",
                    "toolhead_process_capabilities", "toolhead_filament_capacity",
                    "filament_slots_bound_to_physical_tools", "filament_map"}) {
                const auto* previous = findItemLocked(key);
                const auto next = std::find_if(prepared.view.settings.begin(), prepared.view.settings.end(),
                    [key](const auto& item) { return item.key == key; });
                domainChanged = domainChanged ||
                    (previous ? previous->value : std::string{}) !=
                    (next != prepared.view.settings.end() ? next->value : std::string{});
            }
            synchronizePlateMaterials = domainChanged;
        }
    }
    if (synchronizePlateMaterials) {
        // Update every real plate on the document thread, before publishing the
        // revision or any Bridge notification. Import refresh and explicit map
        // edits deliberately do not repair bindings: slicing still validates them.
        const auto target = GeoPlatform::SlicingBackend::instance().configSnapshot();
        if (auto* document = DocumentManager::instance(); document && target) {
            TransientUpdateGuard guard;
            for (const auto& object : document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB)) {
                const auto bed = std::dynamic_pointer_cast<PrintBedDB>(object);
                if (!bed || bed->getProjectSemantics().empty()) continue;
                try {
                    std::vector<libslicer::ConfigDiagnostic> diagnostics;
                    const auto semantics = libslicer::synchronize_project_plate_materials(
                        bed->getProjectSemantics(), *target, &diagnostics);
                    if (semantics != bed->getProjectSemantics()) bed->setProjectSemantics(semantics);
                    for (const auto& diagnostic : diagnostics)
                        LOG_WARN("SliceSettingsBridge: plate {} {}: {}", bed->getDBInstanceID().getValue(),
                                 diagnostic.key, diagnostic.message);
                } catch (const std::exception& error) {
                    // Preserve malformed imported data for the strict slice
                    // diagnostics, rather than discarding the whole plate.
                    LOG_ERROR("SliceSettingsBridge: cannot synchronize plate {}: {}",
                              bed->getDBInstanceID().getValue(), error.what());
                }
            }
        }
    }
    publishActiveSlicingConfig(prepared.view.revision, prepared.view.filament_slots);
    const auto revision = prepared.view.revision;
    const bool remember = markPending && rememberSelection && !prepared.projectLocal;
    installCommittedConfiguration(std::move(prepared));
    if (remember) persistSelection(revision);
    if (!markPending) { QWriteLocker locker(&m_lock); m_hasPendingReslice = false; }
    publishCommittedConfiguration(machineChanged);
    return true;
}

void SliceSettingsBridge::persistSelection(std::uint64_t revision, libslicer::SelectionSaveOptions options) {
    options.remember_current_palette = !m_projectPalette;
    const auto saved = GeoPlatform::SlicingBackend::instance().saveUserSelection(revision, options);
    if (saved) return;
    for (const auto& diagnostic : saved.diagnostics)
        LOG_WARN("SliceSettingsBridge: {}: {}", diagnostic.key, diagnostic.message);
    emit selectionSaveFailed(tr("The current selection is active but could not be saved for next time."));
}

void SliceSettingsBridge::setConfigurationError(const QString& message) {
    bool changed = false;
    {
        QWriteLocker locker(&m_lock);
        changed = m_configurationError != message;
        m_configurationError = message;
    }
    if (changed)
        emit configurationErrorChanged();
}

void SliceSettingsBridge::buildSchemaLocked() {
    auto schema = prepareSchema(m_items);
    m_schemaSettings.swap(schema.settings);
    m_schemaPages.swap(schema.pages);
    m_schemaByKey.swap(schema.byKey);
    m_schemaLoaded = !m_schemaSettings.isEmpty();
    ++m_schemaRevision;
}

const libslicer::SettingItem* SliceSettingsBridge::findItemLocked(std::string_view key) const {
    const auto found = m_itemIndex.find(std::string(key));
    return found == m_itemIndex.end() ? nullptr : &m_items[found->second];
}

bool SliceSettingsBridge::applyChangedItemsLocked(
    const std::vector<libslicer::SettingItem>& changedItems) {
    bool schemaChanged = false;
    for (const auto& changed : changedItems) {
        const auto found = m_itemIndex.find(changed.key);
        if (found == m_itemIndex.end()) {
            m_itemIndex.emplace(changed.key, m_items.size());
            m_items.push_back(changed);
            schemaChanged = true;
            continue;
        }

        auto& current = m_items[found->second];
        schemaChanged = schemaChanged || current.visible != changed.visible ||
                        current.enabled != changed.enabled || current.group != changed.group ||
                        current.label != changed.label || current.description != changed.description ||
                        current.category != changed.category || current.type != changed.type ||
                        current.element_type != changed.element_type || current.level != changed.level ||
                        current.read_only != changed.read_only;
        current = changed;
    }
    if (schemaChanged)
        buildSchemaLocked();
    return schemaChanged;
}

QVariant SliceSettingsBridge::displayValueLocked(const libslicer::SettingItem& item,
    const std::string& serialized) const { return displaySettingValue(item, serialized); }

std::string SliceSettingsBridge::serializeValueLocked(const libslicer::SettingItem& item,
                                                      const QVariant& value) const {
    switch (item.type) {
        case libslicer::SettingType::Boolean:
            return value.toBool() ? "1" : "0";
        case libslicer::SettingType::Integer:
            return QString::number(value.toInt()).toStdString();
        case libslicer::SettingType::Float:
            return QLocale::c().toString(value.toDouble(), 'g', 15).toStdString();
        case libslicer::SettingType::Percent: {
            QString text = value.toString().trimmed();
            if (!text.endsWith(QLatin1Char('%')))
                text += QLatin1Char('%');
            return text.toStdString();
        }
        default:
            return value.toString().toStdString();
    }
}

QVariantMap SliceSettingsBridge::rowForDefinitionLocked(const QVariantMap& definition) const {
    QVariantMap row = definition;
    const QString key = definition.value(QStringLiteral("key")).toString();
    const auto* item = findItemLocked(key.toStdString());
    if (item != nullptr) {
        row.insert(QStringLiteral("value"), displayValueLocked(*item, item->value));
    }
    row.insert(QStringLiteral("defaultValue"), definition.value(QStringLiteral("default")));
    return row;
}

bool SliceSettingsBridge::isVisibleInMode(const QVariantMap& definition, bool showAdvancedMode) const {
    return showAdvancedMode || definition.value(QStringLiteral("mode")).toString() == QStringLiteral("basic");
}

void SliceSettingsBridge::setPendingLocked(bool* changed) {
    *changed = !m_hasPendingReslice;
    m_hasPendingReslice = true;
}

REGISTER_BRIDGE_QML_SINGLETON_CUSTOM(
    SliceSettingsBridge, "SliceSettingsBridge", &SliceSettingsBridge::create)
