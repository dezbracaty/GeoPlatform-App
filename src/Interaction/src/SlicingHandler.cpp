#include <ModelCreationUtil.hpp>
#include <AppDBTypes.hpp>
#include <utility>
#include "SlicingHandler.hpp"
#include "ImportFileFormat.hpp"
#include "InteractionRegistration.hpp"

REGISTER_INTERACTION_ACTION(
    SlicingHandler,
    "model.slice",
    "model.sliceAll",
    "model.sliceAllPlates",
    "slicing.reslice",
    "support.manual.slice",
    "model.importGCode",
    "slicing.clearAllSliceData",
    "slicing.exit")
#include <DocumentManager.hpp>
#include "CameraDB.hpp"
#include "EnvironmentManager.hpp"
#include "EnvironmentSwitchHandler.hpp"
#include "ActionManager.hpp"
#include "SlicingPreviewBridge.hpp"
#include "SlicingPlaybackHandler.hpp"
#include "SlicingHandlerBridge.hpp"
#include "SliceSettingsBridge.hpp"
#include "SlicingBackend.hpp"
#include "SliceSessionBuilder.hpp"
#include "MeshExporter.hpp"
#include "ToolpathPreviewDB.hpp"
#include "ToolpathPreviewPreparation.hpp"
#include "ToolpathResultPublication.hpp"
#include <QPointer>
#include "ManualSupportDB.hpp"
#include "ManualSupportRelations.hpp"
#include <ModelInstanceDB.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <SlicingConfigDB.hpp>
#include "Foundation/Log.h"
#include "MenuData.hpp"
#include "AIDescriptorHelper.hpp"
#include "ScopedTransactionContextMetadata.hpp"
#include "NotificationManager.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QFile>
#include <QDir>
#include <QDateTime>
#include <QTimer>
#include <QScopedValueRollback>
#include <chrono>
#include <algorithm>
#include <vtkCellArray.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>

namespace {

bool sliceBatchInputChanged(const DocumentManager::ChangeNotification& change) {
    const auto& property = change.propertyName;
    switch (change.dbType.getValue()) {
    case AppDBTypes::PRINT_BED_DB.getValue():
        return change.changeType != ChangeType::PROPERTY_CHANGED ||
            property == "Transform" || property == "TemplateDBId" || property == "ProjectSemantics";
    case AppDBTypes::SLICING_CONFIG_DB.getValue():
        return property != "ActivePrintBedDBId";
    case AppDBTypes::MODEL_INSTANCE_DB.getValue():
        return change.changeType != ChangeType::PROPERTY_CHANGED ||
            property == "Transform" || property == "WorldBounds" ||
            property == "ParentPrintBedDBId" || property == "Printable";
    case AppDBTypes::MODEL_OBJECT_DB.getValue():
    case AppDBTypes::MODEL_PART_DB.getValue():
    case AppDBTypes::MODEL_GEOMETRY_DB.getValue():
    case AppDBTypes::MODEL_SURFACE_COLOR_DB.getValue():
    case AppDBTypes::MANUAL_SUPPORT_DB.getValue():
    case AppDBTypes::PRINT_BED_TEMPLATE_DB.getValue():
        return true;
    default:
        return false;
    }
}

std::shared_ptr<GeoPlatform::SlicingConfigDB> batchSlicingConfig() {
    const auto configs = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
    return configs.empty() ? nullptr : std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(configs.front());
}

QString modelOutputTitle(QString name) {
    name = name.trimmed();
    for (const auto* suffix : {".stl", ".obj", ".3mf", ".amf", ".ply", ".off", ".step", ".stp", ".glb", ".gltf"}) {
        const auto extension = QString::fromLatin1(suffix);
        if (name.endsWith(extension, Qt::CaseInsensitive)) { name.chop(extension.size()); break; }
    }
    return name;
}

vtkSmartPointer<vtkPolyData> vtk_poly_data_from_indexed_mesh(
    const IndexedTriangleMesh& mesh) {
    if (!mesh.hasValidTopology()) return {};
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetNumberOfPoints(static_cast<vtkIdType>(mesh.positions.size()));
    for (std::size_t index = 0; index < mesh.positions.size(); ++index) {
        const Vector3& position = mesh.positions[index];
        points->SetPoint(
            static_cast<vtkIdType>(index), position.x, position.y, position.z);
    }
    auto polys = vtkSmartPointer<vtkCellArray>::New();
    for (std::size_t offset = 0; offset < mesh.indices.size(); offset += 3) {
        const vtkIdType triangle[3]{
            static_cast<vtkIdType>(mesh.indices[offset]),
            static_cast<vtkIdType>(mesh.indices[offset + 1]),
            static_cast<vtkIdType>(mesh.indices[offset + 2])};
        polys->InsertNextCell(3, triangle);
    }
    auto polyData = vtkSmartPointer<vtkPolyData>::New();
    polyData->SetPoints(points);
    polyData->SetPolys(polys);
    return polyData;
}

} // namespace

SlicingHandler::SlicingHandler(QObject* parent)
    : StandardActionHandler(parent)
    , m_playbackHandler(std::make_unique<SlicingPlaybackHandler>())
    , m_taskWatcher(std::make_unique<QFutureWatcher<void>>()) {
    auto* bridge = SlicingHandlerBridge::instance();
    connect(bridge, &SlicingHandlerBridge::clearDebugActorsRequested,
            this, &SlicingHandler::clearDebugActors,
            Qt::UniqueConnection);
    auto* preview = SlicingPreviewBridge::instance();
    connect(preview, &SlicingPreviewBridge::publicationEpochChanged,
        this, &SlicingHandler::queueWaitingSliceCompletion);
    connect(preview, &SlicingPreviewBridge::documentTransactionSettled,
        this, &SlicingHandler::queueWaitingSliceCompletion);
}

SlicingHandler::~SlicingHandler() {
    if (m_taskWatcher && m_taskWatcher->isRunning()) {
        m_taskWatcher->cancel();
        try { m_taskWatcher->waitForFinished(); } catch (...) {}
    }
    if (m_batch) DocumentManager::instance()->removeChangeListener(m_batch->listener);
    cleanupUnownedTemporaryPrintOutputs();
}

const QHash<QString, QVariantMap>& SlicingHandler::aiDescriptorTable() const {
    static const QHash<QString, QVariantMap> table = [] {
        QVariantMap descriptor = makeDescriptor(
            "model.slice",
            "Slice Model",
            "Slice one imported model using the current validated printer, process, and filament configuration.",
            "write",
            makeInputSchema({{"modelId", "string", true}}),
            {"slice", "model", "gcode"});
        descriptor.insert("async", true);
        auto allPlates = makeDescriptor("model.sliceAllPlates", "Slice All Plates",
            "Slice every non-empty print plate in the project separately, using the current print configuration.",
            "write", makeInputSchema({}), {"slice", "plate", "gcode"});
        allPlates.insert("async", true);
        return QHash<QString, QVariantMap>{{"model.slice", descriptor}, {"model.sliceAllPlates", allPlates}};
    }();
    return table;
}

