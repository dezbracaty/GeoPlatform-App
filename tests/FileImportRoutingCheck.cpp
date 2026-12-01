#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "EnvironmentManager.hpp"
#include "EnvironmentSwitchHandler.hpp"
#include "FileImportHandler.hpp"
#include "MenuData.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>

#include <iostream>

namespace {

// Test doubles record dispatch only; they do not parse or validate business DBs.
class ImportProbe final : public StandardActionHandler {
public:
    int calls = 0;
    int exits = 0;
    bool reject = false;
    bool suspended = false;
    QVariantMap params;

    void onEnter(std::shared_ptr<ActionContext> context) override {
        StandardActionHandler::onEnter(context);
        ++calls;
        params = context->getParams();
        if (reject) {
            context->setError(ActionErrorCode::InvalidParams, "Importer rejected file");
            setActive(false);
        } else {
            emit requestBackgroundExecution();
        }
    }
    void onSuspend() override { suspended = true; setActive(false); }
    void onResume() override { suspended = false; setActive(true); }
    void onExit() override { ++exits; StandardActionHandler::onExit(); }
    void finish() {
        emit requestResume();
        ActionManager::getInstance()->deactivateActiveHandler();
    }
};

bool require(bool condition, const char* message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

} // namespace

int main(int argc, char* argv[]) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication app(argc, argv);
    MenuData::getInstance()->loadMenusFromFile(QStringLiteral(FILE_IMPORT_MENU_CONFIG));
    auto* manager = ActionManager::getInstance();
    auto& registry = ActionHandlerRegistry::instance();
    auto model = std::make_shared<ImportProbe>();
    auto gcode = std::make_shared<ImportProbe>();
    auto step = std::make_shared<ImportProbe>();
    auto project = std::make_shared<ImportProbe>();
    registry.registerFactory("file.import", [] { return std::make_shared<FileImportHandler>(); });
    registry.registerFactory("import_mesh", [model] { return model; });
    registry.registerFactory("import_step", [step] { return step; });
    registry.registerFactory("project.import", [project] { return project; });
    registry.registerFactory("load_gcode_file", [gcode] { return gcode; });

    QTemporaryDir directory;
    if (!directory.isValid()) return 1;
    bool valid = true;
    const auto createFile = [&](const QString& name) {
        const auto path = directory.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return QString();
        file.write("test fixture\n");
        return path;
    };
    const auto invoke = [&](const QVariant& path, QVariantMap params = {}) {
        params.insert("filePath", path);
        return manager->triggerAction("file.import", params);
    };

    valid &= require(!manager->triggerAction("file.import"), "Missing path accepted");
    valid &= require(!invoke(directory.filePath("missing.gcode")), "Missing file accepted");
    valid &= require(manager->lastActionOutcome().value("error_code") == "ERR_TARGET_NOT_FOUND",
                     "Missing-file error code lost");
    valid &= require(!invoke(directory.path()), "Directory accepted");
    valid &= require(!invoke("https://example.invalid/model.stl"), "Remote URL accepted");
    valid &= require(model->calls == 0 && gcode->calls == 0,
                     "Invalid path reached an importer");

    for (const auto& suffix : {"gcode", "GCODE"}) {
        EnvironmentSwitchHandler::switchEnvironment("normal");
        const QString path = createFile(QString::fromUtf8("中文 空格 #%.") + suffix);
        valid &= require(!path.isEmpty(), "Could not create GCode path fixture");
        const int previousCalls = gcode->calls;
        const int previousExits = gcode->exits;
        valid &= require(invoke(QUrl::fromLocalFile(path), {{"name", "custom name"}}),
                         "GCode dispatch rejected");
        valid &= require(gcode->calls == previousCalls + 1 && model->calls == 0,
                         "GCode dispatched to wrong importer or more than once");
        valid &= require(gcode->params.value("filePath") == path &&
                         gcode->params.value("name") == "custom name" &&
                         gcode->params.value("confirm").toBool(), "GCode parameters corrupted");
        valid &= require(gcode->suspended && gcode->exits == previousExits,
                         "Dispatch prematurely cleaned up background importer");
        valid &= require(MenuData::getInstance()->currentEnvironment() == "slicing" &&
                         manager->currentEnvironment() == "slicing", "Preview environment not selected");
        const auto receipt = manager->lastActionOutcome();
        const auto result = receipt.value("result").toMap();
        valid &= require(receipt.value("actionCode") == "file.import" &&
                         result.value("importAccepted").toBool() &&
                         result.value("importOutcome").toMap().value("pending").toBool(),
                         "Dispatch receipt lost importer pending state");
        // The generic dispatcher remains callable, but the concrete exclusive
        // importer must reject another import until background work has finished.
        valid &= require(!invoke(path), "Concurrent import accepted");
        valid &= require(manager->lastActionOutcome().value("error_code") == "ERR_SYSTEM_UNAVAILABLE",
                         "Nested importer error code lost");
        gcode->finish();
    }

