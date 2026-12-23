#include "CalibrationBridge.hpp"
#include "MenuData.hpp"
#include "InteractionRegistration.hpp"
#include "SlicingBackend.hpp"
#include "SliceSettingsBridge.hpp"
#include "SlicingPreviewBridge.hpp"
#include "ToolpathPreviewPreparation.hpp"
#include "ToolpathResultPublication.hpp"
#include "EnvironmentSwitchHandler.hpp"
#include "TaskStateNotifier.hpp"
#include <DocumentManager.hpp>
#include <PrintBedDB.hpp>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <QtConcurrent>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>

REGISTER_INTERACTION_QML_SINGLETON_CUSTOM(
    CalibrationBridge, "CalibrationBridge", &CalibrationBridge::create)

namespace {
using namespace GeoPlatform;
QString value(const libslicer::ConfigSnapshot& config, const char* key) {
    const auto found = config.value(key);
    return found ? QString::fromStdString(*found) : QString();
}
QString first(const libslicer::ConfigSnapshot& config, const char* key) {
    return value(config, key).section(',', 0, 0).trimmed();
}
QString slotValue(const libslicer::ConfigSnapshot& config, const char* key, std::size_t slot) {
    const auto items = value(config, key).split(',');
    return items.value(qsizetype(slot), items.value(0)).trimmed();
}
QString title(libslicer::CalibMode mode) {
    switch (mode) {
    case libslicer::CalibMode::Calib_PA_Line: return CalibrationBridge::tr("Pressure advance · PA Line");
    case libslicer::CalibMode::Calib_PA_Pattern: return CalibrationBridge::tr("Pressure advance · PA Pattern");
    case libslicer::CalibMode::Calib_PA_Tower: return CalibrationBridge::tr("Pressure advance · PA Tower");
    case libslicer::CalibMode::Calib_Flow_Rate: return CalibrationBridge::tr("Flow ratio");
    case libslicer::CalibMode::Calib_Temp_Tower: return CalibrationBridge::tr("Temperature");
    case libslicer::CalibMode::Calib_Vol_speed_Tower: return CalibrationBridge::tr("Maximum volumetric flow");
    case libslicer::CalibMode::Calib_VFA_Tower: return QStringLiteral("VFA");
    case libslicer::CalibMode::Calib_Retraction_tower: return CalibrationBridge::tr("Retraction");
    case libslicer::CalibMode::Calib_Input_shaping_freq: return CalibrationBridge::tr("Input shaping · Frequency");
    case libslicer::CalibMode::Calib_Input_shaping_damp: return CalibrationBridge::tr("Input shaping · Damping");
    case libslicer::CalibMode::Calib_Cornering: return CalibrationBridge::tr("Cornering");
    case libslicer::CalibMode::Calib_Tolerance_Model: return CalibrationBridge::tr("Tolerance test");
    case libslicer::CalibMode::Calib_Fiber_Landing: return CalibrationBridge::tr("Fiber landing calibration");
    case libslicer::CalibMode::Calib_Fiber_Temperature: return CalibrationBridge::tr("Fiber temperature calibration");
    case libslicer::CalibMode::Calib_Fiber_Turn_Radius: return CalibrationBridge::tr("Minimum fiber turn radius");
    case libslicer::CalibMode::Calib_Fiber_VFA: return CalibrationBridge::tr("Five-arm VFA fiber laydown speed");
    case libslicer::CalibMode::Calib_Fiber_Closed_Loop: return CalibrationBridge::tr("Fiber closed-loop joining");
    case libslicer::CalibMode::Calib_Fiber_Turn_Flow: return CalibrationBridge::tr("Fiber turn flow");
    default: return CalibrationBridge::tr("Calibration");
    }
}
QString calibrationMessage(const std::string& source) {
    const auto text = QString::fromStdString(source);
    if (source == "Loop calibration samples do not fit in one column")
        return CalibrationBridge::tr("Loop calibration samples do not fit in one column");
    static const QRegularExpression radiusRange(
        QStringLiteral("^Loop radius must be between (.+) and (.+) mm for this configuration$"));
    const auto radius = radiusRange.match(text);
    if (radius.hasMatch()) {
        return CalibrationBridge::tr("Loop radius must be between %1 and %2 mm for this configuration")
            .arg(radius.captured(1), radius.captured(2));
    }

    struct DiagnosticTemplate {
        const char* prefix;
        const char* message;
    };
    static constexpr DiagnosticTemplate templates[] = {
        {"Minimum fiber trial spacing: ", QT_TR_NOOP("Minimum fiber trial spacing: %1. Leave room for recessed labels and fiber.")},
        {"Fiber heater temperature limits: ", QT_TR_NOOP("Fiber heater temperature limits: %1")},
        {"Invalid numeric calibration input: ", QT_TR_NOOP("Enter a valid number: %1")},
        {"Unknown calibration choice: ", QT_TR_NOOP("Select a valid option: %1")},
        {"Expected comma-separated positive integers: ", QT_TR_NOOP("Enter integers separated by commas: %1")},
    };
    for (const auto& entry : templates) {
        const QLatin1StringView prefix(entry.prefix);
        if (text.startsWith(prefix)) {
            const auto detail = text.mid(prefix.size()).toUtf8();
            return CalibrationBridge::tr(entry.message)
                .arg(QCoreApplication::translate("Calibration", detail.constData()));
        }
    }
    return QCoreApplication::translate("Calibration", source.c_str());
}
QString diagnostics(const std::vector<libslicer::SliceDiagnostic>& messages) {
    QStringList result;
    for (const auto& item : messages)
        if (!item.warning) result << calibrationMessage(item.message);
    return result.join('\n');
}
std::string serialized(const QVariant& value) {
    return value.metaType().id() == QMetaType::Bool ? (value.toBool() ? "1" : "0") : value.toString().toStdString();
}
std::vector<std::pair<std::string, std::string>> parameterValues(const QVariantMap& values) {
    std::vector<std::pair<std::string, std::string>> result;
    for (auto it = values.begin(); it != values.end(); ++it)
        if (it.key() != "mode") result.emplace_back(it.key().toStdString(), serialized(it.value()));
    return result;
}
QVariantMap formValues(const libslicer::CalibrationParameters& form) {
    QVariantMap values{{"mode", int(form.mode)}};
    for (const auto& f : form.fields)
        values.insert(QString::fromStdString(f.key), f.type == libslicer::SettingType::Boolean
            ? QVariant(f.value == "1") : QVariant(QString::fromStdString(f.value)));
    return values;
}
QVariantMap formDiagnostics(const std::vector<libslicer::SliceDiagnostic>& diagnostics) {
    QStringList errors, warnings;
    for (const auto& d : diagnostics) {
        const auto message = calibrationMessage(d.message);
        (d.warning ? warnings : errors) << message;
    }
    return {{"error", errors.join('\n')}, {"warnings", warnings}};
}
QString typeName(libslicer::SettingType type) {
    using T = libslicer::SettingType;
    switch (type) {
    case T::Boolean: return "boolean";
    case T::Integer: return "integer";
    case T::Float: return "float";
    case T::Percent: return "percent";
    case T::FloatOrPercent: return "floatOrPercent";
    case T::Enum: return "enum";
    case T::String: return "string";
    case T::Point2: return "point2";
    case T::Point3: return "point3";
    case T::List: return "list";
    }
    return {};
}
QVariantMap formView(const libslicer::CalibrationParameters& form) {
    QVariantList fields;
    const auto materials = SliceSettingsBridge::instance()->filamentSlots();
    for (const auto& f : form.fields) {
        QVariantList choices;
        for (const auto& choice : f.enum_items)
            choices << QVariantMap{{"value", QString::fromStdString(choice.value)},
                {"label", QCoreApplication::translate("Calibration", choice.label.c_str())}};
        fields << QVariantMap{{"key", QString::fromStdString(f.key)},
            {"label", QCoreApplication::translate("Calibration", f.label.c_str())},
            {"description", f.description.empty() ? QString() : QCoreApplication::translate("Calibration", f.description.c_str())},
            {"unit", QString::fromStdString(f.unit)}, {"enabled", f.enabled}, {"readOnly", f.read_only},
            {"choices", choices}, {"visible", f.visible}, {"type", typeName(f.type)}, {"nullable", f.nullable},
            {"minimum", f.minimum ? QVariant(*f.minimum) : QVariant()},
            {"maximum", f.maximum ? QVariant(*f.maximum) : QVariant()},
            {"step", f.step ? QVariant(*f.step) : QVariant()},
            {"precision", f.precision ? QVariant(*f.precision) : QVariant()}};
    }
    auto view = formDiagnostics(form.diagnostics);
    view.insert("values", formValues(form)); view.insert("fields", fields); view.insert("canRefine", form.can_refine);
    const auto entry = libslicer::calibration_entry(form.mode);
    view.insert("title", QCoreApplication::translate("Calibration", entry.label.c_str()));
    view.insert("guidance", entry.guidance.empty() ? QString() : QCoreApplication::translate("Calibration", entry.guidance.c_str()));
    view.insert("guideSlug", QString::fromStdString(entry.guide_slug));
    view.insert("sampleLabel", entry.sample_label.empty() ? QString() : QCoreApplication::translate("Calibration", entry.sample_label.c_str()));
    view.insert("fiberSampleCount", qulonglong(form.fiber_sample_count));
    view.insert("fiberCanSlice", form.fiber_sample_count > 0 && view.value("error").toString().isEmpty());
    const auto values = formValues(form);
    const int slot = libslicer::is_fiber_calibration(form.mode) ? (form.fiber_filament_slot ? int(*form.fiber_filament_slot) : values.value("fiber_filament_slot").toInt()) :
        form.mode == libslicer::CalibMode::Calib_Flow_Rate ? values.value("flow_filament_slot").toInt() :
        values.contains("pa_filament_slot") ? values.value("pa_filament_slot").toInt() : 0;
    const auto material = slot >= 0 && slot < materials.size() ? materials[slot].toMap() : QVariantMap{};
    QVariant baseMaterial;
    if (form.fiber_base_filament_slot && *form.fiber_base_filament_slot < std::size_t(materials.size()))
        baseMaterial = materials[qsizetype(*form.fiber_base_filament_slot)].toMap().value("presetName");
    view.insert("context", QVariantMap{{"slot", slot}, {"material", material.value("presetName")},
        {"baseMaterial", baseMaterial},
        {"printer", SliceSettingsBridge::instance()->selectedMachine().value("name")},
        {"flowRatio", values.value("flow_baseline_ratio")}});
    return view;
}
DBInstanceID printBed() {
    auto* document = DocumentManager::instance();
    DBInstanceID id{INVALID_DB_ID};
    if (document) for (const auto& bed : document->getDBInstancesByType(TypeID::PRINT_BED_DB))
        if (bed && (!id.isValid() || bed->getDBInstanceID().getValue() < id.getValue())) id = bed->getDBInstanceID();
    return id;
}
QString resultKey(libslicer::CalibMode mode) {
    using M = libslicer::CalibMode;
    switch (mode) {
    case M::Calib_PA_Line: case M::Calib_PA_Pattern: case M::Calib_PA_Tower: return "pressure_advance";
    case M::Calib_Flow_Rate: return "filament_flow_ratio";
    case M::Calib_Temp_Tower: return "nozzle_temperature";
    case M::Calib_Vol_speed_Tower: return "filament_max_volumetric_speed";
    case M::Calib_Retraction_tower: return "filament_retraction_length";
    default: return {};
    }
}
QString turnProcessKey(libslicer::CalibMode mode) {
    using M = libslicer::CalibMode;
    if (mode == M::Calib_Fiber_Turn_Radius) return QStringLiteral("fiber_infill_bend_radius");
    if (mode == M::Calib_Fiber_Turn_Flow) return QStringLiteral("fiber_infill_turn_feed_multiplier");
    return {};
}
}