ActionState SlicingHandler::onEnter(std::shared_ptr<ActionContext> context) {
    if (!context) return ActionState::FinishedAndExit;
    const auto previousState = m_state;
    const auto previousMode = m_mode;
    const auto retainedState = previousState == State::Inactive
        ? ActionState::FinishedAndExit : ActionState::FinishedAndKeepActive;
    auto* publication = SlicingPreviewBridge::instance();
    if (!publication->acceptsPublication(publication->publicationEpoch())) {
        context->setError(ActionErrorCode::Internal, QStringLiteral("Application is shutting down"));
        return retainedState;
    }

    if (m_clearingSlice) {
        context->setError(ActionErrorCode::Internal, QStringLiteral("Slice cleanup is in progress"));
        return retainedState;
    }
    const QString actionCode = context->getActionCode();
    LOG_INFO("SlicingHandler: onEnter with actionCode={}", actionCode.toStdString());

    // The running slice keeps its ActionContext until the worker has finished.
    if (actionCode == "slicing.exit") {
        if (m_exitContext) {
            context->setError(ActionErrorCode::SystemUnavailable, "Slice cancellation is already pending");
            return ActionState::FinishedAndKeepActive;
        }
        if (m_batch) {
            m_exitContext = context;
            reportInvocationState(context, "running");
            m_batch->control->cancelled.store(true);
            if (m_slicePending) {
                m_taskWatcher->cancel();
                queueWaitingSliceCompletion();
            }
            TaskStateNotifier::instance()->updateDescription(m_taskId, tr("Cancelling plate slicing…"));
            return ActionState::Pending;
        }
        if (m_state == State::Cancelling) {
            context->setError(ActionErrorCode::SystemUnavailable, "Slice cancellation is already pending");
            return ActionState::FinishedAndKeepActive;
        }
        if (m_slicePending && m_taskWatcher->isRunning()) {
            m_exitContext = context;
            reportInvocationState(context, "running");
            m_state = State::Cancelling;
            m_taskWatcher->cancel();
            LOG_INFO("SlicingHandler: Requested cancellation of running slice");
            if (!m_taskId.isEmpty()) {
                TaskStateNotifier::instance()->updateDescription(
                    m_taskId, tr("Cancelling slicing. Waiting for the current operation to finish…"));
            }
            return ActionState::Pending;
        }
        finishSlicingExit();
        return ActionState::FinishedAndExit;
    }

    const bool startsSlice = actionCode == "model.slice" ||
                             actionCode == "model.sliceAll" ||
                             actionCode == "slicing.reslice" ||
                             actionCode == "support.manual.slice";
    const bool startsBatch = actionCode == "model.sliceAllPlates";
    if (m_state == State::Cancelling || (m_batch && actionCode != "slicing.clearAllSliceData") ||
        ((startsSlice || startsBatch) && (m_slicePending || m_taskWatcher->isRunning())) ||
        (startsBatch && TaskStateNotifier::instance()->isBusy())) {
        const QString message = QStringLiteral("A slicing task is already running");
        context->setError(ActionErrorCode::Internal, message);
        LOG_WARN("SlicingHandler: {}", message.toStdString());
        return retainedState;
    }

    StandardActionHandler::activate(context);
    if (startsBatch) {
        startPlateBatch();
        if (m_batch) {
            reportInvocationState(context, "running");
            return ActionState::Pending;
        }
        return context->invocationFinished() ? ActionState::FinishedAndKeepActive : retainedState;
    } else if (startsSlice) {
        // 切片模式
        m_mode = Mode::Slice;
        m_state = State::Preparing;
        m_sliceAllMode = false;
        m_useManualSupportMeshForSlice = false;
        m_slicePrintBedId = INVALID_DB_ID;
        m_sliceSourceModelId = INVALID_DB_ID;
        m_sliceSourceScope =
            GeoPlatform::ToolpathPreviewSourceScope::ImportedGCode;

        QString targetError;
        if (actionCode == "slicing.reslice") {
            if (!resolveResliceTargets(m_pendingModelIds, &targetError)) {
                if (m_context) {
                    m_context->setError(
                        ActionErrorCode::TargetRequired, targetError);
                }
                LOG_ERROR("SlicingHandler: {}", targetError.toStdString());
                m_state = previousState;
                m_mode = previousMode;
                return retainedState;
            }
        } else {
            m_sliceAllMode = (actionCode == "model.sliceAll");
            m_useManualSupportMeshForSlice =
                (actionCode == "support.manual.slice");
            m_pendingModelIds = collectSliceTargets(actionCode);
        }
        m_sliceAllTotalCount = m_pendingModelIds.size();

        if (m_pendingModelIds.isEmpty()) {
            QString message;
            if (m_sliceAllMode) {
                message = tr("No printable models on the current plate.");
            } else if (!targetError.isEmpty()) {
                message = targetError;
            } else {
                message = QString("No modelId provided");
            }
            if (m_context) {
                m_context->setError(ActionErrorCode::TargetRequired, message);
            }
            LOG_ERROR("SlicingHandler: {}", message.toStdString());
            m_state = previousState;
            m_mode = previousMode;
            return retainedState;
        }

        // Reslicing resolves its source model/bed from the old preview above.
        // Keep the old preview until a prepared replacement is accepted.
        SlicingPreviewBridge::instance()->stop();

        // 先切换到 slicing 环境
        EnvironmentSwitchHandler::switchEnvironment("slicing");

        bool started = false;
        QString startError;
        if (m_sliceAllMode) {
            const QStringList plateModelIds = m_pendingModelIds;
            m_pendingModelIds.clear();
            started = startSliceTaskForPlate(plateModelIds, &startError);
        } else {
            while (!m_pendingModelIds.isEmpty() && !started) {
                started = startSliceTaskForModel(m_pendingModelIds.takeFirst(), &startError);
            }
        }

        if (started) {
            reportInvocationState(context, "running");
            return ActionState::Pending;
        }
        {
            const QString message = startError.isEmpty()
                ? QString("Failed to start slice task")
                : startError;
            if (m_context) {
                m_context->setError(ActionErrorCode::Internal, message);
            }
            LOG_ERROR("SlicingHandler: {}", message.toStdString());
            if (m_slicePrintBedId.isValid()) {
                SlicingPreviewBridge::instance()->markPlateSliceFailed(m_slicePrintBedId);
                EnvironmentSwitchHandler::switchEnvironment("preview");
            } else {
                EnvironmentSwitchHandler::switchEnvironment("normal");
            }
        }
        m_state = previousState;
        m_mode = previousMode;
        return retainedState;

    } else if (actionCode == "model.importGCode") {
        // GCode 导入模式：调用 GCodeImportHandler
        // The importer supersedes through the shared publication epoch. Keep
        // an outstanding slice's state until its own completion settles it.
        // 获取文件路径
        auto filePath = getParam("filePath");
        if (!filePath.isValid() || filePath.toString().isEmpty()) {
            filePath = getParam("filepath");
        }

        if (!filePath.isValid() || filePath.toString().isEmpty()) {
            if (m_context) {
                m_context->setError(ActionErrorCode::InvalidParams, "No file path provided");
            }
            LOG_ERROR("SlicingHandler: No file path provided for GCode import");
            return retainedState;
        }

        m_importFilePath = filePath.toString();
        LOG_INFO("SlicingHandler: Import mode for GCode: {}", m_importFilePath.toStdString());

        // 检查文件
        QFileInfo fileInfo(m_importFilePath);
        if (classifyImportFile(m_importFilePath) != ImportFileFormat::GCode) {
            if (m_context) {
                m_context->setError(ActionErrorCode::InvalidParams,
                                   tr("Unsupported file format: %1. Only G-code (*.gcode) files are supported.")
                                       .arg(fileInfo.suffix()));
            }
            return retainedState;
        }
        if (!fileInfo.exists()) {
            if (m_context) {
                m_context->setError(ActionErrorCode::TargetNotFound, QString("File not found: %1").arg(m_importFilePath));
            }
            LOG_ERROR("SlicingHandler: GCode file not found: {}", m_importFilePath.toStdString());
            return retainedState;
        }

        if (!m_slicePending) {
            m_mode = Mode::Import;
            m_state = State::Ready;
        }
        // 先切换到 slicing 环境
        EnvironmentSwitchHandler::switchEnvironment("slicing");

        // 发送开始信号
        emit importStarted(m_importFilePath);

        // 调用 GCodeImportHandler 执行导入
        QVariantMap importParams;
        importParams["filePath"] = m_importFilePath;
        importParams["confirm"] = true;

        const auto receipt = ActionManager::getInstance()->invokeTrackedAction("load_gcode_file", importParams, {}, context, CompletionDisposition::KeepActive);
        const bool importTriggered = receipt.value("success").toBool();
        context->setResult(QVariantMap{{"importOutcome", receipt}});
        LOG_INFO("SlicingHandler: Triggered load_gcode_file, result: {}", importTriggered ? "success" : "failed");

        if (receipt.value("pending").toBool()) {
            reportInvocationState(context, receipt.value("status").toString());
            return ActionState::Pending;
        }
        if (!importTriggered) {
            if (m_context) {
                m_context->setError(ActionErrorCode::Internal, receipt.value("error").toString());
            }
            m_state = previousState;
            m_mode = previousMode;
            return retainedState;
        }
        return ActionState::FinishedAndKeepActive;

    } else if (actionCode == "slicing.clearAllSliceData") {
        LOG_INFO("SlicingHandler: Clear all slice data");
        clearAllSliceData();
        return retainedState;
    } else {
        context->setError(ActionErrorCode::InvalidParams, "Unknown slicing action");
        LOG_WARN("SlicingHandler: Unknown actionCode: {}", actionCode.toStdString());
    }
    return retainedState;
}

