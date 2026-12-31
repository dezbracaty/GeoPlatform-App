#include <DocumentManager.hpp>
#include "PrinterSwitchHandler.hpp"
#include "InteractionRegistration.hpp"
#include "TaskStateNotifier.hpp"
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QtConcurrent>
#include <utility>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QQuickItem>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTimer>

REGISTER_INTERACTION_ACTION(PrinterSwitchHandler, "printer.switch")

PrinterSwitchHandler::PrinterSwitchHandler(QObject* parent)
    : StandardActionHandler(parent), m_bridge(SliceSettingsBridge::instance()) {
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &PrinterSwitchHandler::stop);
}

PrinterSwitchHandler::~PrinterSwitchHandler() { stop(); }

ActionState PrinterSwitchHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);
    reportInvocationState(context, "running");
    const auto params = context->getParams();
    try {
        const auto status = prepare(params.value("modelId").toString(), params.value("variantId").toString(),
            params.value("bedType").toString(), params.value("printerPresetId").toString(),
            [this, context](Status status, const QString& error) {
                if (m_context == context && !context->invocationFinished()) finish(status, error);
            });
        if (status == Status::Pending) return ActionState::Pending;
        finish(status);
    } catch (const std::exception& error) {
        finish(Status::Failed, QString::fromUtf8(error.what()));
    }
    return ActionState::FinishedAndExit;
}

void PrinterSwitchHandler::finish(Status status, const QString& error) {
    if (!m_context || m_context->invocationFinished() || status == Status::Pending) return;
    if (m_switchReview.isRunning()) m_switchReview.waitForFinished();
    m_printerSwitch.reset();
    m_bridge->m_printerSwitchActive = false;
    finishMachinePreparation();
    m_context->setResult(QVariantMap{{"changed", status == Status::Committed},
        {"unchanged", status == Status::Unchanged}, {"cancelled", status == Status::Cancelled}});
    if (status == Status::Failed)
        m_context->setError(ActionErrorCode::ContractValidation,
            error.isEmpty() ? tr("Could not apply machine configuration") : error);
    completeInvocation(m_context, CompletionDisposition::Exit);
}

void PrinterSwitchHandler::onExit() {
    if (m_context && !m_context->invocationFinished()) stop();
    if (m_dialog) {
        disconnect(m_dialog, nullptr, this, nullptr);
        m_dialog->deleteLater();
        m_dialog.clear();
    }
    StandardActionHandler::onExit();
}

void PrinterSwitchHandler::finishMachinePreparation() {
    const auto task = std::exchange(m_switchReviewTask, {});
    if (task.isEmpty()) return;
    m_bridge->m_printerCatalog.clear();
    m_bridge->m_machinePreparationPending = false;
    m_switchReview = {};
    TaskStateNotifier::instance()->endTask(task);
    emit m_bridge->machinePreparationChanged();
}

void PrinterSwitchHandler::stop() {
    if (m_switchReview.isRunning()) m_switchReview.waitForFinished();
    m_printerSwitch.reset();
    m_bridge->m_printerSwitchActive = false;
    finishMachinePreparation();
    finish(Status::Cancelled);
}