struct CalibrationBridge::Session {
    struct Plate {
        std::shared_ptr<GeoPlatform::SliceOutputRecord> output;
        libslicer::ToolpathPreviewPtr preview;
        QString error;
    };
    QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString materialName;
    GeoPlatform::SlicingProfileSnapshot profile;
    libslicer::CalibrationRequest request;
    std::unique_ptr<libslicer::CalibrationTask> task;
    std::vector<Plate> plates;
    std::shared_ptr<std::atomic_bool> valid = std::make_shared<std::atomic_bool>(true);
    std::atomic_bool cancelled{false};
    DBInstanceID bed{INVALID_DB_ID};
    std::uint64_t epoch = 0;
    int target = -1, failed = -1;
    QString error;
    QStringList details;
    bool success = false, canRefine = false;
    std::optional<std::uint64_t> appliedRevision;
    bool canContinue = false;
    GeoPlatform::PreparedToolpathPreview prepared;
};

void CalibrationBridge::installMenu() {
    const auto* group = MenuData::getInstance()->getGroup("Menu", "normal");
    if (!group) return;
    for (auto* root : group->items()) {
        if (root->actionCode() != "menu.calibration") continue;
        QMap<QString, TMenuItem*> groups;
        for (const auto& entry : libslicer::calibration_catalog()) {
            auto* parent = root;
            if (!entry.group.empty()) {
                const auto key = QString::fromStdString(entry.group);
                if (!groups.contains(key)) {
                    auto* child = TMenuItem::Create::SimpleItem(
                        QCoreApplication::translate("Calibration", entry.group.c_str()), false, true);
                    child->enabled(true);
                    root->add(child);
                    groups.insert(key, child);
                }
                parent = groups.value(key);
            }
            auto* item = TMenuItem::Create::SimpleItem(
                QCoreApplication::translate("Calibration", entry.label.c_str()) + QStringLiteral("…"));
            item->actionCode(QString::fromStdString(entry.id));
            item->enabled(true);
            parent->add(item);
        }
        break;
    }
}

