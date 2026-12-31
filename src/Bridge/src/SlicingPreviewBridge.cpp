#include <SliceSettingsBridge.hpp>
#include "SlicingPreviewBridge.hpp"
#include <AppDBTypes.hpp>
#include "BridgeRegistration.hpp"
#include "SlicingPreviewViewDescriptors.hpp"

#include "DocumentManager.hpp"
#include "ModelInstanceDB.hpp"
#include "MaterialDB.hpp"
#include "PrintBedDB.hpp"
#include <SlicingConfigDB.hpp>
#include <PlatePreviewView.hpp>
#include <CameraDB.hpp>
#include <ModelPreviewService.h>
#include <ModelObjectDB.hpp>
#include <QBuffer>
#include <QPainter>
#include <QVector3D>
#include <PrintBedPlacementUtil.hpp>
#include <Printer/PrinterQtFacade.hpp>
#include "ToolpathPreviewDB.hpp"
#include "ToolpathPreviewUtils.hpp"
#include <ToolpathPreviewRelations.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <QPointer>
#include <QThread>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <utility>
#include "Foundation/Log.h"
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <stdexcept>
#include <vector>

namespace {
// Audit JSON keeps its original descriptions. Use the stable stage ID to
// localize the application view while preserving recorded audit artifacts.
void localizeAuditStage(QVariantMap& layer) {
    struct StageText {
        const char* id;
        const char* name;
        const char* purpose;
        const char* expected;
    };
    static constexpr StageText text[] = {
        {"input_slices",
         QT_TR_NOOP("1. Input model slices"),
         QT_TR_NOOP("Show the oriented slice contours used by the support algorithm."),
         QT_TR_NOOP("The contours should align with the model. The plane normal must follow the belt manufacturing direction N.")},
        {"overhang_regions",
         QT_TR_NOOP("2. Overhang regions"),
         QT_TR_NOOP("Show the raw overhangs and the geometric union on each layer."),
         QT_TR_NOOP("Retain the raw measurements. Merge duplicate regions on each layer before sampling contacts.")},
        {"raw_contacts",
         QT_TR_NOOP("3. Raw contact sampling"),
         QT_TR_NOOP("Sample the union of overhang regions on each layer at the configured spacing. Overlay the inset safety core for inspection."),
         QT_TR_NOOP("Samples must lie inside the merged overhang. Retain thin regions even if no complete inset core can be formed.")},
        {"consolidated_contacts",
         QT_TR_NOOP("4. Effective contacts"),
         QT_TR_NOOP("Join continuous overhangs on adjacent slices into surface components and select effective contacts at the configured spacing."),
         QT_TR_NOOP("Retain all raw samples and map them to effective contacts. Each mapping must stay on a connected surface and within the configured spacing radius.")},
        {"root_projection",
         QT_TR_NOOP("5. Root projection"),
         QT_TR_NOOP("Project each effective contact onto the belt plane at world Z=0 along world −Z."),
         QT_TR_NOOP("Each line starts at a contact point and ends at Z=0 with the same world X and Y coordinates.")},
        {"reachable_corridors",
         QT_TR_NOOP("6. Reachable corridors by layer"),
         QT_TR_NOOP("Show the U intervals and U/V regions reachable at each layer given the branch angle and model clearance constraints."),
         QT_TR_NOOP("Expand the previous layer by the allowable branch angle and subtract actual obstructions from the current layer. Preserve the full boundary and avoid enumerating fixed roots.")},
        {"route_classification",
         QT_TR_NOOP("7. Route reachability"),
         QT_TR_NOOP("Show model obstructions and the backtracked route for each contact."),
         QT_TR_NOOP("Prefer vertical trunks. A branch's angle to world Z must stay within the configured limit. Record the failure layer for every unreachable route.")},
        {"tree_topology",
         QT_TR_NOOP("8. Merged tree topology"),
         QT_TR_NOOP("Show simplified branches within the corridors, stable joins, and trunks that reach the belt."),
         QT_TR_NOOP("Each rooted trunk starts at world Z=0 and grows toward world +Z. Adjacent branches merge only after their sections overlap on three consecutive layers. Merged children stop generating separate roots.")},
        {"tapered_primitives",
         QT_TR_NOOP("9. Tapered support skeleton"),
         QT_TR_NOOP("Show the centerlines and end sections of the rectangular tapered supports used in the next stage."),
         QT_TR_NOOP("Sections grow monotonically from contact to root. Rooted trunks prefer world Z. Upper branches shift only as needed for clearance and merging.")},
        {"layer_sections",
         QT_TR_NOOP("10. Sections by layer"),
         QT_TR_NOOP("Intersect the analytic tapered supports with each actual 45° layer plane."),
         QT_TR_NOOP("Center each section on its skeleton and clip it to world Z ≥ 0. Actual supports must cover reachable witness points. In build-plate-only mode, record each enclosed point that cannot reach the belt and keep its support outside the model.")},
        {"path_inputs",
         QT_TR_NOOP("11. Toolpath inputs"),
         QT_TR_NOOP("Show the root line, regular regions, contact regions, and fill paths generated from those contact regions."),
         QT_TR_NOOP("The first nonempty input must be a single open root line. Interface fill paths must cover their regions. Retain the audit data.")},
        {"final_support",
         QT_TR_NOOP("12. Final support toolpaths"),
         QT_TR_NOOP("Show the root line, trunk, and interface extrusion paths written to SupportLayer."),
         QT_TR_NOOP("The first layer must consist of one open path at world Z=0. Each later extrusion footprint must connect to the previous physical layer, an anchored path on the same layer, or the belt. Verify connectivity using actual paths.")},
    };
    const auto id = layer.value(QStringLiteral("stageId")).toString();
    for (const auto& stage : text) {
        if (id != QLatin1StringView(stage.id))
            continue;
        layer.insert(QStringLiteral("stageName"), SlicingPreviewBridge::tr(stage.name));
        layer.insert(QStringLiteral("purpose"), SlicingPreviewBridge::tr(stage.purpose));
        layer.insert(QStringLiteral("expected"), SlicingPreviewBridge::tr(stage.expected));
        return;
    }
}

bool outputPrintBedAvailable(const GeoPlatform::SliceOutputRecord& output) {
    return !output.printBedId.isValid() || DocumentManager::instance()->getDB<PrintBedDB>(output.printBedId);
}

std::shared_ptr<GeoPlatform::SlicingConfigDB> slicingConfig() {
    const auto configs = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
    return configs.empty() ? nullptr : std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(configs.front());
}

bool sliceInputsCurrent(const GeoPlatform::SliceOutputRecord& output) {
    if (!outputPrintBedAvailable(output) || !output.matchesSourceTransforms()) return false;
    if (!output.profileRevision) return true;
    const auto config = slicingConfig();
    return config && output.profileRevision == config->getActiveRevision();
}

struct LegacySliceInputs {
    GeoPlatform::SliceOutputRecord provenance;
    std::shared_ptr<PrintBedDB> bed;
    std::shared_ptr<GeoPlatform::SlicingConfigDB> config;
    std::uint64_t profileRevision = 0;
    std::uint64_t processRevision = 0;
    std::vector<std::shared_ptr<ModelInstanceDB>> models;
    std::vector<std::uint64_t> geometryRevisions;
    std::vector<DBInstanceID> printableModels;
};

std::vector<DBInstanceID> printableModelsOnBed(DBInstanceID bedId) {
    auto* document = DocumentManager::instance();
    std::vector<DBInstanceID> ids;
    for (const auto& entry : document->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB)) {
        const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(entry);
        if (model && model->isValid() && model->getPrintable() && model->getParentPrintBedDBId() == bedId)
            ids.push_back(model->getDBInstanceID());
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

LegacySliceInputs captureLegacySliceInputs(const GeoPlatform::SliceOutputRecord& output) {
    auto* document = DocumentManager::instance();
    LegacySliceInputs inputs;
    inputs.provenance.sourceScope = output.sourceScope;
    inputs.provenance.printBedId = output.printBedId;
    inputs.provenance.sourceModelIds = output.sourceModelIds;
    inputs.bed = document->getDB<PrintBedDB>(output.printBedId);
    if (!inputs.bed) throw std::runtime_error("The output print bed is unavailable");
    const auto offset = PrintBedPlacementUtil::sceneOffset(*inputs.bed);
    inputs.provenance.sourceBedOffset = std::array<double, 3>{offset.x, offset.y, offset.z};
    inputs.processRevision = SliceSettingsBridge::instance()->localProcessRevision();
    inputs.config = slicingConfig();
    inputs.profileRevision = inputs.config ? inputs.config->getActiveRevision() : 0;
    auto& transforms = inputs.provenance.sourceTransforms.emplace();
    for (const auto id : output.sourceModelIds) {
        auto model = document->getDB<ModelInstanceDB>(id);
        if (!model) throw std::runtime_error("Legacy slice source model disappeared");
        const auto matrix = PrintBedPlacementUtil::instancePlateMatrix(*model);
        GeoPlatform::SliceOutputRecord::SourceTransform transform{id, {}, model->geometryRevision(), {}};
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                transform.matrix[row * 4 + col] = matrix(row, col);
        transforms.push_back(std::move(transform));
        inputs.geometryRevisions.push_back(model->geometryRevision());
        inputs.models.push_back(std::move(model));
    }
    if (output.sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Plate)
        inputs.printableModels = printableModelsOnBed(output.printBedId);
    return inputs;
}

bool legacySliceInputsCurrent(const LegacySliceInputs& inputs) {
    auto* document = DocumentManager::instance();
    const auto config = slicingConfig();
    if (config != inputs.config || (config && config->getActiveRevision() != inputs.profileRevision) ||
        inputs.processRevision != SliceSettingsBridge::instance()->localProcessRevision() ||
        document->getDB<PrintBedDB>(inputs.provenance.printBedId) != inputs.bed ||
        !inputs.provenance.matchesSourceTransforms()) return false;

    for (std::size_t i = 0; i < inputs.models.size(); ++i) {
        const auto& model = inputs.models[i];
        if (document->getDBInstance(model->getDBInstanceID()) != model ||
            model->geometryRevision() != inputs.geometryRevisions[i]) return false;
    }
    return inputs.provenance.sourceScope != GeoPlatform::ToolpathPreviewSourceScope::Plate ||
        inputs.printableModels == printableModelsOnBed(inputs.provenance.printBedId);
}

bool plateSourceSetCurrent(const GeoPlatform::SliceOutputRecord& output) {
    if (!output.isModelSlice()) return true;
    auto* document = DocumentManager::instance();
    if (!ToolpathPreviewRelations::sourceModelsAvailable(output.sourceModelIds, output.printBedId)) return false;
    for (const auto id : output.sourceModelIds) {
        const auto model = document->getDB<ModelInstanceDB>(id);
        if (!model || !model->getPrintable()) return false;
    }
    if (output.sourceScope != GeoPlatform::ToolpathPreviewSourceScope::Plate) return true;
    for (const auto& entry : document->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB)) {
        const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(entry);
        if (model && model->isValid() && model->getPrintable() && model->getParentPrintBedDBId() == output.printBedId &&
            std::find(output.sourceModelIds.begin(), output.sourceModelIds.end(), model->getDBInstanceID()) == output.sourceModelIds.end())
            return false;
    }
    return true;
}

QString thumbnailUrl(const QImage& image) {
    if (image.isNull()) return {};
    QByteArray encoded;
    QBuffer buffer(&encoded);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG")) return {};
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(encoded.toBase64());
}
}

SlicingPreviewBridge::SlicingPreviewBridge(QObject* parent)
    : bridge::BridgeBase(parent) {
    m_gcodeLines = new GCodeLineModel(this);
    m_outputWatcher = new QFileSystemWatcher(this);
    connect(m_outputWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        m_changedOutputFiles.insert(path);
        queueDocumentRecheck();
    });
    connect(this, &SlicingPreviewBridge::currentToolpathPreviewChanged, this, [this] {
        m_gcodeLines->setPreview(currentToolpathPreview());
        navigateGCode(true);
    });
    const QPointer<SlicingPreviewBridge> self(this);
    m_documentListenerId = DocumentManager::instance()->addChangeListener([self](const auto& change) {
        if (!self) return;
        const bool modelChanged = change.dbType == AppDBTypes::MODEL_INSTANCE_DB &&
            (change.changeType == ChangeType::OBJECT_CREATED || change.changeType == ChangeType::OBJECT_DELETED ||
             change.propertyName == "Transform" || change.propertyName == "WorldBounds" ||
             change.propertyName == "ParentPrintBedDBId" ||
             change.propertyName == "Printable");
        const bool bedTransform = change.dbType == AppDBTypes::PRINT_BED_DB &&
            change.changeType == ChangeType::PROPERTY_CHANGED && change.propertyName == "Transform";
        const bool partInputs = change.dbType == AppDBTypes::MODEL_PART_DB &&
            (change.propertyName == "LocalTransform" || change.propertyName == "MeshRevision" ||
             change.propertyName == "Role" || change.propertyName == "DefaultFilamentSlot" ||
             change.propertyName == "FilamentBindingMode" || change.propertyName == "SurfaceAnnotations");
        const bool sourceSettings = partInputs ||
            ((change.dbType == AppDBTypes::MODEL_OBJECT_DB || change.dbType == AppDBTypes::MODEL_PART_DB) &&
             (change.propertyName == "ProjectSemantics" || change.propertyName == "DefaultFilamentSlot"));
        const bool bedSettings = change.dbType == AppDBTypes::PRINT_BED_DB &&
            (change.propertyName == "ProjectSemantics" || change.propertyName == "TemplateDBId");
        const bool geometryChanged = change.dbType == AppDBTypes::MODEL_GEOMETRY_DB && change.propertyName == "Geometry";
        const bool thumbnailChanged = modelChanged || bedTransform || bedSettings || sourceSettings || geometryChanged ||
            (change.dbType == AppDBTypes::MODEL_INSTANCE_DB && change.propertyName == "Visible") ||
            (change.dbType == AppDBTypes::PRINT_BED_DB && change.changeType == ChangeType::OBJECT_DELETED) ||
            (change.dbType == AppDBTypes::PRINT_BED_TEMPLATE_DB &&
                (change.propertyName == "Width" || change.propertyName == "Height" || change.propertyName == "Origin"));
        const bool activeBed = change.dbType == AppDBTypes::SLICING_CONFIG_DB && change.propertyName == "ActivePrintBedDBId";
        const bool settings = sourceSettings || bedSettings ||
            (change.dbType == AppDBTypes::SLICING_CONFIG_DB && change.propertyName == "ActiveRevision");
        const bool deletion = change.changeType == ChangeType::OBJECT_DELETED &&
            (change.dbType == AppDBTypes::TOOLPATH_PREVIEW_DB || change.dbType == AppDBTypes::MODEL_INSTANCE_DB ||
             change.dbType == AppDBTypes::PRINT_BED_DB);
        std::shared_ptr<GeoPlatform::ToolpathPreviewDB> replayed;
        if (change.dbType == AppDBTypes::TOOLPATH_PREVIEW_DB && change.changeType == ChangeType::OBJECT_CREATED)
            replayed = DocumentManager::instance()->getDB<GeoPlatform::ToolpathPreviewDB>(change.id);
        if (!thumbnailChanged && !deletion && !replayed && !settings && !activeBed) return;
        const auto collect = [self, change, modelChanged, bedTransform, deletion, replayed,
                              sourceSettings, bedSettings, thumbnailChanged, activeBed] {
            if (!self || self->m_shuttingDown.load()) return;
            self->m_activeBedChanged |= activeBed;
            self->m_thumbnailDirty |= thumbnailChanged;
            if (bedSettings) self->m_changedBedSettings.insert(change.id);
            if (sourceSettings) {
                const auto object = change.dbType == AppDBTypes::MODEL_OBJECT_DB ? change.id
                    : DocumentManager::instance()->getOwner(change.id);
                if (object.isValid()) self->m_changedSourceObjects.insert(object);
            }
            if (deletion) {
                self->m_checkSources = true;
                if (change.dbType == AppDBTypes::TOOLPATH_PREVIEW_DB)
                    self->m_deletedPreviews.insert(change.id);
            }
            if (replayed) self->m_restoredPreviews.push_back(replayed);
            if (bedTransform) self->queuePrintBedRecheck({change.id});
            if (modelChanged) self->queueDocumentRecheck({change.id});
            else self->queueDocumentRecheck();
        };
        if (QThread::currentThread() == self->thread()) collect();
        else QMetaObject::invokeMethod(self.data(), collect, Qt::QueuedConnection);
    });
    m_settledListenerId = DocumentManager::instance()->transactionDocument().addTransactionSettledListener(
        [self](const auto&) {
            if (!self) return;
            QMetaObject::invokeMethod(self.data(), [self] {
                if (!self) return;
                self->queueDocumentRecheck();
                emit self->documentTransactionSettled();
            }, Qt::QueuedConnection);
        });
    LOG_INFO("SlicingPreviewBridge created");
}