PrinterSwitchHandler::Status PrinterSwitchHandler::prepare(
    const QString& modelId, const QString& variantId, const QString& bedType,
    const QString& printerPresetId, SliceSettingsBridge::PrinterSwitchCompletion completion) {
    if (m_bridge->configurationMutationBlocked("machine selection") || (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle) ||
        m_printerSwitch)
        return Status::Failed;
    auto& backend = GeoPlatform::SlicingBackend::instance();
    SliceSettingsBridge::PendingPrinterSwitch pending;
    auto& selection = pending.target;
    selection.machine_model_id = modelId.toStdString();
    selection.machine_variant_id = variantId.toStdString();
    selection.printer_preset_id = printerPresetId.toStdString();
    if (selection.printer_preset_id.empty()) {
        const auto presets = backend.printerPresets(selection.machine_model_id, selection.machine_variant_id);
        if (!presets.empty()) selection.printer_preset_id = presets.front().id;
    }
    if (const auto current = backend.activeConfigView(); current &&
        current->selection.machine_model_id == selection.machine_model_id &&
        current->selection.machine_variant_id == selection.machine_variant_id &&
        current->selection.printer_preset_id == selection.printer_preset_id) {
        const QString bedKey = QStringLiteral("curr_bed_type");
        if (bedType.isEmpty()) return Status::Unchanged;
        if (m_bridge->getSetting(bedKey).toString() == bedType) return Status::Unchanged;
        const auto before = backend.configurationRevision();
        m_bridge->setSetting(bedKey, bedType);
        if (m_bridge->getSetting(bedKey).toString() != bedType || backend.configurationRevision() == before)
            return Status::Failed;
        return Status::Committed;
    }
    if (!bedType.isEmpty()) pending.projectOverrides.emplace_back("curr_bed_type", bedType.toStdString());
    const auto revision = backend.configurationRevision();
    m_bridge->m_printerCatalog = m_bridge->machineModels();
    pending.completion = std::move(completion);
    m_printerSwitch = std::move(pending);
    m_bridge->m_printerSwitchActive = true;
    m_switchReviewTask = QStringLiteral("printer-preset-review");
    // beginTask can synchronously close popups and refresh their catalogs.
    // Install both the pending request and its projection before any signal.
    m_bridge->m_machinePreparationPending = true;
    TaskStateNotifier::instance()->beginTask(m_switchReviewTask, tr("Preparing printer presets…"));
    emit m_bridge->machinePreparationChanged();
    if (m_bridge->m_stopping || !m_printerSwitch) {
        finishMachinePreparation();
        return Status::Cancelled;
    }
    const auto target = m_printerSwitch->target;
    QElapsedTimer reviewTimer;
    reviewTimer.start();
    const bool profile = qEnvironmentVariableIntValue("GEOPLATFORM_STARTUP_PROFILE") == 1;
    if (profile) LOG_INFO("PrinterSwitchHandler: preparation started");
    auto* watcher = new QFutureWatcher<libslicer::PrinterSwitchReview>(this);
    connect(watcher, &QFutureWatcher<libslicer::PrinterSwitchReview>::finished, this,
        [this, watcher, revision, reviewTimer, profile, context = m_context] {
            watcher->deleteLater();
            if (m_bridge->m_stopping || !m_printerSwitch || m_context != context || context->invocationFinished()) return;
            libslicer::PrinterSwitchReview review;
            try {
                review = watcher->result();
            } catch (const std::exception& error) {
                review.diagnostics.push_back({"printer_switch", error.what()});
            } catch (...) {
                review.diagnostics.push_back({"printer_switch", "Could not prepare printer presets"});
            }
            auto& backend = GeoPlatform::SlicingBackend::instance();
            if (review.diagnostics.empty() && (review.revision != revision ||
                !backend.configurationChangesAllowed() ||
                TaskStateNotifier::instance()->taskCount() != 1 ||
                (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle) ||
                backend.configurationRevision() != revision))
                review.diagnostics.push_back({"printer_switch", "The configuration changed while preparing printer presets"});
            if (profile) LOG_INFO("PrinterSwitchHandler: preparation finished elapsedMs={} errors={}",
                                  reviewTimer.elapsed(), review.diagnostics.size());
            finishMachinePreparation();
            if (m_bridge->m_stopping || !m_printerSwitch || m_context != context || context->invocationFinished()) return;
            if (!review.diagnostics.empty()) {
                auto completion = std::move(m_printerSwitch->completion);
                m_printerSwitch.reset();
    m_bridge->m_printerSwitchActive = false;
                const auto message = QString::fromStdString(review.diagnostics.front().message);
                emit m_bridge->settingRejected(QStringLiteral("printer"), message);
                emit m_bridge->machineSelectionChanged();
                if (completion) completion(Status::Failed, message);
                return;
            }
            m_printerSwitch->review = std::move(review);
            if (m_printerSwitch->review.presets.empty()) {
                auto confirmed = std::move(*m_printerSwitch);
                m_printerSwitch.reset();
    m_bridge->m_printerSwitchActive = false;
                m_bridge->applyPrinterSwitch(std::move(confirmed));
            } else {
                showPrinterSwitchDecision();
            }
        });
    m_switchReview = QtConcurrent::run([target] {
        return GeoPlatform::SlicingBackend::instance().reviewPrinterSwitch(target);
    });
    watcher->setFuture(m_switchReview);
    return Status::Pending;
}

void PrinterSwitchHandler::showPrinterSwitchDecision() {
    const auto& pending = *m_printerSwitch;
    const auto& preset = pending.review.presets.at(pending.decisions.size());
    QVariantList changes;
    for (const auto& item : preset.changes) {
        changes.push_back(QVariantMap{
            {"key", QString::fromStdString(item.key)}, {"before", QString::fromStdString(item.before)},
            {"after", QString::fromStdString(item.after)}, {"transferable", item.transferable}});
    }
    reportInvocationState(m_context, "waiting");
    ++m_confirmation;
    m_closing = false;
    m_responseAction.clear();
    m_responseName.clear();
    m_nameOpen = false;
    m_nameClosing = false;
    m_confirmOpen = true;
    m_preset = {{"name", QString::fromStdString(preset.name)}, {"saveAs", preset.save_as},
        {"transferAllowed", preset.transfer_allowed}, {"changes", changes}};
    if (!createDialog()) {
        finish(Status::Failed, tr("Could not open the printer confirmation dialog."));
        return;
    }
    publishPresentation();
}

