#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "CadAssemblyDB.hpp"
#include "CadPointEdit.hpp"
#include "CadPrismEdit.hpp"
#include "CameraDB.hpp"
#include "TempDBScope.hpp"
#include "ViewportCoordinateSystem.hpp"
#include <vtkCellData.h>
#include <vtkStaticCellLocator.h>
#include "DBCopyService.hpp"
#include "DBRelationsRegistration.hpp"
#include "DocumentManager.hpp"
#include "FileImportHandler.hpp"
#include "ModelGraphUtil.hpp"
#include "ModelFilamentAssignmentHandler.hpp"
#include "ModelFileController.hpp"
#include "ModelInstanceDB.hpp"
#include "ModelObjectDB.hpp"
#include "ModelPartDB.hpp"
#include "PrintBedDB.hpp"
#include "PrintBedTemplateDB.hpp"
#include "StepImportHandler.hpp"
#include "SlicingPreviewBridge.hpp"
#include "SliceSettingsBridge.hpp"
#include "SlicingConfigDB.hpp"
#include "SlicingHandler.hpp"
#include "StepImportReader.hpp"
#include "TransactionManager.hpp"
#include "ToolpathResultPublication.hpp"

#include <BRepAlgoAPI_Cut.hxx>
#include <BRep_Builder.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <GProp_GProps.hxx>
#include <StepData_ConfParameters.hxx>
#include <STEPControl_Writer.hxx>
#include <TopoDS_Compound.hxx>
#include <TopLoc_Location.hxx>
#include <gp_Ax1.hxx>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QTimer>
#include <vtkPolyData.h>

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace {
namespace Publication = DocumentPublicationTest;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void checkCoincidentSolidEdges() {
    const auto inward = BRepPrimAPI_MakeBox(1, 1, 1).Shape().Reversed();
    const auto outward = BRepPrimAPI_MakeBox(gp_Pnt(1, 1, 0), 1, 1, 1).Shape();
    BRep_Builder builder;
    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    builder.Add(compound, inward);
    builder.Add(compound, outward);
    TopoDS_Shape source = compound;
    const std::atomic_bool cancelled{false};
    const auto mesh = StepImport::meshSolid(source, cancelled);
    require(mesh->GetNumberOfCells() == 24 && mesh->GetNumberOfPoints() == 14,
        "coincident solid edges lost triangles or changed the exact weld");
    double sixTimesVolume = 0;
    for (vtkIdType cell = 0; cell < mesh->GetNumberOfCells(); ++cell) {
        vtkIdType count = 0;
        const vtkIdType* ids = nullptr;
        mesh->GetCellPoints(cell, count, ids);
        require(count == 3, "STEP mesh cell is not triangular");
        Eigen::Vector3d a, b, c;
        mesh->GetPoint(ids[0], a.data());
        mesh->GetPoint(ids[1], b.data());
        mesh->GetPoint(ids[2], c.data());
        sixTimesVolume += a.dot(b.cross(c));
    }
    require(std::abs(sixTimesVolume - 12) < 1e-8 && inward.Orientation() == TopAbs_REVERSED,
        "STEP meshing did not orient both volumes outward while preserving the source");
}

QString fixture(const QTemporaryDir& directory) {
    const auto path = directory.filePath("plate.step");
    const auto blank = BRepPrimAPI_MakeBox(80, 40, 5).Shape();
    const auto hole = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(40, 20, -1), gp_Dir(0, 0, 1)), 3, 7).Shape();
    STEPControl_Writer writer;
    require(writer.Transfer(BRepAlgoAPI_Cut(blank, hole).Shape(), STEPControl_AsIs) == IFSelect_RetDone,
        "fixture transfer failed");
    require(writer.Write(path.toUtf8().constData()) == IFSelect_RetDone, "fixture write failed");
    return path;
}

QVariantMap importFile(const QString& path, bool cancel = false, bool rejectInvalidProject = false,
                       QVariantMap params = {}, int timeoutMs = 8000) {
    auto* actions = ActionManager::getInstance();
    QEventLoop loop;
    QVariantMap terminal;
    QString id;
    int completions = 0;
    const auto connection = QObject::connect(actions, &ActionManager::invocationCompleted,
        &loop, [&](const QString& invocation, const QVariantMap& result) {
            if (id != invocation) return;
            terminal = result;
            ++completions;
            loop.quit();
        });
    params.insert("filePath", path);
    const auto parent = actions->invokeActionWithReceipt("file.import", params);
    const auto child = parent.value("result").toMap().value("importOutcome").toMap();
    id = child.value("invocationId").toString();
    require(parent.value("success").toBool() && child.value("pending").toBool() && !id.isEmpty(),
        "import did not start as a tracked STEP action");
    if (rejectInvalidProject) {
        const auto invalid = ModelFileController::instance()->importLocal(
            "project.open", {{"filePath", path}});
        require(!invalid.value("accepted").toBool(), "a STEP file was queued as a 3MF project");
        require(StepImportHandler::pendingInvocation() == id, "invalid project disturbed the active STEP import");
    }
    if (cancel) require(StepImportHandler::cancel(id), "pending STEP cancellation was rejected");
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    loop.exec();
    QCoreApplication::processEvents();
    QObject::disconnect(connection);
    require(completions == 1 && terminal.value("released").toBool(), "missing or repeated STEP terminal release");
    return terminal;
}

std::shared_ptr<ModelInstanceDB> instance(const QVariantMap& outcome) {
    require(outcome.value("success").toBool(), qPrintable(outcome.value("error").toString()));
    const auto id = outcome.value("result").toMap().value("instanceId").toLongLong();
    auto value = DocumentManager::instance()->getDB<ModelInstanceDB>(DBInstanceID(id));
    require(!!value, "receipt does not refer to a registered instance");
    return value;
}

CadAssemblyDB::VersionPtr verifyBinding(const std::shared_ptr<ModelInstanceDB>& model) {
    const auto object = model->object();
    require(!!object, "missing owning model object");
    const auto cad = CadAssemblyDB::forObject(object->getDBInstanceID());
    const auto version = cad ? cad->read() : nullptr;
    require(version && version->bindings.size() == 1 && version->definitions->size() == 1,
        "unexpected CAD graph");
    const auto part = object->parts().front();
    const auto& binding = version->bindings.front();
    require(binding.valid && binding.partId == part->getDBInstanceID() &&
        binding.geometryId == part->geometry()->getDBInstanceID() &&
        binding.meshFingerprint == CadAssemblyDB::fingerprint(part->geometry()->read()),
        "CAD binding does not refer to the actual part and geometry version");
    return version;
}

void requireEmpty(DocumentManager& doc, std::size_t objectCount, const char* phase) {
    auto& history = TransactionManager::instance();
    const auto objectIds = doc.getAllDBInstanceIds();
    if (objectIds.size() != objectCount || history.isInTransaction() ||
        history.canUndo() || history.canRedo() || history.recoveryRequired()) {
        std::cerr << phase << ": expected " << objectCount << " objects, got " << objectIds.size()
            << ", active=" << history.isInTransaction() << ", undo=" << history.getUndoStackSize()
            << ", redo=" << history.getRedoStackSize() << ", recovery=" << history.recoveryRequired() << '\n';
        for (auto id : objectIds) std::cerr << id.getValue() << ": "
            << typeIdToString(doc.getDBInstanceType(id)).toStdString() << '\n';
        throw std::runtime_error("STEP did not preserve the document/history");
    }
}

