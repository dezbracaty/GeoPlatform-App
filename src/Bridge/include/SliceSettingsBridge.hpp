#pragma once
#include <atomic>
#include <functional>
#include <optional>
#include <QFuture>
#include <cstdint>

#include <BridgeBase.hpp>
#include "SlicingBackend.hpp"
#include "SlicingConfigDB.hpp"
#include "PrintBedTemplateDB.hpp"

#include <libslicer/api/Library.hpp>

#include <QHash>
#include <QColor>
#include <QJSEngine>
#include <QQmlEngine>
#include <QReadWriteLock>
#include <QVariantList>
#include <QVariantMap>
#include <qqmlregistration.h>

#include <unordered_map>

class SliceSettingsBridge final : public bridge::BridgeBase {
    Q_OBJECT
    Q_PROPERTY(bool hasPendingReslice READ hasPendingReslice NOTIFY hasPendingResliceChanged)
    Q_PROPERTY(QVariantMap settings READ settings WRITE setSettings NOTIFY settingsChanged)
    Q_PROPERTY(QStringList modifiedSettingKeys READ modifiedSettingKeys NOTIFY settingsChanged)
    Q_PROPERTY(QStringList modifiedPrinterSettingKeys READ modifiedPrinterSettingKeys NOTIFY settingsChanged)
    Q_PROPERTY(bool printerPresetModified READ printerPresetModified NOTIFY settingsChanged)
    Q_PROPERTY(bool schemaLoaded READ schemaLoaded NOTIFY schemaChanged)
    Q_PROPERTY(int schemaRevision READ schemaRevision NOTIFY schemaChanged)
    Q_PROPERTY(QString selectedMachineModelId READ selectedMachineModelId NOTIFY machineSelectionChanged)
    Q_PROPERTY(QString selectedMachineVariantId READ selectedMachineVariantId NOTIFY machineSelectionChanged)
    Q_PROPERTY(QVariantMap selectedMachine READ selectedMachine NOTIFY machineSelectionChanged)
    Q_PROPERTY(QString selectedProcessPresetId READ selectedProcessPresetId NOTIFY presetSelectionChanged)
    Q_PROPERTY(QString selectedProcessPresetName READ selectedProcessPresetName NOTIFY presetSelectionChanged)
    Q_PROPERTY(QString selectedFilamentPresetId READ selectedFilamentPresetId NOTIFY presetSelectionChanged)
    Q_PROPERTY(QString selectedFilamentPresetName READ selectedFilamentPresetName NOTIFY presetSelectionChanged)
    Q_PROPERTY(QVariantList compatibleProcessPresets READ compatibleProcessPresets NOTIFY presetSelectionChanged)
    Q_PROPERTY(QVariantList compatibleFilamentPresets READ compatibleFilamentPresets NOTIFY presetSelectionChanged)
    Q_PROPERTY(QVariantList filamentSlots READ filamentSlots NOTIFY filamentSlotsChanged)
    Q_PROPERTY(QVariantMap filamentSlotControls READ filamentSlotControls NOTIFY filamentSlotsChanged)
    Q_PROPERTY(QString configurationError READ configurationError NOTIFY configurationErrorChanged)
    Q_PROPERTY(bool machinePreparationPending READ machinePreparationPending NOTIFY machinePreparationChanged)
    QML_ELEMENT
    QML_SINGLETON

public:
    struct ConfigurationPublicationState {
        bool projectPalette = false;
        bool schemaLoaded = false;
        int schemaRevision = 0;
        bool pendingReslice = false;
        QString error;
    };
    struct PreparedConfiguration {
        libslicer::ActiveConfigView view;
        QVariantMap machine;
        QStringList modifiedProcessKeys;
        QStringList modifiedPrinterKeys;
        std::unordered_map<std::string, std::size_t> itemIndex;
        QVariantList schemaSettings, schemaPages, filamentSlots;
        QHash<QString, QVariantMap> schemaByKey;
        bool projectLocal{false};
        std::optional<ConfigurationPublicationState> previousPublication;
    };
    static PreparedConfiguration prepareConfiguration(libslicer::ActiveConfigView,
        const std::optional<libslicer::ProjectMachine>& = {});
    static std::vector<GeoPlatform::SlicingConfigDB::Filament> documentFilaments(
        const std::vector<libslicer::FilamentSlotInfo>&);
    void installCommittedConfiguration(PreparedConfiguration&&,
        std::optional<bool> projectPalette = std::nullopt) noexcept;
    void swapCommittedConfiguration(PreparedConfiguration&,
                                    std::optional<bool> projectPalette = std::nullopt) noexcept;
    void publishCommittedConfiguration(bool machineChanged = true);
    // Capture persisted selection on the GUI thread, load only backend data in
    // a worker, then supply the result before module registration constructs us.
    static QFuture<GeoPlatform::SlicingConfigActivationResult> prepareStartupConfiguration();
    static void supplyStartupConfiguration(GeoPlatform::SlicingConfigActivationResult result);
    static SliceSettingsBridge* instance();
    static SliceSettingsBridge* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    QVariantMap settings() const;
    QStringList modifiedSettingKeys() const;
    QStringList modifiedPrinterSettingKeys() const;
    bool printerPresetModified() const;
    void setSettings(const QVariantMap& settings);