SlicingPreviewBridge::~SlicingPreviewBridge() {
    if (m_documentListenerId) DocumentManager::instance()->removeChangeListener(m_documentListenerId);
    if (m_settledListenerId)
        DocumentManager::instance()->transactionDocument().removeTransactionSettledListener(m_settledListenerId);
}

SlicingPreviewBridge* SlicingPreviewBridge::instance() {
    static SlicingPreviewBridge* s_instance = nullptr;
    if (!s_instance) {
        s_instance = new SlicingPreviewBridge();
    }
    return s_instance;
}

SlicingPreviewBridge* SlicingPreviewBridge::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine) {
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    auto* bridge = instance();
    QJSEngine::setObjectOwnership(bridge, QJSEngine::CppOwnership);
    return bridge;
}

std::shared_ptr<GeoPlatform::ToolpathPreviewDB> SlicingPreviewBridge::getCurrentPreview() const {
    if (!m_currentOutput || (!m_currentOutput->profileRevision && !m_currentOutput->sourceBedOffset))
        return m_activePreview;
    return sliceInputsCurrent(*m_currentOutput) ? m_activePreview : nullptr;
}

QVariantList SlicingPreviewBridge::supportEditSources() const {
    QVariantList sources;
    const auto output = currentOutput();
    if (!output || !output->isModelSlice()) return sources;
    auto* document = DocumentManager::instance();
    for (const auto id : output->sourceModelIds) {
        const auto model = document->getDB<ModelInstanceDB>(id);
        if (model && model->getPrintable() && model->getParentPrintBedDBId() == output->printBedId)
            sources.append(QVariantMap{{"id", id.toQString()},
                {"name", QString::fromStdString(model->getDisplayName())}});
    }
    return sources;
}

std::shared_ptr<const GeoPlatform::SliceOutputRecord> SlicingPreviewBridge::currentOutput() const {
    if (!m_currentOutput || !outputPrintBedAvailable(*m_currentOutput)) return nullptr;
    if (!m_currentOutput->profileRevision && !m_currentOutput->sourceBedOffset) return m_currentOutput;
    return sliceInputsCurrent(*m_currentOutput) ? m_currentOutput : nullptr;
}

std::shared_ptr<GeoPlatform::TemporaryPrintOutput> SlicingPreviewBridge::findOutputLease(const QString& path) const {
    Q_ASSERT(QThread::currentThread() == thread());
    if (m_currentOutput)
        if (auto lease = m_currentOutput->leaseFor(path)) return lease;
    for (const auto& [id, result] : m_plateOutputs)
        if (auto lease = result.output->leaseFor(path)) return lease;
    for (auto it = m_outputLeaseScopes.rbegin(); it != m_outputLeaseScopes.rend(); ++it)
        if (auto lease = (*it)->leaseFor(path)) return lease;
    return {};
}

void SlicingPreviewBridge::advancePublicationEpoch() {
    ++m_publicationEpoch;
    emit publicationEpochChanged();
}

std::uint64_t SlicingPreviewBridge::beginOutputTask() {
    if (m_shuttingDown.load()) return 0;
    const auto epoch = ++m_publicationEpoch;
    emit publicationEpochChanged();
    return epoch;
}

QString SlicingPreviewBridge::resolveCurrentPrintOutputPath() const {
    return resolveCurrentPrintOutputPath(QStringLiteral("gcode"));
}
QString SlicingPreviewBridge::resolveCurrentPrintOutputPath(const QString& formatId) const {
    const auto output = currentOutput();
    if (!output || !sliceInputsCurrent(*output) || !plateSourceSetCurrent(*output)) return {};
    if (formatId == QStringLiteral("gcode-3mf")) return output->package.path;
    if (formatId == QStringLiteral("gcode")) return output->gcode.path;
    return {};
}
QString SlicingPreviewBridge::previewStatusMessage() const {
    const auto output = currentOutput();
    if (!output) return {};
    if (!m_activePreview) return tr("Slicing completed. Preview unavailable: %1").arg(output->previewError);
    return {};
}
void SlicingPreviewBridge::beginShutdown() {
    m_shuttingDown.store(true);
    if (m_documentListenerId) {
        DocumentManager::instance()->removeChangeListener(m_documentListenerId);
        m_documentListenerId = 0;
    }
    if (m_settledListenerId) {
        DocumentManager::instance()->transactionDocument().removeTransactionSettledListener(m_settledListenerId);
        m_settledListenerId = 0;
    }
    advancePublicationEpoch();
}
void SlicingPreviewBridge::notifyCalibrationOutputInvalidated() {
    if (m_currentOutput && m_currentOutput->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Calibration)
        emit printOutputPathChanged();
}
void SlicingPreviewBridge::notifyCurrentOutput() {
    emit currentModelChanged();
    emit currentToolpathPreviewChanged();
    emit previewArtifactPathChanged();
    emit printOutputPathChanged();
    emit slicedModelListChanged();
    emit currentLayerChanged(); emit currentStepChanged(); emit layerRangeChanged();
    emit totalLayersChanged(); emit totalStepsChanged(); emit statisticsChanged();
    emit colorModeChanged(); emit pathVisibilityChanged(); emit previewLegendItemsChanged();
    emit plateResultsChanged();
}
SlicingPreviewBridge::PreparedOutputPublication SlicingPreviewBridge::makeOutputPublication(
    std::shared_ptr<GeoPlatform::SliceOutputRecord> output,
    std::shared_ptr<GeoPlatform::ToolpathPreviewDB> preview) const {
    PreparedOutputPublication prepared;
    prepared.modelName = output->name;
    prepared.displayModelId = output->displayModelId;
    prepared.artifactPath = preview ? QString::fromStdString(preview->getPreviewArtifactPath()) : QString();
    prepared.output = std::move(output);
    prepared.preview = std::move(preview);
    return prepared;
}
std::optional<SlicingPreviewBridge::PreparedOutputPublication> SlicingPreviewBridge::prepareOutputPublication(
    std::shared_ptr<GeoPlatform::SliceOutputRecord> output,
    std::shared_ptr<GeoPlatform::ToolpathPreviewDB> preview, std::uint64_t epoch, QString* error) const {
    if (!output || (preview && preview->isRetired()) || !acceptsPublication(epoch)) {
        if (error) *error = QStringLiteral("Task cancelled or superseded");
        return std::nullopt;
    }
    if (!output->validate(error)) return std::nullopt;
    if (!outputPrintBedAvailable(*output)) {
        if (error) *error = QStringLiteral("The output print bed is unavailable");
        return std::nullopt;
    }
    if (output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::ImportedGCode && !preview) {
        if (error) *error = QStringLiteral("G-code has no compatible preview");
        return std::nullopt;
    }
    if ((output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::SingleModel ||
         output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Plate) &&
        !ToolpathPreviewRelations::sourceModelsAvailable(output->sourceModelIds, output->printBedId)) {
        if (error) *error = QStringLiteral("Slice source models are missing or no longer belong to the print bed");
        return std::nullopt;
    }
    if (!sliceInputsCurrent(*output) || (output->profileRevision && !plateSourceSetCurrent(*output))) {
        if (error) *error = QStringLiteral("Slice inputs changed. Slice again.");
        return std::nullopt;
    }
    return makeOutputPublication(std::move(output), std::move(preview));
}
void SlicingPreviewBridge::installCommittedOutput(PreparedOutputPublication prepared) {
    const auto bed = prepared.output->printBedId;
    if (prepared.output->isModelSlice() && bed.isValid()) {
        m_activeBedChanged = false;
        m_selectedPlate = bed;
        m_plateStates.erase(bed);
        m_plateOutputs.insert_or_assign(bed, prepared);
        refreshOutputWatches();
    }
    activateOutput(std::move(prepared), true);
    notifyPlateThumbnails();
}

void SlicingPreviewBridge::activateOutput(PreparedOutputPublication prepared, bool publication) {
    // All rejectable work and DB changes have already completed. Install every
    // field before notifying QML; this step never removes the previous DB.
    if (!publication) pause();
    auto previousPreview = std::move(m_activePreview);
    auto previousOutput = std::move(m_currentOutput);
    if (publication && previousOutput && !previousOutput->isModelSlice() && previousPreview &&
        previousPreview != prepared.preview &&
        DocumentManager::instance()->getDBInstance(previousPreview->getDBInstanceID()) == previousPreview) {
        previousPreview->markRetired();
        queueRetiredPreview({previousPreview, previousPreview->getMaterial(), previousOutput});
        queueDocumentRecheck();
    }
    m_currentOutput = std::move(prepared.output);
    m_activePreview = std::move(prepared.preview);
    if (publication && m_activePreview && m_currentOutput->sourceTransforms) {
        // History can restore the preview Actor after this output's file lease
        // has ended. Keep the source predicate without retaining the files.
        GeoPlatform::SliceOutputRecord source;
        source.sourceScope = m_currentOutput->sourceScope;
        source.printBedId = m_currentOutput->printBedId;
        source.sourceModelIds = m_currentOutput->sourceModelIds;
        source.sourceTransforms = m_currentOutput->sourceTransforms;
        source.sourceBedOffset = m_currentOutput->sourceBedOffset;
        m_historicalSources.insert_or_assign(m_activePreview->getDBInstanceID(),
            HistoricalSource{m_activePreview, std::move(source)});
    }
    if (m_currentOutput) m_currentOutput->geometryAvailable = bool(m_activePreview);
    m_activePreviewName = std::move(prepared.modelName);
    m_currentModelId = prepared.displayModelId;
    m_previewArtifactPath = std::move(prepared.artifactPath);
    const bool wasLoading = m_isLoading;
    const bool panelChanged = m_previewPanelVisible != bool(m_activePreview);
    const bool modifierChanged = panelChanged && m_previewInspectModifierPressed;
    const bool snapChanged = panelChanged && m_previewCursorSnapEnabled;
    m_isLoading = false;
    m_previewPanelVisible = bool(m_activePreview);
    if (panelChanged) {
        m_previewInspectModifierPressed = false;
        m_previewCursorSnapEnabled = false;
    }
    // Publish the epoch after installing all fields. Its task listeners queue their work.
    if (publication) advancePublicationEpoch();
    // Every newly displayed result starts in Line Type.
    if (m_activePreview) setPreviewPanelViewType(QStringLiteral("lineType"));
    if (wasLoading) emit isLoadingChanged();
    if (modifierChanged) emit previewInspectModifierPressedChanged();
    if (snapChanged) emit previewCursorSnapEnabledChanged();
    if (panelChanged) emit previewPanelVisibleChanged();
    notifyCurrentOutput();
}

DBInstanceID SlicingPreviewBridge::selectedPlateId() const {
    if (m_currentOutput && !m_currentOutput->isModelSlice() && m_currentOutput->printBedId.isValid())
        return m_currentOutput->printBedId;
    if (DocumentManager::instance()->getDB<PrintBedDB>(m_selectedPlate)) return m_selectedPlate;
    if (const auto config = slicingConfig()) {
        const auto id = config->getActivePrintBedDBId();
        if (DocumentManager::instance()->getDB<PrintBedDB>(id)) return id;
    }
    return DBInstanceID{};
}

QString SlicingPreviewBridge::currentPrintBedId() const {
    const auto id = selectedPlateId();
    return id.isValid() ? id.toQString() : QString{};
}

QVariantMap SlicingPreviewBridge::plateResults() const {
    QVariantMap results;
    for (const auto& [id, state] : m_plateStates) {
        results.insert(id.toQString(), state == PlateState::Expired ? QStringLiteral("expired") : QStringLiteral("failed"));
    }
    for (const auto& [id, result] : m_plateOutputs) {
        const auto state = !sliceInputsCurrent(*result.output) || !GeoPlatform::SliceOutputRecord::readable(result.output->gcode.path)
            ? QStringLiteral("expired") : result.preview ? QStringLiteral("sliced") : QStringLiteral("file");
        results.insert(id.toQString(), state);
    }
    if (m_currentOutput && !m_currentOutput->isModelSlice() && printOutputReady())
        results.insert(m_currentOutput->printBedId.toQString(), m_activePreview ? QStringLiteral("sliced") : QStringLiteral("file"));
    return results;
}

std::shared_ptr<const GeoPlatform::SliceOutputRecord> SlicingPreviewBridge::outputOnPrintBed(DBInstanceID id) const {
    const auto cached = m_plateOutputs.find(id);
    if (cached != m_plateOutputs.end()) return cached->second.output;
    return m_currentOutput && m_currentOutput->printBedId == id ? m_currentOutput : nullptr;
}

std::shared_ptr<GeoPlatform::ToolpathPreviewDB> SlicingPreviewBridge::previewToReplace(
    const GeoPlatform::SliceOutputRecord& output) const {
    if (output.isModelSlice()) {
        const auto cached = m_plateOutputs.find(output.printBedId);
        if (cached != m_plateOutputs.end() && cached->second.preview) return cached->second.preview;
    }
    if (m_currentOutput && m_currentOutput->isModelSlice() &&
        m_plateOutputs.contains(m_currentOutput->printBedId)) return {};
    return m_activePreview;
}

void SlicingPreviewBridge::selectPrintBed(DBInstanceID id) {
    if (!DocumentManager::instance()->getDB<PrintBedDB>(id)) return;
    m_selectedPlate = id;
    if (m_currentOutput && m_currentOutput->printBedId == id) return;
    if (m_currentOutput && !m_currentOutput->isModelSlice()) retireCurrentOutput(false);
    const auto cached = m_plateOutputs.find(id);
    if (cached == m_plateOutputs.end() && !m_currentOutput && !m_activePreview) {
        emit plateResultsChanged();
        return;
    }
    if (cached != m_plateOutputs.end() &&
        (!sliceInputsCurrent(*cached->second.output) || !GeoPlatform::SliceOutputRecord::readable(cached->second.output->gcode.path))) {
        m_plateStates[id] = PlateState::Expired;
        retirePlateOutput(id);
        activateOutput({}, false);
    } else {
        activateOutput(cached == m_plateOutputs.end() ? PreparedOutputPublication{} : cached->second, false);
    }
}

void SlicingPreviewBridge::updatePlateView(qulonglong viewId, bool allPlates, bool calibration) {
    const auto view = DocumentManager::instance()->getDB<WindowDB>(DBInstanceID(viewId));
    if (!view) return;
    const auto preview = getCurrentPreview();
    using Scope = WindowDB::PlatePreviewScope;
    const auto scope = calibration ? Scope::Dedicated : allPlates ? Scope::All : Scope::Single;
    view->setPlatePreview({scope, selectedPlateId(),
                           preview ? preview->getDBInstanceID() : DBInstanceID{}});
}

std::shared_ptr<const GeoPlatform::SliceOutputRecord> SlicingPreviewBridge::displayedOrCachedPlateOutput(DBInstanceID id) const {
    if (m_currentOutput && m_currentOutput->printBedId == id) return m_currentOutput;
    return outputOnPrintBed(id);
}

int SlicingPreviewBridge::plateLayerCount(const QString& plateId) const {
    const DBInstanceID id(plateId.toLongLong());
    const auto output = displayedOrCachedPlateOutput(id);
    if (!output || !output->geometryAvailable || !sliceInputsCurrent(*output) ||
        !GeoPlatform::SliceOutputRecord::readable(output->gcode.path)) return 0;
    const auto preview = output == m_currentOutput ? m_activePreview : m_plateOutputs.at(id).preview;
    return preview && !preview->isRetired() ? preview->getTotalLayers() : 0;
}

void SlicingPreviewBridge::notifyPlateThumbnails() {
    ++m_plateThumbnailRevision;
    emit plateThumbnailChanged();
}