void checkPointEdit(const QString& path) {
    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    const auto model = instance(importFile(path, false, false,
        {{"linearDeflectionMm", 0.010}, {"angularDeflectionRad", 0.24}}));
    const auto source = verifyBinding(model);
    const auto& binding = source->bindings.front();
    const auto& definition = source->definitions->front();
    const auto corner = std::find_if(definition.points.begin(), definition.points.end(), [](const auto& point) {
        return point.localMm == std::array<double, 3>{0, 0, 5};
    });
    require(corner != definition.points.end(), "missing fixture CAD corner");
    const auto sibling = ModelGraphUtil::createInstance(model->object()->getDBInstanceID(),
        {Transform{}, model->getParentPrintBedDBId(), true, 0, model->getSlicingConfigDBId()});
    require(sibling && sibling->object() == model->object(), "fixture does not share an object");
    const auto edit = CadPointEdit::capture(model, source, binding.occurrenceId, corner->sourceVertex);
    require(!!edit, "mounting plate corner has no constraint plan");
    const auto plan = CadPrismEdit::prepare(definition, corner->sourceVertex).value();
    const auto& operation = *edit->operation;
    require(operation.fields().size() == 2 && operation.fields()[0].id == "x" &&
        operation.fields()[1].id == "y" && CadPointEdit::initialValues(operation).value("x") == 0.,
        "the plate operation must describe its two editable coordinates");
    const CadPointEdit::Values numericValues{{"x", -12}, {"y", -3}};
    const auto numericPreview = operation.preview(numericValues);
    const Eigen::Vector3d typedTarget(-12, -3, 5);
    require(numericPreview.valid && numericPreview.marker && numericPreview.marker->isApprox(typedTarget) &&
        operation.fromLocalPosition(typedTarget) == numericValues,
        "numeric and spatial editing must resolve to the same section coordinate");
    require(!operation.preview({{"x", 70}, {"y", 35}}).valid &&
        !operation.preview({{"x", 0}, {"y", 0}, {"z", 4}}).valid &&
        !operation.preview({{"x", std::numeric_limits<double>::quiet_NaN()}, {"y", 0}}).valid,
        "the operation accepted impossible geometry or a field outside its schema");
    require(operation.isUnchanged(CadPointEdit::initialValues(operation)) &&
        operation.isUnchanged({{"x", -1e-8}, {"y", 0}}) &&
        !operation.isUnchanged(numericValues),
        "only motion above the CAD position tolerance should create an edit");

    auto distant = definition;
    gp_Trsf translation;
    translation.SetTranslation(gp_Vec(1000, 0, 0));
    distant.localShape = std::make_shared<const TopoDS_Shape>(
        definition.localShape->Moved(TopLoc_Location(translation)));
    for (auto& point : distant.points) point.localMm[0] += 1000;
    const auto distantOperation = CadPrismEdit::makeOperation(distant, corner->sourceVertex);
    require(distantOperation && distantOperation->isUnchanged({{"x", 1000.00002}, {"y", 0}}) &&
        !distantOperation->isUnchanged({{"x", 1000.0002}, {"y", 0}}),
        "moving a remote local corner must change the printable vertex position");

    auto inward = definition;
    inward.localShape = std::make_shared<const TopoDS_Shape>(definition.localShape->Reversed());
    const auto inwardOperation = CadPrismEdit::makeOperation(inward, corner->sourceVertex);
    require(inwardOperation && inwardOperation->preview(numericValues).valid,
        "the inward plate corner must remain editable");
    const std::atomic_bool notCancelled{false};
    const auto repaired = inwardOperation->rebuild(inward, numericValues, notCancelled, source->meshSettings);
    require(repaired.definition && repaired.mesh && repaired.error.isEmpty(),
        "rebuilding an inward plate must use an outward working copy");
    const auto movedSourcePoint = std::find_if(repaired.definition->points.begin(),
        repaired.definition->points.end(), [&](const auto& point) {
            return point.sourceVertex == corner->sourceVertex;
        });
    require(movedSourcePoint != repaired.definition->points.end() &&
        movedSourcePoint->localMm == std::array<double, 3>{-12, -3, 5} &&
        inward.localShape->Orientation() == TopAbs_REVERSED,
        "editing the inward plate must preserve source point identity and orientation");

    auto tilted = definition;
    gp_Trsf tilt;
    tilt.SetRotation(gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0)), .4);
    tilted.localShape = std::make_shared<const TopoDS_Shape>(definition.localShape->Moved(TopLoc_Location(tilt)));
    for (auto& point : tilted.points) {
        const auto& local = point.localMm;
        const auto moved = gp_Pnt(local[0], local[1], local[2]).Transformed(tilt);
        point.localMm = {moved.X(), moved.Y(), moved.Z()};
    }
    const auto tiltedOperation = CadPrismEdit::makeOperation(tilted, corner->sourceVertex);
    require(tiltedOperation && tiltedOperation->fields()[0].id == "u" &&
        tiltedOperation->fields()[1].id == "v", "an inclined section should expose local U/V parameters");
    const auto tiltedTarget = gp_Pnt(-12, -3, 5).Transformed(tilt);
    const Eigen::Vector3d tiltedXYZ(tiltedTarget.X(), tiltedTarget.Y(), tiltedTarget.Z());
    const auto tiltedPreview = tiltedOperation->preview(tiltedOperation->fromLocalPosition(tiltedXYZ));
    require(tiltedPreview.valid && tiltedPreview.marker && tiltedPreview.marker->isApprox(tiltedXYZ),
        "inclined section parameters must reproduce the same point as the drag position");

    const Eigen::Vector3d selected(0, 0, 5);
    const auto related = CadPointEdit::relatedEdges(definition, *corner, source->meshSettings.linearDeflectionMm);
    require(related.size() == 3 && std::all_of(related.begin(), related.end(), [&](const auto& segment) {
        return segment[0].isApprox(selected) || segment[1].isApprox(selected);
    }), "selected corner must only show the three incident edges");
    const auto seam = std::find_if(definition.points.begin(), definition.points.end(), [](const auto& point) {
        const auto& p = point.localMm;
        return std::abs(p[2] - 5) < 1e-6 && std::abs(std::hypot(p[0] - 40, p[1] - 20) - 3) < 1e-6;
    });
    require(seam != definition.points.end(), "missing through-hole edge vertex");
    require(!CadPointEdit::capture(model, source, binding.occurrenceId, seam->sourceVertex),
        "an unsupported through-hole seam should stay read-only");
    const auto seamEdges = CadPointEdit::relatedEdges(definition, *seam, source->meshSettings.linearDeflectionMm);
    require(seamEdges.size() > 3 && std::all_of(seamEdges.begin(), seamEdges.end(), [](const auto& segment) {
        return std::all_of(segment.begin(), segment.end(), [](const auto& p) {
            return std::abs(std::hypot(p.x() - 40, p.y() - 20) - 3) < 1e-6;
        });
    }), "read-only curved vertex should show its own curved and seam edges");

    const auto invalidPreview = CadPrismEdit::preview(plan, {70, 35, 5});
    require(!invalidPreview.valid && !invalidPreview.surface && !invalidPreview.outline.empty(),
        "invalid target should only show its affected outline");
    const auto dragPreview = CadPrismEdit::preview(plan, {-12, -3, 5});
    require(dragPreview.valid && dragPreview.surface && dragPreview.surface->GetNumberOfPolys() == 2 &&
        dragPreview.outline.size() == 5, "live preview must only contain the changed walls and their moving edges");
    double previewBounds[6];
    dragPreview.surface->GetBounds(previewBounds);
    require(std::abs(previewBounds[0] + 12) < 1e-6 && std::abs(previewBounds[2] + 3) < 1e-6 &&
        std::abs(previewBounds[4]) < 1e-6 && std::abs(previewBounds[5] - 5) < 1e-6,
        "preview geometry did not follow both ends of the corner");
    vtkNew<vtkStaticCellLocator> previewLocator;
    previewLocator->SetDataSet(dragPreview.surface);
    previewLocator->BuildLocator();
    const auto hasSurface = [&](const std::array<double, 3>& start, const std::array<double, 3>& end) {
        double fraction{}, position[3], coordinates[3];
        int subId{};
        return previewLocator->IntersectWithLine(start.data(), end.data(), 1e-6, fraction, position,
            coordinates, subId) != 0;
    };
    require(hasSurface({-6, -10, 2.5}, {-6, 40, 2.5}) &&
        !hasSurface({36, 20, 2.5}, {44, 20, 2.5}) &&
        !hasSurface({79, 20, 2.5}, {81, 20, 2.5}) &&
        !hasSurface({40, 10, -1}, {40, 10, 6}),
        "preview includes faces outside the affected corner or lost a moving wall");

    {
        TransientUpdateGuard transient;
        TempDBScope scope;
        auto camera = scope.create<CameraDB>();
        camera->setOrbitMode(true);
        camera->updateOrbitParameters(Vector3(20, 20, 2), .3f, .4f, 160.f);
        camera->setNearClippingPlane(1.f);
        camera->setFarClippingPlane(1000.f);
        ViewportCoordinateSystem viewport;
        viewport.setLogicalViewportSize({800, 600});
        viewport.setDevicePixelRatio(2.);
        viewport.setActiveCamera(camera);
        const auto projection = viewport.projectionSnapshot();
        for (const Eigen::Vector3d& target : {Eigen::Vector3d(-4, -2, 5), Eigen::Vector3d(-12, -3, 5),
                                              Eigen::Vector3d(-5, -8, 5)}) {
            const auto moving = operation.preview(operation.fromLocalPosition(target));
            const auto mesh = CadPointEdit::previewGeometry(moving, CadAssemblyDB::Matrix::Identity(),
                projection, target, 6.5);
            require(moving.valid && mesh && mesh->GetNumberOfPolys() == 46,
                "a preview publication must contain the two walls, five edge strokes, and the moving marker");
            const auto* colors = mesh->GetCellData()->GetScalars();
            require(colors && colors->GetNumberOfTuples() == mesh->GetNumberOfPolys(),
                "preview faces, strokes, and marker lost their materials");
            const auto projectVertex = [&](vtkIdType id) {
                double v[3];
                mesh->GetPoint(id, v);
                return projection.screenFromWorld(Vector3(float(v[0]), float(v[1]), float(v[2])));
            };
            vtkIdType count{};
            const vtkIdType* ids{};
            mesh->GetCellPoints(4, count, ids);
            const auto a = projectVertex(ids[0]), b = projectVertex(ids[1]);
            require(count == 3 && std::abs(std::hypot(a.x - b.x, a.y - b.y) - 2.) < .03,
                "stroke width must use logical pixels");
            mesh->GetCellPoints(14, count, ids);
            const auto center = projectVertex(ids[0]);
            const auto expected = projection.screenFromWorld(Vector3(float(target.x()), float(target.y()), float(target.z())));
            require(std::hypot(center.x - expected.x, center.y - expected.y) < .03,
                "moving marker must be built at the same target as the preview walls and strokes");
        }
    }

    std::atomic_bool cancelled{false};
    const auto bad = operation.rebuild(definition, {{"x", 70}, {"y", 35}}, cancelled, source->meshSettings);
    require(!bad.definition && !bad.error.isEmpty(), "self-intersecting edit accepted");
    auto result = operation.rebuild(definition, numericValues, cancelled, source->meshSettings);
    require(result.definition && result.mesh, qPrintable(result.error));
    const auto coarse = operation.rebuild(definition, numericValues, cancelled, {0.1, 1.0});
    require(coarse.mesh && result.mesh->GetNumberOfPolys() > coarse.mesh->GetNumberOfPolys(),
        "the through-hole did not use the captured CAD mesh precision during a rebuild");
    const auto& original = *definition.localShape;
    const auto& revised = *result.definition->localShape;
    GProp_GProps originalProperties, revisedProperties;
    BRepGProp::VolumeProperties(original, originalProperties);
    BRepGProp::VolumeProperties(revised, revisedProperties);
    require(BRepCheck_Analyzer(revised).IsValid() &&
        std::abs((revisedProperties.Mass() - originalProperties.Mass()) - 1800) < 1e-4,
        "edited CAD solid has the wrong volume");
    require(BRepClass3d_SolidClassifier(revised, gp_Pnt(40, 20, 2.5), 1e-7).State() == TopAbs_OUT &&
        BRepClass3d_SolidClassifier(revised, gp_Pnt(-5, 0, 2.5), 1e-7).State() == TopAbs_IN &&
        BRepClass3d_SolidClassifier(original, gp_Pnt(-5, 0, 2.5), 1e-7).State() == TopAbs_OUT,
        "original solid or preserved through-hole geometry changed");

    auto output = std::make_shared<GPlatform::SliceOutputRecord>();
    output->printBedId = model->getParentPrintBedDBId();
    output->cadGeometry.push_back({model->getDBInstanceID(), model->geometryRevision()});
    require(output->sourceGeometryMatches(), "slice geometry capture differs from the source");
    const auto undoCount = history.getUndoStackSize();
    QString error;
    require(CadPointEdit::publish(*edit, result, error), qPrintable(error));
    const auto changed = verifyBinding(model);
    require(history.getUndoStackSize() == undoCount + 1 &&
        model->object() != sibling->object() && verifyBinding(sibling) == source &&
        changed->source == source->source &&
        changed->definitions == source->definitions &&
        changed->bindings.front().workingDefinition == result.definition &&
        changed->bindings.front().meshFingerprint != binding.meshFingerprint &&
        !output->sourceGeometryMatches(),
        "CAD or mesh publication changed the shared source or retained stale output");
    const auto late = GPlatform::publishToolpathResult(output, {},
        SlicingPreviewBridge::instance()->publicationEpoch());
    require(!late.accepted && late.error.contains("CAD geometry changed"),
        "old slice could reach the preview publication boundary");
    require(!CadPointEdit::publish(*edit, result, error) &&
        history.getUndoStackSize() == undoCount + 1, "stale edit changed document history");

    QTemporaryDir outputs;
    auto* bridge = SlicingPreviewBridge::instance();
    const auto publishHistoryFixture = [&](const QString& name, GPlatform::ToolpathPreviewSourceScope scope) {
        const auto gcodePath = outputs.filePath(name + ".gcode");
        const auto packagePath = outputs.filePath(name + ".gcode.3mf");
        for (const auto& path : {gcodePath, packagePath}) {
            QFile file(path);
            require(file.open(QIODevice::WriteOnly) && file.write("slice output fixture") > 0,
                "could not stage temporary slice artifacts");
        }
        auto record = std::make_shared<GPlatform::SliceOutputRecord>();
        record->printBedId = output->printBedId;
        record->sourceScope = scope;
        if (scope == GPlatform::ToolpathPreviewSourceScope::SingleModel)
            record->sourceModelId = model->getDBInstanceID();
        record->sourceModelIds = {model->getDBInstanceID()};
        record->cadGeometry = {{model->getDBInstanceID(), model->geometryRevision()}};
        record->setArtifacts(gcodePath, true, packagePath, true);
        require(GPlatform::publishToolpathResult(std::move(record), {}, bridge->beginOutputTask()).accepted &&
            bridge->printOutputReady() && bridge->canExportPrintOutput("gcode") &&
            bridge->canExportPrintOutput("gcode-3mf"), "versioned slice fixtures are not available");
        return QStringList{gcodePath, packagePath};
    };
    const auto requireRetiredOutput = [&](const QStringList& paths) {
        require(!bridge->printOutputReady() && !bridge->canExportPrintOutput("gcode") &&
            !bridge->canExportPrintOutput("gcode-3mf"), "history replay left stale print or export output enabled");
        QCoreApplication::processEvents();
        require(!bridge->currentOutput() && !bridge->geometryAvailable() &&
            !QFile::exists(paths[0]) && !QFile::exists(paths[1]),
            "history replay did not retire the versioned result and both temporary artifacts");
    };

    const auto editedArtifacts = publishHistoryFixture("edited", GPlatform::ToolpathPreviewSourceScope::SingleModel);
    document->undo();
    require(verifyBinding(model) == source && model->object() == sibling->object() &&
        output->sourceGeometryMatches(), "undo did not restore shared CAD/mesh");
    requireRetiredOutput(editedArtifacts);
    const auto originalArtifacts = publishHistoryFixture("original", GPlatform::ToolpathPreviewSourceScope::Plate);
    document->redo();
    require(verifyBinding(model) == changed && verifyBinding(sibling) == source &&
        !output->sourceGeometryMatches(), "redo did not restore edited CAD/mesh");
    requireRetiredOutput(originalArtifacts);
    const auto again = CadPointEdit::capture(model, changed, binding.occurrenceId, corner->sourceVertex);
    require(again && CadPointEdit::initialValues(*again->operation) == numericValues &&
        again->operation->rebuild(*again->definition, again->operation->fromLocalPosition({-13, -4, 5}),
            cancelled, again->version->meshSettings).definition,
        "working shape lost the source point mapping for a second edit");

    QFile gcode(outputs.filePath("part-transform.gcode"));
    require(gcode.open(QIODevice::WriteOnly) && gcode.write("G90\nG1 X1 Y2\n") > 0,
        "could not stage the preview artifact");
    gcode.close();
    output->cadGeometry.front().revision = model->geometryRevision();
    output->gcode.path = gcode.fileName();
    output->sourceScope = GPlatform::ToolpathPreviewSourceScope::SingleModel;
    output->sourceModelId = model->getDBInstanceID();
    output->sourceModelIds = {output->sourceModelId};
    require(GPlatform::publishToolpathResult(output, {}, bridge->beginOutputTask()).accepted &&
        bridge->canExportPrintOutput("gcode"), "current CAD output is not exportable");
    const auto part = model->parts().front();
    auto transform = part->getLocalTransform();
    transform.setPosition({4, 2, 1});
    require(ModelGraphUtil::setPartLocalTransform(part->getDBInstanceID(), transform) &&
        !bridge->canExportPrintOutput("gcode"), "part transform left stale output export enabled");
    QCoreApplication::processEvents();
    require(!bridge->currentOutput(), "part transform did not retire stale preview output");
    std::cout << "CAD point edit changed the valid B-Rep and mesh, preserved the hole, isolated the shared instance, and replayed both versions\n";
}

