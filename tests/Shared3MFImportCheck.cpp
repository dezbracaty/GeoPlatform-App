#include "ApplicationModuleRegistration.hpp"
#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "DocumentManager.hpp"
#include "LocalModelLibraryService.h"
#include "MaterialDB.hpp"
#include "MenuData.hpp"
#include "ModelGeometryDB.hpp"
#include "ModelInstanceDB.hpp"
#include "ModelObjectDB.hpp"
#include "ModelPartDB.hpp"
#include "NotificationManager.h"
#include "PrintBedDB.hpp"
#include "PrintBedTemplateDB.hpp"
#include "SlicingBackend.hpp"
#include "SettingsHelper.h"
#include "TaskStateNotifier.hpp"
#include "TransactionManager.hpp"

#include <QFile>
#include <QGuiApplication>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <vtkPolyData.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
QByteArray bytes(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot read controlled 3MF fixture");
    return file.readAll();
}
template<class T> std::vector<std::shared_ptr<T>> objects(TypeID type) {
    std::vector<std::shared_ptr<T>> result;
    for (const auto& value : DocumentManager::instance()->getDBInstancesByType(type))
        if (auto object = std::dynamic_pointer_cast<T>(value)) result.push_back(object);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a->getDBInstanceID().getValue() < b->getDBInstanceID().getValue();
    });
    return result;
}
QString importAndWait(const QString& filename, const QString& intent,
                      const QString& action = "file.import") {
    const auto& path = filename;
    const auto source = bytes(path);
    auto* actions = ActionManager::getInstance();
    QStringList warnings;
    const auto warningConnection = QObject::connect(NotificationManager::instance(),
        &NotificationManager::warningOccurred, actions,
        [&](const QString&, const QString& message) { warnings.push_back(message); });
    const auto disconnectWarning = qScopeGuard([&] { QObject::disconnect(warningConnection); });
    int completions=0;
    const auto connection=QObject::connect(actions, &ActionManager::actionCompleted,
        actions, [&](const QString& action, bool) {
            // This observes cleanup, not success. The independently checked
            // published graph below owns the business success assertion.
            if (action=="ProjectImportHandler") ++completions;
        });
    const auto disconnect=qScopeGuard([&]{QObject::disconnect(connection);});
    QVariantMap params{{"filePath",path},{"confirmReplace",true},
        {"requestId",QUuid::createUuid().toString(QUuid::WithoutBraces)}};
    if (!intent.isEmpty()) params.insert("intent",intent);
    auto* library = LocalModelLibraryService::instance();
    const auto libraryId = action == "model.library.import" ? library->registerSessionModel(path) : QString{};
    const auto unregister = qScopeGuard([&] { if (!libraryId.isEmpty()) library->unregisterSessionModel(libraryId); });
    if (action == "model.library.import") {
        require(!libraryId.isEmpty(), "Cannot register the controlled library model");
        params.remove("filePath");
        params.insert("libraryItemId",libraryId);
    }
    const auto receipt=actions->invokeActionWithReceipt(action, params);
    require(receipt.value("accepted").toBool() && receipt.value("success").toBool(),
            "Common file.import rejected controlled 3MF input");
    if (!action.startsWith("project.")) {
        const auto routed=receipt.value("result").toMap();
        require(routed.value("importAction").toString()=="project.import" && routed.value("importAccepted").toBool(),
                "3MF did not route to the real ProjectImportHandler");
    }
    require(QTest::qWaitFor([&]{return completions==1 && !TaskStateNotifier::instance()->isBusy();},20000),
            "Concrete 3MF task did not complete exactly once and release its busy state");
    require(source == bytes(path), "Application import modified its controlled input");
    DocumentManager::instance()->flushPendingChanges();
    return warnings.join('\n');
}