void SlicingHandler::startPlateBatch() {
    if ((DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle)) {
        m_context->setError(ActionErrorCode::Internal, tr("Finish the current edit before slicing all plates."));
        return;
    }

    auto* document = DocumentManager::instance();
    document->flushPendingChanges();
    PlateBatch batch;
    batch.context = m_context;
    batch.profileRevision = GeoPlatform::SlicingBackend::instance().configurationRevision();
    if (const auto config = batchSlicingConfig()) batch.originalPlate = config->getActivePrintBedDBId();
    int number = 0;
    for (const auto& bed : PrintBedPlacementUtil::physicalOrder(*document)) {
        ++number;
        const auto id = bed->getDBInstanceID();
        auto models = collectPlateSliceTargets(id);
        if (models.isEmpty()) ++batch.skipped;
        else batch.targets.push_back({id, number, std::move(models)});
    }
    if (batch.targets.empty()) {
        m_context->setError(ActionErrorCode::TargetRequired, tr("No printable models on any plate."));
        return;
    }

    batch.listener = document->addChangeListener([control = batch.control](const auto& change) {
        if (sliceBatchInputChanged(change)) control->inputsChanged.store(true);
    });
    m_batch.emplace(std::move(batch));
    m_mode = Mode::Slice;
    m_state = State::Preparing;
    m_useManualSupportMeshForSlice = false;
    m_taskId = QStringLiteral("slice_all_plates_%1").arg(QDateTime::currentMSecsSinceEpoch());
    TaskStateNotifier::instance()->beginTask(m_taskId, tr("Preparing to slice all plates"));
    LOG_INFO("SlicingHandler: plate batch started plates={} skipped={}",
             m_batch->targets.size(), m_batch->skipped);
    SlicingPreviewBridge::instance()->stop();
    EnvironmentSwitchHandler::switchEnvironment("slicing");
    startNextBatchPlate();
}

bool SlicingHandler::plateBatchInputsChanged() const {
    return m_batch->control->inputsChanged.load() ||
        m_batch->profileRevision != GeoPlatform::SlicingBackend::instance().configurationRevision();
}

void SlicingHandler::startNextBatchPlate() {
    while (m_batch->next < m_batch->targets.size()) {
        if (m_batch->control->cancelled.load()) { finishPlateBatch(BatchEnd::Cancelled); return; }
        if (plateBatchInputsChanged()) { finishPlateBatch(BatchEnd::InputsChanged); return; }

        const auto& target = m_batch->targets[m_batch->next];
        m_slicePrintBedId = target.id;
        m_layerCount = 0;
        QString error;
        // Keep the scope tied to the original bed and model identities even
        // when preview publication selects a different bed.
        if (collectPlateSliceTargets(target.id) != target.modelIds) {
            finishPlateBatch(BatchEnd::InputsChanged);
            return;
        }
        if (startSliceTaskForPlate(target.modelIds, &error)) return;
        if (plateBatchInputsChanged()) { finishPlateBatch(BatchEnd::InputsChanged); return; }
        recordBatchPlate(false, error.isEmpty() ? tr("Failed to start slicing.") : error);
    }

    if (m_batch->control->cancelled.load()) finishPlateBatch(BatchEnd::Cancelled);
    else if (plateBatchInputsChanged()) finishPlateBatch(BatchEnd::InputsChanged);
    else finishPlateBatch(BatchEnd::Finished);
}

void SlicingHandler::recordBatchPlate(bool success, const QString& error) {
    auto& batch = *m_batch;
    const auto& target = batch.targets[batch.next];
    if (success) ++batch.ready;
    else {
        SlicingPreviewBridge::instance()->markPlateSliceFailed(target.id);
        batch.failures << tr("Plate %1: %2").arg(target.number).arg(error);
    }
    batch.results.append(QVariantMap{{"printBedId", target.id.toQString()}, {"plateNumber", target.number},
        {"success", success}, {"error", error}, {"layerCount", success ? m_layerCount : 0},
        {"warnings", success ? m_sliceWarnings : QStringList{}}});
    ++batch.next;
    TaskStateNotifier::instance()->updateProgress(m_taskId, float(batch.next) / float(batch.targets.size()));
    LOG_INFO("SlicingHandler: plate batch result bed={} success={} layers={} error={}",
             target.id.getValue(), success, success ? m_layerCount : 0, error.toStdString());
}

void SlicingHandler::finishPlateBatch(BatchEnd end) {
    const QScopedValueRollback<bool> clearing(m_clearingSlice, true);
    auto batch = std::move(*m_batch);
    m_batch.reset();
    DocumentManager::instance()->removeChangeListener(batch.listener);
    m_slicePending = false;
    m_waitingForDocument = false;
    m_sliceContext.reset();
    m_preparedPreview = {};
    m_sliceSessionCapture.reset();
    m_sliceSession.reset();
    m_plateInstances.clear();
    m_currentModelInstance.reset();
    cleanupUnownedTemporaryPrintOutputs();
    m_state = State::Ready;

    auto* preview = SlicingPreviewBridge::instance();
    if (end != BatchEnd::Superseded) {
        auto selected = batch.originalPlate;
        const auto results = preview->plateResults();
        const auto ready = [&results](DBInstanceID id) {
            const auto value = results.value(id.toQString()).toString();
            return value == "sliced" || value == "file";
        };
        if (!ready(selected)) {
            const auto next = std::find_if(batch.targets.begin(), batch.targets.end(),
                [&ready](const PlateTarget& target) { return ready(target.id); });
            if (next != batch.targets.end()) selected = next->id;
        }
        if (DocumentManager::instance()->getDB<PrintBedDB>(selected) &&
            (DocumentManager::instance()->transactionDocument().transactionState() == GeoPlatform::Document::TransactionState::Idle)) {
            if (const auto config = batchSlicingConfig(); config && config->getActivePrintBedDBId() != selected) {
                TransientUpdateGuard derived;
                config->setActivePrintBedDBId(selected);
            }
            preview->selectPrintBed(selected);
        }
        EnvironmentSwitchHandler::switchEnvironment("preview");
    }

    const auto id = std::exchange(m_taskId, {});
    TaskStateNotifier::instance()->endTask(id);

    const auto total = batch.targets.size();
    const bool finished = end == BatchEnd::Finished;
    const bool success = finished && batch.failures.isEmpty();
    QString summary = tr("%1 of %2 plates sliced.").arg(batch.ready).arg(total);
    if (end == BatchEnd::Cancelled) summary += QStringLiteral(" ") + tr("Slicing cancelled.");
    if (end == BatchEnd::InputsChanged) summary += QStringLiteral(" ") + tr("Project or slice settings changed. Slicing stopped.");
    if (end == BatchEnd::Superseded) summary += QStringLiteral(" ") + tr("Slicing was superseded.");
    if (end == BatchEnd::RecoveryFailed) summary += QStringLiteral(" ") +
        tr("Document recovery failed. Reopen the project before slicing.");
    if (batch.skipped) summary += QStringLiteral(" ") + tr("Skipped %1 empty or unprintable plates.").arg(batch.skipped);
    if (!batch.failures.isEmpty()) summary += QLatin1Char('\n') + batch.failures.join(QLatin1Char('\n'));
    QVariantMap result{{"plates", batch.results}, {"success", success}, {"cancelled", !finished},
        {"skipped", batch.skipped}, {"unprocessed", int(total - batch.next)}};
    batch.context->setResult(result);
    if (!success) batch.context->setError(ActionErrorCode::Internal, summary);
    completeInvocation(batch.context, CompletionDisposition::KeepActive, result);
    if (auto context = std::exchange(m_exitContext, {}))
        completeInvocation(context, CompletionDisposition::KeepActive);
    if (end != BatchEnd::Superseded) {
        auto* notifications = NotificationManager::instance();
        if (success) notifications->showSuccess(tr("Slice All"), summary);
        else notifications->showWarning(tr("Slice All"), summary);
    }
    LOG_INFO("SlicingHandler: plate batch ended ready={} failed={} skipped={} unprocessed={} termination={}",
             batch.ready, batch.failures.size(), batch.skipped, total - batch.next, int(end));
}