QString SlicingPreviewBridge::plateThumbnail(const QString& plateId) {
    const DBInstanceID id(plateId.toLongLong());
    if (!id.isValid() || !DocumentManager::instance()->getDB<PrintBedDB>(id)) return {};

    auto output = displayedOrCachedPlateOutput(id);
    if (output && (!output->geometryAvailable || output->package.path.isEmpty() ||
                   !QFileInfo(output->package.path).isFile() || !sliceInputsCurrent(*output) ||
                   !GeoPlatform::SliceOutputRecord::readable(output->gcode.path)))
        output.reset();

    auto& thumbnail = m_plateThumbnails[id];
    if (thumbnail.output.lock() != output || (!output && thumbnail.request)) {
        thumbnail.output = output;
        thumbnail.package.clear();
        thumbnail.request = 0;
    }
    if (output && !thumbnail.request) {
        const auto request = thumbnail.request = ++m_nextThumbnailRequest;
        auto* worker = new QFutureWatcher<QString>(this);
        connect(worker, &QFutureWatcher<QString>::finished, this, [this, worker, id, request] {
            const auto it = m_plateThumbnails.find(id);
            if (!m_shuttingDown.load() && it != m_plateThumbnails.end() &&
                it->second.request == request && it->second.output.lock() == displayedOrCachedPlateOutput(id)) {
                it->second.package = worker->result();
                if (!it->second.package.isEmpty()) notifyPlateThumbnails();
            }
            worker->deleteLater();
        });
        // Capture the file lease so retiring this result can't unlink the archive during the read.
        worker->setFuture(QtConcurrent::run([path = output->package.path, lease = output->package.lease] {
            (void)lease;
            const auto image = ModelPreviewService::extract3mfThumbnail(path);
            return image.isNull() ? QString{} :
                thumbnailUrl(image.scaled(128, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }));
    }

    if (!thumbnail.package.isEmpty()) return thumbnail.package;
    if (!thumbnail.scene) thumbnail.scene = makePlateSceneThumbnail(id);
    return *thumbnail.scene;
}

QString SlicingPreviewBridge::makePlateSceneThumbnail(DBInstanceID id) const {
    auto* document = DocumentManager::instance();
    const auto bed = document->getDB<PrintBedDB>(id);
    if (!bed || bed->getWidth() <= 0 || bed->getHeight() <= 0) return {};
    Vector3 center;
    try {
        center = bed->getCenter() + PrintBedPlacementUtil::sceneOffset(*bed);
    } catch (const std::invalid_argument&) {
        return {};
    }
    const auto scale = std::min(112.0 / bed->getWidth(), 84.0 / bed->getHeight());
    const QRectF outline(64 - bed->getWidth() * scale / 2, 48 - bed->getHeight() * scale / 2,
                         bed->getWidth() * scale, bed->getHeight() * scale);
    QImage image(128, 96, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#363b41"));
        painter.drawRoundedRect(outline, 4, 4);
        painter.setClipRect(outline.adjusted(2, 2, -2, -2));
        painter.setPen(QColor("#747a81"));
        for (int i = 1; i < 8; ++i) {
            const auto x = outline.left() + i * outline.width() / 8;
            const auto y = outline.top() + i * outline.height() / 8;
            painter.drawLine(QPointF(x, outline.top()), QPointF(x, outline.bottom()));
            painter.drawLine(QPointF(outline.left(), y), QPointF(outline.right(), y));
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#eef0f3"));
        for (const auto& entry : document->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB)) {
            const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(entry);
            if (!model || !model->getVisible() || model->getParentPrintBedDBId() != id) continue;
            const auto bounds = model->worldBounds();
            if (bounds.valid)
                painter.drawRect(QRectF(64 + (bounds.min.x - center.x) * scale,
                                       48 - (bounds.max.y - center.y) * scale,
                                       (bounds.max.x - bounds.min.x) * scale,
                                       (bounds.max.y - bounds.min.y) * scale));
        }
    }
    return thumbnailUrl(image);
}

void SlicingPreviewBridge::fitPlateView(qulonglong viewId, double availableWidth) {
    auto* document = DocumentManager::instance();
    const auto window = document->getDB<WindowDB>(DBInstanceID(viewId));
    const auto camera = window ? window->getCamera() : nullptr;
    if (!camera) return;
    const auto scope = window->platePreview();
    const auto viewport = window->getViewportSize();
    if (scope.scope == WindowDB::PlatePreviewScope::Unrestricted || viewport.x < 1 || viewport.y < 1) return;
    const float width = std::clamp(float(availableWidth), viewport.x * 0.25f, viewport.x);
    const float horizontalShare = width / viewport.y;
    const float verticalShare = std::max(0.4f, 1.0f - 160.0f / viewport.y);

    const auto toQt = [](const Vector3& v) { return QVector3D(v.x, v.y, v.z); };
    const auto fromQt = [](const QVector3D& v) { return Vector3(v.x(), v.y(), v.z()); };
    const auto backward = (toQt(camera->getPosition()) - toQt(camera->getTarget())).normalized();
    const auto right = QVector3D::crossProduct(toQt(camera->getUpVector()), backward).normalized();
    const auto up = QVector3D::crossProduct(backward, right);
    if (up.isNull()) return;
    QVector3D minimum, maximum;
    bool found = false;
    for (const auto type : {AppDBTypes::PRINT_BED_DB, AppDBTypes::MODEL_INSTANCE_DB}) {
        for (const auto& entry : document->getDBInstancesByType(type)) {
            const auto actor = std::dynamic_pointer_cast<ActorDB>(entry);
            if (!actor || !actor->getVisible() || !GeoPlatform::Rendering::includesPlatePreviewObject(scope, *actor)) continue;
            const auto bounds = actor->worldBounds();
            if (!bounds.valid) continue;
            for (const float x : {bounds.min.x, bounds.max.x})
                for (const float y : {bounds.min.y, bounds.max.y})
                    for (const float z : {bounds.min.z, bounds.max.z}) {
                        const QVector3D point(x, y, z);
                        const auto project = [&](const QVector3D& axis) { return QVector3D::dotProduct(point, axis); };
                        const QVector3D p(project(right), project(up), project(backward));
                        minimum = found ? QVector3D(std::min(minimum.x(), p.x()), std::min(minimum.y(), p.y()),
                                                    std::min(minimum.z(), p.z())) : p;
                        maximum = found ? QVector3D(std::max(maximum.x(), p.x()), std::max(maximum.y(), p.y()),
                                                    std::max(maximum.z(), p.z())) : p;
                        found = true;
                    }
        }
    }
    if (!found) return;
    const auto center = (minimum + maximum) * 0.5f;
    const auto extent = maximum - minimum;
    const float halfHeight = 0.55f * std::max(extent.x() / horizontalShare, extent.y() / verticalShare);
    const float fov = std::clamp(camera->getFieldOfView(), 1.0f, 175.0f);
    constexpr float pi = 3.14159265358979323846f;
    const float distance = std::max(1.0f, halfHeight / std::tan(fov * pi / 360.0f) + extent.z() * 0.5f);
    const float shift = halfHeight * (viewport.x - width) / viewport.y;
    const auto target = right * (center.x() + shift) + up * center.y() + backward * center.z();
    TransientUpdateGuard transient;
    camera->setOrthographicSize(halfHeight * 2.0f);
    camera->setTarget(fromQt(target));
    camera->setPosition(fromQt(target + backward * distance));
    camera->syncOrbitParametersFromPosition();
}

QString SlicingPreviewBridge::previewArtifactPath() const {
    if (auto preview = getCurrentPreview()) {
        const QString path = QString::fromStdString(preview->getPreviewArtifactPath());
        if (!path.isEmpty()) {
            return path;
        }
    }
    return m_previewArtifactPath;
}

QString SlicingPreviewBridge::printOutputPath() const {
    return resolveCurrentPrintOutputPath();
}

QString SlicingPreviewBridge::printPackagePath() const {
    return resolveCurrentPrintOutputPath(QStringLiteral("gcode-3mf"));
}

bool SlicingPreviewBridge::printOutputReady() const {
    if (m_currentOutput && m_currentOutput->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Calibration &&
        (!m_currentOutput->calibrationValidity || !m_currentOutput->calibrationValidity->load())) return false;
    return GeoPlatform::SliceOutputRecord::readable(printOutputPath()) || GeoPlatform::SliceOutputRecord::readable(printPackagePath());
}

bool SlicingPreviewBridge::printPackageExportAvailable() const {
    return canExportPrintOutput(QStringLiteral("gcode-3mf"));
}

bool SlicingPreviewBridge::resliceAvailable() const {
    return canResliceCurrentModel();
}

bool SlicingPreviewBridge::isValidPreviewPanelViewType(const QString& viewType) const {
    return GeoPlatform::slicingPreviewViewDescriptorForId(viewType) != nullptr;
}

std::optional<GeoPlatform::ToolpathPreviewColorMode>
SlicingPreviewBridge::previewPanelColorModeForViewType(const QString& viewType) {
    return GeoPlatform::slicingPreviewColorModeForViewType(viewType);
}

static QString colorToHex(const Vector4& color) {
    const auto clampChannel = [](float value) {
        return std::clamp(static_cast<int>(std::round(value * 255.0f)), 0, 255);
    };
    return QColor(clampChannel(color.x), clampChannel(color.y), clampChannel(color.z)).name(QColor::HexRgb);
}

static QString compactDuration(double seconds) {
    const qlonglong totalSeconds = std::max<qlonglong>(0, std::llround(seconds));
    const qlonglong hours = totalSeconds / 3600;
    const qlonglong minutes = (totalSeconds % 3600) / 60;
    const qlonglong remainingSeconds = totalSeconds % 60;
    if (hours > 0) {
        return QStringLiteral("%1h %2m").arg(hours).arg(minutes);
    }
    if (minutes > 0) {
        return QStringLiteral("%1m %2s").arg(minutes).arg(remainingSeconds);
    }
    return QStringLiteral("%1s").arg(remainingSeconds);
}

static QString percentOf(double value, double total) {
    return QStringLiteral("%1%").arg(total > 0.0 ? 100.0 * value / total : 0.0, 0, 'f', 1);
}

static QString filamentUsageText(double volumeMm3,
                                 const GeoPlatform::ToolpathPreviewFilament& filament) {
    constexpr double pi = 3.14159265358979323846;
    const double areaMm2 = pi * filament.diameterMm * filament.diameterMm / 4.0;
    const double lengthM = areaMm2 > 0.0 ? volumeMm3 / areaMm2 / 1000.0 : 0.0;
    const double weightG = volumeMm3 * filament.density / 1000.0;
    return QStringLiteral("%1 m\n%2 g").arg(lengthM, 0, 'f', 2).arg(weightG, 0, 'f', 2);
}

static QVariantMap summaryRow(const QString& label, const QString& value) {
    QVariantMap row;
    row.insert(QStringLiteral("label"), label);
    row.insert(QStringLiteral("value"), value);
    return row;
}

struct RangeDescription {
    QString title;
    float minimum = 0.0f;
    float maximum = 0.0f;
    int decimals = 0;
    bool logarithmic = false;
    bool showTravelOption = false;
};

static std::optional<RangeDescription> rangeDescription(
    const QString& viewType,
    const GeoPlatform::ToolpathPreviewStats& stats) {
    if (viewType == QStringLiteral("speed"))
        return RangeDescription{QStringLiteral("Speed (mm/s)"), stats.minSpeedMmS, stats.maxSpeedMmS, 0, false, true};
    if (viewType == QStringLiteral("actualSpeed"))
        return RangeDescription{QStringLiteral("Actual Speed (mm/s)"), stats.minActualSpeedMmS, stats.maxActualSpeedMmS, 0, false, true};
    if (viewType == QStringLiteral("acceleration"))
        return RangeDescription{QStringLiteral("Acceleration (mm/s²)"), stats.minAccelerationMmS2, stats.maxAccelerationMmS2, 0, false, true};
    if (viewType == QStringLiteral("jerk"))
        return RangeDescription{QStringLiteral("Jerk (mm/s)"), stats.minJerkMmS, stats.maxJerkMmS, 1, false, true};
    if (viewType == QStringLiteral("layerHeight"))
        return RangeDescription{QStringLiteral("Layer height (mm)"), stats.minLayerHeightMm, stats.maxLayerHeightMm, 2, false, false};
    if (viewType == QStringLiteral("lineWidth"))
        return RangeDescription{QStringLiteral("Line width (mm)"), stats.minWidthMm, stats.maxWidthMm, 2, false, false};
    if (viewType == QStringLiteral("volumetricFlow"))
        return RangeDescription{QStringLiteral("Volumetric flow rate (mm³/s)"), stats.minVolumetricFlow, stats.maxVolumetricFlow, 2, false, false};
    if (viewType == QStringLiteral("actualVolumetricFlow"))
        return RangeDescription{QStringLiteral("Actual volumetric flow rate (mm³/s)"), stats.minActualVolumetricFlow, stats.maxActualVolumetricFlow, 2, false, false};
    if (viewType == QStringLiteral("layerTime"))
        return RangeDescription{QStringLiteral("Layer Time"), stats.minLayerTimeS, stats.maxLayerTimeS, 1, false, false};
    if (viewType == QStringLiteral("layerTimeLog"))
        return RangeDescription{QStringLiteral("Layer Time (log)"), stats.minLayerTimeS, stats.maxLayerTimeS, 1, true, false};
    if (viewType == QStringLiteral("fanSpeed"))
        return RangeDescription{QStringLiteral("Fan speed (%)"), stats.minFanSpeedPercent, stats.maxFanSpeedPercent, 0, false, false};
    if (viewType == QStringLiteral("temperature"))
        return RangeDescription{QStringLiteral("Temperature (°C)"), stats.minTemperatureC, stats.maxTemperatureC, 0, false, false};
    if (viewType == QStringLiteral("pressureAdvance"))
        return RangeDescription{QStringLiteral("Pressure Advance"), stats.minPressureAdvance, stats.maxPressureAdvance, 3, false, false};
    return std::nullopt;
}

static QVariantMap legendItemToVariant(const GeoPlatform::ToolpathPreviewLegendItem& item) {
    QVariantMap map;
    map.insert(QStringLiteral("id"), QString::fromStdString(item.id));
    map.insert(QStringLiteral("label"), QString::fromStdString(item.label));
    map.insert(QStringLiteral("color"), colorToHex(item.colorRgba));
    map.insert(QStringLiteral("group"), QString::fromUtf8(GeoPlatform::ToolpathPreviewUtils::legendGroupName(item.group)));
    map.insert(QStringLiteral("rawId"), static_cast<int>(item.rawId));
    map.insert(QStringLiteral("count"), item.segmentCount);
    map.insert(QStringLiteral("visible"), item.visible);
    return map;
}

static QString formatPreviewRange(float value, const QString& unit) {
    if (!std::isfinite(value) || value <= 0.0f) {
        return QStringLiteral("0 %1").arg(unit);
    }
    return QStringLiteral("%1 %2").arg(value, 0, 'f', value >= 100.0f ? 0 : 1).arg(unit);
}

static std::vector<GeoPlatform::ToolpathPreviewLegendItem> buildLegendItemsForViewType(
    const GeoPlatform::ToolpathPreviewDB& preview,
    const QString& viewType) {
    std::vector<GeoPlatform::ToolpathPreviewLegendItem> items;
    if (viewType == QStringLiteral("filament")) {
        return GeoPlatform::ToolpathPreviewUtils::buildLegendItems(
            preview,
            GeoPlatform::ToolpathPreviewLegendGroupKind::Filament);
    }
    if (viewType == QStringLiteral("lineType")) {
        items = GeoPlatform::ToolpathPreviewUtils::buildLegendItems(
            preview,
            GeoPlatform::ToolpathPreviewLegendGroupKind::FeatureType);
        auto moveItems = GeoPlatform::ToolpathPreviewUtils::buildLegendItems(
            preview,
            GeoPlatform::ToolpathPreviewLegendGroupKind::MoveType);
        items.insert(items.end(), moveItems.begin(), moveItems.end());
        // Z-seam markers (OrcaSlicer "options"): a non-drawable move, so it is not a role — add it as
        // its own legend row (colour #E6E6E6) when the model has any.
        std::size_t seamCount = 0;
        for (const auto& opt : preview.getOptions()) {
            if (opt.kind == GeoPlatform::ToolpathEventKind::Seam) {
                ++seamCount;
            }
        }
        if (seamCount > 0) {
            GeoPlatform::ToolpathPreviewLegendItem seam;
            seam.id = "move.seam";
            seam.label = "Seam";
            seam.colorRgba = Vector4(GeoPlatform::kSeamMarkerGrey, GeoPlatform::kSeamMarkerGrey,
                                     GeoPlatform::kSeamMarkerGrey, 1.0f);
            seam.group = GeoPlatform::ToolpathPreviewLegendGroupKind::MoveType;
            seam.rawId = static_cast<std::uint32_t>(GeoPlatform::ToolpathEventKind::Seam);
            seam.segmentCount = static_cast<int>(seamCount);
            seam.visible = preview.getShowSeam();
            items.push_back(seam);
        }
        return items;
    }
    if (viewType == QStringLiteral("tool")) {
        return GeoPlatform::ToolpathPreviewUtils::buildLegendItems(
            preview,
            GeoPlatform::ToolpathPreviewLegendGroupKind::Tool);
    }
    return items;
}

bool SlicingPreviewBridge::applyPreviewPanelRenderStateForViewType(
    const QString& viewType,
    bool restoreFeatureVisibility,
    bool logWhenUnavailable) {
    const auto colorMode = previewPanelColorModeForViewType(viewType);
    if (!colorMode) {
        if (logWhenUnavailable) {
            LOG_ERROR("SlicingPreviewBridge: viewType={} has no render color mapping",
                      viewType.toStdString());
        }
        return false;
    }
    auto preview = getCurrentPreview();
    if (!preview) {
        if (logWhenUnavailable) {
            LOG_DEBUG("SlicingPreviewBridge: no current preview while selecting viewType={}",
                      viewType.toStdString());
        }
        return false;
    }

    bool colorChanged = false;
    if (preview->getColorMode() != *colorMode) {
        preview->setColorMode(*colorMode);
        colorChanged = true;
    }

    bool visibilityChanged = false;
    if (restoreFeatureVisibility &&
        *colorMode == GeoPlatform::ToolpathPreviewColorMode::FeatureType) {
        std::vector<std::uint8_t> roles;
        roles.reserve(preview->getStats().features.size());
        for (const auto& feature : preview->getStats().features) {
            roles.push_back(feature.extrusionRole);
        }
        std::sort(roles.begin(), roles.end());
        roles.erase(std::unique(roles.begin(), roles.end()), roles.end());
        visibilityChanged = preview->setExtrusionRolesVisible(roles, true);
    }

    if (colorChanged) {
        emit colorModeChanged();
    }
    if (visibilityChanged) {
        emit pathVisibilityChanged();
        emit previewLegendItemsChanged();
    }
    return true;
}

void SlicingPreviewBridge::setPreviewInspectorOpen(bool open) {
    if (m_previewInspectorOpen == open) return;
    m_previewInspectorOpen = open;
    emit previewInspectorOpenChanged();
}
void SlicingPreviewBridge::setPreviewInspectorTab(const QString& tab) {
    if (tab != QStringLiteral("types") && tab != QStringLiteral("gcode")) return;
    setPreviewPanelFolded(false);
    if (m_previewInspectorTab == tab) return;
    m_previewInspectorTab = tab;
    emit previewInspectorTabChanged();
}
void SlicingPreviewBridge::togglePreviewInspector() {
    setPreviewInspectorOpen(!m_previewInspectorOpen);
}
void SlicingPreviewBridge::navigateGCode(bool layerStart) {
    const auto preview = getCurrentPreview();
    if (!preview) return;
    const auto layer = preview->getCurrentLayer();
    const auto step = layerStart ? 0 : preview->getCurrentStep();
    const auto line = preview->sourceLineForPosition(layer, step, layerStart);
    const auto label = !line ? tr("Layer %1 · No G-code source for this position").arg(layer+1)
        : layerStart ? tr("Layer %1 · First command · G-code line %2").arg(layer+1).arg(line)
        : step < 0 ? tr("Layer %1 · Last command · G-code line %2").arg(layer+1).arg(line)
        : tr("Layer %1 · Step %2 · G-code line %3").arg(layer+1).arg(step+1).arg(line);
    m_gcodeLines->navigate(line, label);
}

void SlicingPreviewBridge::setPreviewInspectModifierPressed(bool pressed) {
    pressed = pressed && m_previewPanelVisible;
    if (m_previewInspectModifierPressed == pressed) return;
    m_previewInspectModifierPressed = pressed;
    emit previewInspectModifierPressedChanged();
}

void SlicingPreviewBridge::setPreviewCursorSnapEnabled(bool enabled) {
    if (m_previewCursorSnapEnabled == enabled) return;
    m_previewCursorSnapEnabled = enabled;
    emit previewCursorSnapEnabledChanged();
}

void SlicingPreviewBridge::setPreviewPanelVisible(bool visible) {
    if (m_previewPanelVisible == visible) {
        return;
    }
    m_previewPanelVisible = visible;
    // Each preview session starts with the normal pointer. Key releases within
    // a session keep the user's cursor preference.
    setPreviewInspectModifierPressed(false);
    setPreviewCursorSnapEnabled(false);
    emit previewPanelVisibleChanged();
}

void SlicingPreviewBridge::setPreviewPanelFolded(bool folded) {
    if (m_previewPanelFolded == folded) {
        return;
    }
    m_previewPanelFolded = folded;
    emit previewPanelFoldedChanged();
}

bool SlicingPreviewBridge::setPreviewPanelViewType(const QString& viewType) {
    if (!isValidPreviewPanelViewType(viewType)) {
        LOG_ERROR("SlicingPreviewBridge::setPreviewPanelViewType invalid viewType={}",
                  viewType.toStdString());
        return false;
    }
    const bool viewChanged = m_previewPanelViewType != viewType;
    // Apply the renderer state first. The QML selection notification is emitted only after the
    // corresponding DB state has been reconciled, so UI and renderer cannot report different modes.
    applyPreviewPanelRenderStateForViewType(viewType, viewChanged, true);
    if (!viewChanged) {
        return true;
    }
    m_previewPanelViewType = viewType;
    emit previewPanelViewTypeChanged();
    return true;
}

void SlicingPreviewBridge::setPreviewDetailsVisible(bool visible) {
    if (m_previewDetailsVisible == visible) {
        return;
    }
    m_previewDetailsVisible = visible;
    emit previewDetailsVisibleChanged();
}

QVariantList SlicingPreviewBridge::previewPanelViewTypes() const {
    QVariantList result;
    const auto append = [&result](const GeoPlatform::SlicingPreviewViewDescriptor& descriptor) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), QString::fromLatin1(descriptor.id));
        item.insert(QStringLiteral("label"), QString::fromLatin1(descriptor.label));
        item.insert(QStringLiteral("layoutKind"), QString::fromLatin1(descriptor.layoutKind));
        result.append(item);
    };
    const auto preview = getCurrentPreview();
    if (!preview) {
        return result;
    }
    for (const auto type : preview->getSupportedViewTypes()) {
        if (const auto* descriptor = GeoPlatform::slicingPreviewViewDescriptorForType(type)) {
            append(*descriptor);
        }
    }
    return result;
}

