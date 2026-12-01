#include "ModelFileController.hpp"
#include "InteractionRegistration.hpp"
#include "SelectionBridge.hpp"
#include "ModelCreationUtil.hpp"
#include "ImportFileFormat.hpp"
#include "StepImportHandler.hpp"
#include "StepImportOptions.hpp"
#include <ActionManager.hpp>
#include <TransactionManager.hpp>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QUuid>
#include <utility>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <PrintBedDB.hpp>
#include <MenuData.hpp>
#include <MenuItem.hpp>
#include <MenuGroup.hpp>
#include <TaskStateNotifier.hpp>
#include <QUrl>
#include <QThread>

REGISTER_INTERACTION_QML_SINGLETON_CUSTOM(ModelFileController, "ModelFileController", &ModelFileController::create)
ModelFileController* ModelFileController::instance() {
    static auto* value = [] {
        auto* controller = new ModelFileController;
        QQmlEngine::setObjectOwnership(controller, QQmlEngine::CppOwnership);
        return controller;
    }();
    return value;
}
ModelFileController* ModelFileController::create(QQmlEngine*, QJSEngine*) { return instance(); }
ModelFileController::ModelFileController() {
    connect(SelectionBridge::instance(), &SelectionBridge::activeTargetChanged, this, &ModelFileController::capabilitiesChanged);
    const auto updateMenus=[this] {
        std::function<void(TMenuItem*)> update=[&](TMenuItem* item) {
            const auto action=item->actionCode();
            if(action.startsWith("model.export.selection."))item->enabled(canExportSelection());
            else if(action.startsWith("model.export.plate."))item->enabled(canExportPlate());
            else if(action=="file.save" || action=="file.saveAs")item->enabled(canSaveProject());
            else if(action.startsWith("model.export.owner."))item->enabled(!exportTargets("owner").empty());
            for(auto* child:item->getItems())update(child);
        };
        for(const auto* name:{"Menu","NoSelection","SingleModel","MultipleModels","ModelPart"})
            if(const auto* group=MenuData::getInstance()->getGroup(name))for(auto* item:group->items())update(item);
    };
    connect(this,&ModelFileController::capabilitiesChanged,this,updateMenus);
    connect(MenuData::getInstance(),&MenuData::environmentChanged,this,updateMenus);
    updateMenus();

    connect(ActionManager::getInstance(), &ActionManager::invocationCompleted, this,
        [this](const QString& invocationId, const QVariantMap& outcome) {
            if (outcome.value("actionCode") == QStringLiteral("import_step"))
                LOG_INFO("STEP import terminal: {}",
                    QJsonDocument::fromVariant(outcome).toJson(QJsonDocument::Compact).toStdString());
            if (m_localStepInvocations.remove(invocationId)) {
                emit stepImportCompleted(outcome);
            }
            const auto deferredId = m_deferredInvocations.take(invocationId);
            emit localImportCompleted(deferredId.isEmpty() ? invocationId : deferredId, outcome);

            if (!m_deferredOpen || m_deferredOpen->waitingFor != invocationId) return;
            if (!outcome.value("released").toBool()) {
                const auto request = std::exchange(m_deferredOpen, std::nullopt);
                emit localImportCompleted(request->requestId,
                    {{"success", false}, {"released", false},
                     {"error", tr("The STEP import did not release the document.")}});
                return;
            }
            QTimer::singleShot(0, this, [this, invocationId] {
                if (!m_deferredOpen || m_deferredOpen->waitingFor != invocationId) return;
                const auto request = std::exchange(m_deferredOpen, std::nullopt);
                const auto result = dispatchImport(request->action, request->parameters);
                if (result.value("pending").toBool())
                    m_deferredInvocations.insert(result.value("invocationId").toString(), request->requestId);
                else
                    emit localImportCompleted(request->requestId, result);
            });
        }, Qt::QueuedConnection);
    // One process-lifetime projection, like the other document singleton bridges.
    DocumentManager::instance()->addChangeListener([this](const auto& change) {
        if (change.dbType != TypeID::MODEL_INSTANCE_DB && change.dbType != TypeID::PRINT_BED_DB && change.dbType != TypeID::SLICING_CONFIG_DB) return;
        if (QThread::currentThread() == thread()) emit capabilitiesChanged();
        else QMetaObject::invokeMethod(this, [this] { emit capabilitiesChanged(); }, Qt::QueuedConnection);
    });
}
QString ModelFileController::projectFile() const { return m_projectPath.isEmpty() ? QString{} : QUrl::fromLocalFile(m_projectPath).toString(); }
void ModelFileController::setProjectPath(const QString& path) {
    if (m_projectPath == path) return;
    m_projectPath = path; emit projectFileChanged();
}
QVariantList ModelFileController::exportTargets(const QString& scope) const {
    auto* document = DocumentManager::instance();
    QVariantList result;
    if (scope == "selection" || scope == "owner") {
        auto* selection = SelectionBridge::instance();
        auto ids = selection->getSelectedIds();
        if (scope == "owner" && selection->modifierTarget()) ids = {selection->activeInstanceId()};
        for (auto id : ids) if (document->getDB<ModelInstanceDB>(id)) result.append(QString::number(id.getValue()));
    } else {
        const auto bed = ModelCreationUtil::resolvePrintBed();
        for (const auto& db : document->getDBInstancesByType(TypeID::MODEL_INSTANCE_DB)) {
            const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(db);
            if (model && (scope == "project" || (bed && model->getParentPrintBedDBId() == bed->getDBInstanceID())))
                result.append(QString::number(model->getDBInstanceID().getValue()));
        }
    }
    return result;
}
bool ModelFileController::canExportSelection() const { return !exportTargets("selection").empty(); }
bool ModelFileController::canExportPlate() const { return !exportTargets("plate").empty(); }

