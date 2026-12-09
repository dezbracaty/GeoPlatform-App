#include "ApplicationModuleRegistration.hpp"
#include <ActionHandlerRegistry.hpp>
#include <ActionManager.hpp>
#include <DocumentManager.hpp>
#include <ModelCreationUtil.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelGeometryDB.hpp>
#include <TransDBSerialization.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include <StepModelReader.hpp>
#include <TransactionManager.hpp>
#include <UnifiedModelImportHandler.hpp>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QEventLoop>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <BRepPrimAPI_MakeBox.hxx>
#include <StepData_ConfParameters.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <gp_Pln.hxx>
#include <vtkPolyData.h>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void near(float value, float expected, const char* message) { require(std::abs(value - expected) < .002f, message); }

void writeAssembly(const QString& path, double factor = 1, bool inches = false) {
    Handle(TDocStd_Document) document = new TDocStd_Document("BinXCAF");
    XCAFDoc_DocumentTool::Set(document->Main());
    XCAFDoc_DocumentTool::SetLengthUnit(document, 1.0, UnitsMethods_LengthUnit_Millimeter);
    const auto shapes = XCAFDoc_DocumentTool::ShapeTool(document->Main());
    const auto definition = shapes->AddShape(BRepPrimAPI_MakeBox(20*factor, 30*factor, 40*factor).Shape(), false);
    TDataStd_Name::Set(definition, "Box definition");
    TopoDS_Compound compound;
    BRep_Builder{}.MakeCompound(compound);
    const auto assembly = shapes->AddShape(compound, true);
    gp_Trsf first;
    first.SetTranslation(gp_Vec(10*factor, 20*factor, 30*factor));
    shapes->AddComponent(assembly, definition, TopLoc_Location(first));
    gp_Trsf second;
    second.SetRotation(gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)), M_PI / 2);
    second.SetTranslationPart(gp_Vec(60*factor, 80*factor, 10*factor));
    shapes->AddComponent(assembly, definition, TopLoc_Location(second));
    shapes->UpdateAssemblies();
    STEPCAFControl_Writer writer;
    StepData_ConfParameters parameters;
    parameters.InitFromStatic();
    parameters.WriteAssembly = StepData_ConfParameters::WriteMode_Assembly_On;
    parameters.WriteUnit = inches ? UnitsMethods_LengthUnit_Inch : UnitsMethods_LengthUnit_Millimeter;
    require(writer.Transfer(document, parameters), "Cannot transfer STEP test assembly");
    std::ofstream stream(path.toStdString(), std::ios::binary);
    require(writer.WriteStream(stream) == IFSelect_RetDone, "Cannot write STEP test assembly");
}

void writeDiagnosticAssembly(const QString& path, bool includeBox) {
    Handle(TDocStd_Document) document = new TDocStd_Document("BinXCAF");
    XCAFDoc_DocumentTool::Set(document->Main());
    XCAFDoc_DocumentTool::SetLengthUnit(document, 1.0, UnitsMethods_LengthUnit_Millimeter);
    const auto shapes = XCAFDoc_DocumentTool::ShapeTool(document->Main());
    TopoDS_Compound compound;
    BRep_Builder{}.MakeCompound(compound);
    const auto assembly = shapes->AddShape(compound, true);
    if (includeBox) {
        const auto box = shapes->AddShape(BRepPrimAPI_MakeBox(20,30,40).Shape(), false);
        shapes->AddComponent(assembly, box, {});
    }
    // A zero-area planar face is representable in STEP but cannot yield
    // triangles. It is intentionally independent of the valid box.
    BRepBuilderAPI_MakePolygon polygon;
    polygon.Add(gp_Pnt(0,0,0)); polygon.Add(gp_Pnt(1,0,0)); polygon.Add(gp_Pnt(2,0,0)); polygon.Close();
    const auto face = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)), polygon.Wire()).Face();
    const auto empty = shapes->AddShape(face, false);
    shapes->AddComponent(assembly, empty, {});
    shapes->UpdateAssemblies();
    STEPCAFControl_Writer writer;
    StepData_ConfParameters parameters;
    parameters.InitFromStatic();
    parameters.WriteAssembly = StepData_ConfParameters::WriteMode_Assembly_On;
    require(writer.Transfer(document, parameters), "Cannot transfer diagnostic STEP fixture");
    std::ofstream stream(path.toStdString(), std::ios::binary);
    require(writer.WriteStream(stream) == IFSelect_RetDone, "Cannot write diagnostic STEP fixture");
}

