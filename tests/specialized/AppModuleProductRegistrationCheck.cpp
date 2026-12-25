#include "ApplicationModuleRegistration.hpp"
#include "ActionHandlerRegistry.hpp"
#include "AppInfo.h"
#include "CameraBridge.hpp"
#include "CameraDB.hpp"
#include "DBPropertyBridge.hpp"
#include "DocumentManager.hpp"
#include "PrintBedDB.hpp"
#include "PrintBedTemplateDB.hpp"

#include <QCoreApplication>
#include <QMetaProperty>
#include <QtQml/qqml.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {

class RetiredCameraWidget : public AutoRegisterDB {
public:
    explicit RetiredCameraWidget(trans::TypeID type) : m_type(type) {}
    trans::TypeID getTypeID() const override { return m_type; }

private:
    trans::TypeID m_type;
};

bool require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
    }
    return condition;
}

bool hasAction(const std::vector<QString>& actions, const char* actionCode) {
    return std::find(actions.begin(), actions.end(), QString::fromUtf8(actionCode))
        != actions.end();
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    registerApplicationModules();

    const auto actions = ActionHandlerRegistry::instance().getRegisteredActions();
    bool valid = true;
    valid &= require(hasAction(actions, "file.import"),
                     "Unified file import action must be registered");
    valid &= require(!hasAction(actions, "model.import.choose") &&
                     !hasAction(actions, "machine.selector.open") &&
                     !hasAction(actions, "slice.settings") &&
                     !hasAction(actions, "printer.control.open") &&
                     !hasAction(actions, "printer.control.search") &&
                     !hasAction(actions, "model.library.open"),
                     "Presentation-only commands must not be Action handlers");
    valid &= require(hasAction(actions, "interaction.model"),
                     "Interaction actions were not composed");
    valid &= require(hasAction(actions, "import_model"),
                     "Model import action was not composed");
    valid &= require(hasAction(actions, "model.library.local.search"),
                     "Interaction model-library action was not composed");

    // Register the real modules above, then ensure retired viewport controls
    // cannot be recreated through an action or the QML bridge surface.
    for (const char* action : {"widget.create.axis", "widget.delete.axis",
                               "widget.create.orientation", "widget.delete.orientation",
                               "interaction.cameraOrientation", "camera_orientation.handle.clicked"}) {
        valid &= require(!hasAction(actions, action),
                         "A retired viewport widget action is still registered");
        valid &= require(!ActionHandlerRegistry::instance().getOrCreateHandler(action),
                         "A retired viewport widget handler can still be created");
    }
    const auto& dbBridge = DBPropertyBridge::staticMetaObject;
    valid &= require(dbBridge.indexOfProperty("axisDisplayExists") == -1 &&
                     dbBridge.indexOfProperty("orientationDisplayExists") == -1,
                     "Retired viewport widget state is still exposed to QML");
    valid &= require(dbBridge.indexOfProperty("meshCount") >= 0 &&
                     dbBridge.indexOfProperty("gridDisplayExists") >= 0,
                     "Shared DB bridge properties were removed with viewport widgets");
    const auto& cameraBridge = CameraBridge::staticMetaObject;
    valid &= require(cameraBridge.indexOfSignal("orientationClicked(int,QString)") == -1 &&
                     cameraBridge.indexOfMethod("calculateTargetPosition(QString)") == -1 &&
                     cameraBridge.indexOfMethod("calculateTargetUp(QString)") == -1,
                     "Retired orientation animation API is still exposed to QML");
    valid &= require(hasAction(actions, "camera.view.direction") &&
                     ActionHandlerRegistry::instance().getOrCreateHandler("camera.view.direction") ==
                         ActionHandlerRegistry::instance().getOrCreateHandler("camera.view.front"),
                     "Navigator and preset actions must share the camera handler");
    valid &= require(cameraBridge.indexOfMethod("calculateTargetPose(QVector3D)") == -1 &&
                     cameraBridge.indexOfMethod("syncOrbitParameters()") == -1 &&
                     cameraBridge.indexOfSignal("cameraConnected()") >= 0,
                     "Camera pose was not moved out of the QML bridge");
    for (const char* property : {"cameraX", "cameraY", "cameraZ", "upX", "upY", "upZ"}) {
        const int index = cameraBridge.indexOfProperty(property);
        valid &= require(index >= 0 && !cameraBridge.property(index).isWritable(),
                         "Camera state must remain readable and read-only from QML");
    }
    auto* document = DocumentManager::instance();
    const auto camera = trans::TransDB::create<CameraDB>();
    for (const auto type : {trans::TypeID{201}, trans::TypeID{202}}) {
        const auto widget = trans::TransDB::create<RetiredCameraWidget>(type);
        const auto id = widget->getDBInstanceID();
        widget->setProperty(trans::Prop("RetiredCameraWidget", "LinkedCameraID"), camera->getDBInstanceID());
        const auto edges = document->getDependencyRelationEdges();
        valid &= require(!document->getOwner(id).isValid() &&
                         std::none_of(edges.begin(), edges.end(), [&](const auto& edge) { return edge.targetId == id; }),
                         "Retired viewport widget camera reference created a relation");
    }

    valid &= require(qmlTypeId("GeoPlatform", 1, 0, "AppInfo") >= 0,
                     "Core QML registration is missing");
    valid &= require(qmlTypeId("GeoPlatform", 1, 0, "ModelService") >= 0,
                     "Services QML registration is missing");
    valid &= require(qmlTypeId("GeoPlatform", 1, 0, "PrinterService") >= 0,
                     "Printer QML registration is missing");
    valid &= require(qmlTypeId("GeoPlatform", 1, 0, "DBPropertyBridge") >= 0,
                     "Bridge QML registration is missing");

    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    const auto bed = trans::TransDB::create<PrintBedDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    const auto edges = document->getDependencyRelationEdges();
    valid &= require(std::any_of(edges.begin(), edges.end(), [&](const auto& edge) {
        return edge.sourceId == definition->getDBInstanceID() && edge.targetId == bed->getDBInstanceID();
    }), "Print-bed template reference did not create its dependency");

    const QMetaObject& appInfo = AppInfo::staticMetaObject;
    const int localeIndex = appInfo.indexOfProperty("locale");
    const int localesIndex = appInfo.indexOfProperty("locales");
    valid &= require(localeIndex >= 0 && appInfo.property(localeIndex).isWritable(),
                     "AppInfo.locale must remain writable from QML");
    valid &= require(localesIndex >= 0 && !appInfo.property(localesIndex).isWritable(),
                     "AppInfo.locales must remain read-only in QML");

    return valid ? EXIT_SUCCESS : EXIT_FAILURE;
}