bool ModelFileController::canSaveProject() const { return !exportTargets("project").empty(); }

QVariantMap ModelFileController::dispatchImport(const QString& action, const QVariantMap& parameters) {
    auto* manager = ActionManager::getInstance();
    if (TransactionManager::instance().recoveryRequired())
        return {{"accepted", false}, {"success", false}, {"released", true},
                {"error", tr("Reopen the application to recover this document.")}};
    if (action == "project.import" || action == "project.open")
        return manager->invokeTrackedAction(action, parameters);

    const auto receipt = manager->invokeActionWithReceipt(action, parameters);
    if (!receipt.value("accepted").toBool() || !receipt.value("success").toBool() ||
        action != "file.import")
        return receipt;
    return receipt.value("result").toMap().value("importOutcome").toMap();
}

QVariantMap ModelFileController::importLocal(const QString& action, const QVariantMap& parameters) {
    const auto url = parameters.value("filePath").toUrl();
    const QString path = url.isLocalFile() ? url.toLocalFile() : parameters.value("filePath").toString();
    const auto format = classifyImportFile(path);
    const auto pendingStep = StepImportHandler::pendingInvocation();
    const auto intent = parameters.value("intent").toString();
    const bool canReplace = (action == "project.open" || action == "project.import" ||
        (action == "file.import" && format == ImportFileFormat::ThreeMf)) &&
        (intent.isEmpty() || intent == "project");

    if (canReplace && (!pendingStep.isEmpty() || m_deferredOpen)) {
        const QFileInfo file(path);
        if (format != ImportFileFormat::ThreeMf ||
            (!url.scheme().isEmpty() && !url.isLocalFile() && !file.isAbsolute()) ||
            !file.isFile() || !file.isReadable())
            return {{"accepted", false}, {"success", false},
                    {"error", tr("A readable local 3MF file is required.")}};
        const auto name = file.absoluteFilePath();
        auto normalized = parameters;
        normalized.insert("filePath", name);
        if (!m_deferredOpen) {
            m_deferredOpen = DeferredOpen{action, normalized, pendingStep,
                QUuid::createUuid().toString(QUuid::WithoutBraces)};
            StepImportHandler::cancel(pendingStep);
            LOG_INFO("Project open queued until STEP invocation releases: {}",
                pendingStep.toStdString());
        } else if (m_deferredOpen->action != action || m_deferredOpen->parameters != normalized) {
            return {{"accepted", false}, {"success", false},
                {"status", "project_open_already_queued"},
                {"error", tr("A different project is already waiting to open.")}};
        }
        return {{"accepted", true}, {"success", true}, {"pending", true},
            {"status", "queued"}, {"invocationId", m_deferredOpen->requestId}};
    }

    if (m_deferredOpen)
        return {{"accepted", false}, {"success", false},
                {"error", tr("A project is waiting to open.")}};
    const auto outcome = dispatchImport(action, parameters);
    if (action == "file.import" && format == ImportFileFormat::Step && outcome.value("pending").toBool())
        m_localStepInvocations.insert(outcome.value("invocationId").toString());
    return outcome;
}