void run(const QString& externalPath) {
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create STEP fixture directory");
    const auto path = directory.filePath("assembly.StP");
    writeAssembly(path);
    std::atomic_bool cancelled{false};
    const auto read = readStepModel(path, cancelled);
    require(read.error.isEmpty(), qPrintable(read.error));
    require(read.parts.size() == 2 && read.faceCount == 24, "STEP occurrences or triangles were lost");
    near(read.minimum.x, 10, "Occurrence bounds X minimum");
    near(read.minimum.y, 20, "Occurrence bounds Y minimum");
    near(read.minimum.z, 10, "Occurrence bounds Z minimum");
    near(read.maximum.x, 60, "Occurrence bounds X maximum");
    near(read.maximum.y, 100, "Occurrence bounds Y maximum");
    near(read.maximum.z, 70, "Occurrence bounds Z maximum");
    for (const auto& part : read.parts)
        std::cout << "Read occurrence " << part.model.name << " matrix:\n" << part.model.localTransform.getMatrix() << '\n';
    near(read.parts[0].model.localTransform.getPosition().x, 10, "First occurrence translation changed");
    near(read.parts[1].model.localTransform.getMatrix()(0, 1), -1, "Occurrence rotation changed");
    const auto inchPath = directory.filePath("inch.STEP");
    writeAssembly(inchPath, 1, true);
    const auto inch = readStepModel(inchPath, cancelled);
    std::cout << "Inch normalized size: " << inch.maximum.x-inch.minimum.x << ','
        << inch.maximum.y-inch.minimum.y << ',' << inch.maximum.z-inch.minimum.z << '\n';
    require(inch.error.isEmpty() && inch.parts.size() == 2, "Inch STEP failed to read");
    // This writer labels the numerical source coordinates as inches.
    near(inch.maximum.x - inch.minimum.x, 50*25.4f, "Declared STEP inches not normalized to millimeters");
    near(inch.parts[1].model.localTransform.getPosition().y, 80*25.4f, "STEP unit conversion changed occurrence placement");
    cancelled = true;
    require(!readStepModel(path, cancelled).error.isEmpty(), "Cancelled STEP read succeeded");
    cancelled = false;

    registerApplicationModules();
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    std::shared_ptr<PrintBedDB> bed;
    {
        TransactionGuard transaction("STEP test bed");
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setWidth(200);
        bed->setHeight(150);
        bed->setPrintHeight(100);
        bed->setPrintableArea({{0,0},{200,0},{200,150},{0,150}});
        bed->setOrigin({0, 0, 7});
        Transform display;
        display.setPosition({400, 100, 0});
        bed->setTransform(display);
    }
    const auto importer = std::dynamic_pointer_cast<UnifiedModelImportHandler>(
        ActionHandlerRegistry::instance().getOrCreateHandler("import_mesh"));
    require(bool(importer), "STEP real importer not registered");
    bool done = false, success = false;
    QString id, error;
    QVariantMap geometryResult;
    QEventLoop loop;
    QObject::connect(actions, &ActionManager::invocationCompleted, &loop,
        [&](const QString&, const QVariantMap& outcome) {
            if (outcome.value("actionCode") == "import_mesh") geometryResult = outcome.value("result").toMap();
        });
    QObject::connect(importer.get(), &UnifiedModelImportHandler::importCompleted, &loop,
        [&](const QString& created, bool ok, const QString& message) { success = ok; id = created; error = message; });
    QObject::connect(actions, &ActionManager::actionCompleted, &loop,
        [&](const QString& name, bool) { if (name == "UnifiedModelImportHandler") { done = true; loop.quit(); } });
    QTimer::singleShot(30000, &loop, &QEventLoop::quit);
    TransactionManager::instance().clear();
    require(actions->triggerAction("file.import", {{"filePath", path}}), "STEP file.import was rejected");
    if (!done) loop.exec();
    require(done && success, qPrintable(QStringLiteral("STEP real import failed: ") + error));
    require(geometryResult.value("geometryComplete").toBool() && geometryResult.value("geometryStatus") == "complete",
        "Complete STEP result was not distinguished from partial geometry");
    const auto instance = document->getDB<ModelInstanceDB>(DBInstanceID(id.toLongLong()));
    require(bool(instance) && !instance->getPrintable(), "CAD instance became printable");
    const auto bounds = instance->worldBounds();
    near(bounds.max.x - bounds.min.x, 50, "Raw STEP X size changed");
    near(bounds.max.y - bounds.min.y, 80, "Raw STEP Y size changed");
    near(bounds.max.z - bounds.min.z, 60, "Raw STEP Z size changed");
    near(bounds.min.z, 7, "STEP not grounded at bed origin");
    near(instance->getTransform().getScale().x, 1, "Raw STEP instance was scaled");
    require(instance->parts().size() == read.parts.size() && !instance->object()->getPrintableDefault(),
        "CAD graph lost parts or became printable by default");
    for (std::size_t i = 0; i < read.parts.size(); ++i) {
        const auto part = instance->parts()[i];
        require(part->getLocalTransform() == read.parts[i].model.localTransform, "Publication changed source Part local transform");
        const auto geometry = part->geometry()->read();
        auto& poly = const_cast<vtkPolyData&>(geometry.polyData());
        require(poly.GetNumberOfPoints() == read.parts[i].model.geometry->GetNumberOfPoints(), "Publication changed Part vertex count");
        for (vtkIdType vertex = 0; vertex < poly.GetNumberOfPoints(); ++vertex) {
            double actual[3], expected[3];
            poly.GetPoint(vertex, actual);
            read.parts[i].model.geometry->GetPoint(vertex, expected);
            for (int axis = 0; axis < 3; ++axis) near(actual[axis], expected[axis], "Publication changed Part local mesh");
        }
    }
    const auto count = document->getAllDBInstanceIds().size();
    require(TransactionManager::instance().undo(), "STEP import undo failed");
    require(!document->getDB<ModelInstanceDB>(instance->getDBInstanceID()), "STEP undo left instance");
    require(TransactionManager::instance().redo(), "STEP import redo failed");
    require(document->getAllDBInstanceIds().size() == count, "STEP redo did not restore document");
    std::cout << "PASS original-size STEP read + file.import: 2 occurrences, 50 x 80 x 60 mm, grounded, nonprintable, undo/redo\n";

    const auto check = ModelCreationUtil::evaluateImportPlacement(read.minimum, read.maximum, {});
    require(check.valid && !check.oversized && check.factor == 1, "Ordinary STEP dimensions triggered scaling");
    const auto large = ModelCreationUtil::evaluateImportPlacement(read.minimum * 4, read.maximum * 4, {});
    require(large.valid && large.oversized && large.canFit && large.factor < 1 &&
        large.exceededAxes.contains("Y") && large.exceededAxes.contains("Z"), "XYZ build volume not enforced below tenfold threshold");
    near(large.factor, 100.f/240.f, "Uniform fit did not honor Z limit");
    require(ModelCreationUtil::isImportPlacementCurrent(large, read.minimum*4, read.maximum*4, {}), "Unchanged placement expired");
    {
        TransactionGuard transaction("change bed while confirming");
        bed->setPrintHeight(99);
    }
    require(!ModelCreationUtil::isImportPlacementCurrent(large, read.minimum*4, read.maximum*4, {}), "Changed bed accepted stale confirmation");
    {
        TransactionGuard transaction("diamond bed");
        bed->setPrintableArea({{100,0},{200,75},{100,150},{0,75}});
    }
    const auto diamond = ModelCreationUtil::evaluateImportPlacement({0,0,0}, {140,100,20}, {});
    require(diamond.valid && diamond.oversized && diamond.canFit && diamond.factor < 1 &&
        diamond.exceededAxes.contains("XY outline"), "Actual printable outline was replaced by rectangular dimensions");
    {
        TransactionGuard transaction("concave bed with unavailable center");
        bed->setPrintableArea({{0,0},{200,0},{200,25},{25,25},{25,150},{0,150}});
    }
    const auto impossible = ModelCreationUtil::evaluateImportPlacement({0,0,0}, {140,100,20}, {});
    require(impossible.valid && impossible.oversized && !impossible.canFit, "Unproven concave placement offered fit");
    std::cout << "PASS import placement: actual XY outline + Z, reduction only, stale target, no unsupported fit\n";

    {
        TransactionGuard transaction("restore test bed");
        bed->setPrintHeight(100);
        bed->setPrintableArea({{0,0},{200,0},{200,150},{0,150}});
    }
    const auto largePath = directory.filePath("oversized.STEP");
    writeAssembly(largePath, 4);
    const auto source = readStepModel(largePath, cancelled);
    require(source.error.isEmpty(), "Cannot read oversized STEP fixture");
    const auto preview = ModelCreationUtil::evaluateImportPlacement(source.minimum, source.maximum, {});
    const auto beforeFitCount = document->getAllDBInstanceIds().size();
    const auto untouched = trans::serializeState(*instance);
    auto& history = TransactionManager::instance();
    history.clear();
    const auto unconfirmed = ModelCreationUtil::createCadModel(source, {"large", largePath.toStdString(), "STEP", false}, {});
    require(!unconfirmed && document->getAllDBInstanceIds().size() == beforeFitCount && history.getUndoStackSize() == 0,
        "Oversized STEP wrote DB or history before confirmation");
    const auto fitted = ModelCreationUtil::createCadModel(source,
        {"large", largePath.toStdString(), "STEP", false}, {}, &preview, true);
    require(fitted && fitted.instance && !fitted.instance->getPrintable() && history.getUndoStackSize() == 1,
        "Confirmed fit did not create one nonprintable import transaction");
    const auto fittedBounds = fitted.instance->worldBounds();
    near(fittedBounds.max.z - fittedBounds.min.z, preview.fittedSize.z, "Fit did not apply the predicted Z size");
    near((fittedBounds.min.x + fittedBounds.max.x)*.5f, 500, "Fit did not use scene bed center X");
    near((fittedBounds.min.y + fittedBounds.max.y)*.5f, 175, "Fit did not use scene bed center Y");
    near(fittedBounds.min.z, 7, "Fitted instance was not grounded");
    near(fitted.instance->getTransform().getScale().x, preview.factor, "Fit scale is not the predicted root scale");
    for (std::size_t i = 0; i < fitted.parts.size(); ++i) {
        require(fitted.parts[i]->getLocalTransform() == source.parts[i].model.localTransform,
            "Instance fitting modified a source Part local transform");
        const auto geometry = fitted.parts[i]->geometry()->read();
        auto& poly = const_cast<vtkPolyData&>(geometry.polyData());
        require(poly.GetNumberOfCells() == source.parts[i].model.geometry->GetNumberOfCells(), "Fit changed triangle topology");
        for (vtkIdType p = 0; p < poly.GetNumberOfPoints(); ++p) {
            double a[3], b[3]; poly.GetPoint(p,a); source.parts[i].model.geometry->GetPoint(p,b);
            for (int axis = 0; axis < 3; ++axis) near(a[axis], b[axis], "Fit modified a source mesh coordinate");
        }
    }
    require(trans::serializeState(*instance) == untouched, "Fit changed the existing instance");
    const auto fittedState = trans::serializeState(*fitted.instance);
    require(history.undo() && document->getAllDBInstanceIds().size() == beforeFitCount, "Fitted import was not removed by one Undo");
    require(history.redo() && trans::serializeState(*fitted.instance) == fittedState, "Fitted import Redo changed instance state");
    std::cout << "PASS confirmed fit: no preconfirmation writes, source Parts/meshes unchanged, root-only scale, centered/grounded, one Undo/Redo\n";

    const auto partialPath = directory.filePath("partial.step");
    const auto emptyPath = directory.filePath("empty.step");
    writeDiagnosticAssembly(partialPath, true);
    writeDiagnosticAssembly(emptyPath, false);
    const auto partial = readStepModel(partialPath, cancelled);
    std::cout << "Partial fixture: parts=" << partial.parts.size() << " missingFaces=" << partial.unmeshedDefinitionFaces
        << " skipped=" << partial.skippedPartOccurrences << " error=" << partial.error.toStdString() << '\n';
    require(partial.error.isEmpty() && partial.parts.size() == 1 && !partial.geometryComplete() &&
        partial.unmeshedDefinitionFaces > 0 && partial.skippedPartOccurrences == 1,
        "Unmeshed faces/parts incorrectly failed or disappeared from diagnostics");
    const auto importFixture = [&](const QString& file) {
        done = success = false; id.clear(); error.clear();
        require(actions->triggerAction("file.import", {{"filePath", file}}), "Diagnostic STEP dispatch rejected");
        if (!done) loop.exec();
        require(done, "Diagnostic STEP import did not terminate");
    };
    history.clear();
    const auto beforePartial = document->getAllDBInstanceIds().size();
    importFixture(partialPath);
    require(success && !id.isEmpty(), "Usable partial STEP did not publish through file.import");
    require(!geometryResult.value("geometryComplete").toBool() && geometryResult.value("geometryStatus") == "partial" &&
        geometryResult.value("unmeshedDefinitionFaces").toInt() == 1 && geometryResult.value("skippedPartOccurrences").toInt() == 1,
        "Partial STEP completion lost geometry status or diagnostic counts");
    const auto partialInstance = document->getDB<ModelInstanceDB>(DBInstanceID(id.toLongLong()));
    require(partialInstance && partialInstance->parts().size() == 1 && !partialInstance->getPrintable(), "Partial CAD graph is empty or printable");
    require(history.getUndoStackSize() == 1 && history.undo() && document->getAllDBInstanceIds().size() == beforePartial,
        "Partial import did not retain single-transaction Undo");
    const auto beforeEmpty = document->getAllDBInstanceIds().size();
    const auto redoCount = history.getRedoStackSize();
    importFixture(emptyPath);
    require(!success && id.isEmpty() && !error.isEmpty() && document->getAllDBInstanceIds().size() == beforeEmpty &&
        history.getUndoStackSize() == 0 && history.getRedoStackSize() == redoCount,
        "No-mesh STEP created an empty model or changed history");
    require(geometryResult.value("geometryStatus") == "unavailable" && !geometryResult.value("geometryComplete").toBool(),
        "Failed STEP falsely reported complete geometry");
    std::cout << "PASS partial STEP file.import and completely unmeshed STEP rejection without DB/history changes\n";
    if (!externalPath.isEmpty()) {
        const auto external = readStepModel(externalPath, cancelled);
        std::cout << "External STEP: parts=" << external.parts.size() << " vertices=" << external.vertexCount
                  << " triangles=" << external.faceCount << " missingFaces=" << external.unmeshedDefinitionFaces
                  << " recoveredFaces=" << external.recoveredDefinitionFaces
                  << " skippedParts=" << external.skippedPartOccurrences << " complete=" << external.geometryComplete()
                  << " size=" << external.maximum.x-external.minimum.x << ',' << external.maximum.y-external.minimum.y
                  << ',' << external.maximum.z-external.minimum.z << " error=" << external.error.toStdString() << '\n';
        require(external.error.isEmpty(), qPrintable(external.error));
        QJsonArray parts;
        for (const auto& part : external.parts) {
            QJsonArray matrix;
            const auto& value = part.model.localTransform.getMatrix();
            for (int row = 0; row < 4; ++row)
                for (int column = 0; column < 4; ++column)
                    matrix.append(value(row, column));
            parts.append(QJsonObject{{"name", QString::fromStdString(part.model.name)},
                {"orderIndex", part.model.orderIndex}, {"localMatrix", matrix}});
        }
        std::cout << "External source parts JSON: "
                  << QJsonDocument(parts).toJson(QJsonDocument::Compact).constData() << '\n';
        if (QCoreApplication::arguments().contains("--publish-external")) {
            const auto placement = ModelCreationUtil::evaluateImportPlacement(external.minimum, external.maximum, {});
            require(placement.valid && placement.canFit, "External CAD placement cannot fit test bed");
            for (bool fit : {false, true}) {
                history.clear();
                const auto before = document->getAllDBInstanceIds().size();
                const auto graph = ModelCreationUtil::createCadModel(external,
                    {"external", externalPath.toStdString(), "STEP", false}, {}, &placement, fit);
                require(graph && graph.instance && graph.parts.size() == external.parts.size(), "External CAD graph failed publication");
                require(!graph.instance->getPrintable() && history.getUndoStackSize() == 1, "External CAD import is not one nonprintable transaction");
                near(graph.instance->getTransform().getScale().x, fit ? placement.factor : 1, "External CAD root scale mismatch");
                std::vector<trans::SerializedState> states;
                for (std::size_t i = 0; i < graph.parts.size(); ++i) {
                    const auto& part = graph.parts[i];
                    require(part->getLocalTransform() == external.parts[i].model.localTransform, "External CAD Part local transform changed");
                    const auto geometry = part->geometry()->read();
                    auto& mesh = const_cast<vtkPolyData&>(geometry.polyData());
                    const auto sourceMesh = external.parts[i].model.geometry;
                    require(mesh.GetNumberOfPoints() == sourceMesh->GetNumberOfPoints() &&
                        mesh.GetNumberOfCells() == sourceMesh->GetNumberOfCells(), "External CAD mesh topology changed");
                    for (vtkIdType point = 0; point < mesh.GetNumberOfPoints(); ++point) {
                        double actual[3], original[3];
                        mesh.GetPoint(point, actual); sourceMesh->GetPoint(point, original);
                        for (int axis = 0; axis < 3; ++axis)
                            require(actual[axis] == original[axis], "External CAD mesh coordinate changed");
                    }
                    states.push_back(trans::serializeState(*part));
                }
                const auto rootState = trans::serializeState(*graph.instance);
                require(history.undo() && document->getAllDBInstanceIds().size() == before, "External CAD one Undo failed");
                require(history.redo() && trans::serializeState(*graph.instance) == rootState, "External CAD Redo changed root state");
                for (std::size_t i = 0; i < graph.parts.size(); ++i)
                    require(trans::serializeState(*graph.parts[i]) == states[i], "External CAD Redo changed Part state");
                std::cout << "PASS external CAD publication: fit=" << fit << " scale="
                          << graph.instance->getTransform().getScale().x << " parts=" << graph.parts.size()
                          << " original Part transforms/mesh coordinates and exact Undo/Redo states\n";
                require(history.undo(), "External CAD cleanup Undo failed");
            }
            history.clear();
        }
    }
}
}
int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("GPlatformTests");
    app.setApplicationName("StepImportCheck");
    int code = 0;
    try {
        const auto arguments = app.arguments();
        const int exportIndex = arguments.indexOf("--export-fixtures");
        if (exportIndex > 0 && exportIndex + 1 < arguments.size()) {
            const auto root = arguments[exportIndex + 1];
            writeAssembly(root + "/ordinary.StP");
            writeAssembly(root + "/oversized.STEP", 4);
            writeAssembly(root + "/inch.step", 1, true);
        }
        const int externalIndex = arguments.indexOf("--external");
        run(externalIndex > 0 && externalIndex + 1 < arguments.size() ? arguments[externalIndex+1] : QString{});
    }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; code = 1; }
    ActionManager::getInstance()->cleanupBeforeShutdown();
    ActionHandlerRegistry::instance().clearCache();
    return code;
}