void checkSharedLeafEdit(const QString& path) {
    auto* document = DocumentManager::instance();
    const auto model = instance(importFile(path));
    const auto cad = CadAssemblyDB::forObject(model->object()->getDBInstanceID());
    const auto source = cad->read();
    std::vector<const CadAssemblyDB::Binding*> handles;
    for (const auto& leaf : source->bindings)
        if (const auto definition = source->definitionFor(leaf); definition && definition->name == "Handle")
            handles.push_back(&leaf);
    require(handles.size() == 2 && source->definitionFor(*handles[0]) == source->definitionFor(*handles[1]),
        "cabinet handles do not share a source definition");
    const auto& definition = *source->definitionFor(*handles[0]);
    const auto point = std::find_if(definition.points.begin(), definition.points.end(), [](const auto& value) {
        return value.localMm == std::array<double, 3>{0, 0, 3};
    });
    require(point != definition.points.end(), "missing cabinet handle corner");
    const auto edit = CadPointEdit::capture(model, source, handles[0]->occurrenceId, point->sourceVertex);
    require(!!edit, "cabinet corner has no constraint plan");
    std::atomic_bool cancelled{false};
    auto rebuilt = edit->operation->rebuild(definition, edit->operation->fromLocalPosition({-2, -0.5, 3}),
        cancelled, source->meshSettings);
    require(rebuilt.definition && rebuilt.mesh, qPrintable(rebuilt.error));
    QString error;
    require(CadPointEdit::publish(*edit, rebuilt, error), qPrintable(error));
    const auto changed = cad->read();
    const auto& edited = changed->bindings[handles[0] - source->bindings.data()];
    const auto& sibling = changed->bindings[handles[1] - source->bindings.data()];
    require(changed->definitions == source->definitions &&
        changed->definitionFor(edited)->workingDefinitionId != QUuid{} &&
        changed->definitionFor(edited)->productDefinition == definition.productDefinition &&
        changed->definitionFor(sibling) == &definition &&
        sibling.meshFingerprint == handles[1]->meshFingerprint &&
        edited.meshFingerprint != handles[0]->meshFingerprint &&
        CadAssemblyDB::fingerprint(document->getDB<ModelGeometryDB>(sibling.geometryId)->read()) == sibling.meshFingerprint,
        "editing one occurrence changed its sibling or lost source provenance");
    document->undo();
    require(cad->read() == source, "undo did not restore both source occurrences");
    document->redo();
    require(cad->read() == changed, "redo did not restore the derived occurrence");
    std::cout << "Edited one cabinet handle occurrence. The other kept its source definition, mesh and instance binding\n";
}