QVariantMap SlicingPreviewBridge::previewPanelData(const QString& viewType) const {
    QVariantMap result;
    const auto* descriptor = GeoPlatform::slicingPreviewViewDescriptorForId(viewType);
    result.insert(QStringLiteral("viewType"), viewType);
    result.insert(QStringLiteral("layoutKind"),
                  descriptor ? QString::fromLatin1(descriptor->layoutKind) : QString());
    result.insert(QStringLiteral("preferredWidth"), descriptor ? descriptor->preferredWidth : 330);
    if (!descriptor) {
        return result;
    }

    const auto preview = getCurrentPreview();
    if (!preview) {
        return result;
    }
    const auto& stats = preview->getStats();

    // Process options use the same row contract/delegate as the existing feature legend.
    QVariantList optionRows;
    std::size_t cuts = 0, finishBlocks = 0;
    double tailLength = 0, finishLength = 0;
    for (const auto& event : preview->getOptions()) {
        if (event.kind != GeoPlatform::ToolpathEventKind::FiberCut) continue;
        ++cuts;
        if (event.fiberRoute) {
            const auto lengths = GeoPlatform::ToolpathPreviewUtils::fiberRouteLengths(*preview, *event.fiberRoute);
            tailLength += lengths.first;
            finishLength += lengths.second;
            finishBlocks += !event.fiberRoute->finishRanges.empty();
        }
    }
    const auto optionRow = [&](const QString& id, const QString& label, const QString& color,
                               bool visible, const QString& measurement) {
        QVariantMap row;
        row.insert(QStringLiteral("id"), id);
        row.insert(QStringLiteral("label"), label);
        row.insert(QStringLiteral("color"), color);
        row.insert(QStringLiteral("visible"), visible);
        row.insert(QStringLiteral("displayEnabled"), true);
        row.insert(QStringLiteral("time"), QString());
        row.insert(QStringLiteral("percent"), QString());
        row.insert(QStringLiteral("usagePrimary"), measurement);
        row.insert(QStringLiteral("usageSecondary"), QString());
        optionRows.append(row);
    };
    if (cuts) {
        optionRow(QStringLiteral("move.fiberCuts"), tr("Fiber cut points"), QStringLiteral("#ff8c28"),
                  preview->getShowFiberCutPoints(), tr("%1 cuts").arg(cuts));
        optionRow(QStringLiteral("move.fiberTail"), tr("Highlight fiber remaining after cut"), QStringLiteral("#b450e6"),
                  preview->getHighlightFiberTail(), QStringLiteral("%1 mm").arg(tailLength, 0, 'f', 2));
        optionRow(QStringLiteral("move.fiberProcess"), tr("Additional travel"), QStringLiteral("#469bff"),
                  preview->getShowFiberProcess(), tr("%1 mm\n%2 segments").arg(finishLength, 0, 'f', 2).arg(finishBlocks));
    } else {
        // SDK phases remain useful when source capture or local annotations are
        // unavailable. Keep their display controls without inventing route data.
        const auto& segments = preview->getSegments();
        if (std::any_of(segments.begin(), segments.end(), GeoPlatform::ToolpathPreviewUtils::isFiberTail))
            optionRow(QStringLiteral("move.fiberTail"), tr("Highlight fiber remaining after cut"), QStringLiteral("#b450e6"),
                      preview->getHighlightFiberTail(), {});
        if (std::any_of(segments.begin(), segments.end(), GeoPlatform::ToolpathPreviewUtils::isFiberFinish))
            optionRow(QStringLiteral("move.fiberProcess"), tr("Additional travel"), QStringLiteral("#469bff"),
                      preview->getShowFiberProcess(), {});
    }
    result.insert(QStringLiteral("optionRows"), optionRows);

    if (viewType == QStringLiteral("summary")) {
        QVariantList rows;
        rows.append(summaryRow(QStringLiteral("Total"),
                               QStringLiteral("%1 m / %2 g")
                                   .arg(stats.totalFilamentLengthMm / 1000.0, 0, 'f', 2)
                                   .arg(stats.totalFilamentWeightG, 0, 'f', 2)));
        rows.append(summaryRow(QStringLiteral("Cost"),
                               QString::number(stats.totalFilamentCost, 'f', 2)));
        rows.append(summaryRow(QStringLiteral("Total time"),
                               compactDuration(stats.totalTimeS)));
        result.insert(QStringLiteral("summaryRows"), rows);
        return result;
    }

    if (viewType == QStringLiteral("lineType")) {
        QVariantList rows;
        const auto legendItems = GeoPlatform::ToolpathPreviewUtils::buildLegendItems(
            *preview, GeoPlatform::ToolpathPreviewLegendGroupKind::FeatureType);
        for (const auto& feature : stats.features) {
            const auto legend = std::find_if(legendItems.begin(), legendItems.end(),
                                             [&feature](const auto& item) {
                                                 return item.rawId == feature.extrusionRole;
                                             });
            if (legend == legendItems.end()) {
                continue;
            }
            QVariantMap row;
            row.insert(QStringLiteral("id"), QString::fromStdString(legend->id));
            row.insert(QStringLiteral("color"), colorToHex(legend->colorRgba));
            row.insert(QStringLiteral("label"), QString::fromStdString(legend->label));
            row.insert(QStringLiteral("time"), compactDuration(feature.durationS));
            row.insert(QStringLiteral("percent"), percentOf(feature.durationS, stats.totalTimeS));
            row.insert(QStringLiteral("usagePrimary"),
                       QStringLiteral("%1 m").arg(feature.filamentLengthM, 0, 'f', 2));
            row.insert(QStringLiteral("usageSecondary"),
                       QStringLiteral("%1 g").arg(feature.filamentWeightG, 0, 'f', 2));
            row.insert(QStringLiteral("visible"), legend->visible);
            row.insert(QStringLiteral("displayEnabled"), true);
            rows.append(row);
        }

        for (const auto kind : {GeoPlatform::ToolpathPreviewOptionKind::Travel,
                                GeoPlatform::ToolpathPreviewOptionKind::Wipe,
                                GeoPlatform::ToolpathPreviewOptionKind::Seam}) {
            const auto option = std::find_if(stats.options.begin(), stats.options.end(),
                                             [kind](const auto& value) { return value.kind == kind; });
            if (option == stats.options.end() ||
                (option->occurrenceCount == 0 && option->durationS <= 0.0 && option->distanceMm <= 0.0)) {
                continue;
            }
            const bool seam = kind == GeoPlatform::ToolpathPreviewOptionKind::Seam;
            const bool wipe = kind == GeoPlatform::ToolpathPreviewOptionKind::Wipe;
            QVariantMap row;
            row.insert(QStringLiteral("id"), seam ? QStringLiteral("move.seam")
                                                   : wipe ? QStringLiteral("move.wipe")
                                                          : QStringLiteral("move.travel"));
            row.insert(QStringLiteral("color"), seam
                ? QStringLiteral("#e6e6e6")
                : colorToHex(GeoPlatform::ToolpathPreviewUtils::featureTypeColorRgba(
                      0, wipe ? GeoPlatform::ToolpathMotionKind::Wipe
                              : GeoPlatform::ToolpathMotionKind::Travel)));
            row.insert(QStringLiteral("label"), seam ? QStringLiteral("Seam")
                                                       : wipe ? QStringLiteral("Wipe")
                                                              : QStringLiteral("Travel"));
            row.insert(QStringLiteral("time"), compactDuration(option->durationS));
            row.insert(QStringLiteral("percent"), percentOf(option->durationS, stats.totalTimeS));
            row.insert(QStringLiteral("usagePrimary"),
                       QStringLiteral("%1 m").arg(option->distanceMm / 1000.0, 0, 'f', 2));
            row.insert(QStringLiteral("usageSecondary"),
                       QStringLiteral("%1 occurrences").arg(option->occurrenceCount));
            row.insert(QStringLiteral("visible"), seam ? preview->getShowSeam()
                                                        : wipe ? true : preview->getShowTravel());
            row.insert(QStringLiteral("displayEnabled"), !wipe);
            rows.append(row);
        }
        using DiagnosticKind = GeoPlatform::FiberDiagnosticKind;
        const auto diagnostic_row = [&](DiagnosticKind kind, const QString& id,
                                        const QString& label, const QString& color, const QString& description) {
            const auto count = std::count_if(preview->getFiberFillDiagnostics().begin(),
                preview->getFiberFillDiagnostics().end(), [kind](const auto& value) { return value.kind == kind; });
            if (!count) return;
            QVariantMap row;
            row.insert(QStringLiteral("id"), id);
            row.insert(QStringLiteral("label"), label);
            row.insert(QStringLiteral("color"), color);
            row.insert(QStringLiteral("visible"), preview->getShowFiberDiagnostics() &&
                       !(preview->getHiddenFiberDiagnosticKinds() & (1u << unsigned(kind))));
            row.insert(QStringLiteral("displayEnabled"), true);
            row.insert(QStringLiteral("time"), QString());
            row.insert(QStringLiteral("percent"), QString());
            row.insert(QStringLiteral("usagePrimary"), description.arg(count));
            row.insert(QStringLiteral("usageSecondary"), QString());
            rows.append(row);
        };
        diagnostic_row(DiagnosticKind::RejectedPath, QStringLiteral("diagnostic.fiberRejected"),
                       tr("Rejected fiber paths (debug)"), QStringLiteral("#ff8000"), tr("%1 candidate paths"));
        diagnostic_row(DiagnosticKind::OriginalContourRegion, QStringLiteral("diagnostic.fiberOriginalRegion"),
                       tr("Original contour regions (debug)"), QStringLiteral("#00c8e6"), tr("%1 regions (including holes)"));
        diagnostic_row(DiagnosticKind::ContourCandidate, QStringLiteral("diagnostic.fiberCandidate"),
                       tr("Original contour candidates (debug)"), QStringLiteral("#b480ff"), tr("%1 paths"));
        diagnostic_row(DiagnosticKind::RoundedContourCandidate, QStringLiteral("diagnostic.fiberRoundedCandidate"),
                       tr("Rounded contour candidates (debug)"), QStringLiteral("#60df80"), tr("%1 paths"));
        diagnostic_row(DiagnosticKind::MissingContourRegion, QStringLiteral("diagnostic.fiberMissingRegion"),
                       tr("Regions without contour candidates (debug)"), QStringLiteral("#ff3030"), tr("%1 unlaid regions (recorded by reason)"));
        rows.append(optionRows);
        result.insert(QStringLiteral("optionRows"), QVariantList{});
        result.insert(QStringLiteral("featureRows"), rows);
        return result;
    }

    if (viewType == QStringLiteral("filament")) {
        const auto positive = [](double value) { return value > 0.0; };
        const bool hasModel = std::any_of(stats.filamentUsage.begin(), stats.filamentUsage.end(),
                                         [&](const auto& usage) { return positive(usage.modelVolumeMm3); });
        const bool hasSupport = std::any_of(stats.filamentUsage.begin(), stats.filamentUsage.end(),
                                           [&](const auto& usage) { return positive(usage.supportVolumeMm3); });
        const bool hasFlushed = std::any_of(stats.filamentUsage.begin(), stats.filamentUsage.end(),
                                           [&](const auto& usage) { return positive(usage.flushedVolumeMm3); });
        const bool hasTower = std::any_of(stats.filamentUsage.begin(), stats.filamentUsage.end(),
                                         [&](const auto& usage) { return positive(usage.towerVolumeMm3); });
        const bool hasTotal = hasSupport || hasFlushed || hasTower;
        QVariantList columns;
        const auto appendColumn = [&columns](const char* id, const char* label, bool present) {
            if (!present) return;
            QVariantMap column;
            column.insert(QStringLiteral("id"), QString::fromLatin1(id));
            column.insert(QStringLiteral("label"), QString::fromLatin1(label));
            columns.append(column);
        };
        appendColumn("model", "Model", hasModel);
        appendColumn("support", "Support", hasSupport);
        appendColumn("flushed", "Flushed", hasFlushed);
        appendColumn("tower", "Tower", hasTower);
        appendColumn("total", "Total", hasTotal);

        QVariantList rows;
        auto usages = stats.filamentUsage;
        std::sort(usages.begin(), usages.end(), [](const auto& lhs, const auto& rhs) {
            return lhs.filamentId < rhs.filamentId;
        });
        for (const auto& usage : usages) {
            const auto filament = std::find_if(preview->getFilaments().begin(), preview->getFilaments().end(),
                                               [&usage](const auto& item) { return item.id == usage.filamentId; });
            if (filament == preview->getFilaments().end()) {
                continue;
            }
            const auto previewColor = std::find_if(preview->getColors().begin(), preview->getColors().end(),
                                                   [&usage](const auto& item) {
                                                       return item.filamentId == usage.filamentId;
                                                   });
            const bool displayEnabled = previewColor != preview->getColors().end();
            QVariantMap row;
            row.insert(QStringLiteral("id"), displayEnabled
                ? QStringLiteral("filament.color.%1").arg(previewColor->id)
                : QStringLiteral("filament.%1").arg(usage.filamentId));
            row.insert(QStringLiteral("color"), colorToHex(displayEnabled
                ? previewColor->colorRgba : filament->colorRgba));
            row.insert(QStringLiteral("label"), displayEnabled && !previewColor->name.empty()
                ? QString::fromStdString(previewColor->name)
                : QStringLiteral("Filament %1").arg(usage.filamentId));
            row.insert(QStringLiteral("model"), filamentUsageText(usage.modelVolumeMm3, *filament));
            row.insert(QStringLiteral("support"), filamentUsageText(usage.supportVolumeMm3, *filament));
            row.insert(QStringLiteral("flushed"), filamentUsageText(usage.flushedVolumeMm3, *filament));
            row.insert(QStringLiteral("tower"), filamentUsageText(usage.towerVolumeMm3, *filament));
            row.insert(QStringLiteral("total"), filamentUsageText(usage.totalVolumeMm3, *filament));
            row.insert(QStringLiteral("visible"), displayEnabled
                ? preview->isPreviewColorIdVisible(previewColor->id) : true);
            row.insert(QStringLiteral("displayEnabled"), displayEnabled);
            rows.append(row);
        }

        QVariantList footerRows;
        footerRows.append(summaryRow(QStringLiteral("Filament changes"),
                                     QString::number(stats.totalFilamentChanges)));
        footerRows.append(summaryRow(QStringLiteral("Tool changes"),
                                     QString::number(stats.totalToolChanges)));
        footerRows.append(summaryRow(QStringLiteral("Cost"),
                                     QString::number(stats.totalFilamentCost, 'f', 2)));
        result.insert(QStringLiteral("filamentRows"), rows);
        result.insert(QStringLiteral("usageColumns"), columns);
        result.insert(QStringLiteral("footerRows"), footerRows);
        const int preferredWidth = 420 + 84 * (static_cast<int>(columns.size()) - 1);
        result.insert(QStringLiteral("preferredWidth"), std::clamp(preferredWidth, 420, 640));
        return result;
    }

    if (const auto range = rangeDescription(viewType, stats)) {
        QVariantList rows;
        for (int index = 10; index >= 0; --index) {
            const double normalized = static_cast<double>(index) / 10.0;
            double value = range->minimum + normalized * (range->maximum - range->minimum);
            if (range->logarithmic) {
                const double logMinimum = std::log1p(std::max(range->minimum, 0.0f));
                const double logMaximum = std::log1p(std::max(range->maximum, 0.0f));
                value = std::expm1(logMinimum + normalized * (logMaximum - logMinimum));
            }
            QVariantMap row;
            row.insert(QStringLiteral("color"), colorToHex(
                GeoPlatform::ToolpathPreviewUtils::rangeColorRgba(static_cast<float>(normalized))));
            row.insert(QStringLiteral("label"), QString::number(value, 'f', range->decimals));
            rows.append(row);
        }
        if (range->showTravelOption) {
            QVariantMap option;
            option.insert(QStringLiteral("id"), QStringLiteral("move.travel"));
            option.insert(QStringLiteral("color"), colorToHex(
                GeoPlatform::ToolpathPreviewUtils::featureTypeColorRgba(
                    0, GeoPlatform::ToolpathMotionKind::Travel)));
            option.insert(QStringLiteral("label"), QStringLiteral("Travel"));
            option.insert(QStringLiteral("visible"), preview->getShowTravel());
            option.insert(QStringLiteral("displayEnabled"), true);
            option.insert(QStringLiteral("time"), QString());
            option.insert(QStringLiteral("percent"), QString());
            option.insert(QStringLiteral("usagePrimary"), QString());
            option.insert(QStringLiteral("usageSecondary"), QString());
            optionRows.prepend(option);
        }
        result.insert(QStringLiteral("rangeTitle"), range->title);
        result.insert(QStringLiteral("rangeRows"), rows);
        result.insert(QStringLiteral("optionRows"), optionRows);
    }
    return result;
}