QStringList SlicingHandler::collectSliceTargets(const QString& actionCode) const {
    QStringList targets;

    if (actionCode == "model.slice" || actionCode == "support.manual.slice") {
        QString modelId = getParam("modelId").toString();
        if (!modelId.isEmpty()) {
            targets.append(modelId);
        }
        return targets;
    }

    return collectPlateSliceTargets(defaultPrintBedId());
}

DBInstanceID SlicingHandler::defaultPrintBedId() const {
    const auto requested = getParam("printBedId");
    const auto bed = ModelCreationUtil::resolvePrintBed(requested);
    return bed ? bed->getDBInstanceID() : INVALID_DB_ID;
}

QStringList SlicingHandler::collectPlateSliceTargets(
    DBInstanceID printBedId) const {
    QStringList targets;
    auto* document = DocumentManager::instance();
    if (!document || !printBedId.isValid()) return targets;

    const auto models = document->getDBInstancesByType(
        AppDBTypes::MODEL_INSTANCE_DB);
    std::vector<DBInstanceID> sortedIds;
    sortedIds.reserve(models.size());
    for (const auto& object : models) {
        const auto instance =
            std::dynamic_pointer_cast<ModelInstanceDB>(object);
        if (!instance || !instance->isValid() ||
            !instance->getPrintable() ||
            instance->getParentPrintBedDBId() != printBedId) {
            continue;
        }
        sortedIds.push_back(instance->getDBInstanceID());
    }
    std::sort(
        sortedIds.begin(), sortedIds.end(),
        [](DBInstanceID lhs, DBInstanceID rhs) {
            return lhs.getValue() < rhs.getValue();
        });
    for (const DBInstanceID id : sortedIds) {
        targets.push_back(QString::fromStdString(id.toString()));
    }
    return targets;
}

bool SlicingHandler::resolveResliceTargets(
    QStringList& targets, QString* errorMessage) {
    targets.clear();
    const auto output = SlicingPreviewBridge::instance()->currentOutput();
    auto* document = DocumentManager::instance();
    if (!output || !document) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("No active slice output");
        }
        return false;
    }

    m_sliceSourceScope = output->sourceScope;
    if (m_sliceSourceScope == GeoPlatform::ToolpathPreviewSourceScope::Calibration) {
        if (errorMessage) *errorMessage = QStringLiteral("Calibration must be prepared and sliced through its native calibration task");
        return false;
    }
    if (m_sliceSourceScope ==
        GeoPlatform::ToolpathPreviewSourceScope::ImportedGCode) {
        if (errorMessage) {
            *errorMessage =
                QStringLiteral("Imported GCode cannot be resliced");
        }
        return false;
    }

    if (m_sliceSourceScope ==
        GeoPlatform::ToolpathPreviewSourceScope::Plate) {
        m_slicePrintBedId = output->printBedId;
        m_sliceAllMode = true;
        targets = collectPlateSliceTargets(m_slicePrintBedId);
        if (targets.isEmpty()) {
            if (errorMessage) {
                *errorMessage = QStringLiteral(
                    "No printable model remains on the preview print bed");
            }
            return false;
        }
        LOG_INFO(
            "SlicingHandler: resolved reslice scope=Plate bed={} models={}",
            m_slicePrintBedId.getValue(), targets.size());
        return true;
    }

    m_sliceSourceModelId = output->sourceModelId;
    const auto instance = document->getDB<ModelInstanceDB>(
        m_sliceSourceModelId);
    if (!instance || !instance->isValid() ||
        !instance->getPrintable()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral(
                "The source model for this preview is unavailable");
        }
        return false;
    }
    m_slicePrintBedId = instance->getParentPrintBedDBId();
    targets.push_back(QString::fromStdString(
        m_sliceSourceModelId.toString()));
    LOG_INFO(
        "SlicingHandler: resolved reslice scope=SingleModel model={} bed={} manualSupport={}",
        m_sliceSourceModelId.getValue(),
        m_slicePrintBedId.getValue(),
        m_useManualSupportMeshForSlice);
    return true;
}

bool SlicingHandler::prepareModelForSlice(const QString& modelId, QString* errorMessage) {
    m_modelId = modelId;
    if (m_modelId.isEmpty()) {
        if (errorMessage) {
            *errorMessage = "No modelId provided";
        }
        return false;
    }

    auto* docManager = DocumentManager::instance();
    if (!docManager) {
        if (errorMessage) {
            *errorMessage = "DocumentManager not available";
        }
        return false;
    }

    auto dbObj = docManager->getDBInstance(DBInstanceID(m_modelId));
    m_currentModelInstance =
        std::dynamic_pointer_cast<ModelInstanceDB>(dbObj);
    if (!m_currentModelInstance) {
        if (errorMessage) {
            *errorMessage = QString("Printable model not found: %1").arg(m_modelId);
        }
        return false;
    }

    if (!m_currentModelInstance->isValid() ||
        !m_currentModelInstance->getPrintable()) {
        if (errorMessage) {
            *errorMessage = "Model has no valid mesh data";
        }
        return false;
    }

    m_modelName = modelOutputTitle(QString::fromStdString(dbObj->getDisplayName()));
    if (m_modelName.isEmpty()) {
        m_modelName = QString("Model_%1").arg(m_modelId);
    }

    return true;
}

bool SlicingHandler::startSliceTaskForModel(const QString& modelId, QString* errorMessage) {
    m_taskStartTime = std::chrono::steady_clock::now();
    m_sliceSessionCapture.reset();
    m_sliceSession.reset();
    QString prepareError;
    if (!prepareModelForSlice(modelId, &prepareError)) {
        LOG_ERROR("SlicingHandler: {}", prepareError.toStdString());
        if (errorMessage) {
            *errorMessage = prepareError;
        }
        return false;
    }

    m_sliceSourceScope =
        GeoPlatform::ToolpathPreviewSourceScope::SingleModel;
    m_sliceSourceModelId = m_currentModelInstance->getDBInstanceID();
    m_slicePrintBedId = m_currentModelInstance->getParentPrintBedDBId();
    if (!m_slicePrintBedId.isValid()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral(
                "The model is not assigned to a print bed");
        }
        return false;
    }

    m_supportMeshStlPath.clear();
    m_needCleanupSupportMeshStl = false;
    if (m_useManualSupportMeshForSlice) {
        m_supportMeshStlPath = getOrExportSupportMeshSTL();
        if (m_supportMeshStlPath.isEmpty()) {
            const QString message = QString("No committed manual support mesh found for model %1")
                .arg(m_modelName);
            LOG_ERROR("SlicingHandler: {}", message.toStdString());
            if (errorMessage) {
                *errorMessage = message;
            }
            return false;
        }
    }

    LOG_INFO("SlicingHandler: Slice mode for model '{}' (ID: {})",
             m_modelName.toStdString(), m_modelId.toStdString());

    SliceSessionBuilder::Request sessionRequest;
    sessionRequest.modelIds = {DBInstanceID(m_modelId)};
    sessionRequest.supportTargetModelId = DBInstanceID(m_modelId);
    if (!m_supportMeshStlPath.isEmpty()) {
        sessionRequest.supportEnforcerPaths = {m_supportMeshStlPath.toStdString()};
    }
    const auto captureStart = std::chrono::steady_clock::now();
    m_localProcessRevision = SliceSettingsBridge::instance()->localProcessRevision();
    auto captured = SliceSessionBuilder::capture(sessionRequest);
    const auto captureMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - captureStart).count();
    if (!captured) {
        const QString message = QString::fromStdString(captured.error);
        if (m_needCleanupSupportMeshStl && !m_supportMeshStlPath.isEmpty()) {
            QFile::remove(m_supportMeshStlPath);
            m_supportMeshStlPath.clear();
            m_needCleanupSupportMeshStl = false;
        }
        LOG_ERROR("SlicingHandler: {}", message.toStdString());
        if (errorMessage) {
            *errorMessage = message;
        }
        return false;
    }
    m_sliceSessionCapture = std::move(captured.request);
    LOG_INFO("SlicingHandler: captured immutable slice sources models={} documentMs={}",
             sessionRequest.modelIds.size(), captureMs);

    QString taskDescription = m_useManualSupportMeshForSlice
        ? tr("Slicing %1 with manual supports...").arg(m_modelName)
        : tr("Slicing %1...").arg(m_modelName);
    if (m_sliceAllMode) {
        int processedCount = qMax(1, m_sliceAllTotalCount - m_pendingModelIds.size());
        int totalCount = qMax(processedCount, m_sliceAllTotalCount);
        taskDescription = tr("Slicing %1 (%2/%3)...")
            .arg(m_modelName)
            .arg(processedCount)
            .arg(totalCount);
    }

    m_taskId = TaskStateNotifier::instance()->beginTask(
        QString("slice_%1_%2").arg(m_modelId).arg(QDateTime::currentMSecsSinceEpoch()),
        taskDescription
    );
    TaskStateNotifier::instance()->updateProgress(m_taskId, 0.0f);

    emit sliceProgress(0, QString("Preparing to slice %1").arg(m_modelName));

    m_state = State::Processing;

    startSliceWorker();

    return true;
}