    Q_INVOKABLE QVariant getSetting(const QString& key,
                                    const QVariant& defaultValue = QVariant()) const;
    Q_INVOKABLE void setSetting(const QString& key, const QVariant& value);
    Q_INVOKABLE void ensureSetting(const QString& key, const QVariant& value);
    Q_INVOKABLE bool hasSetting(const QString& key) const;
    Q_INVOKABLE void removeSetting(const QString& key);
    Q_INVOKABLE void restoreCurrentPreset(const QString& tab = QStringLiteral("process"), int filamentSlot = -1);
    Q_INVOKABLE void markCurrentAsSliced();
    void markAsSlicedForRevision(std::uint64_t sliced, std::optional<std::uint64_t> active);
    std::uint64_t localProcessRevision() const noexcept { return m_localProcessRevision.load(); }
    Q_INVOKABLE void markNeedsReslice();
    Q_INVOKABLE QVariantList machineModels() const;
    Q_INVOKABLE QVariantList buildPlateOptions() const;
    enum class PrinterSwitchStatus { Pending, Committed, Unchanged, Failed, Cancelled };
    using PrinterSwitchCompletion = std::function<void(PrinterSwitchStatus, const QString&)>;
    Q_INVOKABLE QVariantMap savePreset(const QString& type, int filamentSlot, const QString& revision,
        bool saveAs, const QString& name, bool validateOnly, bool overwriteConfirmed = false);
    Q_INVOKABLE bool selectProcessPreset(const QString& presetId);
    Q_INVOKABLE bool selectFilamentPreset(const QString& presetId);
    Q_INVOKABLE bool selectFilamentPresetForSlot(int slotIndex, const QString& presetId);
    Q_INVOKABLE bool setFilamentToolMapping(const QVariantList& tools, bool automatic);
    Q_INVOKABLE bool setFilamentSlotCount(int slotCount);
    Q_INVOKABLE bool addFilamentToTool(int physicalTool);
    Q_INVOKABLE bool removeFilamentSlot(int slotIndex);
    Q_INVOKABLE bool setFilamentColor(int slotIndex, const QColor& color,
        const QString& expectedRevision = {});
    bool refreshActiveConfig();

    Q_INVOKABLE QVariantMap filamentSlotSettings(int slotIndex) const;
    Q_INVOKABLE QVariantMap openFilamentSlotEditor(int slotIndex) const;
    Q_INVOKABLE QString saveFilamentSlotSettings(int slotIndex, const QString& revision,
        const QVariantMap& changes);
    Q_INVOKABLE QString configurationRevisionToken() const;
    Q_INVOKABLE QVariantMap getSettingSchema(const QString& key) const;
    Q_INVOKABLE QVariantList parameterModifiers(const QString& modelId) const;
    Q_INVOKABLE QVariantList localProcessSettings(const QString& modelId, const QString& partId) const;
    static QVariantList draftProcessSettings(const std::vector<libslicer::SettingItem>& items);
    Q_INVOKABLE QVariant indexLocalProcessSettings(const QVariantList& rows) const;
    Q_INVOKABLE QVariantList searchLocalProcessSettings(const QVariant& index, const QString& searchText,
                                                        bool showAdvancedMode, const QString& excludedPage) const;
    Q_INVOKABLE QString editLocalProcessSetting(const QString& modelId, const QString& partId,
        const QString& key, const QVariant& value, bool inherit = false);
    Q_INVOKABLE QVariantList getTabPages(const QString& tab,
                                         bool showAdvancedMode = false) const;
    Q_INVOKABLE QVariantList getPageSchema(const QString& tab,
                                           const QString& page,
                                           bool showAdvancedMode = false,
                                           const QString& searchText = QString()) const;
    Q_INVOKABLE QVariantList getGlobalSearchResults(const QString& searchText,
                                                    bool showAdvancedMode = false,
                                                    const QString& tab = {},
                                                    const QString& excludedPage = {},
                                                    const QStringList& allowedKeys = {}) const;