    EnvironmentSwitchHandler::switchEnvironment("normal");
    for (const auto& suffix : {"stl", "STL"}) {
        const QString path = createFile(QString("model.") + suffix);
        valid &= require(invoke(path, {{"scale", 2.0}}), "Model dispatch rejected");
        valid &= require(model->params.value("filePath") == path &&
                         model->params.value("scale").toDouble() == 2.0,
                         "Model parameters corrupted");
        valid &= require(manager->currentEnvironment() == "normal", "Model import switched to preview");
        model->finish();
    }

    gcode->reject = true;
    valid &= require(!invoke(createFile("rejected.gcode"), {{"confirm", false}}),
                     "Rejected import reported success");
    valid &= require(!gcode->params.value("confirm").toBool(), "Explicit confirmation overwritten");
    valid &= require(manager->lastActionOutcome().value("error_code") == "ERR_INVALID_PARAMS" &&
                     manager->lastActionOutcome().value("error") == "Importer rejected file",
                     "Importer error was not propagated");
    valid &= require(manager->currentEnvironment() == "normal", "Rejected GCode switched environment");

    for (const auto& name : {"model.3mf", "中文 空格.3MF", "print.gcode.3mf"}) {
        const auto path = createFile(QString::fromUtf8(name));
        const int previous = project->calls;
        valid &= require(invoke(path, {{"intent", "geometry"}, {"requestId", "routing"},
                                      {"confirmReplace", false}}),
                         "3MF did not reach project workflow");
        valid &= require(project->calls == previous + 1 && project->params.value("filePath") == path &&
                         project->params.value("intent") == "geometry" &&
                         project->params.value("requestId") == "routing" &&
                         !project->params.value("confirmReplace").toBool(),
                         "3MF intent or explicit decisions lost during dispatch");
        valid &= require(manager->lastActionOutcome().value("result").toMap()
                             .value("importOutcome").toMap().value("pending").toBool(),
                         "3MF pending receipt lost");
        project->finish();
    }
    for (const auto* name : {"source.step", "source.STP"}) {
        const auto path = createFile(name);
        const int before = step->calls;
        valid &= require(invoke(QUrl::fromLocalFile(path)) &&
                         step->calls == before + 1 && step->params.value("filePath") == path,
                         "STEP did not reach its dedicated importer");
        step->finish();
    }
    // The product intentionally exposes STEP, STL, 3MF and .gcode. Other suffixes
    // must reject at dispatch rather than reaching a different mesh loader.
    const int calls = model->calls, projectCalls = project->calls, gcodeCalls = gcode->calls;
    for (const auto& suffix : {"txt", "obj", "glb", "gco", "g"})
        valid &= require(!invoke(createFile(QString("unsupported.") + suffix)), "Unsupported suffix accepted");
    valid &= require(model->calls == calls && project->calls == projectCalls && gcode->calls == gcodeCalls,
                     "Unsupported suffix reached an importer");

    gcode->reject = false;
    EnvironmentManager::instance()->setValidationCallback([](const QString&) { return false; });
    valid &= require(!invoke(createFile("switch-rejected.gcode")), "Preview switch rejection ignored");
    valid &= require(manager->lastActionOutcome().value("result").toMap().value("importAccepted").toBool(),
                     "Preview failure lost already-accepted import receipt");
    EnvironmentManager::instance()->setValidationCallback({});
    gcode->finish();

    manager->cleanupBeforeShutdown();
    registry.clearCache();
    if (valid) std::cout << "File import routing checks passed\n";
    return valid ? 0 : 1;
}