QVariantMap PrinterSwitchHandler::printerSwitchPresetNameStatus(const QString& name) {
    if (!m_printerSwitch || m_bridge->machinePreparationPending() || m_bridge->m_stopping) return {};
    const auto& pending = *m_printerSwitch;
    const auto& preset = pending.review.presets.at(pending.decisions.size());
    const auto status = GeoPlatform::SlicingBackend::instance().savePrinterSwitchPreset(
        pending.review.revision, preset.type, name.toStdString(), true, preset.name);
    if (!status.diagnostics.empty())
        return {{"valid", false}, {"message", tr(status.diagnostics.front().message.c_str())}};
    return {{"valid", true}, {"message", status.overwrite_warning.empty()
        ? QString{} : tr(status.overwrite_warning.c_str())}};
}

void PrinterSwitchHandler::resolvePrinterSwitch(const QString& action, const QString& saveName) {
    if (!m_printerSwitch || m_bridge->machinePreparationPending() || m_bridge->m_stopping) return;
    using Action = libslicer::PrinterSwitchAction;
    auto& backend = GeoPlatform::SlicingBackend::instance();
    auto& pending = *m_printerSwitch;
    const auto& preset = pending.review.presets.at(pending.decisions.size());
    const auto stayOnSource = [&](Status status, const QString& message = {}) {
        const bool publishSavedSelection = pending.dependentPresetSaved;
        auto completion = std::move(pending.completion);
        m_printerSwitch.reset();
        m_bridge->m_printerSwitchActive = false;
        if (publishSavedSelection)
            m_bridge->persistSelection(backend.configurationRevision());
        emit m_bridge->machineSelectionChanged();
        if (!message.isEmpty()) emit m_bridge->settingRejected(QStringLiteral("printer"), message);
        if (completion) completion(status, message);
    };
    Action decision = Action::Cancel;
    if (action == QStringLiteral("save")) {
        // Orca saves dependent presets in the bundle during review. It exports
        // the selection of the printer the user ends up on.
        const bool dependent = preset.type != libslicer::PrinterSwitchPreset::Printer;
        auto saved = backend.savePrinterSwitchPreset(pending.review.revision, preset.type, saveName.toStdString(), false, preset.name);
        if (!saved) {
            const auto message = saved.diagnostics.empty() ? tr("Could not save preset")
                : QString::fromStdString(saved.diagnostics.front().message);
            stayOnSource(Status::Failed, message);
            return;
        }
        pending.presetSaved = true;
        pending.dependentPresetSaved |= dependent;
        GeoPlatform::SlicingConfigActivationResult activation{saved.view.valid(), std::move(saved.view), {}};
        m_bridge->replaceConfig(std::move(activation), true, false, !dependent);
        pending.review = backend.reviewPrinterSwitch(pending.target, true);
        if (!pending.review.diagnostics.empty()) {
            const auto message = QString::fromStdString(pending.review.diagnostics.front().message);
            stayOnSource(Status::Failed, tr("Preset saved. Printer switch failed. %1").arg(message));
            return;
        }
        // Saving changes the review list; replay decisions against its new identities.
        pending.decisions.clear();
    } else {
        if (action == QStringLiteral("transfer")) decision = Action::Transfer;
        else if (action == QStringLiteral("discard")) decision = Action::Discard;
        if (decision == Action::Cancel && preset.cancel_switch) {
            stayOnSource(Status::Cancelled);
            return;
        }
        pending.decisions.push_back({preset.type, decision});
    }
    if (pending.decisions.size() < pending.review.presets.size()) {
        showPrinterSwitchDecision();
        return;
    }
    auto confirmed = std::move(pending);
    m_printerSwitch.reset();
    m_bridge->m_printerSwitchActive = false;
    reportInvocationState(m_context, "running");
    m_bridge->applyPrinterSwitch(std::move(confirmed));
}