bool SlicingPreviewBridge::setPreviewPanelRowVisible(const QString& viewType,
                                                     const QString& rowId,
                                                     bool visible) {
    const auto preview = getCurrentPreview();
    if (!preview || !GeoPlatform::slicingPreviewViewDescriptorForId(viewType)) {
        return false;
    }

    bool changed = false;
    if (rowId == QStringLiteral("diagnostic.fiberRejected") ||
        rowId == QStringLiteral("diagnostic.fiberOriginalRegion") ||
        rowId == QStringLiteral("diagnostic.fiberMissingRegion") ||
        rowId == QStringLiteral("diagnostic.fiberCandidate") ||
        rowId == QStringLiteral("diagnostic.fiberRoundedCandidate")) {
        const auto kind = rowId == QStringLiteral("diagnostic.fiberCandidate")
            ? GeoPlatform::FiberDiagnosticKind::ContourCandidate
            : rowId == QStringLiteral("diagnostic.fiberRoundedCandidate")
                ? GeoPlatform::FiberDiagnosticKind::RoundedContourCandidate
            : rowId == QStringLiteral("diagnostic.fiberOriginalRegion")
            ? GeoPlatform::FiberDiagnosticKind::OriginalContourRegion
            : rowId == QStringLiteral("diagnostic.fiberMissingRegion")
                ? GeoPlatform::FiberDiagnosticKind::MissingContourRegion : GeoPlatform::FiberDiagnosticKind::RejectedPath;
        const unsigned int bit = 1u << unsigned(kind);
        const auto previous = preview->getHiddenFiberDiagnosticKinds();
        const unsigned int allKinds = (1u << (unsigned(GeoPlatform::FiberDiagnosticKind::RoundedContourCandidate) + 1u)) - 1u;
        const auto hidden = visible
            ? (preview->getShowFiberDiagnostics() ? previous : allKinds) & ~bit
            : previous | bit;
        const bool shown = (visible || preview->getShowFiberDiagnostics()) &&
            std::any_of(preview->getFiberFillDiagnostics().begin(), preview->getFiberFillDiagnostics().end(),
                        [hidden](const auto& value) { return !(hidden & (1u << unsigned(value.kind))); });
        changed = hidden != previous || shown != preview->getShowFiberDiagnostics();
        preview->setHiddenFiberDiagnosticKinds(hidden);
        preview->setShowFiberDiagnostics(shown);
    } else if (rowId == QStringLiteral("move.fiberCuts")) {
        changed = preview->getShowFiberCutPoints() != visible;
        preview->setShowFiberCutPoints(visible);
    } else if (rowId == QStringLiteral("move.fiberTail")) {
        changed = preview->getHighlightFiberTail() != visible;
        preview->setHighlightFiberTail(visible);
    } else if (rowId == QStringLiteral("move.fiberProcess")) {
        if (preview->getShowFiberProcess() != visible) {
            preview->setShowFiberProcess(visible);
            changed = true;
        }
    } else if (rowId == QStringLiteral("move.travel")) {
        if (preview->getShowTravel() != visible) {
            preview->setShowTravel(visible);
            changed = true;
        }
    } else if (rowId == QStringLiteral("move.seam")) {
        if (preview->getShowSeam() != visible) {
            preview->setShowSeam(visible);
            changed = true;
        }
    } else if (rowId.startsWith(QStringLiteral("feature.role."))) {
        bool ok = false;
        const auto role = rowId.mid(13).toUInt(&ok);
        if (!ok || role > 0xffu) return false;
        changed = preview->setExtrusionRoleVisible(static_cast<std::uint8_t>(role), visible);
    } else if (rowId.startsWith(QStringLiteral("filament.color."))) {
        bool ok = false;
        const auto colorId = rowId.mid(15).toUInt(&ok);
        if (!ok || colorId > 0xffffu) return false;
        changed = preview->setPreviewColorIdVisible(static_cast<std::uint16_t>(colorId), visible);
    } else {
        return false;
    }

    if (changed) {
        emit pathVisibilityChanged();
        emit previewLegendItemsChanged();
    }
    return true;
}

QVariantList SlicingPreviewBridge::previewLegendItems(const QString& viewType) const {
    QVariantList result;
    if (viewType != QStringLiteral("filament") &&
        viewType != QStringLiteral("lineType") &&
        viewType != QStringLiteral("tool")) {
        LOG_ERROR("SlicingPreviewBridge::previewLegendItems unsupported viewType={}", viewType.toStdString());
        return result;
    }

    const auto preview = getCurrentPreview();
    if (!preview) {
        return result;
    }

    const auto items = buildLegendItemsForViewType(*preview, viewType);
    for (const auto& item : items) {
        result.append(legendItemToVariant(item));
    }
    return result;
}

QVariantMap SlicingPreviewBridge::previewGradientRange(const QString& viewType) const {
    QVariantMap result;
    const auto preview = getCurrentPreview();
    if (!preview) {
        return result;
    }
    const auto& stats = preview->getStats();
    if (viewType == QStringLiteral("speed")) {
        result.insert(QStringLiteral("leftLabel"), formatPreviewRange(stats.minSpeedMmS, QStringLiteral("mm/s")));
        result.insert(QStringLiteral("rightLabel"), formatPreviewRange(stats.maxSpeedMmS, QStringLiteral("mm/s")));
        result.insert(QStringLiteral("min"), stats.minSpeedMmS);
        result.insert(QStringLiteral("max"), stats.maxSpeedMmS);
        result.insert(QStringLiteral("unit"), QStringLiteral("mm/s"));
        return result;
    }
    if (viewType == QStringLiteral("layerHeight")) {
        result.insert(QStringLiteral("leftLabel"), formatPreviewRange(stats.minLayerHeightMm, QStringLiteral("mm")));
        result.insert(QStringLiteral("rightLabel"), formatPreviewRange(stats.maxLayerHeightMm, QStringLiteral("mm")));
        result.insert(QStringLiteral("min"), stats.minLayerHeightMm);
        result.insert(QStringLiteral("max"), stats.maxLayerHeightMm);
        result.insert(QStringLiteral("unit"), QStringLiteral("mm"));
        return result;
    }
    if (viewType == QStringLiteral("lineWidth")) {
        result.insert(QStringLiteral("min"), stats.minWidthMm);
        result.insert(QStringLiteral("max"), stats.maxWidthMm);
        result.insert(QStringLiteral("unit"), QStringLiteral("mm"));
        return result;
    }
    if (viewType == QStringLiteral("flow")) {
        result.insert(QStringLiteral("min"), stats.minVolumetricFlow);
        result.insert(QStringLiteral("max"), stats.maxVolumetricFlow);
        result.insert(QStringLiteral("unit"), QStringLiteral("mm³/s"));
        return result;
    }
    LOG_ERROR("SlicingPreviewBridge::previewGradientRange unsupported viewType={}", viewType.toStdString());
    return result;
}

bool SlicingPreviewBridge::setPreviewLegendItemVisible(const QString& viewType,
                                                       const QString& itemId,
                                                       bool visible) {
    if (viewType != QStringLiteral("filament") &&
        viewType != QStringLiteral("lineType") &&
        viewType != QStringLiteral("tool")) {
        LOG_ERROR("SlicingPreviewBridge::setPreviewLegendItemVisible unsupported viewType={} itemId={}",
                  viewType.toStdString(),
                  itemId.toStdString());
        return false;
    }

    const auto preview = getCurrentPreview();
    if (!preview) {
        LOG_ERROR("SlicingPreviewBridge::setPreviewLegendItemVisible no current preview viewType={} itemId={}",
                  viewType.toStdString(),
                  itemId.toStdString());
        return false;
    }

    const auto items = buildLegendItemsForViewType(*preview, viewType);
    const auto itemIt = std::find_if(items.begin(), items.end(), [&itemId](const auto& item) {
        return item.id == itemId.toStdString();
    });
    if (itemIt == items.end()) {
        LOG_ERROR("SlicingPreviewBridge::setPreviewLegendItemVisible unknown item viewType={} itemId={}",
                  viewType.toStdString(),
                  itemId.toStdString());
        return false;
    }
    if (itemIt->visible == visible) {
        return true;
    }

    bool changed = false;
    switch (itemIt->group) {
    case GeoPlatform::ToolpathPreviewLegendGroupKind::Filament:
        changed = preview->setPreviewColorIdVisible(static_cast<std::uint16_t>(itemIt->rawId), visible);
        break;
    case GeoPlatform::ToolpathPreviewLegendGroupKind::FeatureType:
        changed = preview->setExtrusionRoleVisible(static_cast<std::uint8_t>(itemIt->rawId), visible);
        break;
    case GeoPlatform::ToolpathPreviewLegendGroupKind::Tool:
        changed = preview->setToolIdVisible(static_cast<std::uint16_t>(itemIt->rawId), visible);
        break;
    case GeoPlatform::ToolpathPreviewLegendGroupKind::MoveType:
        if (itemIt->id == "move.seam") {
            if (preview->getShowSeam() != visible) {
                preview->setShowSeam(visible);
                changed = true;
            }
        } else if (preview->getShowTravel() != visible) {  // Travel
            preview->setShowTravel(visible);
            changed = true;
        }
        break;
    }

    if (changed) {
        emit pathVisibilityChanged();
        emit previewLegendItemsChanged();
    }
    return true;
}