bool SlicingHandler::startSliceTaskForPlate(const QStringList& modelIds, QString* errorMessage) {
    m_taskStartTime = std::chrono::steady_clock::now();
    m_sliceSessionCapture.reset();
    m_sliceSession.reset();
    auto* docManager = DocumentManager::instance();
    if (!docManager) {
        if (errorMessage)
            *errorMessage = QStringLiteral("DocumentManager not available");
        return false;
    }

    m_plateInstances.clear();
    std::vector<DBInstanceID> validModelIds;
    DBInstanceID printBedId = m_slicePrintBedId;
    for (const QString& modelId : modelIds) {
        auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(
            docManager->getDBInstance(DBInstanceID(modelId)));
        if (!instance || !instance->isValid() || !instance->getPrintable()) {
            LOG_WARN("SlicingHandler: skipping invalid plate model {}", modelId.toStdString());
            continue;
        }
        const DBInstanceID instanceBedId =
            instance->getParentPrintBedDBId();
        if (!instanceBedId.isValid()) {
            LOG_WARN(
                "SlicingHandler: skipping plate model {} without a print bed",
                modelId.toStdString());
            continue;
        }
        if (!printBedId.isValid()) {
            printBedId = instanceBedId;
        }
        if (instanceBedId != printBedId) {
            LOG_WARN(
                "SlicingHandler: skipping model {} from another print bed {}",
                modelId.toStdString(), instanceBedId.getValue());
            continue;
        }
        validModelIds.push_back(DBInstanceID(modelId));
        m_plateInstances.push_back(std::move(instance));
    }
    if (validModelIds.empty()) {
        if (errorMessage)
            *errorMessage = QStringLiteral("No valid model remains on the plate");
        return false;
    }

    m_sliceSourceScope = GeoPlatform::ToolpathPreviewSourceScope::Plate;
    m_sliceSourceModelId = INVALID_DB_ID;
    m_slicePrintBedId = printBedId;

    const auto firstModel = docManager->getDBInstance(validModelIds.front());
    m_currentModelInstance =
        std::dynamic_pointer_cast<ModelInstanceDB>(firstModel);
    m_modelId = QString::fromStdString(validModelIds.front().toString());
    QString firstModelName = modelOutputTitle(QString::fromStdString(firstModel->getDisplayName()));
    if (firstModelName.isEmpty()) {
        firstModelName = QStringLiteral("Model_%1").arg(m_modelId);
    }
    m_modelName = validModelIds.size() == 1
        ? firstModelName
        : QStringLiteral("%1 and %2 more").arg(firstModelName).arg(validModelIds.size() - 1);

    SliceSessionBuilder::Request sessionRequest;
    sessionRequest.modelIds = validModelIds;
    const auto captureStart = std::chrono::steady_clock::now();
    m_localProcessRevision = SliceSettingsBridge::instance()->localProcessRevision();
    auto captured = SliceSessionBuilder::capture(sessionRequest);
    const auto captureMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - captureStart).count();
    if (!captured) {
        if (errorMessage) *errorMessage = QString::fromStdString(captured.error);
        return false;
    }
    m_sliceSessionCapture = std::move(captured.request);
    LOG_INFO("SlicingHandler: captured immutable plate slice sources models={} documentMs={}",
             sessionRequest.modelIds.size(), captureMs);

    const QString taskDescription = tr("Slicing %1 models on the plate...")
        .arg(validModelIds.size());
    if (m_batch) {
        TaskStateNotifier::instance()->updateDescription(m_taskId,
            tr("Slicing plate %1 (%2/%3)").arg(m_batch->targets[m_batch->next].number)
                .arg(m_batch->next + 1).arg(m_batch->targets.size()));
    } else {
        m_taskId = TaskStateNotifier::instance()->beginTask(
            QString("slice_plate_%1").arg(QDateTime::currentMSecsSinceEpoch()), taskDescription);
        TaskStateNotifier::instance()->updateProgress(m_taskId, 0.0f);
        emit sliceProgress(0, taskDescription);
    }

    m_state = State::Processing;
    startSliceWorker();
    LOG_INFO("SlicingHandler: starting one plate slice with {} models", validModelIds.size());
    return true;
}

void SlicingHandler::startSliceWorker() {
    auto* bridge = SlicingPreviewBridge::instance();
    m_publicationEpoch = bridge->beginOutputTask();
    m_outputAtStart = bridge->outputOnPrintBed(m_slicePrintBedId);
    m_sliceContext = m_batch ? m_batch->context : m_context;
    m_slicePending = true;
    m_waitingForDocument = false;
    disconnect(m_sliceFinished);
    m_sliceFinished = connect(m_taskWatcher.get(), &QFutureWatcher<void>::finished, this,
        [this, epoch = m_publicationEpoch] {
            if (m_slicePending && m_publicationEpoch == epoch) onTaskCompleted();
        });
    m_taskWatcher->setFuture(QtConcurrent::run([this] { performSlice(); }));
}

void SlicingHandler::onExit() {
    LOG_INFO("SlicingHandler: onExit");
    const QScopedValueRollback<bool> clearing(m_clearingSlice, true);
    cancelSliceTask();
    m_exitContext.reset();

    // 清理资源
    m_currentModelInstance.reset();
    m_plateInstances.clear();
    m_sliceSessionCapture.reset();
    m_sliceSession.reset();
    if (m_needCleanupSupportMeshStl && !m_supportMeshStlPath.isEmpty()) {
        QFile::remove(m_supportMeshStlPath);
    }
    m_supportMeshStlPath.clear();
    m_needCleanupSupportMeshStl = false;
    cleanupUnownedTemporaryPrintOutputs();
    m_gcodePath.clear();
    m_gcode3mfPath.clear();
    m_state = State::Inactive;
    m_sliceAllMode = false;
    m_useManualSupportMeshForSlice = false;
    m_sliceAllTotalCount = 0;
    m_pendingModelIds.clear();

    // 调用基类实现
    StandardActionHandler::onExit();
}