void checkAssembly(const QString& path, const std::array<double, 3>& offset, bool repeated) {
    const auto result = importFile(path, false, false, {{"splitCompound", repeated}});
    const auto model = instance(result);
    const auto object = model->object();
    const auto cad = CadAssemblyDB::forObject(object->getDBInstanceID())->read();
    require(cad->bindings.size() == 4 && cad->occurrences->size() == 7, "flattened or missing cabinet nodes");
    require(std::all_of(cad->bindings.begin(), cad->bindings.end(),
        [](const auto& leaf) { return leaf.solidIndex == 0; }), "split changed a single-solid assembly leaf");
    const unsigned definitions = repeated ? 4 : 6;
    require(cad->definitions->size() == definitions, "incorrect number of source product definitions");
    std::set<int> handleDefinitions;
    std::set<std::string> handleParents;
    std::set<DBInstanceID::ValueType> handleParts;
    for (const auto& node : *cad->occurrences) {
        auto def = std::find_if(cad->definitions->begin(), cad->definitions->end(),
            [&](const auto& d) { return d.productDefinition == node.productDefinition; });
        require(def != cad->definitions->end(), "occurrence missing a source definition");
        if (def->name != "Handle") continue;
        require(node.parentId && node.sourceUsagePath.size() == 2, "handle has no real door parent");
        handleDefinitions.insert(node.productDefinition);
        handleParents.insert(*node.parentId);
        const auto parent = std::find_if(cad->occurrences->begin(), cad->occurrences->end(),
            [&](const auto& parent) { return parent.id == *node.parentId; });
        const auto binding = std::find_if(cad->bindings.begin(), cad->bindings.end(),
            [&](const auto& leaf) { return leaf.occurrenceId == node.id; });
        require(parent != cad->occurrences->end() && binding != cad->bindings.end(), "missing assembly route or binding");
        const auto part = DocumentManager::instance()->getDB<ModelPartDB>(binding->partId);
        require(part && binding->geometryId == part->geometry()->getDBInstanceID() &&
            part->getLocalTransform().getMatrix().isApprox((parent->localToParent * node.localToParent).cast<float>()),
            "nested transform failed to reach the real part");
        handleParts.insert(binding->partId.getValue());
    }
    require(handleDefinitions.size() == 1 && handleParents.size() == 2 && handleParts.size() == 2,
        "handle identity or independent occurrences were lost");
    const auto bounds = object->localBounds();
    const auto size = bounds.max - bounds.min;
    std::cout << path.toStdString() << " bounds " << size.x << " × " << size.y << " × " << size.z << '\n';
    require(std::abs(size.x-offset[0])<0.04 && std::abs(size.y-offset[1])<0.04 &&
        std::abs(size.z-offset[2])<0.04, "cabinet bounds differ from independent geometry");
    DocumentManager::instance()->undo();
}