bool SlicingPreviewBridge::setPreviewLegendGroupVisible(const QString& viewType, bool visible) {
    if (viewType != QStringLiteral("filament") &&
        viewType != QStringLiteral("lineType") &&
        viewType != QStringLiteral("tool")) {
        LOG_ERROR("SlicingPreviewBridge::setPreviewLegendGroupVisible unsupported viewType={}",
                  viewType.toStdString());
        return false;
    }

    const auto preview = getCurrentPreview();
    if (!preview) {
        LOG_ERROR("SlicingPreviewBridge::setPreviewLegendGroupVisible no current preview viewType={}",
                  viewType.toStdString());
        return false;
    }

    if (viewType == QStringLiteral("lineType")) {
        const auto rows = previewPanelData(viewType).value(QStringLiteral("featureRows")).toList();
        for (const auto& value : rows) {
            const auto row = value.toMap();
            if (row.value(QStringLiteral("displayEnabled")).toBool())
                setPreviewPanelRowVisible(viewType, row.value(QStringLiteral("id")).toString(), visible);
        }
        return true;
    }

    const auto items = buildLegendItemsForViewType(*preview, viewType);
    std::vector<std::uint16_t> colorIds;
    std::vector<std::uint8_t> roles;
    std::vector<std::uint16_t> toolIds;
    bool hasTravelItem = false;
    bool hasSeamItem = false;
    for (const auto& item : items) {
        switch (item.group) {
        case GeoPlatform::ToolpathPreviewLegendGroupKind::Filament:
            colorIds.push_back(static_cast<std::uint16_t>(item.rawId));
            break;
        case GeoPlatform::ToolpathPreviewLegendGroupKind::FeatureType:
            roles.push_back(static_cast<std::uint8_t>(item.rawId));
            break;
        case GeoPlatform::ToolpathPreviewLegendGroupKind::Tool:
            toolIds.push_back(static_cast<std::uint16_t>(item.rawId));
            break;
        case GeoPlatform::ToolpathPreviewLegendGroupKind::MoveType:
            if (item.id == "move.seam") {
                hasSeamItem = true;
            } else {
                hasTravelItem = true;
            }
            break;
        }
    }

    bool changed = false;
    if (!colorIds.empty()) {
        changed = preview->setPreviewColorIdsVisible(colorIds, visible) || changed;
    }
    if (!roles.empty()) {
        changed = preview->setExtrusionRolesVisible(roles, visible) || changed;
    }
    if (!toolIds.empty()) {
        changed = preview->setToolIdsVisible(toolIds, visible) || changed;
    }
    if (hasTravelItem && preview->getShowTravel() != visible) {
        preview->setShowTravel(visible);
        changed = true;
    }
    if (hasSeamItem && preview->getShowSeam() != visible) {
        preview->setShowSeam(visible);
        changed = true;
    }

    if (changed) {
        emit pathVisibilityChanged();
        emit previewLegendItemsChanged();
    }
    return true;
}

bool SlicingPreviewBridge::resetPreviewLegendVisibility() {
    const auto preview = getCurrentPreview();
    if (!preview) {
        LOG_ERROR("SlicingPreviewBridge::resetPreviewLegendVisibility no current preview");
        return false;
    }

    const bool changed = preview->resetLegendVisibility();
    if (changed) {
        emit pathVisibilityChanged();
        emit previewLegendItemsChanged();
    }
    return true;
}

void SlicingPreviewBridge::togglePreviewPanelVisible() { setPreviewPanelVisible(!m_previewPanelVisible); }
void SlicingPreviewBridge::togglePreviewPanelFolded() { setPreviewPanelFolded(!m_previewPanelFolded); }
void SlicingPreviewBridge::togglePreviewDetailsVisible() { setPreviewDetailsVisible(!m_previewDetailsVisible); }

int SlicingPreviewBridge::currentLayer() const {
    if (auto preview = getCurrentPreview()) {
        return preview->getCurrentLayer();
    }
    return 0;
}

int SlicingPreviewBridge::currentStep() const {
    if (auto preview = getCurrentPreview()) {
        const int step = preview->getCurrentStep();
        const int totalSteps = preview->getTotalSteps();
        return step < 0 || totalSteps <= 0 ? -1 : std::min(step, totalSteps - 1);
    }
    return -1;
}

void SlicingPreviewBridge::setCurrentStep(int step) {
    if (auto preview = getCurrentPreview()) {
        const int totalSteps = preview->getTotalSteps();
        const int nextStep =
            step < 0 || totalSteps <= 0 ? -1 : std::min(step, totalSteps - 1);
        if (preview->getCurrentStep() != nextStep) {
            preview->setCurrentStep(nextStep);
            emit currentStepChanged();
        }
        navigateGCode(false);
    }
}

int SlicingPreviewBridge::layerRangeStart() const {
    if (auto preview = getCurrentPreview()) {
        return preview->getShowLayerRangeStart();
    }
    return 0;
}

int SlicingPreviewBridge::layerRangeEnd() const {
    if (auto preview = getCurrentPreview()) {
        return preview->getShowLayerRangeEnd();
    }
    return 0;
}

int SlicingPreviewBridge::totalLayers() const {
    if (auto preview = getCurrentPreview()) {
        return preview->getTotalLayers();
    }
    return 0;
}

int SlicingPreviewBridge::totalSteps() const {
    if (auto preview = getCurrentPreview()) {
        return preview->getTotalSteps();
    }
    return 0;
}

void SlicingPreviewBridge::refreshAlgorithmAuditCache(
    const std::shared_ptr<GeoPlatform::ToolpathPreviewDB>& preview) const {
    const auto cachedPreview = m_cachedAuditPreview.lock();
    const std::uint64_t generation = preview
        ? preview->getPreviewDataGeneration() : 0;
    if (cachedPreview == preview &&
        m_cachedAuditPreviewGeneration == generation) {
        return;
    }

    m_cachedAuditPreview = preview;
    m_cachedAuditPreviewGeneration = generation;
    m_cachedAuditStages.clear();
    if (!preview) {
        return;
    }

    const QByteArray metadata = QByteArray::fromStdString(preview->getMetadataJson());
    if (metadata.isEmpty()) {
        return;
    }

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(metadata, &error);
    const QJsonObject root = document.object();
    if (error.error != QJsonParseError::NoError ||
        root.value(QStringLiteral("schema")).toString() !=
            QStringLiteral("gplatform.belt_support_algorithm_audit.v1")) {
        return;
    }

    const QJsonArray stages = root.value(QStringLiteral("stages")).toArray();
    m_cachedAuditStages.reserve(stages.size());
    for (const QJsonValue& value : stages) {
        const QJsonObject stage = value.toObject();
        const QJsonObject metricObject =
            stage.value(QStringLiteral("metrics")).toObject();
        QStringList metricKeys = metricObject.keys();
        metricKeys.sort();
        QStringList metricText;
        for (const QString& key : metricKeys) {
            metricText.push_back(QStringLiteral("%1: %2").arg(
                key,
                QString::number(metricObject.value(key).toDouble(), 'f', 2)));
        }
        m_cachedAuditStages.append(QVariantMap{
            {QStringLiteral("algorithmAudit"), true},
            {QStringLiteral("stageId"), stage.value(QStringLiteral("id")).toString()},
            {QStringLiteral("stageName"), stage.value(QStringLiteral("name")).toString()},
            {QStringLiteral("purpose"), stage.value(QStringLiteral("purpose")).toString()},
            {QStringLiteral("expected"), stage.value(QStringLiteral("expected")).toString()},
            {QStringLiteral("elapsedMs"), stage.value(QStringLiteral("elapsed_ms")).toDouble()},
            {QStringLiteral("lineCount"), stage.value(QStringLiteral("line_count")).toInteger()},
            {QStringLiteral("recordCount"), stage.value(QStringLiteral("record_count")).toInteger()},
            {QStringLiteral("metrics"), metricObject.toVariantMap()},
            {QStringLiteral("metricsText"), metricText.join(QStringLiteral("  ·  "))},
            {QStringLiteral("auditOutputPath"), root.value(QStringLiteral("output_path")).toString()},
            {QStringLiteral("finalSupportGenerated"), root.value(QStringLiteral("final_support_generated")).toBool()}
        });
    }
}

QVariantMap SlicingPreviewBridge::layerInfo(int layer) const {
    const auto preview = getCurrentPreview();
    if (!preview) {
        return {};
    }
    const auto& layers = preview->getLayers();
    if (layer < 0 || layer >= static_cast<int>(layers.size())) {
        return {};
    }
    const auto& item = layers[static_cast<std::size_t>(layer)];
    QVariantMap result{
        {QStringLiteral("index"), layer},
        {QStringLiteral("displayNumber"), layer + 1},
        {QStringLiteral("printZMm"), item.printZMm},
        {QStringLiteral("layerHeightMm"), item.heightMm},
        {QStringLiteral("durationS"), item.durationS},
        {QStringLiteral("stepCount"), static_cast<qulonglong>(item.segmentCount)}
    };
    refreshAlgorithmAuditCache(preview);
    if (layer < m_cachedAuditStages.size()) {
        const QVariantMap audit = m_cachedAuditStages.at(layer).toMap();
        for (auto it = audit.cbegin(); it != audit.cend(); ++it) {
            result.insert(it.key(), it.value());
        }
        localizeAuditStage(result);
    }
    return result;
}

void SlicingPreviewBridge::play() { emit playbackPlayRequested(); }
void SlicingPreviewBridge::pause() { emit playbackPauseRequested(); }
void SlicingPreviewBridge::stop() { emit playbackStopRequested(); }

bool SlicingPreviewBridge::movePreviewLayerBy(int direction) {
    const auto preview = currentToolpathPreview();
    if ((direction != -1 && direction != 1) || !previewPanelVisible() || isLoading() ||
        !preview || !preview->isVisible() || totalLayers() <= 0) return false;

    const int layer = std::clamp(layerRangeEnd() + direction, 0, totalLayers() - 1);
    if (layerRangeStart() != layer || layerRangeEnd() != layer) {
        if (isPlaying()) pause();
        setLayerRange(layer, layer);
    }
    return true;
}

bool SlicingPreviewBridge::movePreviewStepBy(int direction) {
    const auto preview = currentToolpathPreview();
    if ((direction != -1 && direction != 1) || !previewPanelVisible() || isLoading() ||
        !preview || !preview->isVisible() || totalSteps() <= 0) return false;

    const int lastStep = totalSteps() - 1;
    const int step = currentStep() < 0 ? lastStep : currentStep();
    const int nextStep = std::clamp(step + direction, 0, lastStep);
    if (nextStep != step) {
        if (isPlaying()) pause();
        setCurrentStep(nextStep);
    }
    return true;
}

void SlicingPreviewBridge::setLayerRange(int start, int end) {
    if (auto preview = getCurrentPreview()) {
        if (preview->getTotalLayers() <= 0) {
            return;
        }
        const int maxLayer = std::max(0, preview->getTotalLayers() - 1);
        const int validStart = std::clamp(start, 0, maxLayer);
        const int validEnd = std::clamp(end, validStart, maxLayer);
        const bool rangeChanged =
            preview->getShowLayerRangeStart() != validStart ||
            preview->getShowLayerRangeEnd() != validEnd;
        if (!rangeChanged) {
            return;
        }

        const int previousLayer = preview->getCurrentLayer();
        const int previousStep = preview->getCurrentStep();
        if (preview->getShowLayerRangeStart() != validStart) {
            preview->setShowLayerRangeStart(validStart);
        }
        if (preview->getShowLayerRangeEnd() != validEnd) {
            preview->setShowLayerRangeEnd(validEnd);
        }
        // A new vertical range starts fully visible. Horizontal scrubbing then
        // applies one shared Step cap to every layer in the range.
        if (previousLayer != validEnd) {
            preview->setCurrentLayer(validEnd);
        }
        if (previousStep >= 0) {
            preview->setCurrentStep(-1);
        }
        emit layerRangeChanged();
        emit totalStepsChanged();
        if (previousLayer != validEnd) {
            emit currentLayerChanged();
        }
        if (previousStep >= 0) {
            emit currentStepChanged();
        }
        navigateGCode(true);
    }
}

void SlicingPreviewBridge::setIsPlaying(bool playing) {
    playing ? emit playbackPlayRequested() : emit playbackPauseRequested();
}

void SlicingPreviewBridge::setPlaybackSpeed(float speed) { emit playbackSpeedChangeRequested(speed); }
void SlicingPreviewBridge::setIsLooping(bool looping) { emit playbackLoopingChangeRequested(looping); }

void SlicingPreviewBridge::updatePlaybackPlaying(bool playing) {
    if (m_isPlaying == playing) {
        return;
    }
    m_isPlaying = playing;
    emit isPlayingChanged();
}

void SlicingPreviewBridge::updatePlaybackSpeed(float speed) {
    if (qFuzzyCompare(m_playbackSpeed, speed)) {
        return;
    }
    m_playbackSpeed = speed;
    emit playbackSpeedChanged();
}

void SlicingPreviewBridge::updatePlaybackLooping(bool looping) {
    if (m_isLooping == looping) {
        return;
    }
    m_isLooping = looping;
    emit isLoopingChanged();
}

void SlicingPreviewBridge::addToolpathPreview(int modelId, const QString& modelName,
    std::shared_ptr<GeoPlatform::ToolpathPreviewDB> preview) {
    if (!preview) return;
    QString error;
    const auto artifact = QString::fromStdString(preview->getPreviewArtifactPath());
    const auto output = QString::fromStdString(preview->getPrintGCodePath());
    if (!replaceLegacyToolpathPreview(modelId, modelName, std::move(preview), artifact, output, &error))
        LOG_WARN("Failed to replace legacy toolpath preview: {}", error.toStdString());
}
bool SlicingPreviewBridge::replaceLegacyToolpathPreview(int modelId, const QString& modelName,
    std::shared_ptr<GeoPlatform::ToolpathPreviewDB> preview,
    const QString& artifactPath, const QString& printOutputPath, QString* error) {
    const auto epoch = publicationEpoch();
    if (!preview || preview->isRetired() || !acceptsPublication(epoch)) {
        if (error) *error = QStringLiteral("Preview unavailable, cancelled or superseded");
        return false;
    }
    auto* document = DocumentManager::instance();
    auto output = std::make_shared<GeoPlatform::SliceOutputRecord>();
    output->setArtifacts(printOutputPath, false,
        QString::fromStdString(preview->getPrintGCode3mfPath()), false, {},
        [this](const QString& path) { return findOutputLease(path); });
    output->sourceScope = preview->getSourceScope();
    output->name = modelName.trimmed();
    // This compatibility entry receives a raw model name, unlike published slice titles.
    if (output->sourceScope != GeoPlatform::ToolpathPreviewSourceScope::ImportedGCode) {
        for (const auto* suffix : {".stl", ".obj", ".3mf", ".amf", ".ply", ".off", ".step", ".stp", ".glb", ".gltf"}) {
            const auto extension = QString::fromLatin1(suffix);
            if (output->name.endsWith(extension, Qt::CaseInsensitive)) { output->name.chop(extension.size()); break; }
        }
    }
    output->sourceModelId = preview->getSourceModelDBId();
    output->sourceModelIds = preview->getSourceModelDBIds();
    const bool modelSlice = output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::SingleModel ||
        output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Plate;
    if (output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::SingleModel &&
        output->sourceModelIds.empty() && output->sourceModelId.isValid())
        output->sourceModelIds.push_back(output->sourceModelId);
    output->sourceModelId = output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::SingleModel &&
        output->sourceModelIds.size() == 1 ? output->sourceModelIds.front() : DBInstanceID{};
    output->printBedId = document->getOwner(preview->getDBInstanceID());
    output->displayModelId = modelId;
    output->stats = preview->getStats();
    if (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle) {
        if (error) *error = QStringLiteral("A document edit is still in progress");
        return false;
    }
    if (modelSlice && !ToolpathPreviewRelations::sourceModelsAvailable(output->sourceModelIds, output->printBedId)) {
        if (error) *error = QStringLiteral("Legacy slice preview has no valid source models");
        return false;
    }
    const bool readable = GeoPlatform::SliceOutputRecord::readable(output->gcode.path);
    auto prepared = readable ? prepareOutputPublication(output, preview, epoch, error)
                             : std::optional<PreparedOutputPublication>(makeOutputPublication(output, preview));
    if (!prepared) return false;
    prepared->artifactPath = artifactPath;
    if (!retireInvalidOutputForReplacement(epoch, error)) return false;
    const auto previousPreview = m_activePreview;
    const auto previousMaterial = previousPreview ? previousPreview->getMaterial() : nullptr;
    if (preview->isRetired() || document->getDBInstance(preview->getDBInstanceID()) != preview) {
        if (error) *error = QStringLiteral("Preview unavailable, cancelled or superseded");
        return false;
    }
    std::optional<LegacySliceInputs> inputs;
    const auto precedingOutput = m_currentOutput;
    {
        auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Replace legacy toolpath preview");
        if (!transaction) {
            if (error) *error = QStringLiteral("Document is unavailable for preview replacement");
            return false;
        }
        try {
            if (modelSlice) {
                ImmediateNotifyGuard immediate;
                preview->setSourceModelDBIds(output->sourceModelIds);
                preview->setSourceModelDBId(output->sourceModelId);
                if (!ToolpathPreviewRelations::sourceEdgesMatch(preview->getDBInstanceID(), output->sourceModelIds))
                    throw std::runtime_error("Failed to bind legacy slice source models");
            }
            if (previousPreview && previousPreview != preview && document->getDBInstance(previousPreview->getDBInstanceID()) == previousPreview &&
                !document->unregisterDBInstance(previousPreview->getDBInstanceID()))
                throw std::runtime_error("Failed to remove previous toolpath preview");
            if (!acceptsPublication(epoch)) throw std::runtime_error("Task cancelled or superseded");
            if (readable && !output->validate(error)) throw std::runtime_error(error ? error->toStdString() : "Print output unavailable");
            if (modelSlice && (!ToolpathPreviewRelations::sourceModelsAvailable(output->sourceModelIds, output->printBedId) ||
                !ToolpathPreviewRelations::sourceEdgesMatch(preview->getDBInstanceID(), output->sourceModelIds)))
                throw std::runtime_error("Legacy slice source models or dependencies changed before publication");
            if (modelSlice) inputs.emplace(captureLegacySliceInputs(*output));
            transaction->commit();
        } catch (...) {
            transaction->rollback();
            try { throw; }
            catch (const std::bad_alloc&) { throw; }
            catch (const std::exception& exception) {
                if (error) *error = QString::fromUtf8(exception.what());
                return false;
            }
        }
    }
    if (!acceptsPublication(epoch) || m_currentOutput != precedingOutput ||
        m_activePreview != previousPreview || preview->isRetired() ||
        document->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle ||
        document->getDBInstance(preview->getDBInstanceID()) != preview ||
        document->getOwner(preview->getDBInstanceID()) != output->printBedId ||
        (inputs && !legacySliceInputsCurrent(*inputs))) {
        if (error) *error = QStringLiteral("Preview replacement was superseded or its inputs changed");
        return false;
    }
    if (readable && !prepareOutputPublication(output, preview, epoch, error)) return false;
    installCommittedOutput(std::move(*prepared));
    // The compatibility API also accepts standalone DB-owned artifacts. New
    // publication DBs borrow paths, so this does not own their record leases.
    if (previousPreview && previousPreview != preview) previousPreview->releasePrintOutputArtifacts();
    return true;
}
void SlicingPreviewBridge::removeToolpathPreview(int modelId) {
    if (modelId == m_currentModelId) clearAllToolpathPreviews();
}
void SlicingPreviewBridge::forgetCurrentOutput(bool cancelLoad, const std::function<void()>& beforeSignals) {
    m_activePreview.reset();
    m_currentOutput.reset();
    m_activePreviewName.clear();
    m_currentModelId = -1;
    m_previewArtifactPath.clear();
    const bool panelChanged = std::exchange(m_previewPanelVisible, false);
    const bool modifierChanged = panelChanged && std::exchange(m_previewInspectModifierPressed, false);
    const bool snapChanged = panelChanged && std::exchange(m_previewCursorSnapEnabled, false);
    const bool loadingChanged = cancelLoad && std::exchange(m_isLoading, false);
    if (beforeSignals) beforeSignals();
    // All old fields are detached before invoking callbacks that can publish a replacement.
    if (!m_currentOutput && !m_activePreview) stop();
    if (panelChanged) emit previewPanelVisibleChanged();
    if (modifierChanged) emit previewInspectModifierPressedChanged();
    if (snapChanged) emit previewCursorSnapEnabledChanged();
    if (loadingChanged) emit isLoadingChanged();
}

