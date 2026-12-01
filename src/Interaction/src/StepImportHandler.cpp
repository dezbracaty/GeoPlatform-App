#include "StepImportHandler.hpp"
#include "StepImportReader.hpp"
#include "StepImportOptions.hpp"
#include "ImportFileFormat.hpp"
#include "InteractionRegistration.hpp"
#include "ModelCreationUtil.hpp"

#include <CameraNavigationController.hpp>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPartDB.hpp>
#include <PrintBedDB.hpp>
#include <SliceSettingsBridge.hpp>
#include <TransactionManager.hpp>

#include <QFileInfo>
#include <QFutureWatcher>
#include <QPointer>
#include <QUrl>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>
#include <vtkPolyData.h>
#include <stdexcept>

REGISTER_INTERACTION_ACTION(StepImportHandler, "import_step")

namespace {
QPointer<StepImportHandler> activeImport;

QString exceptionMessage() {
    try { throw; }
    catch (const std::exception& error) { return QString::fromUtf8(error.what()); }
    catch (...) { return QStringLiteral("Unexpected STEP publication failure"); }
}
}

struct StepImportHandler::Operation {
    QString id;
    QString path;
    StepImport::Options options;
    DBInstanceID bed;
    std::uint64_t generation{};
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    StepImport::Prepared input;
    QVariantMap result;
    bool committed{};
};

StepImportHandler::StepImportHandler(QObject* parent) : StandardBackgroundHandler(parent) {}
StepImportHandler::~StepImportHandler() { onCleanup(); }

QString StepImportHandler::pendingInvocation() {
    return activeImport && activeImport->m_operation ? activeImport->m_operation->id : QString{};
}

bool StepImportHandler::cancel(const QString& invocationId) {
    if (invocationId.isEmpty() || invocationId != pendingInvocation() ||
        activeImport->m_operation->committed) return false;
    activeImport->m_operation->cancelled->store(true);
    return true;
}

bool StepImportHandler::onInitialize() {
    const auto path = getParam("filePath").toString();
    const QFileInfo file(path);
    const QUrl url(path);
    const auto bed = ModelCreationUtil::resolvePrintBed(getParam("printBedId"));
    if (activeImport || TransactionManager::instance().recoveryRequired()) {
        m_context->setError(ActionErrorCode::SystemUnavailable, tr("The document cannot start a STEP import."));
        return false;
    }
    if (!bed || classifyImportFile(path) != ImportFileFormat::Step ||
        (!url.scheme().isEmpty() && !file.isAbsolute()) || !file.isFile() || !file.isReadable()) {
        m_context->setError(ActionErrorCode::InvalidParams, tr("A readable local STEP file and a print bed are required."));
        return false;
    }
    const auto options = StepImport::optionsFromParams(getParams());
    if (!options) {
        m_context->setError(ActionErrorCode::InvalidParams,
            tr("STEP import options require linear deflection (0.001–0.100 mm), angular deflection (0.01–1.00 rad) and checkbox values."));
        return false;
    }
    m_operation = std::make_unique<Operation>();
    m_operation->id = m_context->getInvocationId();
    if (m_operation->id.isEmpty())
        m_operation->id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_operation->path = path;
    m_operation->options = *options;
    m_operation->bed = bed->getDBInstanceID();
    m_operation->generation = DocumentManager::instance()->projectGeneration();
    activeImport = this;
    return true;
}

void StepImportHandler::onBackgroundStarted() {
    auto* watcher = new QFutureWatcher<StepImport::Prepared>(this);
    const auto id = m_operation->id;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, id] {
        watcher->deleteLater();
        if (!m_operation || m_operation->id != id) return;
        try {
            m_operation->input = watcher->result();
        } catch (...) {
            m_operation->input.error = exceptionMessage();
        }
        requestResumeFromBackground();
    });
    const auto path = m_operation->path;
    const auto cancellation = m_operation->cancelled;
    const auto options = m_operation->options;
    watcher->setFuture(QtConcurrent::run([path, cancellation, options] {
        return StepImport::read(path, *cancellation, options);
    }));
}