QString writeOptionFixture(const QString& path, const TopoDS_Shape& shape) {
    STEPControl_Writer writer;
    StepData_ConfParameters parameters;
    parameters.InitFromStatic();
    parameters.WriteAssembly = StepData_ConfParameters::WriteMode_Assembly_Off;
    require(writer.Transfer(shape, STEPControl_AsIs, parameters) == IFSelect_RetDone &&
        writer.Write(path.toUtf8().constData()) == IFSelect_RetDone, "options fixture STEP write failed");
    return path;
}

vtkIdType checkClosedMesh(const std::shared_ptr<ModelPartDB>& part, const std::array<double, 6>& bounds,
                         double tolerance) {
    const auto snapshot = part->geometry()->read();
    auto& mesh = const_cast<vtkPolyData&>(snapshot.polyData());
    double actual[6];
    mesh.GetBounds(actual);
    for (std::size_t i = 0; i < bounds.size(); ++i)
        require(std::abs(actual[i] - bounds[i]) <= tolerance, "mesh geometry was displaced or dimensions changed");
    std::map<std::pair<vtkIdType, vtkIdType>, std::pair<int, int>> uses;
    double volume = 0;
    for (vtkIdType cell = 0; cell < mesh.GetNumberOfCells(); ++cell) {
        vtkIdType count;
        const vtkIdType* ids;
        mesh.GetCellPoints(cell, count, ids);
        require(count == 3, "mesh face is not a triangle");
        Eigen::Vector3d a, b, c;
        mesh.GetPoint(ids[0], a.data());
        mesh.GetPoint(ids[1], b.data());
        mesh.GetPoint(ids[2], c.data());
        volume += a.dot(b.cross(c)) / 6;
        for (int edge = 0; edge < 3; ++edge) {
            const auto start = ids[edge], end = ids[(edge + 1) % 3];
            auto& [count, direction] = uses[std::minmax(start, end)];
            ++count;
            direction += start < end ? 1 : -1;
        }
    }
    require(volume > 0 && std::all_of(uses.begin(), uses.end(),
        [](const auto& edge) { return edge.second == std::pair{2, 0}; }),
        "mesh has an open/unpaired edge or does not face outward");
    return mesh.GetNumberOfCells();
}