void SlicingPreviewBridge::queueDocumentRecheck(const std::vector<DBInstanceID>& models) {
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, models] { queueDocumentRecheck(models); }, Qt::QueuedConnection);
        return;
    }
    if (m_shuttingDown.load()) return;
    m_changedModels.insert(models.begin(), models.end());
    if (std::exchange(m_documentCheckQueued, true)) return;
    QMetaObject::invokeMethod(this, &SlicingPreviewBridge::checkDocumentChanges, Qt::QueuedConnection);
}

void SlicingPreviewBridge::notifyDocumentEditFinished() {
    queueDocumentRecheck();
}

void SlicingPreviewBridge::queuePrintBedRecheck(const std::vector<DBInstanceID>& beds) {
    Q_ASSERT(QThread::currentThread() == thread());
    m_changedBeds.insert(beds.begin(), beds.end());
    queueDocumentRecheck();
}

void SlicingPreviewBridge::queueRetiredPreview(RetiredPreview retired) {
    const auto queued = std::find_if(m_retiredPreviews.begin(), m_retiredPreviews.end(),
        [&](const auto& entry) { return entry.preview == retired.preview; });
    if (queued == m_retiredPreviews.end()) m_retiredPreviews.push_back(std::move(retired));
    else {
        if (retired.output) queued->output = std::move(retired.output);
        if (retired.material) queued->material = std::move(retired.material);
        queued->dataCleared |= retired.dataCleared;
    }
}

bool SlicingPreviewBridge::cleanRetiredPreview(RetiredPreview& retired) {
    auto& history = DocumentManager::instance()->transactionDocument();
    if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) return false;
    auto* document = DocumentManager::instance();
    const auto id = retired.preview->getDBInstanceID();
    if (retired.output) m_outputLeaseScopes.push_back(retired.output);
    const auto scope = qScopeGuard([&] { if (retired.output) m_outputLeaseScopes.pop_back(); });
    document->flushPendingChanges();
    if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) return false;

    const auto registered = [&] { return document->getDBInstance(id) == retired.preview; };
    if (!registered()) return true;
    if (!retired.dataCleared) {
        retired.dataCleared = true;
        retired.preview->clearPreviewData();
    }
    if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) return false;

    // Remove the captured material first. Its synchronous deletion observers
    // can open a tool transaction before the preview itself is unregistered.
    if (registered()) {
        const auto material = retired.preview->getMaterial();
        if (material && (!retired.material || material == retired.material)) {
            if (!retired.material) retired.material = material;
            retired.preview->removeMaterial();
            if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) return false;
        } else if (material) {
            document->detachOwnedChild(material->getDBInstanceID());
        }
    }
    if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) return false;
    if (registered()) document->unregisterDBInstance(id);
    if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) return false;
    document->flushPendingChanges();
    return history.transactionState() == GeoPlatform::Document::TransactionState::Idle;
}

void SlicingPreviewBridge::retireCurrentOutput(bool clear, const std::function<void()>& beforeSignals) {
    RetiredPreview retired{m_activePreview, m_activePreview ? m_activePreview->getMaterial() : nullptr, m_currentOutput};
    if (retired.output && retired.output->isModelSlice()) {
        const auto it = m_plateOutputs.find(retired.output->printBedId);
        if (it != m_plateOutputs.end() && it->second.output == retired.output) m_plateOutputs.erase(it);
        refreshOutputWatches();
    }
    if (retired.preview) retired.preview->markRetired();
    if (retired.output) m_outputLeaseScopes.push_back(retired.output);
    const bool hasLeaseScope = bool(retired.output);
    const auto scope = qScopeGuard([&] { if (hasLeaseScope) m_outputLeaseScopes.pop_back(); });
    const auto cleanup = qScopeGuard([&] {
        if (retired.preview) {
            queueRetiredPreview(std::move(retired));
            queueDocumentRecheck();
        }
    });
    forgetCurrentOutput(clear, beforeSignals);
    if (retired.preview && cleanRetiredPreview(retired)) retired.preview.reset();
    notifyCurrentOutput();
    notifyPlateThumbnails();
}

void SlicingPreviewBridge::retireUnpublishedPreview(
    const std::shared_ptr<GeoPlatform::ToolpathPreviewDB>& preview,
    std::shared_ptr<const GeoPlatform::SliceOutputRecord> output) {
    if (!preview || m_activePreview == preview ||
        std::any_of(m_plateOutputs.begin(), m_plateOutputs.end(),
                    [&](const auto& entry) { return entry.second.preview == preview; })) return;
    auto* document = DocumentManager::instance();
    if (document->getDBInstance(preview->getDBInstanceID()) != preview) return;
    preview->markRetired();
    queueRetiredPreview({preview, preview->getMaterial(), std::move(output)});
    {
        ImmediateNotifyGuard immediate;
        document->notifyPropertyChangeIsolatingListeners(preview.get(), "Visible");
    }
    queueDocumentRecheck();
}

void SlicingPreviewBridge::retireReplacedProjectOutputs(std::uint64_t epoch,
    const std::shared_ptr<const GeoPlatform::SliceOutputRecord>& previousCurrent,
    const std::vector<std::shared_ptr<const GeoPlatform::SliceOutputRecord>>& previousOutputs) {
    if (acceptsPublication(epoch) && m_currentOutput == previousCurrent) {
        const bool wasLoading = std::exchange(m_isLoading, false);
        advancePublicationEpoch();
        if (wasLoading && !m_isLoading) emit isLoadingChanged();
    }
    for (const auto& output : previousOutputs) {
        if (m_currentOutput == output) retireCurrentOutput(false);
        const auto it = m_plateOutputs.find(output->printBedId);
        if (it != m_plateOutputs.end() && it->second.output == output) retirePlateOutput(it->first);
    }
}

void SlicingPreviewBridge::retirePlateOutput(DBInstanceID id) {
    const auto it = m_plateOutputs.find(id);
    if (it == m_plateOutputs.end()) return;
    const auto result = it->second;
    m_plateOutputs.erase(it);
    refreshOutputWatches();
    if (result.output == m_currentOutput) {
        retireCurrentOutput(false);
        return;
    }
    if (result.preview) {
        result.preview->markRetired();
        queueRetiredPreview({result.preview, result.preview->getMaterial(), result.output});
        queueDocumentRecheck();
    }
    notifyPlateThumbnails();
}

void SlicingPreviewBridge::refreshOutputWatches() {
    QStringList paths;
    for (const auto& [id, result] : m_plateOutputs) {
        if (result.output->profileRevision && !result.output->gcode.path.isEmpty())
            paths.append(result.output->gcode.path);
    }
    paths.removeDuplicates();
    const auto watched = m_outputWatcher->files();
    for (const auto& path : watched)
        if (!paths.contains(path)) m_outputWatcher->removePath(path);
    for (const auto& path : paths)
        if (!watched.contains(path)) m_outputWatcher->addPath(path);
}

void SlicingPreviewBridge::markPlateSliceFailed(DBInstanceID id) {
    if (!DocumentManager::instance()->getDB<PrintBedDB>(id)) return;
    m_plateStates[id] = PlateState::Failed;
    retirePlateOutput(id);
    emit plateResultsChanged();
}

void SlicingPreviewBridge::checkDocumentChanges() {
    m_documentCheckQueued = false;
    auto& history = DocumentManager::instance()->transactionDocument();
    if (m_shuttingDown.load() || history.transactionState() != GeoPlatform::Document::TransactionState::Idle) return;
    const auto transforms = std::exchange(m_changedModels, {});
    auto beds = std::exchange(m_changedBeds, {});
    const auto deleted = std::exchange(m_deletedPreviews, {});
    const bool checkSources = std::exchange(m_checkSources, false);
    const auto changedObjects = std::exchange(m_changedSourceObjects, {});
    const auto changedBedSettings = std::exchange(m_changedBedSettings, {});
    const auto changedFiles = std::exchange(m_changedOutputFiles, {});
    auto* document = DocumentManager::instance();
    std::vector<std::pair<DBInstanceID, std::shared_ptr<GeoPlatform::SliceOutputRecord>>> expired;
    for (const auto& [id, result] : m_plateOutputs) {
        const auto& sourceIds = result.output->sourceModelIds;
        const bool changedSourceSettings = !changedObjects.empty() &&
            std::any_of(sourceIds.begin(), sourceIds.end(), [&](DBInstanceID modelId) {
                const auto model = document->getDB<ModelInstanceDB>(modelId);
                const auto object = model ? model->object() : nullptr;
                return object && changedObjects.count(object->getDBInstanceID());
            });
        const bool current = sliceInputsCurrent(*result.output) &&
            (!result.output->profileRevision || (!changedSourceSettings && !changedBedSettings.count(id) &&
             !changedFiles.count(result.output->gcode.path) && plateSourceSetCurrent(*result.output) &&
             GeoPlatform::SliceOutputRecord::readable(result.output->gcode.path)));
        const bool previewExists = !result.preview || (!result.preview->isRetired() &&
            document->getDBInstance(result.preview->getDBInstanceID()) == result.preview);
        if (!current || !previewExists) expired.emplace_back(id, result.output);
    }
    for (const auto& [id, output] : expired) {
        const auto cached = m_plateOutputs.find(id);
        if (cached == m_plateOutputs.end() || cached->second.output != output) continue;
        if (document->getDB<PrintBedDB>(id)) m_plateStates[id] = PlateState::Expired;
        retirePlateOutput(id);
    }
    std::erase_if(m_plateStates, [document](const auto& entry) {
        return !document->getDB<PrintBedDB>(entry.first);
    });
    if (!expired.empty()) emit plateResultsChanged();
    if (std::exchange(m_thumbnailDirty, false) && !m_plateThumbnails.empty()) {
        std::erase_if(m_plateThumbnails, [document](const auto& entry) {
            return !document->getDB<PrintBedDB>(entry.first);
        });
        for (auto& entry : m_plateThumbnails) entry.second.scene.reset();
        notifyPlateThumbnails();
    }
    const auto output = m_currentOutput;
    const auto preview = m_activePreview;
    const bool removedPreview = preview && deleted.count(preview->getDBInstanceID()) &&
        document->getDBInstance(preview->getDBInstanceID()) != preview;
    const bool removedBed = output && checkSources && !outputPrintBedAvailable(*output);
    const bool removedFileSource = output && !preview && checkSources && output->isModelSlice() &&
        !ToolpathPreviewRelations::sourceModelsAvailable(output->sourceModelIds, output->printBedId);
    const bool movedSource = output && output->sourceTransforms &&
        (beds.count(output->printBedId) ||
         std::any_of(output->sourceModelIds.begin(), output->sourceModelIds.end(),
            [&](const auto& id) { return transforms.count(id) != 0; })) && !output->matchesSourceTransforms();
    const bool changedAnnotations = output && !changedObjects.empty() && !output->matchesSourceTransforms();
    if (removedPreview || removedBed || removedFileSource || movedSource || changedAnnotations)
        retireCurrentOutput(false);

    std::erase_if(m_historicalSources, [](const auto& entry) { return entry.second.preview.expired(); });
    auto restoredPreviews = std::exchange(m_restoredPreviews, {});
    for (const auto& [id, recorded] : m_historicalSources) {
        if (!beds.count(recorded.provenance.printBedId) &&
            std::none_of(recorded.provenance.sourceModelIds.begin(), recorded.provenance.sourceModelIds.end(),
                         [&](const auto& model) { return transforms.count(model) != 0; })) continue;
        const auto previous = recorded.preview.lock();
        if (previous && previous != m_activePreview && document->getDBInstance(id) == previous)
            restoredPreviews.push_back(previous);
    }
    for (const auto& restored : restoredPreviews) {
        const auto item = restored.lock();
        if (!item) continue;
        if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) {
            m_restoredPreviews.push_back(item);
            continue;
        }
        const auto id = item->getDBInstanceID();
        if (document->getDBInstance(id) != item) continue;
        const auto owner = document->getOwner(id);
        const auto recorded = m_historicalSources.find(id);
        if (recorded != m_historicalSources.end() && recorded->second.preview.lock() == item) {
            const auto& provenance = recorded->second.provenance;
            if (owner != provenance.printBedId ||
                !ToolpathPreviewRelations::sourceEdgesMatch(id, provenance.sourceModelIds) ||
                !provenance.matchesSourceTransforms()) item->markRetired();
        }
        if (item->isRetired() && item == m_activePreview) retireCurrentOutput(false);
        else if (item->isRetired()) queueRetiredPreview({item, item->getMaterial(), {}});
        else if (owner.isValid()) beds.insert(owner);
    }
    auto retired = std::exchange(m_retiredPreviews, {});
    for (auto& entry : retired)
        if (!cleanRetiredPreview(entry)) queueRetiredPreview(std::move(entry));
    for (const auto& bedId : beds) {
        if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle) {
            m_changedBeds.insert(bedId);
            continue;
        }
        const auto bed = document->getDB<PrintBedDB>(bedId);
        if (!bed) continue;
        const auto children = document->getOwnedChildren(bedId, ToolpathPreviewRelations::PrintBedPreviewsRelation);
        for (const auto& id : children) {
            if (history.transactionState() != GeoPlatform::Document::TransactionState::Idle || document->getDBInstance(bedId) != bed) {
                m_changedBeds.insert(bedId);
                break;
            }
            const auto child = document->getDB<GeoPlatform::ToolpathPreviewDB>(id);
            if (!child || child->isRetired() || document->getOwner(id) != bedId) continue;
            const auto scope = child->getSourceScope();
            if (scope != GeoPlatform::ToolpathPreviewSourceScope::ImportedGCode &&
                scope != GeoPlatform::ToolpathPreviewSourceScope::Calibration) continue;
            Transform anchor;
            try {
                anchor.setPosition(PrintBedPlacementUtil::sceneOffset(*bed));
            } catch (const std::invalid_argument&) {
                break;
            }
            if (child->getTransform() != anchor) {
                TransientUpdateGuard transient;
                child->setTransform(anchor);
            }
        }
    }
    if (history.transactionState() == GeoPlatform::Document::TransactionState::Idle) {
        if (std::exchange(m_activeBedChanged, false) && (!m_currentOutput || m_currentOutput->isModelSlice())) {
            if (const auto config = slicingConfig()) {
                const auto id = config->getActivePrintBedDBId();
                if (id != m_selectedPlate) selectPrintBed(id);
            }
        }
        static const bool timing = qEnvironmentVariableIsSet("GEOPLATFORM_AUTO_ORIENT_TIMING");
        if (timing && !transforms.empty())
            LOG_INFO("[ORIENT TIMING] source check ns={} models={} retired={}",
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count(),
                transforms.size(), movedSource);
    }
}