void checkSharedInstances() {
    auto* document = DocumentManager::instance();
    const auto models = objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB);
    const auto instances = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    require(models.size() == 2 && instances.size() == 2, "Wrong shared 3MF import object or instance count");
    std::vector<std::shared_ptr<ModelGeometryDB>> geometries;
    for (std::size_t i = 0; i < models.size(); ++i) {
        const auto& model = models[i];
        const auto& instance = instances[i];
        const auto parts = model->parts();
        require(parts.size() == 1 && instance->object() == model && instance->getPrintable(),
                "Wrong object, part or printable state for imported instance");
        const auto& part = parts.front();
        const auto geometry = part->geometry();
        const auto material = part->getMaterial();
        require(geometry && material &&
                document->getOwner(instance->getDBInstanceID()) == model->getDBInstanceID() &&
                document->getOwner(part->getDBInstanceID()) == model->getDBInstanceID() &&
                document->getOwner(geometry->getDBInstanceID()) == part->getDBInstanceID() &&
                document->getOwner(material->getDBInstanceID()) == part->getDBInstanceID(),
                "Imported instance or part has the wrong owner");
        const auto read = geometry->read();
        require(bool(read), "Imported part has no immutable geometry");
        auto& mesh = const_cast<vtkPolyData&>(read.polyData());
        require(mesh.GetNumberOfPoints() == 8 && mesh.GetNumberOfPolys() == 12,
                "Imported box does not have the fixture vertex and triangle counts");
        const auto bounds = instance->worldBounds();
        const auto size = bounds.getSize();
        require(bounds.valid && std::abs(size.x - 20) < 1e-4 &&
                std::abs(size.y - 30) < 1e-4 && std::abs(size.z - 40) < 1e-4 &&
                std::abs(bounds.min.z) < 1e-4, "Imported bounds differ from the source box on the bed");
        geometries.push_back(geometry);
    }
    require(geometries[0] != geometries[1], "Foreign instances did not get independent geometry copies");
    const auto delta = instances[1]->worldBounds().getCenter() - instances[0]->worldBounds().getCenter();
    require(std::abs(std::abs(delta.x) - 60) < 1e-4 && std::abs(delta.y) < 1e-4 && std::abs(delta.z) < 1e-4,
            "Geometry append changed the source relative placement");
}
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("GPlatformTests");
    app.setApplicationName("Shared3MF-" + QUuid::createUuid().toString(QUuid::Id128));
    QTemporaryDir settings;
    int status = 0;
    try {
        require(settings.isValid(), "Cannot create isolated 3MF integration settings");
        qputenv("GPLATFORM_CONFIG_ROOT", settings.path().toUtf8());
        SettingsHelper::getInstance()->init(argv);
        registerApplicationModules();
        MenuData::getInstance()->loadMenusFromFile(QStringLiteral(SHARED_3MF_MENUS));
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        const auto input = QStringLiteral(SHARED_3MF_FIXTURE);
        const auto revision = GPlatform::SlicingBackend::instance().configurationRevision();
        for (const auto* action : {"file.import", "import_model", "model.library.import"}) {
            const auto warnings = importAndWait(input, {}, action);
            require(warnings.contains("Confirm the import options to continue."),
                    "An interactive 3MF alias silently chose an import mode");
            require(objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).empty() &&
                    objects<PrintBedDB>(TypeID::PRINT_BED_DB).size() == 1 &&
                    GPlatform::SlicingBackend::instance().configurationRevision() == revision,
                    "An undecided import modified the document or configuration");
        }
        importAndWait(input, "geometry", "model.library.import");
        checkSharedInstances();
        require(ActionManager::getInstance()->triggerAction("edit.undo"), "Cannot undo shared 3MF append");
        require(objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB).empty() &&
                objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).empty(), "Undo left a shared 3MF model graph");
        require(ActionManager::getInstance()->triggerAction("edit.redo"), "Cannot redo shared 3MF append");
        checkSharedInstances();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        status = 1;
    }
    ActionManager::getInstance()->cleanupBeforeShutdown();
    ActionHandlerRegistry::instance().clearCache();
    return status;
}