void checkMeshOptions(const QDir& output) {
    auto* doc = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    const auto empty = doc->getAllDBInstanceIds().size();
    BRep_Builder builder;
    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    builder.Add(compound, BRepPrimAPI_MakeBox(20, 30, 4).Shape());
    builder.Add(compound, BRepPrimAPI_MakeBox(gp_Pnt(43, -8, 2), 12, 9, 6).Shape());
    const auto compoundPath = writeOptionFixture(output.filePath("two-solid-product.step"), compound);
    const auto spherePath = writeOptionFixture(output.filePath("sphere-40mm.step"), BRepPrimAPI_MakeSphere(20).Shape());
    auto* actions = ActionManager::getInstance();
    const auto invalidSettings = {
        QVariantMap{{"linearDeflectionMm", 0.0009}}, QVariantMap{{"linearDeflectionMm", "0.003"}},
        QVariantMap{{"angularDeflectionRad", 1.01}}, QVariantMap{{"angularDeflectionRad", std::numeric_limits<double>::quiet_NaN()}},
        QVariantMap{{"angularDeflectionRad", true}}, QVariantMap{{"splitCompound", 1}},
        QVariantMap{{"splitCompound", QVariant{}}}};
    for (auto params : invalidSettings) {
        params.insert("filePath", compoundPath);
        const auto receipt = actions->invokeActionWithReceipt("file.import", params);
        require(!receipt.value("success").toBool() && receipt.value("error_code") == "ERR_INVALID_PARAMS" &&
            StepImportHandler::pendingInvocation().isEmpty(), "invalid STEP options admitted a background import");
        requireEmpty(*doc, empty, "invalid options");
    }

    const auto unitedOutcome = importFile(compoundPath);
    const auto united = instance(unitedOutcome);
    const auto unpartitioned = verifyBinding(united);
    const auto& original = unpartitioned->definitions->front();
    const auto stepText = QString::fromLatin1(unpartitioned->source->bytes);
    const auto count = [&stepText](const QString& expression) {
        auto matches = QRegularExpression(expression).globalMatch(stepText);
        int n = 0;
        while (matches.hasNext()) { matches.next(); ++n; }
        return n;
    };
    require(count("=\\s*PRODUCT_DEFINITION\\(") == 1 &&
        count("=\\s*MANIFOLD_SOLID_BREP\\(") == 2 &&
        count("=\\s*NEXT_ASSEMBLY_USAGE_OCCURRENCE\\(") == 0 &&
        unpartitioned->occurrences->size() == 1 && original.points.size() == 16 &&
        unpartitioned->meshSettings.linearDeflectionMm == 0.003 &&
        unpartitioned->meshSettings.angularDeflectionRad == 0.50 && !unpartitioned->meshSettings.splitCompound &&
        checkClosedMesh(united->parts().front(), {0, 55, -8, 30, 0, 8}, 1e-6) == 24,
        "unsplit fixture is not one product and one mesh containing both solids");
    const auto unsplitPlacement = united->getTransformMatrix();
    const auto unsplitBounds = united->object()->localBounds();
    const auto& unsplitOccurrence = unpartitioned->occurrences->front();
    require(unsplitOccurrence.localToParent.isIdentity() &&
        united->parts().front()->getLocalTransform().getMatrix().isIdentity(),
        "unsplit product placement was applied twice or lost");
    doc->undo();
    history.clear();
    requireEmpty(*doc, empty, "prepare the same empty bed for the split import");

    const auto splitOutcome = importFile(compoundPath, false, false, {{"splitCompound", true}});
    const auto split = instance(splitOutcome);
    const auto cadFor = [](const auto& model) { return CadAssemblyDB::forObject(model->object()->getDBInstanceID()); };
    const auto source = cadFor(split)->read();
    require(source->source->sha256 == unpartitioned->source->sha256 &&
        source->occurrences->size() == 1 && source->definitions->size() == 1 &&
        source->definitions->front().points.size() == original.points.size() &&
        source->definitions->front().productDefinition == original.productDefinition,
        "split changed STEP source identity");
    require(source->bindings.size() == 2 && split->parts().size() == 2 && source->meshSettings.splitCompound,
        "split did not produce two parts of one object");
    const auto splitBounds = split->object()->localBounds();
    const auto& splitOccurrence = source->occurrences->front();
    require(splitOccurrence.id == unsplitOccurrence.id &&
        splitOccurrence.localToParent.isApprox(unsplitOccurrence.localToParent) &&
        split->getTransformMatrix().isApprox(unsplitPlacement) &&
        splitBounds.min == unsplitBounds.min && splitBounds.max == unsplitBounds.max,
        "split changed source transform, model-space bounds or placement on the same empty bed");
    std::cout << "Same empty-bed instance matrix in both modes:\n" << unsplitPlacement
              << "\nBoth modes have local extents [0,55] × [-8,30] × [0,8] mm\n";
    const auto& first = source->bindings.front();
    const auto& second = source->bindings.back();
    const auto& firstDef = *source->definitionFor(first);
    const auto& secondDef = *source->definitionFor(second);
    const auto firstPart = doc->getDB<ModelPartDB>(first.partId);
    const auto secondPart = doc->getDB<ModelPartDB>(second.partId);
    require(first.occurrenceId == second.occurrenceId && first.key() != second.key() &&
        first.occurrenceId == source->occurrences->front().id && &firstDef != &secondDef &&
        firstDef.sourceSolidEntities.size() == 1 && secondDef.sourceSolidEntities.size() == 1 &&
        firstDef.sourceSolidEntities != secondDef.sourceSolidEntities &&
        firstDef.points.size() == 8 && secondDef.points.size() == 8 &&
        firstPart->getLocalTransform().getMatrix().isIdentity() && secondPart->getLocalTransform().getMatrix().isIdentity() &&
        checkClosedMesh(firstPart, {0, 20, 0, 30, 0, 4}, 1e-6) == 12 &&
        checkClosedMesh(secondPart, {43, 55, -8, 1, 2, 8}, 1e-6) == 12,
        "split lost solid source identities, geometry positions or vertices");
    const auto sibling = ModelGraphUtil::createInstance(split->object()->getDBInstanceID(),
        {Transform{}, split->getParentPrintBedDBId(), true, 0, split->getSlicingConfigDBId()});
    const auto point = std::find_if(firstDef.points.begin(), firstDef.points.end(),
        [](const auto& point) { return point.localMm == std::array<double, 3>{0, 0, 4}; });
    require(sibling && point != firstDef.points.end(), "could not stage split part edit");
    const auto edit = CadPointEdit::capture(split, source, first.key(), point->sourceVertex);
    require(edit && !CadPointEdit::capture(split, source, second.key(), point->sourceVertex),
        "split point misplaced or visible in the other body's binding");
    const std::atomic_bool cancelled{false};
    const auto rebuilt = edit->operation->rebuild(firstDef, edit->operation->fromLocalPosition({-2, -1, 4}),
        cancelled, source->meshSettings);
    QString error;
    require(CadPointEdit::publish(*edit, rebuilt, error), qPrintable(error));
    const auto changed = cadFor(split)->read();
    const auto& editedPart = changed->bindings.front();
    const auto& otherPart = changed->bindings.back();
    require(cadFor(sibling)->read() == source && split->object() != sibling->object() &&
        changed->definitions == source->definitions && changed->occurrences == source->occurrences &&
        changed->definitionFor(editedPart) == rebuilt.definition.get() &&
        changed->definitionFor(otherPart) == &secondDef && editedPart.meshFingerprint != first.meshFingerprint &&
        otherPart.geometryId != second.geometryId && otherPart.meshFingerprint == second.meshFingerprint &&
        CadAssemblyDB::fingerprint(doc->getDB<ModelGeometryDB>(otherPart.geometryId)->read()) == second.meshFingerprint,
        "split instance isolation or editing changed a sibling part or its source");
    doc->undo();
    require(cadFor(split)->read() == source && split->object() == sibling->object(), "split edit undo failed");
    doc->redo();
    require(cadFor(split)->read() == changed && cadFor(sibling)->read() == source, "split edit redo failed");
    std::cout << "One source product #" << original.productDefinition << ", two solids #"
              << firstDef.sourceSolidEntities.front() << " and #" << secondDef.sourceSolidEntities.front()
              << ", 16 proven points, 1 -> 2 parts, 24 triangles in both modes, split edit isolated and replayed\n";

    const auto measure = [&](double linear, double angular) {
        const auto receipt = importFile(spherePath, false, false,
            {{"linearDeflectionMm", linear}, {"angularDeflectionRad", angular}}, 20000);
        const auto model = instance(receipt);
        const auto cad = verifyBinding(model);
        const auto modelData = receipt.value("result").toMap();
        const auto triangles = checkClosedMesh(model->parts().front(), {-20, 20, -20, 20, -20, 20}, 0.11);
        require(cad->meshSettings.linearDeflectionMm == linear && cad->meshSettings.angularDeflectionRad == angular &&
            modelData.value("triangleCount").toLongLong() == triangles, "receipt or DB did not capture the requested tessellation");
        for (const auto& size : modelData.value("dimensionsMm").toList())
            require(std::abs(size.toDouble() - 40.0) < 1e-5, "source sphere bounds changed");
        std::cout << "40 mm sphere at " << linear << " mm / " << angular << " rad: " << triangles
                  << " outward triangles, all edges paired\n";
        return triangles;
    };
    const auto coarse = measure(0.100, 1.00);
    const auto fine = measure(0.001, 0.10);
    require(fine > coarse, "distinct STEP mesh tolerances produced no expected change in mesh density");
    require(history.canUndo() && StepImportHandler::pendingInvocation().isEmpty(), "STEP options left an active invocation");
}
} // namespace

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication app(argc, argv);
    try {
        GPlatform::DBRelations::registerModule();
        auto* document = DocumentManager::instance();
        auto& history = TransactionManager::instance();
        auto& factories = ActionHandlerRegistry::instance();
        factories.registerFactory("file.import", [] { return std::make_shared<FileImportHandler>(); });
        factories.registerFactory("import_step", [] { return std::make_shared<StepImportHandler>(); });
        factories.registerFactory("model.filament.assign", [] { return std::make_shared<ModelFilamentAssignmentHandler>(); });
        factories.registerFactory("model.sliceAll", [] { return std::make_shared<SlicingHandler>(); });
        const auto bedTemplate = trans::TransDB::create<PrintBedTemplateDB>();
        bedTemplate->setWidth(220);
        bedTemplate->setHeight(220);
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(bedTemplate->getDBInstanceID());
        SliceSettingsBridge::instance();
        history.clear();
        const auto arguments = app.arguments();
        if (arguments.size() >= 2 && arguments[1] == "--mesh-options") {
            QTemporaryDir temporary;
            const QDir output(arguments.size() == 3 ? arguments[2] : temporary.path());
            require(output.exists(), "STEP fixture output directory does not exist");
            checkMeshOptions(output);
            return 0;
        }
        if (arguments.size() == 1) checkCoincidentSolidEdges();
        if (arguments.size() == 3 && arguments[1] == "--root-placement") {
            const auto model = instance(importFile(arguments[2]));
            const auto cad = verifyBinding(model);
            const auto& root = cad->occurrences->front();
            const double angle = 27 * std::acos(-1.0) / 180;
            CadAssemblyDB::Matrix expected = CadAssemblyDB::Matrix::Identity();
            expected(0, 0) = expected(1, 1) = std::cos(angle);
            expected(0, 1) = -std::sin(angle);
            expected(1, 0) = std::sin(angle);
            expected.col(3) << 21, -13, 7, 1;
            require(!root.parentId && root.localToParent.isApprox(expected, 1e-9) &&
                model->parts().front()->getLocalTransform().getMatrix().isApprox(expected.cast<float>()),
                "free-root placement was lost or applied twice");
            std::cout << "Root placement retained and applied once (21, -13, 7) mm, 27 degrees\n";
            return 0;
        }
        if (arguments.size() == 5 && arguments[1] == "--cabinet") {
            checkAssembly(arguments[2], {98.9125, 53.9741, 7.0}, false);
            checkAssembly(arguments[3], {98.9125, 53.9741, 7.0}, false);
            checkAssembly(arguments[4], {98.9125, 53.9741, 7.0}, true);
            return 0;
        }
        if (arguments.size() == 3 && arguments[1] == "--edit-cabinet") {
            checkSharedLeafEdit(arguments[2]);
            return 0;
        }
        const auto empty = document->getAllDBInstanceIds().size();
        QTemporaryDir directory;
        const auto path = fixture(directory);
        if (arguments.contains("--edit")) {
            checkPointEdit(path);
            return 0;
        }
        using Fault = Publication::FaultPoint;
        if (app.arguments().contains("--unrecoverable")) {
            Publication::setFaultHook([](Fault e) {
                if (e == Fault::RegistrationInserted) throw std::runtime_error("injected registration");
                throw std::runtime_error("injected compensation");
            });
            const auto result = importFile(path);
            require(!result.value("success").toBool() && history.recoveryRequired() &&
                result.value("result").toMap().value("recoveryRequired").toBool(), "recovery gate not entered");
            const auto slice = ActionManager::getInstance()->invokeActionWithReceipt("model.sliceAll", {});
            require(!slice.value("success").toBool() &&
                slice.value("error_code") == "ERR_SYSTEM_UNAVAILABLE",
                "recovery did not block the real slicing action");
            try { history.beginTransaction("must be rejected"); }
            catch (const std::runtime_error&) { return 0; }
            throw std::runtime_error("recovery did not block new transaction");
        }

        bool injected = false;
        Publication::setFaultHook([&](Fault point) {
            if (!injected && point == Fault::RegistrationInserted) {
                injected = true;
                throw std::runtime_error("injected registration");
            }
        });
        const auto registered = importFile(path);
        std::cout << "Registration test: " << QJsonDocument::fromVariant(registered).toJson(QJsonDocument::Compact).constData() << std::endl;
        Publication::setFaultHook({});
        require(injected && !registered.value("success").toBool(), "registration failure committed");
        requireEmpty(*document, empty, "registration compensation");

        int created = 0, deleted = 0;
        const auto observer = document->addChangeListener([&](const auto& change) {
            if (change.dbType != TypeID::MODEL_OBJECT_DB) return;
            if (change.changeType == ChangeType::OBJECT_CREATED) {
                ++created;
                throw std::runtime_error("injected create observer");
            }
            if (change.changeType == ChangeType::OBJECT_DELETED) {
                ++deleted;
                throw std::runtime_error("injected rollback observer");
            }
        });
        const auto observerResult = importFile(path);
        std::cout << "Observer test: " << QJsonDocument::fromVariant(observerResult).toJson(QJsonDocument::Compact).constData() << std::endl;
        document->removeChangeListener(observer);
        require(created == 1 && deleted == 1 && !observerResult.value("success").toBool(),
            "observer isolation did not finish reverse replay");
        requireEmpty(*document, empty, "observer rollback");

        const auto cancelled = importFile(path, true);
        require(cancelled.value("status") == "cancelled", "cancel did not release with cancelled terminal");
        requireEmpty(*document, empty, "cancellation");

        QFile complete(path);
        const auto truncatedPath = directory.filePath("missing-exchange-end.step");
        QFile truncated(truncatedPath);
        require(complete.open(QIODevice::ReadOnly) && truncated.open(QIODevice::WriteOnly),
            "could not stage the truncated STEP input");
        const auto completeBytes = complete.readAll();
        const auto exchangeEnd = completeBytes.lastIndexOf("END-ISO-10303-21;");
        require(exchangeEnd > 0 && truncated.write(completeBytes.first(exchangeEnd)) == exchangeEnd,
            "could not remove the STEP exchange terminator");
        truncated.close();
        complete.close();
        require(!importFile(truncatedPath).value("success").toBool(), "truncated STEP exchange was accepted");
        requireEmpty(*document, empty, "truncated exchange");

        int remainingBatches = 70;
        bool timerSawCompletePublication = false;
        bool unregisteredNotice = false;
        std::weak_ptr<CadAssemblyDB> removedDuringFactory;
        const std::string chained = "step-contract.batch";
        const std::string removed = "step-contract.removed";
        const auto chainedListener = document->addChangeListener([&](const auto& change) {
            if (change.propertyName == removed) {
                unregisteredNotice = !removedDuringFactory.expired() &&
                    !document->getDBInstance(change.id);
            }
            if (change.dbType != TypeID::MODEL_OBJECT_DB) return;
            if (change.changeType == ChangeType::OBJECT_CREATED) {
                QTimer::singleShot(0, &app, [&] {
                    timerSawCompletePublication = remainingBatches < 0 && !history.isInTransaction();
                });
                DerivedUpdateGuard unrecorded;
                const auto ephemeral = trans::TransDB::create<CadAssemblyDB>();
                removedDuringFactory = ephemeral;
                document->notifyChange(ephemeral.get(), ChangeType::PROPERTY_CHANGED, removed);
                document->unregisterDBInstance(ephemeral->getDBInstanceID());
            } else if (change.propertyName != chained) {
                return;
            }
            const auto db = document->getDBInstance(change.id);
            if (db && remainingBatches-- > 0)
                document->notifyChange(db.get(), ChangeType::PROPERTY_CHANGED, chained);
        });
        const auto batches = importFile(path, false, true);
        document->removeChangeListener(chainedListener);
        require(batches.value("success").toBool() && timerSawCompletePublication &&
            unregisteredNotice && removedDuringFactory.expired(),
            "STEP released before its chained notifications and retained object finished");
        document->undo();
        history.clear();
        requireEmpty(*document, empty, "notification drain");

        int lateBatches = 48;
        const auto lateObserver = document->addChangeListener([&](const auto& change) {
            if (change.dbType != TypeID::MODEL_OBJECT_DB ||
                (change.changeType != ChangeType::OBJECT_CREATED && change.propertyName != chained)) return;
            if (lateBatches-- == 0) throw std::runtime_error("injected late STEP observer");
            const auto db = document->getDBInstance(change.id);
            if (db) document->notifyChange(db.get(), ChangeType::PROPERTY_CHANGED, chained);
        });
        const auto late = importFile(path);
        document->removeChangeListener(lateObserver);
        require(lateBatches == -1 && !late.value("success").toBool() &&
            late.value("error").toString().contains("injected late STEP observer"),
            "late observer failed after STEP was committed");
        requireEmpty(*document, empty, "late observer rollback");

        const auto spherePath = directory.filePath("sphere.step");
        STEPControl_Writer sphereWriter;
        require(sphereWriter.Transfer(BRepPrimAPI_MakeSphere(1.2).Shape(), STEPControl_AsIs) == IFSelect_RetDone &&
            sphereWriter.Write(spherePath.toUtf8().constData()) == IFSelect_RetDone, "sphere fixture write failed");
        const auto sphereOutcome = importFile(spherePath);
        const auto sphere = instance(sphereOutcome);
        const auto sphereCad = verifyBinding(sphere);
        const auto sphereDimensions = sphereOutcome.value("result").toMap().value("dimensionsMm").toList();
        require(sphere->parts().front()->geometry()->triangleCount() > 100 &&
            sphereCad->source->bytes.contains("SPHERICAL_SURFACE") && sphereDimensions.size() == 3,
            "closed curved solid or original STEP source was lost");
        for (const auto& dimension : sphereDimensions)
            require(std::abs(dimension.toDouble() - 2.4) < 1e-5, "sphere lost its original size");
        std::cout << "Closed sphere imported at 2.4 mm, "
                  << sphere->parts().front()->geometry()->triangleCount() << " triangles, "
                  << sphereCad->definitions->front().points.size() << " proven source points\n";
        document->undo();
        history.clear();
        requireEmpty(*document, empty, "curved-solid import undo");

        bool appended = false;
        const auto commitListener = history.addTransactionCommittedListener([&](const auto& entry) {
            if (entry.description == "Import STEP") {
                appended = true;
                throw std::runtime_error("injected refresh");
            }
        });
        const auto imported = importFile(path);
        history.removeTransactionCommittedListener(commitListener);
        const auto model = instance(imported);
        require(appended && imported.value("result").toMap().contains("publicationWarning") &&
            !history.isInTransaction() && document->canUndo(), "durable history commit did not survive refresh failure");
        const auto source = verifyBinding(model);
        require(source->source->sha256 == QCryptographicHash::hash(source->source->bytes, QCryptographicHash::Sha256).toHex(),
            "retained source bytes/hash differ");
        const auto& points = source->definitions->front().points;
        require(points.size() == 10, "missing authored points");
        for (const auto& p : points) {
            require(p.sourceVertex > 0 &&
                (std::abs(p.localMm[0]-40)>1.e-6 || std::abs(p.localMm[1]-20)>1.e-6),
                "invented a hole center");
        }

        document->undo();
        require(document->getAllDBInstanceIds().size() == empty &&
            !history.canUndo() && history.canRedo() && !history.isInTransaction(),
            "undo did not remove the entire STEP-owned object graph");
        require(QFile::rename(path, directory.filePath("moved.step")), "could not move source");
        document->redo();
        require(verifyBinding(model) == source, "redo did not restore the same retained source and version");

        const auto copied = [&] {
            TransactionGuard transaction("Copy CAD");
            const auto result = DBCopyService(*document).copy({model->object()->getDBInstanceID()});
            require(result.success, "CAD graph copy failed");
            transaction.commit();
            return document->getDB<ModelInstanceDB>(result.idMap.at(model->getDBInstanceID()));
        }();
        const auto copyCad = verifyBinding(copied);
        require(copyCad->assemblyUuid != source->assemblyUuid &&
            copyCad->bindings.front().partUuid != source->bindings.front().partUuid &&
            copyCad->bindings.front().partId != source->bindings.front().partId &&
            copyCad->definitions == source->definitions && copyCad->source == source->source,
            "copy did not separate ownership and share immutable CAD");
        document->undo();

        const auto config = document->getDB<GPlatform::SlicingConfigDB>(model->getSlicingConfigDBId());
        require(!!config, "missing slicing configuration for filament action");
        {
            TransientUpdateGuard setup;
            config->setFilaments(std::vector<GPlatform::SlicingConfigDB::Filament>(2));
        }
        const auto shared = ModelGraphUtil::createInstance(model->object()->getDBInstanceID(),
            {Transform{}, bed->getDBInstanceID(), true, 0, config->getDBInstanceID()});
        const auto assigned = ActionManager::getInstance()->invokeActionWithReceipt(
            "model.filament.assign", {{"modelId", QString::number(shared->getDBInstanceID().getValue())},
                                     {"slot", 2}});
        require(assigned.value("success").toBool() && model->object() != shared->object() &&
            model->parts().front()->getDefaultFilamentSlot() == 1 &&
            shared->parts().front()->getDefaultFilamentSlot() == 2,
            "filament assignment did not separate the shared CAD model");
        const auto separated = verifyBinding(shared);
        require(separated->bindings.front().partUuid != source->bindings.front().partUuid &&
            separated->bindings.front().geometryId != source->bindings.front().geometryId,
            "write-on-separation retained a stale leaf binding");
        document->undo();
        require(verifyBinding(shared) == source, "undo did not rejoin the actual CAD owner");
        require(ModelGraphUtil::replacePartGeometry(source->bindings.front().partId,
            vtkSmartPointer<vtkPolyData>(const_cast<vtkPolyData*>(&model->parts().front()->geometry()->read().polyData()))),
            "geometry replacement failed");
        const auto cadDb = CadAssemblyDB::forObject(model->object()->getDBInstanceID());
        require(!cadDb->read()->bindings.front().valid, "geometry replacement did not invalidate the CAD binding");
        document->undo();
        require(verifyBinding(model) == source, "geometry undo did not restore the CAD binding");
        std::cout << "STEP Action release, retained points, registration compensation, replay and CAD copying passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