void PrinterSwitchHandler::publishPresentation() {
    const QVariantMap view = {
        {"confirmation", m_confirmation}, {"preset", m_preset},
        {"nameText", m_name}, {"nameStatus", m_nameStatus}};
    if (!m_dialog) return;
    m_dialog->setProperty("view", view);
    if (auto* dialog = m_dialog->findChild<QObject*>("printerSwitch.dialog"))
        QMetaObject::invokeMethod(dialog, m_confirmOpen && !m_closing ? "open" : "close");
    if (auto* dialog = m_dialog->findChild<QObject*>("printerSwitch.nameDialog"))
        QMetaObject::invokeMethod(dialog, m_nameOpen && !m_closing && !m_nameClosing ? "open" : "close");
}

void PrinterSwitchHandler::consumeResponse() {
    if (!m_closing || m_confirmOpen || m_nameOpen || m_responseQueued) return;
    m_responseQueued = true;
    QTimer::singleShot(0, this, [this, context = m_context, confirmation = m_confirmation] {
        m_responseQueued = false;
        if (context != m_context || !context || context->invocationFinished() || confirmation != m_confirmation) return;
        const auto action = std::exchange(m_responseAction, {});
        const auto name = std::exchange(m_responseName, {});
        m_closing = false;
        m_preset.clear();
        resolvePrinterSwitch(action.isEmpty() ? QStringLiteral("cancel") : action, name);
    });
}

bool PrinterSwitchHandler::createDialog() {
    if (m_dialog) return true;
    QQuickWindow* window = qobject_cast<QQuickWindow*>(QGuiApplication::focusWindow());
    if (!window || window->property("geoPlatformReplayControlWindow").toBool() ||
        !window->isVisible() || !qmlEngine(window)) {
        window = nullptr;
        for (auto* candidate : QGuiApplication::allWindows()) {
            auto* quick = qobject_cast<QQuickWindow*>(candidate);
            if (quick && !quick->property("geoPlatformReplayControlWindow").toBool() &&
                quick->isVisible() && qmlEngine(quick)) { window = quick; break; }
        }
    }
    if (!window) return false;
    QQmlComponent component(qmlEngine(window), QUrl("qrc:/qt/qml/GeoPlatform/qml/dialogs/PrinterSwitchDialog.qml"));
    auto* dialog = component.createWithInitialProperties({{"hostItem", QVariant::fromValue(window->contentItem())}});
    if (!dialog) {
        LOG_WARN("PrinterSwitchHandler: cannot create confirmation dialog: {}", component.errorString().toStdString());
        return false;
    }
    dialog->setParent(this);
    QQmlEngine::setObjectOwnership(dialog, QQmlEngine::CppOwnership);
    m_dialog = dialog;
    connect(dialog, SIGNAL(input(QVariant)), this, SLOT(handleDialogInput(QVariant)));
    connect(window, &QObject::destroyed, dialog, [this] { stop(); });
    return true;
}

void PrinterSwitchHandler::handleDialogInput(QVariant value) {
    if (sender() != m_dialog || !m_context || m_context->invocationFinished()) return;
    const auto response = value.toMap();
    if (response.value("confirmation").toInt() != m_confirmation) return;
    const auto event = response.value("event").toString();
    if (event == "closed") {
        m_confirmOpen = false;
        if (!m_closing) { m_closing = true; m_responseAction = "cancel"; }
        publishPresentation();
        consumeResponse();
    } else if (event == "nameClosed") {
        m_nameOpen = false;
        m_nameClosing = false;
        publishPresentation();
        consumeResponse();
    } else if (event == "nameCancel" && m_nameOpen) {
        m_nameClosing = true;
        publishPresentation();
    } else if (event == "name" && m_nameOpen && !m_closing) {
        m_name = response.value("name").toString();
        m_nameStatus = printerSwitchPresetNameStatus(m_name);
        publishPresentation();
    } else if (event == "choose" && !m_closing) {
        const auto action = response.value("action").toString();
        if (action != "save" && action != "transfer" && action != "discard" && action != "cancel")
            return;
        if (action == "save" && m_preset.value("saveAs").toBool()) {
            m_name = m_preset.value("name").toString() + " - " + tr("Copy");
            m_nameStatus = printerSwitchPresetNameStatus(m_name);
            m_nameOpen = true;
        } else {
            m_responseAction = action;
            m_responseName = response.value("name").toString();
            m_closing = true;
        }
        publishPresentation();
    } else if (event == "saveName" && m_nameOpen && !m_closing && m_nameStatus.value("valid").toBool()) {
        m_responseAction = "save";
        m_responseName = m_name;
        m_closing = true;
        publishPresentation();
    } else if (event == "cancel" && m_bridge->machinePreparationPending()) {
        stop();
    }
}