void SlicingHandler::performSlice() {
    LOG_INFO("[SLICING] performSlice started for: {}", m_modelName.toStdString());
    m_preparedPreview = {};
    m_success = false;
    m_errorMessage.clear();
    m_pendingOutput.reset();

    auto cleanupTemporaryInputs = [this]() {
        if (m_needCleanupSupportMeshStl && !m_supportMeshStlPath.isEmpty()) {
            QFile::remove(m_supportMeshStlPath);
            LOG_DEBUG("SlicingHandler: Cleaned up temporary support STL: {}",
                      m_supportMeshStlPath.toStdString());
            m_needCleanupSupportMeshStl = false;
        }
    };

    // 辅助函数：在主线程中更新进度
    const QPointer<SlicingHandler> self(this);
    const auto taskId = m_taskId;
    const auto epoch = m_publicationEpoch;
    auto* bridge = SlicingPreviewBridge::instance();
    auto updateProgress = [self, taskId, epoch, bridge](float progress, const QString& description = QString()) {
        if (!self || !bridge->acceptsPublication(epoch)) return;
        QMetaObject::invokeMethod(self, [self, taskId, epoch, bridge, progress, description] {
            if (!self || !bridge->acceptsPublication(epoch) || self->m_taskId != taskId || self->m_state != State::Processing) return;
            auto* notifier = TaskStateNotifier::instance();
            if (self->m_batch) {
                const auto& batch = *self->m_batch;
                notifier->updateProgress(taskId, (float(batch.next) + progress) / float(batch.targets.size()));
            } else {
                notifier->updateProgress(taskId, progress);
                if (!description.isEmpty()) notifier->updateDescription(taskId, description);
            }
        }, Qt::QueuedConnection);
    };

    updateProgress(0.1f, tr("Capturing the slicing geometry..."));
    auto captured = m_sliceSessionCapture;
    if (!captured) {
        m_success = false;
        m_errorMessage = "Slice source snapshot is unavailable";
        cleanupTemporaryInputs();
        LOG_ERROR("SlicingHandler: {}", m_errorMessage.toStdString());
        return;
    }
    const auto snapshotStart = std::chrono::steady_clock::now();
    const auto control = m_batch ? m_batch->control : nullptr;
    const auto cancelled = [this, control] {
        return (control && (control->cancelled.load() || control->inputsChanged.load())) ||
            (m_taskWatcher && m_taskWatcher->isCanceled()) ||
            !SlicingPreviewBridge::instance()->acceptsPublication(m_publicationEpoch);
    };
    auto built = SliceSessionBuilder::build(*captured, cancelled);
    if (!built) {
        m_success = false;
        m_errorMessage = QString::fromStdString(built.error);
        cleanupTemporaryInputs();
        LOG_ERROR("SlicingHandler: {}", m_errorMessage.toStdString());
        return;
    }
    m_sliceSession = std::move(built.session);
    // The materialized session now owns all slicer arrays and configuration.
    // Release the source lease before the long slice phase.
    m_sliceSessionCapture.reset();
    captured.reset();
    const auto snapshotMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - snapshotStart).count();
    const auto session = m_sliceSession;
    LOG_INFO("SlicingHandler: materialized immutable session={} profileRevision={} models={} in workerMs={}",
             session->id, session->profileRevision, session->sources.size(), snapshotMs);

    updateProgress(0.2f, tr("Slicing %1...").arg(m_modelName));
    libslicer::SliceCallbacks callbacks;
    callbacks.progress_details = [&updateProgress](const libslicer::SliceProgress& progress) {
        // libslicer reports progress relative to its own slicing phase. Map it
        // into the whole task range so preparation (0-30%), slicing (30-90%)
        // and preview creation (90-100%) remain monotonic in the shared UI.
        const float taskProgress = 0.3f + std::clamp(progress.progress, 0.0f, 1.0f) * 0.6f;
        updateProgress(taskProgress, GeoPlatform::describeSlicingProgress(progress));
    };
    callbacks.is_cancelled = cancelled;

    updateProgress(0.3f, tr("Slicing with libslicer..."));
    const auto result = GeoPlatform::SlicingBackend::instance().slice(*session, callbacks);
    m_success = result.success;
    m_gcodePath = QString::fromStdString(result.output.path);
    m_gcodeIsLibraryTemporary = result.success &&
        result.output.ownership == libslicer::OutputArtifactOwnership::LibraryTemporary;
    m_gcode3mfPath = QString::fromStdString(result.gcode_3mf.path);
    m_gcode3mfIsLibraryTemporary = result.success &&
        result.gcode_3mf.ownership == libslicer::OutputArtifactOwnership::LibraryTemporary;
    m_pendingOutput = std::make_shared<GeoPlatform::SliceOutputRecord>();
    m_pendingOutput->setArtifacts(m_gcodePath, m_gcodeIsLibraryTemporary, m_gcode3mfPath,
        m_gcode3mfIsLibraryTemporary, m_outputAtStart);
    m_pendingOutput->name = m_modelName;
    m_pendingOutput->sourceScope = m_sliceSourceScope;
    m_pendingOutput->sourceModelId = m_sliceSourceModelId;
    m_pendingOutput->sourceBedOffset = session->sourceBedOffset;
    m_pendingOutput->profileRevision = session->profileRevision;
    auto& snapshot = m_pendingOutput->sourceTransforms.emplace();
    if (session->sources.size() == session->request.objects.size()) {
        for (std::size_t index = 0; index < session->sources.size(); ++index) {
            const DBInstanceID id(session->sources[index].modelId);
            m_pendingOutput->sourceModelIds.push_back(id);
            snapshot.push_back({id, session->request.objects[index].transform,
                                session->sources[index].geometryRevision,
                                session->sources[index].surfaceAnnotations});
        }
    }
    m_pendingOutput->printBedId = m_slicePrintBedId;
    m_pendingOutput->displayModelId = m_sliceSourceScope == GeoPlatform::ToolpathPreviewSourceScope::SingleModel
        ? int(m_sliceSourceModelId.getValue()) : int(DBInstanceID(m_modelId).getValue());
    m_pendingOutput->stats.totalTimeS = float(result.summary.estimated_time_seconds);
    m_pendingOutput->stats.totalExtrusionMm = float(result.summary.filament_used_mm);
    m_pendingOutput->stats.totalLayers = int(result.summary.layer_count);
    m_totalTime = result.summary.estimated_time_seconds;
    m_filamentUsed = result.summary.filament_used_mm / 1000.0;
    m_layerCount = static_cast<int>(result.summary.layer_count);

    if (result.preview && result.preview->schema_version == libslicer::toolpath_schema_version) {
        for (const auto& feature : result.preview->statistics.features) {
            if (feature.role == libslicer::ToolpathExtrusionRole::SparseInfill) {
                LOG_INFO("TOOLPATH sparseInfill paths={} renderSegments={} lengthMm={:.3f} volumeMm3={:.3f}",
                         feature.path_count,
                         feature.render_segment_count,
                         feature.length_mm,
                         feature.extrusion_volume_mm3);
                break;
            }
        }
    }

    m_sliceWarnings.clear();
    for (const auto& diagnostic : result.diagnostics) {
        if (diagnostic.warning) {
            LOG_WARN("Slicing warning [{}]: {}", diagnostic.code, diagnostic.message);
            m_sliceWarnings.push_back(QCoreApplication::translate("LibSlicerSettings", diagnostic.message.c_str()));
        } else if (diagnostic.code == "fiber_infill_summary") {
            LOG_INFO("{}", diagnostic.message);
        }
    }
    if (!m_success) {
        QStringList messages;
        for (const auto& diagnostic : result.diagnostics) {
            if (!diagnostic.warning) {
                messages.push_back(QCoreApplication::translate("LibSlicerSettings", diagnostic.message.c_str()));
            }
        }
        m_errorMessage = result.cancelled
            ? QStringLiteral("Slicing cancelled")
            : messages.join(QStringLiteral("; "));
        if (m_errorMessage.isEmpty()) {
            m_errorMessage = QStringLiteral("libslicer failed without a diagnostic");
        }
    } else {
        m_errorMessage.clear();
    }

    if (m_success && !m_pendingOutput->hasValidSourceTransforms()) {
        m_success = false;
        m_errorMessage = QStringLiteral("Slicing completed without a valid source transform snapshot");
    }
    if (m_success) {
        m_success = m_pendingOutput->validate(&m_errorMessage);
        if (m_success && result.preview) {
            auto source = GeoPlatform::captureToolpathSource(m_gcodePath, callbacks.is_cancelled);
            m_preparedPreview = GeoPlatform::prepareToolpathPreview(*result.preview, std::move(source), callbacks.is_cancelled);
        } else if (m_success) {
            m_preparedPreview.error = QStringLiteral("No toolpath preview was provided");
        }
        if (m_preparedPreview.cancelled) { m_success = false; m_errorMessage = QStringLiteral("Slicing cancelled"); }
        m_pendingOutput->warnings.append(m_sliceWarnings);
    }

    cleanupTemporaryInputs();

    if (m_success) {
        updateProgress(0.9f, tr("Creating the visualization..."));
        LOG_INFO("SlicingHandler: Slicing completed successfully");
        LOG_INFO("  GCode: {}", m_gcodePath.toStdString());
        LOG_INFO("  GCode 3MF: {}", m_gcode3mfPath.toStdString());
        LOG_INFO("  Time: {:.1f} min, Filament: {:.2f} m, Layers: {}",
                 m_totalTime / 60.0, m_filamentUsed, m_layerCount);
    } else {
        LOG_ERROR("SlicingHandler: Slicing failed: {}", m_errorMessage.toStdString());
    }
}