void StepImportHandler::fail(QString error, bool recoveryRequired) {
    auto& result = m_operation->result;
    result = {{"success", false}, {"errorMessage", error}};
    if (recoveryRequired) result.insert("recoveryRequired", true);
    m_context->setResult(result);
    m_context->setError(recoveryRequired ? ActionErrorCode::SystemUnavailable : ActionErrorCode::Internal, error);
}

void StepImportHandler::onBackgroundCompleted() {
    auto& op = *m_operation;
    auto* document = DocumentManager::instance();
    const auto bed = ModelCreationUtil::resolvePrintBed(QVariant::fromValue(op.bed.getValue()));
    if (op.cancelled->load() || document->projectGeneration() != op.generation || !bed) {
        op.result = {{"cancelled", true}, {"success", false}};
        return;
    }
    if (!op.input.error.isEmpty()) {
        fail(op.input.error);
        return;
    }
    auto& history = TransactionManager::instance();
    const auto priorCommit = history.getUndoTransactionSummary().id;
    std::unique_ptr<DocumentManager::ImportPublication> publication;
    try {
        publication = std::make_unique<DocumentManager::ImportPublication>(*document);
        auto metadata = m_context->getInvocationMetadata();
        metadata.insert("invocationId", op.id);
        const ScopedTransactionContextMetadata scope("import_step", metadata);
        history.beginTransaction("Import STEP");
        if (!history.isInTransaction()) throw std::runtime_error("Could not begin STEP transaction");

        std::vector<ModelGraphUtil::PartCreateInfo> parts;
        qlonglong triangleCount = 0;
        for (auto& leaf : op.input.leaves) {
            leaf.part.inputKey = CadAssemblyDB::Binding::keyFor(leaf.occurrenceId, leaf.solidIndex);
            triangleCount += leaf.part.geometry->GetNumberOfPolys();
            parts.push_back(std::move(leaf.part));
        }
        const auto graph = ModelGraphUtil::createObject(
            {QFileInfo(op.path).completeBaseName().toStdString(), op.path.toStdString(), "step"},
            std::move(parts),
            ModelGraphUtil::InstanceCreateInfo{
                ModelCreationUtil::placementForBounds(op.input.bounds, *bed), op.bed, true, 0,
                ModelCreationUtil::activeSlicingConfigId()});
        if (!graph || !graph.instance) throw std::runtime_error(graph.error);

        for (const auto& leaf : op.input.leaves) {
            const auto key = CadAssemblyDB::Binding::keyFor(leaf.occurrenceId, leaf.solidIndex);
            const auto& part = graph.partsByInputKey.at(key);
            const auto geometry = part->geometry();
            if (!geometry) throw std::runtime_error("STEP part has no geometry binding");
            auto fingerprint = CadAssemblyDB::fingerprint(geometry->read());
            if (fingerprint.isEmpty()) throw std::runtime_error("Cannot fingerprint STEP geometry");
            op.input.cad.bindings.push_back({leaf.occurrenceId, QUuid::createUuid(), part->getDBInstanceID(),
                geometry->getDBInstanceID(), CadAssemblyDB::Matrix::Identity(), std::move(fingerprint),
                true, {}, leaf.solidIndex});
        }
        if (op.input.cad.bindings.size() != op.input.leaves.size())
            throw std::runtime_error("Incomplete STEP part bindings");
        const auto cad = trans::TransDB::create<CadAssemblyDB>();
        if (!cad || !document->attachOwnedChild(graph.object->getDBInstanceID(),
                cad->getDBInstanceID(), CadAssemblyDB::kOwnerRelation))
            throw std::runtime_error("Cannot attach the CAD assembly to the model object");
        int pointCount = 0;
        for (const auto& definition : *op.input.cad.definitions)
            pointCount += static_cast<int>(definition.points.size());
        const auto hash = QString::fromLatin1(op.input.cad.source->sha256);
        cad->publish(std::make_shared<const CadAssemblyDB::Version>(std::move(op.input.cad)));
        const auto size = op.input.bounds.max - op.input.bounds.min;
        const auto instance = QString::number(graph.instance->getDBInstanceID().getValue());
        op.result = {{"success", true}, {"objectId", instance}, {"instanceId", instance},
            {"dimensionsMm", QVariantList{size.x, size.y, size.z}}, {"pointCount", pointCount},
            {"sourceSha256", hash}, {"printBedId", QString::number(op.bed.getValue())},
            {"partCount", static_cast<qlonglong>(op.input.leaves.size())},
            {"triangleCount", triangleCount}, {"meshSettings", StepImport::optionsParams(op.options)}};
        if (op.input.excludedSurfaceFaces) {
            op.result.insert("excludedSurfaceFaces", op.input.excludedSurfaceFaces);
            op.result.insert("surfaceWarning",
                tr("Excluded surface geometry (%1 faces outside closed solids).").arg(op.input.excludedSurfaceFaces));
        }
        publication->drainNotifications();
        if (!publication->observerError().empty())
            throw std::runtime_error(publication->observerError());
        if (op.cancelled->load() || document->projectGeneration() != op.generation)
            throw std::runtime_error("STEP import cancelled");

        history.commitTransaction();
        op.committed = true;
    } catch (...) {
        const auto problem = exceptionMessage();
        const auto top = history.getUndoTransactionSummary();
        const auto action = top.metadata.find("actionCode");
        const auto invocation = top.metadata.find("invocationId");
        op.committed = top.id != priorCommit &&
            action != top.metadata.end() && action->second == "import_step" &&
            invocation != top.metadata.end() && invocation->second == op.id.toStdString();
        if (op.committed) {
            op.result.insert("publicationWarning", problem);
            history.commitTransaction();  // Finishes the moved-from active transaction.
            try {
                publication->refreshHistoryState();
            } catch (...) {
                op.result.insert("publicationWarning", problem + "\n" + exceptionMessage());
            }
        } else if (publication) {
            try {
                history.rollbackTransaction();
                publication->compensateRegistration();
                publication->drainNotifications();
                if (!publication->matchesBefore())
                    throw std::runtime_error("STEP rollback did not restore the original document");
                if (op.cancelled->load() || document->projectGeneration() != op.generation)
                    op.result = {{"cancelled", true}, {"success", false}};
                else
                    fail(problem);
            } catch (...) {
                publication->requireRecovery();
                fail(tr("STEP rollback failed. Reopen the application to recover. %1").arg(exceptionMessage()), true);
            }
        } else {
            fail(problem);
        }
    }

    if (op.committed) {
        try {
            publication->drainNotifications();
            if (!publication->observerError().empty())
                op.result.insert("publicationWarning", QString::fromStdString(publication->observerError()));
        } catch (...) {
            publication->requireRecovery();
            op.result.insert("recoveryRequired", true);
            op.result.insert("publicationWarning", exceptionMessage());
        }
        publication.reset();
        try {
            SliceSettingsBridge::instance()->markNeedsReslice();
            if (auto camera = CameraNavigationController::currentCamera())
                CameraNavigationController::fitScene(camera);
        } catch (...) {
            op.result.insert("publicationWarning", exceptionMessage());
        }
    }
}

QVariant StepImportHandler::getCompletionResult() const {
    return m_operation ? QVariant(m_operation->result) : QVariant{};
}

QString StepImportHandler::getTaskDescription() const { return tr("Importing STEP…"); }

void StepImportHandler::onCleanup() {
    if (m_operation) m_operation->cancelled->store(true);
    if (activeImport == this) activeImport.clear();
    m_operation.reset();
}