bool SlicingPreviewBridge::retireInvalidOutputForReplacement(std::uint64_t epoch, QString* error) {
    const auto output = m_currentOutput;
    if (!output || !output->sourceTransforms) return true;
    auto& history = DocumentManager::instance()->transactionDocument();
    if (history.transactionState() == GeoPlatform::Document::TransactionState::Idle) {
        if (output->matchesSourceTransforms()) return true;
        const auto preview = m_activePreview;
        if (m_plateOutputs.contains(output->printBedId))
            m_plateStates[output->printBedId] = PlateState::Expired;
        retireCurrentOutput(false);
        const bool oldStillRegistered = preview &&
            DocumentManager::instance()->getDBInstance(preview->getDBInstanceID()) == preview;
        if (acceptsPublication(epoch) && history.transactionState() == GeoPlatform::Document::TransactionState::Idle &&
            !m_currentOutput && !m_activePreview && !oldStillRegistered) return true;
    }
    if (error) *error = QStringLiteral("Preview replacement cancelled or a document edit is in progress");
    return false;
}

void SlicingPreviewBridge::clearAllToolpathPreviewsInternal(int preservedModelId,
    const std::function<void()>& settleTask) {
    if (m_clearingPreview) return;
    const QScopedValueRollback<bool> clearing(m_clearingPreview, true);
    const bool preserve = preservedModelId >= 0 && m_currentOutput &&
        m_currentOutput->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::SingleModel &&
        m_currentOutput->sourceModelId == DBInstanceID(std::uint64_t(preservedModelId));
    const auto invalidateTask = [&] {
        advancePublicationEpoch();
        if (settleTask) settleTask();
    };
    if (preserve) {
        const bool loadingChanged = std::exchange(m_isLoading, false);
        invalidateTask();
        if (loadingChanged) emit isLoadingChanged();
        notifyCurrentOutput();
    } else {
        if (preservedModelId < 0) {
            m_plateStates.clear();
            std::vector<DBInstanceID> inactive;
            for (const auto& [id, result] : m_plateOutputs)
                if (result.output != m_currentOutput) inactive.push_back(id);
            for (const auto id : inactive) retirePlateOutput(id);
            m_selectedPlate = DBInstanceID{};
            m_activeBedChanged = false;
        } else if (m_currentOutput && m_plateOutputs.contains(m_currentOutput->printBedId)) {
            m_plateStates[m_currentOutput->printBedId] = PlateState::Expired;
        }
        retireCurrentOutput(true, invalidateTask);
    }
}
void SlicingPreviewBridge::clearAllToolpathPreviews() { clearAllToolpathPreviewsInternal(-1); }
void SlicingPreviewBridge::clearAllDBReferences() { clearAllToolpathPreviews(); }

bool SlicingPreviewBridge::showFiberFillDiagnostics(const QString& previewToken) {
    const auto preview = getCurrentPreview();
    if (!preview || preview->getFiberFillDiagnostics().empty()) return false;
    const QString token = QStringLiteral("%1:%2")
        .arg(preview->getDBInstanceID().getValue()).arg(preview->getPreviewDataGeneration());
    if (previewToken != token) return false; // Never activate a stale result.
    setPreviewPanelViewType(QStringLiteral("lineType"));
    setPreviewPanelVisible(true);
    setPreviewPanelFolded(false);
    preview->setHiddenFiberDiagnosticKinds(0);
    preview->setShowFiberDiagnostics(true);
    emit pathVisibilityChanged();
    emit previewLegendItemsChanged();
    // Focus the first affected layer, even if the previous slider range excluded it.
    const auto& diagnostics = preview->getFiberFillDiagnostics();
    const auto missing = std::find_if(diagnostics.begin(), diagnostics.end(), [](const auto& value) {
        return value.kind == GeoPlatform::FiberDiagnosticKind::MissingContourRegion;
    });
    const auto layerId = (missing == diagnostics.end() ? diagnostics.front() : *missing).layerId;
    for (size_t i = 0; i < preview->getLayers().size(); ++i)
        if (preview->getLayers()[i].id == layerId) { setLayerRange(int(i), int(i)); break; }
    return true;
}

void SlicingPreviewBridge::setCurrentModelId(int modelId) {
    if (modelId == m_currentModelId) {
        return;
    }
    if (!m_activePreview) {
        LOG_ERROR("SlicingPreviewBridge::setCurrentModelId unknown modelId={}", modelId);
        return;
    }
    m_currentModelId = modelId;
    applyPreviewPanelRenderStateForViewType(m_previewPanelViewType, false, false);
    emit currentModelChanged();
    emit currentToolpathPreviewChanged();
    emit previewArtifactPathChanged();
    emit printOutputPathChanged();
    emit currentLayerChanged();
    emit currentStepChanged();
    emit totalLayersChanged();
    emit totalStepsChanged();
    emit statisticsChanged();
    emit previewLegendItemsChanged();
}

std::shared_ptr<GeoPlatform::ToolpathPreviewDB> SlicingPreviewBridge::currentToolpathPreview() const {
    return getCurrentPreview();
}

QVariant SlicingPreviewBridge::slicedModelList() const {
    QVariantList result;
    if (m_currentOutput || m_activePreview) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), m_currentModelId);
        item.insert(
            QStringLiteral("name"),
            m_activePreviewName.isEmpty()
                ? QStringLiteral("Toolpath %1").arg(m_currentModelId)
                : m_activePreviewName);
        result.append(item);
    }
    return result;
}

void SlicingPreviewBridge::beginPreviewLoad(const QString& artifactPath) {
    m_previewArtifactPath = artifactPath;
    emit previewArtifactPathChanged();
    if (!m_isLoading) {
        m_isLoading = true;
        emit isLoadingChanged();
    }
}

void SlicingPreviewBridge::completePreviewLoad(const QString& artifactPath,
                                               const QString& printOutputPath,
                                               int modelId,
                                               const QString& modelName,
                                               std::shared_ptr<GeoPlatform::ToolpathPreviewDB> preview) {
    if (!preview) {
        failPreviewLoad(artifactPath, tr("Failed to create toolpath preview object"));
        return;
    }

    QString error;
    if (!replaceLegacyToolpathPreview(modelId, modelName, preview, artifactPath, printOutputPath, &error)) {
        failPreviewLoad(artifactPath, error);
        return;
    }
    emit previewLoadFinished(true, artifactPath);

    LOG_INFO("SlicingPreviewBridge::completePreviewLoad artifact={} printOutput={} layers={} drawable={}",
             artifactPath.toStdString(),
             printOutputPath.toStdString(),
             preview->getTotalLayers(),
             preview->getStats().renderSegmentCount);
}

void SlicingPreviewBridge::failPreviewLoad(const QString& artifactPath, const QString& errorMessage) {
    if (m_isLoading) {
        m_isLoading = false;
        emit isLoadingChanged();
    }
    emit previewLoadError(errorMessage);
    emit previewLoadFinished(false, artifactPath);
}

void SlicingPreviewBridge::cancelPreviewLoad() {
    if (m_isLoading) {
        m_isLoading = false;
        emit isLoadingChanged();
    }
}

void SlicingPreviewBridge::clearPreview() { clearAllToolpathPreviewsInternal(-1); }

void SlicingPreviewBridge::clearPreviewForAction(const std::function<void()>& settleTask) {
    clearAllToolpathPreviewsInternal(-1, settleTask);
}

void SlicingPreviewBridge::clearPreviewPreservingModel(int modelId) {
    clearAllToolpathPreviewsInternal(modelId);
}

bool SlicingPreviewBridge::canExportPrintOutput(const QString& formatId) const {
    if (m_currentOutput && m_currentOutput->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Calibration &&
        (!m_currentOutput->calibrationValidity || !m_currentOutput->calibrationValidity->load())) return false;
    const QString sourcePath = resolveCurrentPrintOutputPath(formatId);
    return GeoPlatform::SliceOutputRecord::readable(sourcePath);
}

bool SlicingPreviewBridge::submitConfirmedPrint(const QString& formatId, const QString& path,
        const QString& deviceId, const QString& destinationName, bool printNow, bool leveling) {
    const auto output = currentOutput();
    auto* printer = GeoPlatform::Printer::PrinterQtFacade::instance();
    if (!output || !printer->canReceiveJob() || printer->selectedDeviceId() != deviceId || !canExportPrintOutput(formatId) ||
        path != resolveCurrentPrintOutputPath(formatId)) return false;
    printer->submitJobWithSource(path, destinationName, formatId, printNow, leveling,
        false, false, false, false, output->leaseFor(path));
    return true;
}

bool SlicingPreviewBridge::exportCurrentPrintOutputAs(const QString& formatId, const QString& savePath) {
    if (m_currentOutput && m_currentOutput->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Calibration && !canExportPrintOutput(formatId)) {
        emit previewLoadError(tr("Calibration settings changed. Prepare and slice the calibration again before exporting."));
        return false;
    }
    const QString sourcePath = resolveCurrentPrintOutputPath(formatId);
    if (sourcePath.isEmpty() || !QFileInfo::exists(sourcePath)) {
        emit previewLoadError(tr("The selected print output is unavailable: %1").arg(formatId));
        return false;
    }

    QString target = savePath.trimmed();
    if (target.isEmpty()) {
        return false;
    }
    if (QFileInfo(target).suffix().isEmpty()) {
        target += formatId == QStringLiteral("gcode-3mf")
            ? QStringLiteral(".gcode.3mf")
            : QStringLiteral(".gcode");
    }
    if (QFileInfo(sourcePath).absoluteFilePath() == QFileInfo(target).absoluteFilePath()) {
        return true;
    }
    QFile source(sourcePath);
    if (!source.open(QIODevice::ReadOnly)) {
        emit previewLoadError(tr("Unable to read source print output: %1").arg(source.errorString()));
        return false;
    }

    QSaveFile destination(target);
    destination.setDirectWriteFallback(false);
    if (!destination.open(QIODevice::WriteOnly)) {
        emit previewLoadError(tr("Unable to create export file: %1").arg(destination.errorString()));
        return false;
    }

    constexpr qint64 chunkSize = 1024 * 1024;
    while (!source.atEnd()) {
        const QByteArray chunk = source.read(chunkSize);
        if (chunk.isEmpty() && source.error() != QFileDevice::NoError) {
            destination.cancelWriting();
            emit previewLoadError(tr("Unable to read source print output: %1").arg(source.errorString()));
            return false;
        }
        if (destination.write(chunk) != chunk.size()) {
            const QString error = destination.errorString();
            destination.cancelWriting();
            emit previewLoadError(tr("Export failed: %1").arg(error));
            return false;
        }
    }
    if (!destination.commit()) {
        emit previewLoadError(tr("Unable to replace export file: %1").arg(destination.errorString()));
        return false;
    }
    return true;
}

QString SlicingPreviewBridge::defaultPrintOutputFileName(const QString& formatId) const {
    QString baseName = QStringLiteral("slicing_result");
    if (m_currentOutput && !m_currentOutput->name.isEmpty()) {
        baseName = m_currentOutput->name.trimmed();
        // Imported records retain their original filename. Slice records already
        // contain the title captured at the model boundary: never strip it again.
        if (m_currentOutput->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::ImportedGCode) {
            for (const auto* suffix : {".gcode.3mf", ".gcode", ".gco", ".g"}) {
                const auto extension = QString::fromLatin1(suffix);
                if (baseName.endsWith(extension, Qt::CaseInsensitive)) { baseName.chop(extension.size()); break; }
            }
        }
        for (qsizetype i = 0; i < baseName.size(); ++i)
            if (baseName[i].unicode() < 32 || baseName[i].unicode() == 127 || QStringLiteral("\\/:*?\"<>|").contains(baseName[i]))
                baseName[i] = '_';
        while (baseName.startsWith('.')) baseName.remove(0, 1);
        while (baseName.endsWith('.') || baseName.endsWith(' ')) baseName.chop(1);
        if (baseName.trimmed().isEmpty()) {
            baseName = QStringLiteral("slicing_result");
        }
    }
    const QString suffix = formatId == QStringLiteral("gcode-3mf")
        ? QStringLiteral(".gcode.3mf")
        : QStringLiteral(".gcode");
    const auto bytes = baseName.toUtf8();
    qsizetype keep = 255 - suffix.toUtf8().size();
    if (bytes.size() > keep) {
        while (keep > 0 && (static_cast<unsigned char>(bytes[keep]) & 0xc0) == 0x80) --keep;
        baseName = QString::fromUtf8(bytes.constData(), keep);
    }
    return baseName + suffix;
}

QString SlicingPreviewBridge::defaultExportPrintOutputFileUrl(const QString& formatId) const {
    const QString suggestedName = defaultPrintOutputFileName(formatId);
    QString defaultDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/GeoPlatform/Gcode";
    QDir().mkpath(defaultDir);
    return QUrl::fromLocalFile(QDir(defaultDir).absoluteFilePath(suggestedName)).toString();
}

QStringList SlicingPreviewBridge::printOutputNameFilters(const QString& formatId) const {
    if (formatId == QStringLiteral("gcode-3mf")) {
        return {tr("Sliced G-code 3MF (*.gcode.3mf)"), tr("All files (*)")};
    }
    if (formatId == QStringLiteral("gcode")) {
        return {tr("G-code (*.gcode)"), tr("All files (*)")};
    }
    return {tr("All files (*)")};
}

bool SlicingPreviewBridge::canResliceCurrentModel() const {
    const auto output = m_currentOutput;
    auto* document = DocumentManager::instance();
    if (!output || !document || output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::ImportedGCode ||
        output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::Calibration) return false;
    if (output->sourceScope == GeoPlatform::ToolpathPreviewSourceScope::SingleModel) {
        const auto instance = document->getDB<ModelInstanceDB>(output->sourceModelId);
        return instance && instance->isValid() && instance->getPrintable();
    }
    if (!output->printBedId.isValid()) return false;
    for (const auto& object : document->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB)) {
        const auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(object);
        if (instance && instance->isValid() && instance->getPrintable() &&
            instance->getParentPrintBedDBId() == output->printBedId) return true;
    }
    return false;
}

float SlicingPreviewBridge::totalTime() const {
    return m_currentOutput ? m_currentOutput->stats.totalTimeS : 0.0f;
}

float SlicingPreviewBridge::totalExtrusion() const {
    return m_currentOutput ? m_currentOutput->stats.totalExtrusionMm : 0.0f;
}

float SlicingPreviewBridge::totalPrintDistance() const {
    return m_currentOutput ? m_currentOutput->stats.totalPrintDistanceMm : 0.0f;
}

float SlicingPreviewBridge::totalTravelDistance() const {
    return m_currentOutput ? m_currentOutput->stats.totalTravelDistanceMm : 0.0f;
}

int SlicingPreviewBridge::colorMode() const {
    return getCurrentPreview()
        ? static_cast<int>(getCurrentPreview()->getColorMode())
        : static_cast<int>(GeoPlatform::ToolpathPreviewColorMode::PreviewColor);
}

void SlicingPreviewBridge::setColorMode(int mode) {
    if (auto preview = getCurrentPreview()) {
        const auto colorMode = static_cast<GeoPlatform::ToolpathPreviewColorMode>(mode);
        if (preview->getColorMode() == colorMode) {
            return;
        }
        preview->setColorMode(colorMode);
        emit colorModeChanged();
    }
}

bool SlicingPreviewBridge::showTravel() const {
    return getCurrentPreview() ? getCurrentPreview()->getShowTravel() : false;
}

void SlicingPreviewBridge::setShowTravel(bool show) {
    if (auto preview = getCurrentPreview()) {
        if (preview->getShowTravel() == show) {
            return;
        }
        preview->setShowTravel(show);
        emit pathVisibilityChanged();
        emit previewLegendItemsChanged();
    }
}

REGISTER_BRIDGE_QML_SINGLETON_CUSTOM(
    SlicingPreviewBridge, "SlicingPreviewBridge", &SlicingPreviewBridge::create)