void SlicingHandler::queueWaitingSliceCompletion() {
    if (!m_waitingForDocument) return;
    const auto epoch = m_publicationEpoch;
    const auto id = m_taskId;
    const std::weak_ptr<GeoPlatform::SliceOutputRecord> output = m_pendingOutput;
    QMetaObject::invokeMethod(this, [this, epoch, id, output] {
        if (m_waitingForDocument && m_publicationEpoch == epoch && m_taskId == id &&
            m_pendingOutput == output.lock())
            onTaskCompleted();
    }, Qt::QueuedConnection);
}

void SlicingHandler::onTaskCompleted() {
    if (!m_slicePending || (m_state != State::Processing && m_state != State::Cancelling)) return;
    try { m_taskWatcher->future().waitForFinished(); }
    catch (const std::exception& error) { m_success = false; m_errorMessage = QString::fromUtf8(error.what()); }
    catch (...) { m_success = false; m_errorMessage = QStringLiteral("Unexpected slicing task failure"); }
    const auto documentState = DocumentManager::instance()->transactionDocument().transactionState();
    const bool recoveryRequired = documentState == GeoPlatform::Document::TransactionState::RecoveryRequired;
    if (m_batch) {
        if (!SlicingPreviewBridge::instance()->acceptsPublication(m_publicationEpoch)) {
            finishPlateBatch(BatchEnd::Superseded);
            return;
        }
        if (m_batch->control->cancelled.load() || m_taskWatcher->isCanceled()) {
            finishPlateBatch(BatchEnd::Cancelled);
            return;
        }
        if (recoveryRequired) {
            finishPlateBatch(BatchEnd::RecoveryFailed);
            return;
        }
        if (documentState != GeoPlatform::Document::TransactionState::Idle) {
            m_waitingForDocument = true;
            return;
        }
        DocumentManager::instance()->flushPendingChanges();
        if (plateBatchInputsChanged() ||
            m_localProcessRevision != SliceSettingsBridge::instance()->localProcessRevision()) {
            finishPlateBatch(BatchEnd::InputsChanged);
            return;
        }
    }
    if (m_state == State::Cancelling) {
        finishSlicingExit();
        if (auto context = std::exchange(m_exitContext, {}))
            completeInvocation(context, CompletionDisposition::Exit);
        return;
    }
    if (m_taskWatcher->isCanceled() ||
        !SlicingPreviewBridge::instance()->acceptsPublication(m_publicationEpoch)) {
        cancelSliceTask();
        return;
    }
    const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - m_taskStartTime).count();
    if (!m_waitingForDocument)
        LOG_INFO("[SLICING TIMING] Backend ready task={} elapsed={}ms", m_taskId.toStdString(), duration);
    if (m_success && recoveryRequired) {
        m_success = false;
        m_errorMessage = tr("Document recovery failed. Reopen the project before slicing.");
    }
    if (m_success && documentState != GeoPlatform::Document::TransactionState::Idle) {
        m_waitingForDocument = true;
        return;
    }

    m_waitingForDocument = false;
    const QScopedValueRollback<bool> completingBatch(m_clearingSlice, m_clearingSlice || bool(m_batch));
    const auto taskContext = std::exchange(m_sliceContext, {});
    const bool trackedInvocation = taskContext && !taskContext->getInvocationId().trimmed().isEmpty();
    const ScopedTransactionContextMetadata transactionScope(
        taskContext ? taskContext->getActionCode() : getActionCode(),
        taskContext ? taskContext->getInvocationMetadata() : QVariantMap{},
        trackedInvocation);
    m_state = State::Ready;

    std::optional<GeoPlatform::Notifications::Notification> completionNotification;
    // 只处理切片模式（导入由 GCodeImportHandler 处理）
    if (m_mode == Mode::Slice) {
        const auto completedTaskEpoch = m_publicationEpoch;
        const auto completedTaskId = m_taskId;
        const auto completedOutput = m_pendingOutput;
        if (m_success && m_localProcessRevision != SliceSettingsBridge::instance()->localProcessRevision()) {
            m_success = false;
            m_errorMessage = tr("Model or modifier settings changed during slicing. Slice again.");
        }
        if (m_success) {
            // 在主线程中创建可视化
            if (completedOutput) completedOutput->localProcessRevision = m_localProcessRevision;
            try { createToolpathPreview(); }
            catch (const std::exception& error) { m_success = false; m_errorMessage = QString::fromUtf8(error.what()); }
            catch (...) { m_success = false; m_errorMessage = QStringLiteral("Unexpected toolpath publication failure"); }
        }

        if (m_publicationEpoch != completedTaskEpoch || m_taskId != completedTaskId) return;

        if (m_batch) {
            auto* bridge = SlicingPreviewBridge::instance();
            // This publication advances the epoch once on acceptance. An
            // unrelated publication or clear supersedes the remaining batch.
            if (!bridge->acceptsPublication(completedTaskEpoch + (m_success ? 1 : 0))) {
                finishPlateBatch(BatchEnd::Superseded);
                return;
            }
            if (!m_success && plateBatchInputsChanged()) {
                finishPlateBatch(BatchEnd::InputsChanged);
                return;
            }
            if (m_success) {
                const auto active = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
                SliceSettingsBridge::instance()->markAsSlicedForRevision(m_sliceSession->profileRevision,
                    active ? std::optional<std::uint64_t>(active->revision) : std::nullopt);
            } else {
                m_preparedPreview = {};
                cleanupUnownedTemporaryPrintOutputs();
            }
            recordBatchPlate(m_success, m_success ? QString{} : m_errorMessage);
            m_slicePending = false;
            startNextBatchPlate();
            return;
        }

        // Snapshot the result now; publish only after this invocation's cleanup.
        completionNotification = GeoPlatform::Notifications::Notification{
            m_success ? tr("Slicing complete") : tr("Slicing failed"),
            m_success ? tr("Slicing is complete. Return to the application to view the results.") : m_errorMessage,
            m_success ? GeoPlatform::Notifications::Severity::Success
                      : GeoPlatform::Notifications::Severity::Error};

        // Successful output acceptance is independent from preview availability.
        if (m_success) {
            const auto active = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
            SliceSettingsBridge::instance()->markAsSlicedForRevision(m_sliceSession->profileRevision,
                active ? std::optional<std::uint64_t>(active->revision) : std::nullopt);
            EnvironmentSwitchHandler::switchEnvironment("preview");

            if (!m_taskId.isEmpty()) {
                TaskStateNotifier::instance()->updateProgress(m_taskId, 1.0f);
                TaskStateNotifier::instance()->updateDescription(m_taskId, tr("Slicing complete"));
            }

            const auto totalMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - m_taskStartTime).count();
            LOG_INFO("[SLICING TIMING] Preview ready task={} total={}ms previewAndSwitch={}ms",
                     m_taskId.toStdString(), totalMs, totalMs - duration);
            emit sliceProgress(100, "Slicing completed");
            if (!m_sliceWarnings.isEmpty())
                NotificationManager::instance()->showWarning(
                    tr("Slicing warnings"), m_sliceWarnings.join(QStringLiteral("\n")));
            emit sliceCompleted(m_gcodePath, true);
        } else {
            m_preparedPreview = {};
            cleanupUnownedTemporaryPrintOutputs();
            auto* preview = SlicingPreviewBridge::instance();
            if (preview->acceptsPublication(completedTaskEpoch)) {
                preview->markPlateSliceFailed(m_slicePrintBedId);
                EnvironmentSwitchHandler::switchEnvironment("preview");
            }
            emit sliceCompleted("", false, m_errorMessage);
            if (taskContext) {
                taskContext->setError(ActionErrorCode::Internal, m_errorMessage);
            }
        }

        QVariantMap completionResult;
        completionResult.insert("modelId", m_modelId);
        completionResult.insert("gcodePath", m_success ? m_gcodePath : QString());
        completionResult.insert("previewAvailable", m_success && SlicingPreviewBridge::instance()->geometryAvailable());
        completionResult.insert("warnings", m_sliceWarnings);
        completionResult.insert("estimatedTimeSeconds", m_totalTime);
        completionResult.insert("filamentUsedMeters", m_filamentUsed);
        completionResult.insert("layerCount", m_layerCount);

        const auto finishedTaskId = std::exchange(m_taskId, {});
        if (!finishedTaskId.isEmpty()) TaskStateNotifier::instance()->endTask(finishedTaskId);

        auto* bridge = SlicingPreviewBridge::instance();
        if (m_success && completedOutput && bridge->currentOutput() == completedOutput &&
            bridge->canExportPrintOutput(QStringLiteral("gcode")) &&
            !SliceSettingsBridge::instance()->hasPendingReslice()) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - m_taskStartTime).count();
            LOG_INFO("[SLICING TIMING] Export output ready task={} epoch={} elapsed={}ms",
                     finishedTaskId.toStdString(), completedTaskEpoch, elapsed);
            if (taskContext) taskContext->reportEvent(QStringLiteral("outputReady"));
        }

        m_sliceAllMode = false;
        m_useManualSupportMeshForSlice = false;
        m_sliceAllTotalCount = 0;
        m_pendingModelIds.clear();
        m_slicePending = false;
        completeInvocation(taskContext, CompletionDisposition::KeepActive, completionResult);
    } else {
        m_slicePending = false;
    }

    // 不自动退出 - 保持 Handler 活跃
    LOG_INFO("SlicingHandler: Task completed in environment '{}'",
             m_success ? "preview" : "normal");
    if (completionNotification) {
        NotificationManager::instance()->notify(completionNotification->title,
            completionNotification->body, completionNotification->severity);
    }
}