QVariantMap ModelFileController::importFromUi(const QString& action, const QVariantMap& parameters) {
    const auto url = parameters.value("filePath").toUrl();
    const QString path = url.isLocalFile() ? url.toLocalFile() : parameters.value("filePath").toString();
    if (action != "file.import" || classifyImportFile(path) != ImportFileFormat::Step)
        return importLocal(action, parameters);

    const auto reject = [](const QString& error) {
        return QVariantMap{{"accepted", false}, {"success", false}, {"released", true}, {"error", error}};
    };
    if (m_stepConfirmation || !StepImportHandler::pendingInvocation().isEmpty() || m_deferredOpen)
        return reject(tr("Another file import is in progress."));
    if (TransactionManager::instance().recoveryRequired())
        return reject(tr("Reopen the application to recover this document."));
    const QFileInfo file(path);
    const auto bed = ModelCreationUtil::resolvePrintBed(parameters.value("printBedId"));
    if ((!url.scheme().isEmpty() && !url.isLocalFile() && !file.isAbsolute()) ||
        !file.isFile() || !file.isReadable() || !bed)
        return reject(tr("A readable local STEP file and a print bed are required."));

    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::allWindows()) {
        auto* quick = qobject_cast<QQuickWindow*>(candidate);
        if (quick && quick->isVisible() && qmlEngine(quick)) {
            window = quick;
            if (quick->isActive()) break;
        }
    }
    if (!window) return reject(tr("Cannot open the STEP import options."));

    using Settings = CadAssemblyDB::MeshSettings;
    QQmlComponent component(qmlEngine(window),
        QUrl(QStringLiteral("qrc:/qt/qml/GPlatform/qml/dialogs/StepImportDialog.qml")));
    auto* dialog = component.createWithInitialProperties({
        {"hostItem", QVariant::fromValue(window->contentItem())}, {"fileName", file.fileName()},
        {"defaults", StepImport::settingsParams({})},
        {"linearMin", Settings::minLinearDeflectionMm}, {"linearMax", Settings::maxLinearDeflectionMm},
        {"angularMin", Settings::minAngularDeflectionRad}, {"angularMax", Settings::maxAngularDeflectionRad}});
    if (!dialog) {
        LOG_WARN("Cannot create STEP import dialog: {}", component.errorString().toStdString());
        return reject(tr("Cannot open the STEP import options."));
    }
    auto normalized = parameters;
    normalized.insert("filePath", file.absoluteFilePath());
    normalized.insert("printBedId", QVariant::fromValue(bed->getDBInstanceID().getValue()));
    const auto requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_stepConfirmation = StepConfirmation{dialog, requestId, std::move(normalized),
        DocumentManager::instance()->projectGeneration()};
    dialog->setParent(this);
    QQmlEngine::setObjectOwnership(dialog, QQmlEngine::CppOwnership);
    connect(dialog, SIGNAL(decision(QVariant)), this, SLOT(resolveStepOptions(QVariant)));
    connect(dialog, &QObject::destroyed, this, [this, requestId] {
        if (m_stepConfirmation && m_stepConfirmation->requestId == requestId) resolveStepOptions({});
    });
    connect(window, &QObject::destroyed, dialog, [this, requestId] {
        if (m_stepConfirmation && m_stepConfirmation->requestId == requestId) resolveStepOptions({});
    });
    LOG_INFO("STEP mesh options opened: {} ({})", requestId.toStdString(), file.fileName().toStdString());
    QMetaObject::invokeMethod(dialog, "open");
    return {{"accepted", true}, {"success", true}, {"pending", true},
            {"status", "awaiting_options"}, {"invocationId", requestId}};
}

void ModelFileController::resolveStepOptions(const QVariant& decision) {
    if (!m_stepConfirmation) return;
    const auto request = std::exchange(m_stepConfirmation, std::nullopt);
    const auto values = decision.toMap();
    const bool confirmed = !values.isEmpty();
    const auto settings = StepImport::settingsFromParams(values);
    if (auto* dialog = request->dialog.data()) {
        disconnect(dialog, nullptr, this, nullptr);
        if (confirmed && settings)
            QMetaObject::invokeMethod(dialog, "rememberOptions", Q_ARG(QVariant, QVariant(StepImport::settingsParams(*settings))));
        QMetaObject::invokeMethod(dialog, "close");
        dialog->deleteLater();
    }
    if (!confirmed || request->generation != DocumentManager::instance()->projectGeneration()) {
        LOG_INFO("STEP mesh options cancelled: {}", request->requestId.toStdString());
        emit localImportCompleted(request->requestId,
            {{"accepted", true}, {"success", false}, {"released", true}, {"status", "cancelled"}});
        return;
    }
    QVariantMap outcome;
    if (settings) {
        auto params = request->parameters;
        params.insert(StepImport::settingsParams(*settings));
        outcome = importLocal("file.import", params);
        if (outcome.value("pending").toBool()) {
            m_deferredInvocations.insert(outcome.value("invocationId").toString(), request->requestId);
            return;
        }
    } else {
        outcome = {{"accepted", false}, {"success", false}, {"released", true},
                   {"error", tr("Invalid STEP mesh settings.")}};
    }
    emit stepImportCompleted(outcome);
    emit localImportCompleted(request->requestId, outcome);
}