    bool hasPendingReslice() const;
    bool schemaLoaded() const;
    int schemaRevision() const;
    QString selectedMachineModelId() const;
    QString selectedMachineVariantId() const;
    QVariantMap selectedMachine() const;
    static PrintBedToolRegions bedToolRegions(const libslicer::MachineVariantOption& variant);
    QString selectedProcessPresetId() const;
    QString selectedProcessPresetName() const;
    QString selectedFilamentPresetId() const;
    QString selectedFilamentPresetName() const;
    QVariantList compatibleProcessPresets() const;
    QVariantList compatibleFilamentPresets() const;
    QVariantList filamentSlots() const;
    QVariantMap filamentSlotControls() const;
    QString configurationError() const;
    bool machinePreparationPending() const noexcept { return m_machinePreparationPending; }

signals:
    void hasPendingResliceChanged();
    void settingsChanged();
    void localProcessSettingsChanged();
    void settingChanged(const QString& key, const QVariant& value);
    void settingRejected(const QString& key, const QString& message);
    void selectionSaveFailed(const QString& message);
    void schemaChanged();
    void machineSelectionChanged();
    void presetSelectionChanged();
    void filamentSlotsChanged();
    void configurationErrorChanged();
    void machinePreparationChanged();

private:
    explicit SliceSettingsBridge(QObject* parent = nullptr);
    ~SliceSettingsBridge() override;

    void buildSchemaLocked();
    void refreshPresetState(bool refreshToolAreas = false);
    bool configurationMutationBlocked(const char* operation) const;
    const libslicer::SettingItem* findItemLocked(std::string_view key) const;
    bool applyChangedItemsLocked(const std::vector<libslicer::SettingItem>& changedItems);
    QVariant displayValueLocked(const libslicer::SettingItem& item,
                                const std::string& serialized) const;
    std::string serializeValueLocked(const libslicer::SettingItem& item,
                                     const QVariant& value) const;
    QVariantMap rowForDefinitionLocked(const QVariantMap& definition) const;
    static QVariantList presetOptions(const std::vector<libslicer::PresetOption>& options);
    static QVariantList filamentSlotItems(const libslicer::ActiveConfigView&);
    static QString presetName(const std::vector<libslicer::PresetOption>& options,
                              const std::string& selectedId);
    bool isVisibleInMode(const QVariantMap& definition, bool showAdvancedMode) const;
    void setPendingLocked(bool* changed);
    void setConfigurationError(const QString& message);
    void persistSelection(std::uint64_t revision, libslicer::SelectionSaveOptions options = {});
    bool replaceConfig(GeoPlatform::SlicingConfigActivationResult&& result, bool markPending,
                       bool synchronizePlateMaterials = false, bool rememberSelection = true);
    struct PendingPrinterSwitch {
        libslicer::ConfigSelection target;
        libslicer::PrinterSwitchReview review;
        std::vector<libslicer::PrinterSwitchDecision> decisions;
        std::vector<std::pair<std::string, std::string>> projectOverrides;
        bool presetSaved{false};
        bool dependentPresetSaved{false};
        PrinterSwitchCompletion completion;
    };
    bool applyPrinterSwitch(PendingPrinterSwitch&&);
    friend class PrinterSwitchHandler;
    bool m_machinePreparationPending{false};
    bool m_printerSwitchActive{false};
    QVariantList m_printerCatalog;
    bool m_stopping{false};

    mutable QReadWriteLock m_lock;
    libslicer::ResolvedSelection m_selection;
    std::vector<libslicer::PresetOption> m_compatibleProcesses;
    std::vector<libslicer::PresetOption> m_compatibleFilaments;
    std::vector<libslicer::SettingItem> m_items;
    QStringList m_modifiedProcessKeys;
    QStringList m_modifiedPrinterKeys;
    std::unordered_map<std::string, std::size_t> m_itemIndex;
    QVariantList m_schemaSettings;
    QVariantList m_schemaPages;
    QVariantList m_filamentSlots;
    QString m_configurationError;
    QHash<QString, QVariantMap> m_schemaByKey;
    bool m_schemaLoaded{false};
    int m_schemaRevision{0};
    struct SearchEntry {
        QVariantMap definition;
        QString key, label, localizedLabel, searchableText, tab, page;
        int tabOrder;
        bool basic;
    };
    struct SearchMatch {
        const SearchEntry* entry;
        int rank;
    };
    struct LocalSearchIndex {
        QList<SearchEntry> entries;
    };
    QList<SearchEntry> indexSettings(const QVariantList& definitions) const;
    static QList<SearchMatch> matchSettings(const QList<SearchEntry>& index, const QString& searchText,
                                           bool showAdvancedMode, const QString& tab,
                                           const QString& excludedPage, const QStringList& allowedKeys);
    mutable QList<SearchEntry> m_searchIndex;
    mutable int m_searchSchemaRevision{-1};
    mutable QString m_searchLocale;
    bool m_hasPendingReslice{false};
    bool m_projectPalette{false};
    std::atomic<std::uint64_t> m_localProcessRevision{0};
    std::size_t m_documentListenerId{0};
    QVariantMap m_projectMachine;
};