void CalibrationBridge::openEntry(const QString& id) {
    const auto entries = libslicer::calibration_catalog();
    const auto entry = std::find_if(entries.begin(), entries.end(), [&](const auto& row) {
        return QString::fromStdString(row.id) == id;
    });
    if (entry != entries.end())
        openParameters(static_cast<int>(entry->initial_mode));
}

CalibrationBridge* CalibrationBridge::instance() {
    static auto* bridge = new CalibrationBridge(QCoreApplication::instance());
    return bridge;
}
CalibrationBridge* CalibrationBridge::create(QQmlEngine*, QJSEngine*) {
    auto* bridge = instance();
    QJSEngine::setObjectOwnership(bridge, QJSEngine::CppOwnership);
    return bridge;
}
CalibrationBridge::CalibrationBridge(QObject* parent) : QObject(parent) {
    m_available = GeoPlatform::SlicingBackend::instance().available();
    connect(&m_watcher, &QFutureWatcher<void>::finished, this, &CalibrationBridge::finishWork);
    auto* settings = SliceSettingsBridge::instance();
    connect(settings, &SliceSettingsBridge::settingsChanged, this, &CalibrationBridge::invalidate);
    connect(settings, &SliceSettingsBridge::machineSelectionChanged, this, &CalibrationBridge::invalidate);
    connect(settings, &SliceSettingsBridge::presetSelectionChanged, this, &CalibrationBridge::invalidate);
    connect(SlicingPreviewBridge::instance(), &SlicingPreviewBridge::printOutputPathChanged, this, [this] { emit changed(); });
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &CalibrationBridge::shutdown);
}
CalibrationBridge::~CalibrationBridge() { shutdown(); }
bool CalibrationBridge::configurationValid() const { return m_session && m_session->valid->load(); }
bool CalibrationBridge::canContinueRefinement() const { return m_session && m_session->canContinue && !m_running && !m_closing; }
QVariantMap CalibrationBridge::refinementForm() {
    if (!canContinueRefinement() || !m_session->canRefine || !m_session->appliedRevision ||
        TaskStateNotifier::instance()->isBusy() || !GeoPlatform::SlicingBackend::instance().configurationChangesAllowed())
        return {{"error", tr("This result is not yet available for fine-tuning.")}};
    const auto session = m_session;
    const auto profile = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
    if (!profile || profile->revision != *session->appliedRevision) {
        invalidate(); return {{"error", tr("The configuration changed. Recalibrate.")}};
    }
    try {
        auto form = libslicer::calibration_parameters(session->request.mode, profile->config, parameterValues(m_parameters));
        form = libslicer::update_calibration_parameters(std::move(form), "next_pass", "");
        m_form = std::move(form);
        m_formRevision = profile->revision;
        return formView(*m_form);
    } catch (const std::exception& e) { return {{"error", calibrationMessage(e.what())}}; }
}
bool CalibrationBridge::previewActive() const {
    const auto output = SlicingPreviewBridge::instance()->currentOutput();
    return m_session && output && output->calibrationTaskId == m_session->id;
}
QVariantMap CalibrationBridge::currentContext() const {
    // Never enqueue a synchronous configuration query behind a long SDK job.
    if (TaskStateNotifier::instance()->isBusy() || !GeoPlatform::SlicingBackend::instance().configurationChangesAllowed()) return {};
    const auto profile = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
    if (!profile) return {};
    auto* settings = SliceSettingsBridge::instance();
    return {{"printer", settings->selectedMachine().value("name")},
            {"material", settings->selectedFilamentPresetName()}, {"slot", 0},
            {"flowRatio", first(profile->config,"filament_flow_ratio")}};
}
QVariantMap CalibrationBridge::parameterForm(int mode, const QVariantMap& values) {
    if (TaskStateNotifier::instance()->isBusy() || !GeoPlatform::SlicingBackend::instance().configurationChangesAllowed())
        return {{"error", tr("Wait for the running task to finish before editing parameters.")}};
    try {
        const auto profile = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
        if (!profile) throw std::runtime_error("Calibration has no configuration");
        m_form = libslicer::calibration_parameters(static_cast<libslicer::CalibMode>(mode), profile->config, parameterValues(values));
        m_formRevision = profile->revision;
        return formView(*m_form);
    } catch (const std::exception& e) {
        m_form.reset(); return {{"error", calibrationMessage(e.what())}};
    }
}
QVariantMap CalibrationBridge::updateParameter(const QString& key, const QVariant& value, bool focusOut) {
    if (!m_form) return {{"error", tr("Load the calibration parameters first.")}};
    try {
        // Pure SDK operation on the captured snapshot; no synchronous query is
        // enqueued behind a long-running slicing job on each text edit.
        m_form = libslicer::update_calibration_parameters(*m_form, key.toStdString(), serialized(value), focusOut);
        return formView(*m_form);
    } catch (const std::exception& e) { return {{"error", calibrationMessage(e.what())}}; }
}
QVariantMap CalibrationBridge::formPresentation() const {
    return m_form ? formView(*m_form) : QVariantMap{};
}
QVariantMap CalibrationBridge::validateParameterForm() const {
    if (!m_form) return {{"error", tr("Load the calibration parameters first.")}};
    return formDiagnostics(libslicer::validate_calibration_parameters(*m_form).diagnostics);
}
void CalibrationBridge::openParameters(int mode) {
    if (!m_closing && m_available && !TaskStateNotifier::instance()->isBusy()) emit parametersRequested(mode);
}
bool CalibrationBridge::prepare(const QVariantMap& parameters) {
    if (m_closing || m_running || !m_available || TaskStateNotifier::instance()->isBusy()) return false;
    auto session = std::make_shared<Session>();
    m_error.clear();
    const auto profile = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
    session->bed = printBed();
    if (!profile || !profile->valid() || !session->bed.isValid()) {
        m_error = tr("Select a valid print configuration and open the Prepare workspace first."); emit changed(); return false;
    }
    if (m_form && parameters == formValues(*m_form) && m_formRevision != profile->revision) {
        m_error = tr("The print configuration changed. Reload it and review the parameters."); emit changed(); return false;
    }
    session->profile = *profile;
    try {
        const auto form = libslicer::calibration_parameters(static_cast<libslicer::CalibMode>(parameters.value("mode").toInt()),
            profile->config, parameterValues(parameters));
        auto validation = libslicer::validate_calibration_parameters(form);
        if (!validation) { m_error = formDiagnostics(validation.diagnostics).value("error").toString(); emit changed(); return false; }
        session->request = std::move(validation.request);
        session->canRefine = form.can_refine;
        m_form = form;
        m_formRevision = profile->revision;
    } catch (const std::exception& e) { m_error = calibrationMessage(e.what()); emit changed(); return false; }
    const auto materials = SliceSettingsBridge::instance()->filamentSlots();
    const auto slot = session->request.fiber ? session->request.fiber->fiber_filament_slot :
        session->request.mode == libslicer::CalibMode::Calib_Flow_Rate ? session->request.flow_filament_slot :
        session->request.pa_target ? session->request.pa_target->material_slot : 0;
    if (slot >= std::size_t(materials.size())) { m_error = tr("The target material no longer exists."); emit changed(); return false; }
    session->materialName = materials[qsizetype(slot)].toMap().value("presetName").toString();
    if (session->request.pa_target)
        session->materialName += QStringLiteral(" · T%1").arg(session->request.pa_target->physical_tool);
    session->request.config = profile->config;
    invalidate();
    m_session = session;
    m_parameters = formValues(*m_form);
    m_details.clear();
    m_recordPath.clear();
    m_plates.clear(); m_flowSamples.clear(); m_selectedPlate = -1;
    startWork(true);
    return true;
}
void CalibrationBridge::cancel() {
    if (!m_running || !m_session) return;
    if (m_session->cancelled.exchange(true)) return;
    m_state = "cancelling"; m_message = tr("Cancelling. Waiting for the current operation to finish…");
    if (!m_taskId.isEmpty()) TaskStateNotifier::instance()->updateDescription(m_taskId, m_message);
    emit changed();
}
void CalibrationBridge::invalidate() {
    if (!m_session) return;
    const bool wasValid = m_session->valid->exchange(false);
    const bool wasContinuable = std::exchange(m_session->canContinue, false);
    if (!wasValid && !wasContinuable) return;
    if (m_running) cancel();
    else m_state = "stale";
    SlicingPreviewBridge::instance()->notifyCalibrationOutputInvalidated();
    emit changed();
}
bool CalibrationBridge::retry() {
    if (!m_session || m_running || m_closing || !configurationValid() || TaskStateNotifier::instance()->isBusy()) return false;
    startWork(!m_session->task);
    return true;
}
bool CalibrationBridge::selectPlate(int index) {
    if (!m_session || m_running || m_closing || !configurationValid() || TaskStateNotifier::instance()->isBusy() ||
        index < 0 || index >= int(m_session->plates.size()) || !m_session->plates[index].output) return false;
    if (previewActive() && index == m_selectedPlate) return true;
    startWork(false, index);
    return true;
}
void CalibrationBridge::clear() {
    if (m_running) { cancel(); return; }
    invalidate(); m_session.reset(); m_form.reset(); m_parameters.clear(); m_plates.clear(); m_flowSamples.clear();
    m_selectedPlate = -1; m_state = "idle"; m_error.clear(); m_details.clear(); m_recordPath.clear(); emit changed();
}
void CalibrationBridge::shutdown() {
    if (m_closing) return;
    m_closing = true;
    if (m_session) m_session->cancelled.store(true);
    if (m_watcher.isRunning()) { try { m_watcher.waitForFinished(); } catch (...) {} }
    if (!m_taskId.isEmpty()) TaskStateNotifier::instance()->endTask(m_taskId);
    m_taskId.clear(); m_running = false; m_session.reset(); m_form.reset();
}
void CalibrationBridge::startWork(bool prepareTask, int plate) {
    auto session = m_session;
    session->cancelled.store(false); session->success = false; session->error.clear();
    session->failed = -1; session->target = plate; session->prepared = {};
    session->epoch = SlicingPreviewBridge::instance()->beginOutputTask();
    m_running = true; m_error.clear(); m_progress = -1;
    const auto generation = ++m_generation;
    m_state = prepareTask ? "preparing" : plate >= 0 ? "loading" : "slicing";
    m_message = prepareTask ? tr("Preparing calibration models and arranging plates…") : plate >= 0 ? tr("Loading build plate %1…").arg(plate+1) : tr("Slicing calibration task…");
    m_taskId = TaskStateNotifier::instance()->beginTask("calibration_"+session->id, m_message);
    emit changed();
    const QPointer<CalibrationBridge> self(this);
    auto* publication = SlicingPreviewBridge::instance();
    const auto update = [self, session, generation](const QString& phase, float fraction, const QString& message) {
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, session, generation, phase, fraction, message] {
            if (!self || self->m_closing || self->m_generation != generation || self->m_session != session || !self->m_running || session->cancelled.load()) return;
            self->m_state = phase; self->m_progress = fraction; self->m_message = message;
            TaskStateNotifier::instance()->updateProgress(self->m_taskId, std::max(0.0f, fraction));
            TaskStateNotifier::instance()->updateDescription(self->m_taskId, message);
            emit self->changed();
        }, Qt::QueuedConnection);
    };
    m_watcher.setFuture(QtConcurrent::run([session, prepareTask, plate, update, publication] {
        try {
            const auto cancelled = [session, publication] { return session->cancelled.load() || !session->valid->load() || !publication->acceptsPublication(session->epoch); };
            libslicer::SliceCallbacks callbacks;
            callbacks.is_cancelled = cancelled;
            if (prepareTask) {
                session->details.clear();
                auto prepared = GeoPlatform::SlicingBackend::instance().prepareCalibration(session->request, callbacks);
                for (const auto& d : prepared.diagnostics) session->details << QString::fromStdString(d.message);
                if (!prepared || cancelled()) { session->cancelled.store(prepared.cancelled || cancelled()); session->error = diagnostics(prepared.diagnostics); return; }
                session->task = std::move(prepared.task);
                session->plates.clear(); session->plates.resize(session->task->plates().size());
            }
            if (!session->task || session->plates.empty()) { session->error = tr("The original preparation routine returned no usable plates."); return; }
            if (plate < 0) {
                const auto count = session->plates.size();
                for (std::size_t i = 0; i < count; ++i) {
                    if (cancelled()) { session->cancelled.store(true); return; }
                    auto& item = session->plates[i];
                    if (item.output) continue; // Retry only incomplete plates, using the same native task.
                    session->failed = int(i);
                    update("slicing", float(i)/float(count), tr("Slicing build plate %1 / %2…").arg(i+1).arg(count));
                    callbacks.progress_details = [update, i, count](const libslicer::SliceProgress& progress) {
                        update("slicing", (float(i)+std::clamp(progress.progress,0.0f,1.0f))/float(count),
                            tr("Build plate %1 / %2 · %3").arg(i+1).arg(count).arg(GeoPlatform::describeSlicingProgress(progress)));
                    };
                    libslicer::CalibrationOutputOptions options;
                    options.generate_preview = true; options.generate_gcode_3mf = true;
                    const bool fiber = libslicer::is_fiber_calibration(session->request.mode);
                    auto result = GeoPlatform::SlicingBackend::instance().sliceCalibration(*session->task, i, options, callbacks);
                    auto output = std::make_shared<GeoPlatform::SliceOutputRecord>();
                    output->setArtifacts(QString::fromStdString(result.output.path),
                        result.output.ownership == libslicer::OutputArtifactOwnership::LibraryTemporary,
                        QString::fromStdString(result.gcode_3mf.path),
                        result.gcode_3mf.ownership == libslicer::OutputArtifactOwnership::LibraryTemporary);
                    if (!result || cancelled()) {
                        session->cancelled.store(result.cancelled || cancelled());
                        item.error = diagnostics(result.diagnostics); session->error = item.error; return;
                    }
                    output->name = title(session->request.mode)+QStringLiteral("_plate_%1").arg(i+1);
                    output->sourceScope = GeoPlatform::ToolpathPreviewSourceScope::Calibration;
                    output->requiresPreview = fiber;
                    output->printBedId = session->bed;
                    output->calibrationTaskId = session->id;
                    output->calibrationPlateIndex = int(i);
                    output->calibrationValidity = session->valid;
                    output->stats.totalTimeS = float(result.summary.estimated_time_seconds);
                    output->stats.totalExtrusionMm = float(result.summary.filament_used_mm);
                    output->stats.totalLayers = int(result.summary.layer_count);
                    for (const auto& d : result.diagnostics) if (d.warning) output->warnings << QString::fromStdString(d.message);
                    if (!output->validate(&item.error)) { session->error = item.error; return; }
                    item.output = std::move(output); item.preview = std::move(result.preview); item.error.clear();
                }
                session->target = 0;
            }
            session->failed = -1;
            auto& selected = session->plates.at(std::size_t(session->target));
            if (!selected.output) { session->error = tr("This build plate has not been sliced successfully."); return; }
            update("loading", -1, tr("Loading preview for build plate %1…").arg(session->target+1));
            if (selected.preview) {
                auto source = GeoPlatform::captureToolpathSource(selected.output->gcode.path, cancelled);
                session->prepared = GeoPlatform::prepareToolpathPreview(*selected.preview, std::move(source), cancelled);
            } else session->prepared.error = tr("Calibration output is available without a toolpath preview.");
            if (selected.output->requiresPreview && !session->prepared.geometryAvailable && !cancelled()) {
                session->error = session->prepared.error.isEmpty() ? tr("Fiber calibration has no drawable preview.") : session->prepared.error;
                selected.output.reset();
                selected.preview.reset();
                return;
            }
            session->cancelled.store(cancelled() || session->prepared.cancelled);
            session->success = !session->cancelled.load();
        } catch (const std::exception& e) { session->error = calibrationMessage(e.what()); }
        catch (...) { session->error = tr("The calibration task encountered an unknown error."); }
    }));
}
void CalibrationBridge::refreshPlates() {
    m_plates.clear();
    if (!m_session) return;
    for (std::size_t i=0; i<m_session->plates.size(); ++i) {
        const auto& p=m_session->plates[i];
        m_plates << QVariantMap{{"index",int(i)},{"name",tr("Build plate %1").arg(i+1)},
            {"ready",bool(p.output)},{"error",p.error}, {"objects",int(m_session->task->plates()[i].objects.size())}};
    }
}
void CalibrationBridge::refreshFlowSamples() {
    m_flowSamples.clear();
    if (!m_session || !m_session->task || m_selectedPlate < 0 ||
        m_selectedPlate >= int(m_session->plates.size()) || !m_session->plates[m_selectedPlate].output) return;
    const auto& objects = m_session->task->plates()[m_selectedPlate].objects;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        if (!objects[i].flow_sample) continue;
        const auto& sample = *objects[i].flow_sample;
        const auto result = m_session->task->flow_result(std::size_t(m_selectedPlate), i);
        m_flowSamples << QVariantMap{{"taskId", m_session->id}, {"plateIndex", m_selectedPlate}, {"objectIndex", int(i)},
            {"label", QString::fromStdString(sample.label)}, {"baseline", sample.baseline_flow_ratio},
            {"candidate", sample.calibrated_flow_ratio}, {"selectable", bool(result)}, {"error", diagnostics(result.diagnostics)}};
    }
}
void CalibrationBridge::finishWork() {
    if (m_closing || !m_running || !m_session) return;
    const auto session=m_session;
    try { m_watcher.future().waitForFinished(); } catch (...) { session->success=false; }
    // The SDK worker is now idle. A single synchronous revision check here is
    // safe; no QML getter ever waits behind the calibration job.
    std::optional<GeoPlatform::SlicingProfileSnapshot> active;
    if (!session->cancelled.load() && session->valid->load() &&
        SlicingPreviewBridge::instance()->acceptsPublication(session->epoch) &&
        GeoPlatform::SlicingBackend::instance().configurationChangesAllowed()) {
        active=GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
        if (!active || active->revision!=session->profile.revision) session->valid->store(false);
    } else session->cancelled.store(true);
    if (!session->valid->load() || !SlicingPreviewBridge::instance()->acceptsPublication(session->epoch)) session->cancelled.store(true);
    bool accepted=false;
    if (session->success && !session->cancelled.load()) {
        try {
            const auto result=GeoPlatform::publishToolpathResult(session->plates[session->target].output,
                std::move(session->prepared),session->epoch);
            accepted=result.accepted;
            if (!accepted) session->error=result.error;
        } catch (const std::exception& e) { session->error=calibrationMessage(e.what()); }
        catch (...) { session->error=tr("Failed to publish the calibration preview."); }
    }
    m_running=false;
    if (!m_taskId.isEmpty()) TaskStateNotifier::instance()->endTask(m_taskId);
    m_taskId.clear();
    refreshPlates();
    m_details = session->details.join('\n');
    if (accepted) {
        m_selectedPlate=session->target; m_state="ready"; m_progress=1;
        m_message=tr("Calibration slicing complete"); m_error.clear();
        SliceSettingsBridge::instance()->markAsSlicedForRevision(session->profile.revision,active->revision);
        EnvironmentSwitchHandler::switchEnvironment("preview");
    } else {
        m_state=!session->valid->load()?"stale":session->cancelled.load()?"cancelled":"failed";
        m_error=session->error;
        if (m_error.isEmpty() && m_state=="failed") m_error=tr("Calibration failed without detailed diagnostics.");
        m_message=m_state=="cancelled"?tr("Calibration cancelled"):m_state=="stale"?tr("The configuration has changed. Prepare the calibration again."):tr("Calibration failed");
        if (session->failed>=0 && !m_error.isEmpty()) m_error.prepend(tr("Build plate %1:\n").arg(session->failed+1));
    }
    refreshFlowSamples();
    emit changed(); emit completed(accepted);
}
QVariantMap CalibrationBridge::resultContext() const {
    if (!m_session) return {};
    const auto mode = m_session->request.mode;
    const auto key=resultKey(mode);
    const auto processKey = turnProcessKey(mode);
    const auto& config=m_session->profile.config;
    const auto slot = m_session->request.mode == libslicer::CalibMode::Calib_Flow_Rate ? m_session->request.flow_filament_slot :
        m_session->request.pa_target ? m_session->request.pa_target->material_slot : 0;
    QString oldValue = key.isEmpty() ? QString() : slotValue(config, key.toUtf8().constData(), slot);
    if (m_session->request.mode == libslicer::CalibMode::Calib_Flow_Rate)
        oldValue = m_parameters.value("flow_baseline_ratio").toString();
    QVariantList turnSamples;
    if (!processKey.isEmpty() && !m_running && m_session->task && m_selectedPlate >= 0) {
        const auto& samples = m_session->task->plates().at(std::size_t(m_selectedPlate)).fiber_samples;
        const libslicer::FiberCalibrationSample* last = nullptr;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const auto& sample = samples[i];
            if (!sample.process_value || (last && last->value == sample.value)) continue;
            turnSamples.append(QVariantMap{{"label", QStringLiteral("%1 %2").arg(
                QString::number(sample.value), QString::fromStdString(sample.unit))},
                {"taskId",m_session->id},{"plateIndex",m_selectedPlate},{"objectIndex",qulonglong(i)}});
            last = &sample;
        }
    }
    const auto entry = libslicer::calibration_entry(mode);
    return {{"title",title(mode)},{"mode",int(mode)},
        {"guidance", QCoreApplication::translate("Calibration", entry.guidance.c_str())},
        {"key",key},{"oldValue",oldValue},
        {"singlePlate",libslicer::is_fiber_calibration(mode)},
        {"canRecord",!libslicer::is_fiber_calibration(mode) || !processKey.isEmpty()},
        {"appliesToProcess",!processKey.isEmpty()},{"turnSamples",turnSamples},
        {"material",m_session->materialName},
        {"canRefine",m_session->canRefine},
        {"appliesToMaterial",!key.isEmpty()},{"slot",qulonglong(slot)},
        {"unit",m_session->request.mode==libslicer::CalibMode::Calib_Input_shaping_freq?QStringLiteral("Hz"):
            key=="nozzle_temperature"?QStringLiteral("℃"):key=="filament_max_volumetric_speed"?QStringLiteral("mm³/s"):
            key=="filament_retraction_length"?QStringLiteral("mm"):
            m_session->request.mode==libslicer::CalibMode::Calib_VFA_Tower?QStringLiteral("mm/s"):
            m_session->request.mode==libslicer::CalibMode::Calib_Cornering?
                (first(config,"gcode_flavor")=="marlin2"&&first(config,"machine_max_junction_deviation").toDouble()>0?QStringLiteral("mm"):QStringLiteral("mm/s")):QString()},
        {"inheritedRetraction",first(config,"retraction_length")},
        {"pressureAdvanceEnabled",slotValue(config,"enable_pressure_advance",slot)=="1"}};
}
bool CalibrationBridge::acceptResult(const QVariantMap& observation) {
    if (!m_session || m_running || m_closing || !configurationValid() || TaskStateNotifier::instance()->isBusy() ||
        !previewActive() || m_selectedPlate<0 || m_selectedPlate>=int(m_session->plates.size()) || !m_session->plates[m_selectedPlate].output) return false;
    const auto session = m_session;
    m_error.clear();
    const auto fail=[this](const QString& error){m_error=error;emit changed();return false;};
    if (!observation.value("observed").toBool()) return fail(tr("Inspect the test print first."));
    const auto active=GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
    if (!active || active->revision!=m_session->profile.revision) { invalidate(); return fail(tr("The material or print configuration changed. Recalibrate.")); }
    const auto key=resultKey(m_session->request.mode);
    const auto processKey=turnProcessKey(m_session->request.mode);
    const auto input=observation.value("value").toString().trimmed();
    const bool flow = m_session->request.mode == libslicer::CalibMode::Calib_Flow_Rate;
    libslicer::CalibrationFlowResult flowResult;
    const libslicer::FlowCalibrationSample* flowSample = nullptr;
    const libslicer::FiberCalibrationSample* turnSample = nullptr;
    int sampleIndex = -1;
    if (flow || !processKey.isEmpty()) {
        bool indexOk = false, plateOk = false;
        sampleIndex = observation.value("objectIndex").toInt(&indexOk);
        const int plateIndex = observation.value("plateIndex").toInt(&plateOk);
        if (observation.value("taskId").toString() != m_session->id || !indexOk || !plateOk ||
            plateIndex != m_selectedPlate || sampleIndex < 0)
            return fail(tr("Select a calibration sample from the current build plate."));
        if (flow) {
            flowResult = m_session->task->flow_result(std::size_t(plateIndex), std::size_t(sampleIndex));
            if (!flowResult) return fail(diagnostics(flowResult.diagnostics));
            flowSample = &*m_session->task->plates()[plateIndex].objects[sampleIndex].flow_sample;
        } else {
            const auto& samples = m_session->task->plates()[plateIndex].fiber_samples;
            if (std::size_t(sampleIndex) >= samples.size() || !samples[sampleIndex].process_value)
                return fail(tr("Select a test line label from this build plate."));
            turnSample = &samples[sampleIndex];
        }
    } else if (input.isEmpty()) return fail(tr("Enter your observations."));
    if (m_session->request.mode==libslicer::CalibMode::Calib_Input_shaping_freq ||
        m_session->request.mode==libslicer::CalibMode::Calib_Input_shaping_damp) {
        const double maximum=m_session->request.mode==libslicer::CalibMode::Calib_Input_shaping_freq?500:1;
        for(const auto& field:{QStringLiteral("value"),QStringLiteral("valueY")}) {
            bool ok=false;const double n=observation.value(field).toString().toDouble(&ok);
            if(!ok || !std::isfinite(n) || n<0 || n>maximum) return fail(tr("Enter valid results for both the X and Y axes."));
        }
    }
    std::vector<std::pair<std::string,std::string>> patch = flowResult.config_patch;
    const auto slot = turnSample ? m_session->request.fiber->fiber_filament_slot :
        flow ? m_session->request.flow_filament_slot :
        m_session->request.pa_target ? m_session->request.pa_target->material_slot : 0;
    if (turnSample && observation.value("applyToProcess").toBool())
        patch.emplace_back(processKey.toStdString(), QString::number(*turnSample->process_value, 'g', 15).toStdString());
    if (!key.isEmpty() && !flow) {
        bool ok=false; const double number=input.toDouble(&ok);
        if (!ok || !std::isfinite(number) || number<0 ||
            ((key=="filament_flow_ratio" || key=="filament_max_volumetric_speed") && number<=0) ||
            (key=="nozzle_temperature" && (number>500 || number!=std::floor(number))))
            return fail(tr("Enter a valid calibration result. Use a whole number for temperature."));
        const auto replaceSlot=[&](const QString& k,const QString& v){
            auto items=value(active->config,k.toUtf8().constData()).split(',');
            while (items.size() <= qsizetype(slot)) items << items.value(0);
            items[qsizetype(slot)]=v;
            patch.emplace_back(k.toStdString(),items.join(',').toStdString());
        };
        replaceSlot(key,QString::number(number,'g',15));
        if(key=="pressure_advance") {
            if (!observation.value("enablePressureAdvance").toBool() && slotValue(active->config,"enable_pressure_advance",slot)!="1")
                return fail(tr("Confirm that pressure advance will be enabled for the current material before applying the PA value."));
            replaceSlot("enable_pressure_advance","1");
        }
        if(key=="filament_retraction_length" && !observation.value("overrideRetraction").toBool())
            return fail(tr("Confirm the override of the retraction length inherited by the current material."));
    }
    const auto directory=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/calibration";
    if (!QDir().mkpath(directory)) return fail(tr("Could not create the calibration records folder."));
    const auto path=directory+"/"+m_session->id+".json";
    QJsonObject record{{"version",2},{"task",m_session->id},{"mode",int(m_session->request.mode)},
        {"applicationPid",QCoreApplication::applicationPid()},
        {"plate",m_selectedPlate},{"parameters",QJsonObject::fromVariantMap(m_parameters)},
        {"observation",QJsonObject::fromVariantMap(observation)}, {"materialKey",key},
        {"machine",QString::fromStdString(active->selection.machine_model_id)},
        {"materialSlot",qint64(slot)}, {"configurationRevision",qint64(active->revision)},
        {"materialPreset",slot >= active->selection.filament_preset_ids.size()?QString():QString::fromStdString(active->selection.filament_preset_ids[slot])},
        {"at",QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}, {"applied",false}};
    if (flowSample) {
        record.insert("sampleIndex", sampleIndex); record.insert("sampleLabel", QString::fromStdString(flowSample->label));
        record.insert("baselineFlowRatio", flowSample->baseline_flow_ratio); record.insert("calibratedFlowRatio", flowSample->calibrated_flow_ratio);
        record.insert("logicalExtruder", qint64(flowResult.logical_extruder_index));
        record.insert("physicalTool", qint64(flowResult.physical_tool_index)); record.insert("nozzleDiameterMm", flowResult.nozzle_diameter_mm);
    }
    if (m_session->request.pa_target) {
        record.insert("logicalExtruder", qint64(m_session->request.pa_target->logical_extruder));
        record.insert("physicalTool", qint64(m_session->request.pa_target->physical_tool));
    }
    if (turnSample) {
        record.insert("sampleIndex", sampleIndex);
        record.insert("sampleValue", turnSample->value);
        record.insert("sampleUnit", QString::fromStdString(turnSample->unit));
        record.insert("processKey", processKey);
        record.insert("processValue", *turnSample->process_value);
    }
    const auto write=[&](){QSaveFile f(path);f.setDirectWriteFallback(false);if(!f.open(QIODevice::WriteOnly))return false;const auto data=QJsonDocument(record).toJson();return f.write(data)==data.size() && f.commit();};
    if(!write()) return fail(tr("Could not save calibration observations. The configuration was left unchanged."));
    m_recordPath=path;
    if (!patch.empty()) {
        m_session->canContinue = false;
        const auto result=GeoPlatform::SlicingBackend::instance().applyConfigPatchIfRevision(m_session->profile.revision,patch);
        if (!result) {
            if (std::any_of(result.settings.diagnostics.begin(), result.settings.diagnostics.end(),
                [](const auto& d) { return d.key == "revision"; })) invalidate();
            QStringList errors;for(const auto& d:result.settings.diagnostics)errors<<QString::fromStdString(d.message);
            return fail(errors.isEmpty()?tr("The calibration value did not pass configuration validation."):errors.join('\n'));
        }
        session->appliedRevision = result.appliedRevision;
        invalidate();
        record.insert("applied",true);
        record.insert("appliedRevision",qint64(result.appliedRevision));
        const bool saved=write();
        const bool refreshed=SliceSettingsBridge::instance()->refreshActiveConfig();
        if (refreshed && m_session == session && !m_closing && session->canRefine && !TaskStateNotifier::instance()->isBusy() &&
            GeoPlatform::SlicingBackend::instance().configurationChangesAllowed()) {
            const auto current=GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
            session->canContinue = current && current->revision == result.appliedRevision;
        }
        if (m_session == session && !m_closing) {
            if(!refreshed)m_error=tr("The current configuration was updated, but the interface could not refresh. Reload the configuration. The preset has yet to be saved.");
            if(!saved)m_error=tr("The current configuration was updated, but the record status could not be updated. The observations were retained. The preset has yet to be saved.");
        }
    }
    if (m_session == session && !m_closing) {
        m_recordPath=path;
        emit changed();
        if (m_session == session && !m_closing) emit resultAccepted(!patch.empty(),path);
    }
    return true;
}