void SlicingHandler::finishSlicingExit() {
    const QScopedValueRollback<bool> clearing(m_clearingSlice, true);
    auto* bridge = SlicingPreviewBridge::instance();
    clearAllSliceData();
    m_mode = Mode::Slice;
    if (!bridge->currentOutput() && !bridge->isLoading())
        EnvironmentSwitchHandler::switchEnvironment("normal");
}

void SlicingHandler::cleanupUnownedTemporaryPrintOutputs() {
    m_pendingOutput.reset();
    m_outputAtStart.reset();
    m_gcodeIsLibraryTemporary = m_gcode3mfIsLibraryTemporary = false;
}

void SlicingHandler::cancelSliceTask() {
    if (m_batch) {
        if (m_taskWatcher->isRunning()) {
            m_taskWatcher->cancel();
            try { m_taskWatcher->waitForFinished(); } catch (...) {}
        }
        finishPlateBatch(BatchEnd::Superseded);
        return;
    }
    if (!m_slicePending || (m_state != State::Processing && m_state != State::Cancelling)) return;
    if (m_taskWatcher->isRunning()) {
        m_taskWatcher->cancel();
        try { m_taskWatcher->waitForFinished(); } catch (...) {}
    }
    const auto id = std::exchange(m_taskId, {});
    const auto context = std::exchange(m_sliceContext, {});
    m_slicePending = false;
    m_waitingForDocument = false;
    m_state = State::Ready;
    m_success = false;
    m_errorMessage = QStringLiteral("Slicing cancelled");
    m_preparedPreview = {};
    cleanupUnownedTemporaryPrintOutputs();
    if (context) context->setError(ActionErrorCode::Internal, m_errorMessage);
    if (!id.isEmpty()) TaskStateNotifier::instance()->endTask(id);
    if (context) {
        auto result = context->getResult().toMap();
        result.insert("cancelled", true);
        context->setResult(result);
    }
    completeInvocation(context, CompletionDisposition::KeepActive);
}

void SlicingHandler::clearAllSliceData() {
    const QScopedValueRollback<bool> clearing(m_clearingSlice, true);
    SlicingPreviewBridge::instance()->clearPreviewForAction([this] { cancelSliceTask(); });
}

QString SlicingHandler::getOrExportSupportMeshSTL() {
    m_needCleanupSupportMeshStl = false;

    const auto support = ManualSupportRelations::findForModel(
        DBInstanceID(m_modelId));
    // The generated cache shares the slicer's plate-local coordinates. The
    // Actor transform is solely its placement in the editing view.
    const auto geometry = support ? support->getGeneratedGeometry() : nullptr;
    const auto supportPolyData = geometry && support->hasGeneratedGeometry()
        ? vtk_poly_data_from_indexed_mesh(*geometry)
        : vtkSmartPointer<vtkPolyData>{};
    if (!supportPolyData ||
        supportPolyData->GetNumberOfPoints() <= 0 ||
        supportPolyData->GetNumberOfPolys() <= 0) {
        return QString();
    }

    QString tempDir = QDir::tempPath();
    QString tempStl = QString("%1/slice_support_%2.stl")
        .arg(tempDir)
        .arg(QDateTime::currentMSecsSinceEpoch());

    if (GeoPlatform::MeshExporter::exportToSTL(supportPolyData, tempStl.toStdString(), true)) {
        m_needCleanupSupportMeshStl = true;
        LOG_INFO("SlicingHandler: Exported temporary support STL: {}", tempStl.toStdString());
        return tempStl;
    }

    LOG_ERROR("SlicingHandler: Failed to export support STL");
    return QString();
}

void SlicingHandler::createToolpathPreview() {
    if (!m_success || !m_pendingOutput) return;
    const auto output = m_pendingOutput;
    const auto taskId = m_taskId;
    const auto epoch = m_publicationEpoch;
    auto published = GeoPlatform::publishToolpathResult(output, std::move(m_preparedPreview), epoch);
    if (m_pendingOutput != output || m_taskId != taskId || m_publicationEpoch != epoch) return;
    m_success = published.accepted;
    if (!m_success) { m_errorMessage = published.error; return; }
    m_sliceWarnings = m_pendingOutput->warnings;
    if (!m_pendingOutput->geometryAvailable) m_sliceWarnings << m_pendingOutput->previewError;
    cleanupUnownedTemporaryPrintOutputs();
    if (published.preview && !published.preview->getFiberFillDiagnostics().empty()) {
        const QString token = QStringLiteral("%1:%2").arg(published.preview->getDBInstanceID().getValue())
            .arg(published.preview->getPreviewDataGeneration());
        emit NotificationManager::instance()->fiberFillDebugAvailable(token, int(published.preview->getFiberFillDiagnostics().size()));
    }
}

void SlicingHandler::setDebugMode(bool enabled) {
    LOG_INFO("SlicingHandler: Debug mode set to {}", enabled);
}

void SlicingHandler::clearDebugActors() {
    LOG_DEBUG("SlicingHandler: Cleared debug actors");
}
