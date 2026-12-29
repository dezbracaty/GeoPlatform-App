#pragma once

#include "SliceSession.hpp"
#include <libslicer/api/Library.hpp>
#include <libslicer/api/Calibration.hpp>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace GeoPlatform {

QString describeSlicingProgress(const libslicer::SliceProgress& progress);

using SlicingConfigActivationResult = libslicer::ConfigActivationResult;

struct SlicingConfigPatchResult {
    libslicer::SettingsResult settings;
    std::uint64_t appliedRevision{0};
    explicit operator bool() const noexcept { return bool(settings); }
};

// Process-level infrastructure gateway for the slicer SDK. QML bridges only
// project its configuration state; job handlers execute through this service.
class SlicingBackend final {
public:
    class ProjectCommitLease final {
    public:
        ProjectCommitLease();
        ProjectCommitLease(ProjectCommitLease&&) noexcept;
        ProjectCommitLease& operator=(ProjectCommitLease&&) noexcept;
        ~ProjectCommitLease();
        explicit operator bool() const noexcept;
        libslicer::ConfigurationInstallResult install(const libslicer::ConfigurationState&);
        void release() noexcept;
    private:
        class State;
        std::unique_ptr<State> m_state;
        friend class SlicingBackend;
    };
    static SlicingBackend& instance();

    ~SlicingBackend();
    bool available() const noexcept;
    bool configurationChangesAllowed() const noexcept;
    const std::vector<libslicer::MachineModelOption>& machineModels() const noexcept;
    std::vector<libslicer::MachineModelOption> projectMachineModels() const;
    const std::vector<libslicer::BuildPlateOption>& buildPlateOptions() const noexcept;
    std::vector<libslicer::PresetOption> printerPresets(const std::string& model, const std::string& variant) const;
    libslicer::PrinterSwitchReview reviewPrinterSwitch(const libslicer::ConfigSelection&, bool afterSave = false);
    libslicer::PrinterSwitchSaveResult savePrinterSwitchPreset(
        std::uint64_t revision, libslicer::PrinterSwitchPreset, const std::string& name, bool validateOnly = false, const std::string& sourcePresetId = {});
    libslicer::PrinterSwitchSaveResult savePreset(std::uint64_t revision, libslicer::PrinterSwitchPreset type,
        libslicer::PresetSaveMode mode, const std::string& name, std::optional<std::size_t> filamentSlot,
        bool validateOnly, bool overwriteConfirmed);
    libslicer::PrinterSwitchResult preparePrinterSwitch(const libslicer::ConfigSelection&,
        std::uint64_t revision, const std::vector<libslicer::PrinterSwitchDecision>&,
        const std::vector<std::pair<std::string, std::string>>& projectOverrides);
    libslicer::PrinterSwitchResult prepareStartupConfiguration(const libslicer::ConfigSelection& fallback);
    libslicer::SelectionSaveResult saveUserSelection(
        std::uint64_t revision, const libslicer::SelectionSaveOptions& options = {});
    SlicingConfigActivationResult activateConfig(
        const libslicer::ConfigSelection& selection,
        const std::vector<std::pair<std::string, std::string>>& patch = {});
    libslicer::SettingsResult applyConfigPatch(
        const std::vector<std::pair<std::string, std::string>>& patch);
    libslicer::SettingsResult applyFilamentPatch(std::size_t slotIndex, std::uint64_t expectedRevision,
        const std::vector<std::pair<std::string, std::string>>& patch);
    SlicingConfigPatchResult applyConfigPatchIfRevision(std::uint64_t expectedRevision,
        const std::vector<std::pair<std::string, std::string>>& patch);
    libslicer::SettingsResult setConfigValue(std::string_view key, std::string_view value);
    libslicer::SettingsResult resetConfigValue(std::string_view key);
    SlicingConfigActivationResult restorePreset(libslicer::SettingGroup group, std::optional<std::size_t> filamentSlot = std::nullopt);
    std::optional<libslicer::ActiveConfigView> activeConfigView() const;
    std::uint64_t configurationRevision() const;
    libslicer::ConfigActivationResult setFilamentPreset(
        std::size_t slotIndex, std::string_view presetId);
    libslicer::ConfigActivationResult resizeFilamentSlots(std::size_t slotCount);
    libslicer::ConfigActivationResult addFilamentToTool(std::size_t physicalTool);
    libslicer::ConfigurationState prepareFilamentRemoval(std::size_t slotIndex, std::uint64_t expectedRevision,
        std::vector<libslicer::ConfigDiagnostic>& diagnostics);
    libslicer::SettingsResult setFilamentColor(
        std::size_t slotIndex, libslicer::Rgba8 color,
        std::optional<std::uint64_t> expectedRevision = std::nullopt);
    std::optional<libslicer::ConfigSnapshot> configSnapshot() const;
    std::optional<SlicingProfileSnapshot> activeProfileSnapshot() const;
    std::vector<libslicer::CalibMode> calibrationModes() const;
    libslicer::CalibrationPrepareResult prepareCalibration(
        const libslicer::CalibrationRequest& request,
        const libslicer::SliceCallbacks& callbacks = {}) const;
    libslicer::SliceResult sliceCalibration(
        const libslicer::CalibrationTask& task, std::size_t plateIndex,
        const libslicer::CalibrationOutputOptions& output = {},
        const libslicer::SliceCallbacks& callbacks = {}) const;
    libslicer::SliceResult slice(const SliceSession& session,
                                 const libslicer::SliceCallbacks& callbacks = {}) const;
    libslicer::SliceResult slice(const libslicer::SliceRequest& request,
                                 const libslicer::SliceCallbacks& callbacks = {}) const;
    libslicer::GCodePreviewResult loadGCodePreview(
        const libslicer::GCodePreviewRequest& request,
        const libslicer::SliceCallbacks& callbacks = {}) const;
    libslicer::ProjectImportResult importProject(
        const libslicer::ProjectImportRequest& request,
        const libslicer::SliceCallbacks& callbacks = {}) const;
    libslicer::ProjectReadResult readProject(const libslicer::ProjectReadRequest&,
        const libslicer::SliceCallbacks& = {},
        const libslicer::ProjectDecisionCallback& = {}) const;
    libslicer::ProjectWriteResult writeProject(const libslicer::ProjectWriteRequest&,
        const libslicer::SliceCallbacks& = {}) const;
    std::optional<libslicer::ProjectMachine> activeProjectMachine() const;
    ProjectCommitLease beginProjectCommit(std::uint64_t expectedRevision);

    SlicingBackend(const SlicingBackend&) = delete;
    SlicingBackend& operator=(const SlicingBackend&) = delete;

private:
    SlicingBackend();

    class Impl;
    std::unique_ptr<Impl> m_impl;
    bool m_available{false};
    std::vector<libslicer::MachineModelOption> m_machineModels;
    std::vector<libslicer::BuildPlateOption> m_buildPlateOptions;
};

} // namespace GeoPlatform
