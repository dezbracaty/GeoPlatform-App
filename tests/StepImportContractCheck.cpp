#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "CadAssemblyDB.hpp"
#include "CadFaceEdit.hpp"
#include "CadPointEdit.hpp"
#include "CameraDB.hpp"
#include "TempDBScope.hpp"
#include "ViewportCoordinateSystem.hpp"
#include <vtkCellData.h>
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
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepLib.hxx>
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
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopLoc_Location.hxx>
#include <gp_Pln.hxx>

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

void checkFaceEdits(const QString& platePath) {
    QTemporaryDir scratch;
    require(scratch.isValid(), "cannot create a STEP fixture directory");
    const auto plate = instance(importFile(platePath.isEmpty() ? fixture(scratch) : platePath));
    auto version = verifyBinding(plate);
    const auto pointId = [](const auto& definition, const auto& predicate) {
        const auto it = std::find_if(definition.points.begin(), definition.points.end(),
            [&](const auto& point) { return predicate(point.localMm); });
        require(it != definition.points.end(), "required STEP source point is missing");
        return it->sourceVertex;
    };
    const auto pick = [](const auto& model, const auto& version, const Eigen::Vector3d& from,
                         const Eigen::Vector3d& direction, const QString& kind) {
        const auto& leaf = version->bindings.front();
        const auto* definition = version->definitionFor(leaf);
        const int face = CadFaceEdit::pickFace(*definition, from, direction);
        const auto captured = CadPointEdit::captureFace(model, version, leaf.key(), face);
        require(captured && captured->operation->id() == kind, "required face operation not offered");
        return captured;
    };
    const std::atomic_bool cancelled{false};
    const auto commit = [&](const auto& captured, const CadPointEdit::Values& values) {
        const auto preview = captured->operation->preparePreview(*captured->definition, values, cancelled);
        require(preview.valid && preview.prepared, qPrintable(preview.error));
        QString error;
        require(CadPointEdit::publish(*captured, *preview.prepared, error), qPrintable(error));
    };
    const auto& source = version->definitions->front();
    const int seam = pointId(source, [](const auto& p) {
        return std::abs(p[2] - 5) < 1e-6 && std::abs(std::hypot(p[0] - 40, p[1] - 20) - 3) < 1e-6;
    });
    const int corner = pointId(source, [](const auto& p) {
        return p == std::array<double, 3>{0, 0, 5};
    });
    const auto atBore = Eigen::Vector3d{40, 20, 4};
    const auto radius = pick(plate, version, atBore, Eigen::Vector3d::UnitX(), QStringLiteral("holeDiameter"));
    const auto preview = [&](const auto& edit, const CadPointEdit::Values& values) {
        return edit->operation->preparePreview(*edit->definition, values, cancelled);
    };
    const auto diameterPreview = preview(radius, {{"diameter", 10}});
    require(diameterPreview.valid && diameterPreview.prepared && diameterPreview.surface &&
        radius->operation->selectionRegion().surface &&
        !preview(radius, {{"diameter", 100}}).valid,
        qPrintable(QStringLiteral("through-hole selection or preview failed: ") + diameterPreview.error));
    commit(radius, {{"diameter", 10}});

    const auto enlarged = verifyBinding(plate);
    const auto& upper = *enlarged->definitionFor(enlarged->bindings.front());
    require(BRepClass3d_SolidClassifier(*upper.localShape, gp_Pnt(44, 20, 2.5), 1e-6).State() == TopAbs_OUT,
        "radius commit did not enlarge the through-hole");
    require(pointId(upper, [](const auto& p) {
        return std::abs(p[2] - 5) < 1e-6 && std::abs(std::hypot(p[0] - 40, p[1] - 20) - 5) < 1e-6;
    }) == seam, "radius commit did not preserve the source seam identity");

    const auto reduced = pick(plate, enlarged, atBore, Eigen::Vector3d::UnitX(), QStringLiteral("holeDiameter"));
    commit(reduced, {{"diameter", 4}});
    const auto shrunk = verifyBinding(plate);
    const auto& smaller = *shrunk->definitionFor(shrunk->bindings.front());
    require(BRepClass3d_SolidClassifier(*smaller.localShape, gp_Pnt(43, 20, 2.5), 1e-6).State() == TopAbs_IN &&
        BRepClass3d_SolidClassifier(*smaller.localShape, gp_Pnt(41, 20, 2.5), 1e-6).State() == TopAbs_OUT,
        "reducing the diameter did not add material and keep a through-hole");
    DocumentManager::instance()->undo();
    require(verifyBinding(plate) == enlarged, "diameter undo lost the original geometry version");
    const auto cap = pick(plate, enlarged, {10, 10, 30}, -Eigen::Vector3d::UnitZ(), QStringLiteral("faceOffset"));
    const auto capPreview = preview(cap, {{"offset", 2}});
    require(capPreview.valid && capPreview.surface && capPreview.surface->GetNumberOfPolys() > 0 &&
        !preview(cap, {{"offset", -5}}).valid,
        qPrintable(QStringLiteral("face offset preview failed: ") + capPreview.error));
    commit(cap, {{"offset", 2}});
    const auto thickened = verifyBinding(plate);
    const auto& thicker = *thickened->definitionFor(thickened->bindings.front());
    require(pointId(thicker, [](const auto& p) { return p == std::array<double, 3>{0, 0, 7}; }) == corner &&
        BRepClass3d_SolidClassifier(*thicker.localShape, gp_Pnt(40, 20, 6), 1e-6).State() == TopAbs_OUT &&
        BRepClass3d_SolidClassifier(*thicker.localShape, gp_Pnt(10, 10, 6), 1e-6).State() == TopAbs_IN,
        "cap offset lost the selected vertex, solid, or through-hole");
    DocumentManager::instance()->undo();
    require(verifyBinding(plate) == enlarged, "undo did not restore the pre-offset definition");
    DocumentManager::instance()->redo();
    require(verifyBinding(plate) == thickened, "redo did not restore the offset definition");
    const auto side = pick(plate, thickened, {90, 10, 3}, -Eigen::Vector3d::UnitX(), QStringLiteral("faceOffset"));
    commit(side, {{"offset", -2}});
    const auto shortened = verifyBinding(plate);
    const auto& narrower = *shortened->definitionFor(shortened->bindings.front());
    require(BRepClass3d_SolidClassifier(*narrower.localShape, gp_Pnt(79, 10, 3), 1e-6).State() == TopAbs_OUT &&
        BRepClass3d_SolidClassifier(*narrower.localShape, gp_Pnt(77, 10, 3), 1e-6).State() == TopAbs_IN &&
        BRepClass3d_SolidClassifier(*narrower.localShape, gp_Pnt(40, 20, 3), 1e-6).State() == TopAbs_OUT,
        "inward side-face offset did not shorten the plate and preserve its through-hole");
}

void checkVertexEdits(const QString& platePath) {
    QTemporaryDir directory;
    require(directory.isValid(), "cannot create vertex edit fixture directory");
    const auto plate = instance(importFile(platePath.isEmpty() ? fixture(directory) : platePath));
    const auto source = verifyBinding(plate);
    const auto& binding = source->bindings.front();
    const auto& definition = *source->definitionFor(binding);
    const auto sourcePoint = [](const auto& definition, const std::array<double, 3>& xyz) {
        const auto it = std::find_if(definition.points.begin(), definition.points.end(),
            [&](const auto& point) { return point.localMm == xyz; });
        require(it != definition.points.end(), "editable source vertex missing");
        return it->sourceVertex;
    };

    const auto vertex = sourcePoint(definition, {0, 0, 5});
    const auto edit = CadPointEdit::captureVertex(plate, source, binding.key(), vertex);
    require(edit && edit->operation->id() == "vertex", "the plate corner did not resolve to a vertex operation");
    const auto& operation = *edit->operation;
    const auto values = operation.fromLocalPosition({-8, -4, 5});
    require(operation.fields().size() == 3 && values.value("z") == 5. &&
        operation.fromLocalPosition({-8, -4, 5.001}) == values &&
        operation.isUnchanged(CadPointEdit::initialValues(operation)),
        "vertex drag and numeric entry do not share the local XYZ fields");

    const std::atomic_bool active{false};
    const std::atomic_bool cancelled{true};
    const auto offsetHolePlane = operation.preparePreview(definition, {{"x", -8}, {"y", -4}, {"z", 6}}, active);
    const auto collapse = operation.preparePreview(definition, {{"x", 80}, {"y", 0}, {"z", 5}}, active);
    require(!offsetHolePlane.valid && !offsetHolePlane.error.isEmpty() && !offsetHolePlane.prepared &&
        !collapse.valid && !collapse.prepared &&
        !operation.preparePreview(definition, values, cancelled).prepared,
        "a failed or cancelled edit produced a committable shape");

    const auto assertMovedOne = [](const auto& before, const auto& after, int selected,
                                   const Eigen::Vector3d& target) {
        require(before.points.size() == after.points.size(), "the edit added or removed a STEP source point");
        for (std::size_t i = 0; i < before.points.size(); ++i) {
            const auto& original = before.points[i];
            const auto& edited = after.points[i];
            const Eigen::Vector3d expected = original.sourceVertex == selected
                ? target : Eigen::Vector3d(original.localMm.data());
            require(original.sourceVertex == edited.sourceVertex &&
                (Eigen::Vector3d(edited.localMm.data()) - expected).norm() < 1e-6,
                "a non-selected STEP vertex moved or the selected point missed its target");
        }
    };

    const auto inward = operation.preparePreview(definition, {{"x", 4}, {"y", 3}, {"z", 5}}, active);
    require(inward.valid && inward.surface && inward.marker && inward.prepared,
        qPrintable(QStringLiteral("inward vertex preview failed: ") + inward.error));
    assertMovedOne(definition, *inward.prepared->definition, vertex, {4, 3, 5});
    for (const double z : {0.01, 2.5, 4.99}) {
        require(BRepClass3d_SolidClassifier(*inward.prepared->definition->localShape,
            gp_Pnt(40, 20, z), 1e-7).State() == TopAbs_OUT,
            "the through-hole is blocked after the inward vertex move");
    }

    const auto preview = operation.preparePreview(definition, values, active);
    require(preview.valid && preview.surface && preview.marker &&
        preview.prepared && preview.prepared->mesh && preview.outline.size() == 3,
        qPrintable(QStringLiteral("plate vertex preview failed: ") + preview.error));
    const auto& revised = *preview.prepared->definition;
    assertMovedOne(definition, revised, vertex, {-8, -4, 5});
    require(BRepCheck_Analyzer(*revised.localShape).IsValid() &&
        BRepClass3d_SolidClassifier(*revised.localShape, gp_Pnt(40, 20, 2.5), 1e-7).State() == TopAbs_OUT &&
        BRepClass3d_SolidClassifier(*revised.localShape, gp_Pnt(10, 10, 2.5), 1e-7).State() == TopAbs_IN,
        "single vertex edit opened the solid or altered the through-hole");
    QString error;
    require(CadPointEdit::publish(*edit, *preview.prepared, error), qPrintable(error));
    const auto edited = verifyBinding(plate);
    const auto bore = CadFaceEdit::pickFace(revised, {40, 20, 2.5}, Eigen::Vector3d::UnitX());
    const auto diameter = CadPointEdit::captureFace(plate, edited, binding.key(), bore);
    require(diameter && diameter->operation->id() == "holeDiameter",
        "the analytically preserved bore could not be picked after vertex edit");
    const auto enlargedBore = diameter->operation->preparePreview(revised, {{"diameter", 8}}, active);
    require(enlargedBore.valid && enlargedBore.prepared,
        qPrintable(QStringLiteral("hole resize after vertex edit failed: ") + enlargedBore.error));
    require(BRepClass3d_SolidClassifier(*enlargedBore.prepared->definition->localShape,
        gp_Pnt(43.5, 20, 2.5), 1e-7).State() == TopAbs_OUT,
        "hole resize after vertex edit failed to expand the bore");

    const auto again = CadPointEdit::captureVertex(plate, edited, binding.key(), vertex);
    require(bool(again), "the derived vertex cannot be reselected after ruled face reconstruction");
    const auto next = again->operation->preparePreview(*again->definition,
        again->operation->fromLocalPosition({-9, -5, 5}), active);
    require(next.valid && next.prepared, qPrintable(QStringLiteral("second plate vertex edit failed: ") + next.error));
    assertMovedOne(revised, *next.prepared->definition, vertex, {-9, -5, 5});
    DocumentManager::instance()->undo();
    require(verifyBinding(plate) == source, "undo did not restore the original CAD and mesh");
    DocumentManager::instance()->redo();
    require(verifyBinding(plate) == edited, "redo did not restore the exact vertex preview");

    // A five-vertex non-prismatic solid exercises the same topology operation
    // with a true XYZ change and a different incidence degree.
    const gp_Pnt base[]{{0, 0, 0}, {36, 0, 0}, {29, 24, 0}, {0, 27, 0}};
    const gp_Pnt apex(11, 13, 22);
    BRepBuilderAPI_MakePolygon bottom;
    for (const auto& p : base) bottom.Add(p);
    bottom.Close();
    BRepBuilderAPI_Sewing sewing;
    sewing.Add(BRepBuilderAPI_MakeFace(bottom.Wire()).Face());
    for (int i = 0; i < 4; ++i) {
        BRepBuilderAPI_MakePolygon boundary(base[i], base[(i + 1) % 4], apex, true);
        sewing.Add(BRepBuilderAPI_MakeFace(boundary.Wire()).Face());
    }
    sewing.Perform();
    auto solid = BRepBuilderAPI_MakeSolid(TopoDS::Shell(sewing.SewedShape())).Solid();
    require(BRepLib::OrientClosedSolid(solid) && BRepCheck_Analyzer(solid).IsValid(), "fixture pyramid is invalid");
    const auto path = directory.filePath("oblique-pyramid.step");
    STEPControl_Writer writer;
    require(writer.Transfer(solid, STEPControl_AsIs) == IFSelect_RetDone &&
        writer.Write(path.toUtf8().constData()) == IFSelect_RetDone, "cannot export the vertex fixture");
    const auto pyramid = instance(importFile(path));
    const auto pyramidVersion = verifyBinding(pyramid);
    const auto& leaf = pyramidVersion->bindings.front();
    const auto& pyramidDefinition = *pyramidVersion->definitionFor(leaf);
    const auto apexId = sourcePoint(pyramidDefinition, {11, 13, 22});
    const auto apexEdit = CadPointEdit::captureVertex(pyramid, pyramidVersion, leaf.key(), apexId);
    require(bool(apexEdit), "the four-edge apex did not resolve to the same vertex operation");
    const auto apexResult = apexEdit->operation->preparePreview(pyramidDefinition, {{"x", 15}, {"y", 9}, {"z", 25}}, active);
    require(apexResult.valid && apexResult.prepared, qPrintable(apexResult.error));
    assertMovedOne(pyramidDefinition, *apexResult.prepared->definition, apexId, {15, 9, 25});
    std::cout << "One vertex moved on the plate and on the oblique pyramid. All other STEP points stayed fixed.\n";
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

void checkCadEditPublication(const QString& path) {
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
    const auto face = CadFaceEdit::pickFace(definition, {10, 10, 25}, -Eigen::Vector3d::UnitZ());
    const auto edit = CadPointEdit::captureFace(model, source, binding.key(), face);
    require(edit && edit->operation->id() == QStringLiteral("faceOffset"), "selected face is not editable");
    const auto& operation = *edit->operation;
    const CadPointEdit::Values values{{"offset", 2}};
    const std::atomic_bool cancelled{false};
    const auto preview = operation.preparePreview(definition, values, cancelled);
    require(preview.valid && preview.surface && preview.prepared && !preview.outline.empty(),
        qPrintable(QStringLiteral("cannot prepare the edited face: ") + preview.error));
    require(operation.isUnchanged(CadPointEdit::initialValues(operation)) &&
        !operation.isUnchanged(values) &&
        !operation.preparePreview(definition, {{"offset", -5}}, cancelled).valid,
        "face offset accepted a collapse or lost its numerical no-op rule");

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
    const auto seamEdges = CadPointEdit::relatedEdges(definition, *seam, source->meshSettings.linearDeflectionMm);
    require(seamEdges.size() > 3 && std::all_of(seamEdges.begin(), seamEdges.end(), [](const auto& segment) {
        return std::all_of(segment.begin(), segment.end(), [](const auto& p) {
            return std::abs(std::hypot(p.x() - 40, p.y() - 20) - 3) < 1e-6;
        });
    }), "read-only curved vertex should show its own curved and seam edges");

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
        CadPointEdit::Preview highlight;
        highlight.outline = {related.front()};
        const auto mesh = CadPointEdit::previewGeometry(highlight, CadAssemblyDB::Matrix::Identity(), projection);
        require(mesh && mesh->GetNumberOfPolys() == 2 && mesh->GetCellData()->GetScalars() &&
                mesh->GetCellData()->GetScalars()->GetNumberOfTuples() == mesh->GetNumberOfPolys(),
            "a related edge must produce two colored triangles");
        const auto project = [&](vtkIdType id) {
            double p[3];
            mesh->GetPoint(id, p);
            return projection.screenFromWorld(Vector3(float(p[0]), float(p[1]), float(p[2])));
        };
        const auto a = project(0), b = project(1);
        require(std::abs(std::hypot(a.x - b.x, a.y - b.y) - 2.) < .03,
            "highlight stroke width must use logical pixels");
    }

    const auto result = *preview.prepared;
    const auto coarseOperation = CadFaceEdit::makeOperation(definition, face, {0.1, 1.0});
    require(bool(coarseOperation), "coarse mesh face is not editable");
    const auto coarse = coarseOperation->preparePreview(definition, values, cancelled);
    require(coarse.prepared && result.mesh->GetNumberOfPolys() > coarse.prepared->mesh->GetNumberOfPolys(),
        "the through-hole did not use the captured CAD mesh precision during a rebuild");
    const auto& original = *definition.localShape;
    const auto& revised = *result.definition->localShape;
    GProp_GProps originalProperties, revisedProperties;
    BRepGProp::VolumeProperties(original, originalProperties);
    BRepGProp::VolumeProperties(revised, revisedProperties);
    const double expectedAddedVolume = (80 * 40 - 9 * std::acos(-1.)) * 2;
    require(BRepCheck_Analyzer(revised).IsValid() &&
        std::abs(revisedProperties.Mass() - originalProperties.Mass() - expectedAddedVolume) < 1e-4,
        "edited CAD solid has the wrong volume");
    require(BRepClass3d_SolidClassifier(revised, gp_Pnt(40, 20, 6), 1e-7).State() == TopAbs_OUT &&
        BRepClass3d_SolidClassifier(revised, gp_Pnt(10, 10, 6), 1e-7).State() == TopAbs_IN &&
        BRepClass3d_SolidClassifier(original, gp_Pnt(10, 10, 6), 1e-7).State() == TopAbs_OUT,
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
    const auto updatedFace = CadFaceEdit::pickFace(*changed->definitionFor(changed->bindings.front()),
        {10, 10, 25}, -Eigen::Vector3d::UnitZ());
    const auto again = CadPointEdit::captureFace(model, changed, binding.key(), updatedFace);
    require(again && again->operation->preparePreview(*again->definition, {{"offset", 1}}, cancelled).prepared,
        "working shape lost the selected face for a second edit");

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
    std::cout << "CAD face edit changed the valid B-Rep and mesh, preserved the hole, isolated the shared instance, and replayed both versions\n";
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
    const auto face = CadFaceEdit::pickFace(definition, {1, 1, 20}, -Eigen::Vector3d::UnitZ());
    const auto edit = CadPointEdit::captureFace(model, source, handles[0]->key(), face);
    require(bool(edit), "cabinet handle face is not editable");
    std::atomic_bool cancelled{false};
    const auto preview = edit->operation->preparePreview(definition, {{"offset", 1}}, cancelled);
    require(preview.valid && preview.prepared, qPrintable(preview.error));
    QString error;
    require(CadPointEdit::publish(*edit, *preview.prepared, error), qPrintable(error));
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
        QVariantMap{{"splitCompound", QVariant{}}}, QVariantMap{{"closedSolidsOnly", "true"}}};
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
    require(bool(sibling), "could not stage split part edit");
    const Eigen::Vector3d pickOrigin(10, 15, 20);
    const Eigen::Vector3d pickDirection = -Eigen::Vector3d::UnitZ();
    const auto face = CadFaceEdit::pickFace(firstDef, pickOrigin, pickDirection);
    const auto edit = CadPointEdit::captureFace(split, source, first.key(), face);
    require(edit && CadFaceEdit::pickFace(secondDef, pickOrigin, pickDirection) == 0,
        "split face misplaced or visible in the other body's binding");
    const std::atomic_bool cancelled{false};
    const auto preview = edit->operation->preparePreview(firstDef, {{"offset", 1}}, cancelled);
    require(preview.valid && preview.prepared, qPrintable(preview.error));
    QString error;
    require(CadPointEdit::publish(*edit, *preview.prepared, error), qPrintable(error));
    const auto changed = cadFor(split)->read();
    const auto& editedPart = changed->bindings.front();
    const auto& otherPart = changed->bindings.back();
    require(cadFor(sibling)->read() == source && split->object() != sibling->object() &&
        changed->definitions == source->definitions && changed->occurrences == source->occurrences &&
        changed->definitionFor(editedPart) == preview.prepared->definition.get() &&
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

namespace {
void checkCompatibility(const QDir& output) {
    auto* doc = DocumentManager::instance();
    const auto empty = doc->getAllDBInstanceIds().size();
    const auto undoImport = [&] {
        doc->undo();
        TransactionManager::instance().clear();
        requireEmpty(*doc, empty, "STEP compatibility undo");
    };
    const auto writeBytes = [&](const QString& file, const QByteArray& bytes) {
        const auto path = output.filePath(file);
        QFile fixture(path);
        require(fixture.open(QIODevice::WriteOnly) && fixture.write(bytes) == bytes.size(),
            "could not write derived STEP fixture");
        return path;
    };
    const auto first = BRepPrimAPI_MakeBox(20, 30, 4).Shape();
    QFile control(writeOptionFixture(output.filePath("radian-box.step"), first));
    require(control.open(QIODevice::ReadOnly), "could not read STEP unit fixture");
    const auto base = QString::fromLatin1(control.readAll());
    const QRegularExpression angle(R"(#(\d+)\s*=\s*\(\s*NAMED_UNIT\(\*\)\s*PLANE_ANGLE_UNIT\(\)\s*SI_UNIT\(\$,\.RADIAN\.\)\s*\);)");
    const auto angleMatch = angle.match(base);
    require(angleMatch.hasMatch() && base.contains("ENDSEC;\nEND-ISO-10303-21;"),
        "STEP unit fixture has unexpected syntax");
    const auto degreeFixture = [&](const QString& dimensions, const QString& factor, const QString& radian) {
        auto value = base;
        value.replace(angleMatch.capturedStart(), angleMatch.capturedLength(),
            "#" + angleMatch.captured(1) + "=(CONVERSION_BASED_UNIT('DEGREE',#900001)"
            "NAMED_UNIT(" + dimensions + ")PLANE_ANGLE_UNIT());");
        value.insert(value.lastIndexOf("ENDSEC;"),
            "#900001=PLANE_ANGLE_MEASURE_WITH_UNIT(PLANE_ANGLE_MEASURE(" + factor + ")," + radian + ");\n"
            "#900002=(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.));\n");
        return value.toLatin1();
    };
    const auto degree = degreeFixture("*", "1.745329251994E-2", "#900002");
    const auto recovered = instance(importFile(writeBytes("degree-box.step", degree)));
    const auto source = verifyBinding(recovered);
    require(source->source->bytes == degree && source->definitions->front().points.size() == 8 &&
        checkClosedMesh(recovered->parts().front(), {0, 20, 0, 30, 0, 4}, 1e-6) == 12,
        "recovered unit changed the original source or printable solid");
    undoImport();

    const auto rejectFixture = [&](const QString& path, const QVariantMap& options, const QString& error) {
        auto* preview = SlicingPreviewBridge::instance();
        const auto epoch = preview->publicationEpoch();
        const auto outputBefore = preview->currentOutput();
        const bool geometryBefore = preview->geometryAvailable();
        const auto outcome = importFile(path, false, false, options);
        require(!outcome.value("success").toBool() && outcome.value("error").toString().contains(error),
            qPrintable("unexpected STEP compatibility result: " + outcome.value("error").toString()));
        requireEmpty(*doc, empty, "rejected STEP compatibility fixture");
        require(StepImportHandler::pendingInvocation().isEmpty() && preview->publicationEpoch() == epoch &&
            preview->currentOutput() == outputBefore && preview->geometryAvailable() == geometryBefore,
            "failed STEP changed the pending import or slicing state");
    };
    const QVariantMap closed{{"closedSolidsOnly", true}};
    const QRegularExpression millimetres(
        R"(#(\d+)\s*=\s*\(\s*LENGTH_UNIT\(\)\s*NAMED_UNIT\(\*\)\s*SI_UNIT\(\.MILLI\.,\.METRE\.\)\s*\);)");
    const auto degreeText = QString::fromLatin1(degree);
    const auto mm = millimetres.match(degreeText);
    require(mm.hasMatch(), "STEP unit fixture has no millimetre unit");
    const auto length = "#" + mm.captured(1);
    const QRegularExpression assignment(R"(GLOBAL_UNIT_ASSIGNED_CONTEXT\s*\(\()" + length + ",");
    require(assignment.match(degreeText).hasMatch(), "STEP unit fixture has no length assignment");
    auto conflict = degreeText;
    conflict.replace(assignment, "GLOBAL_UNIT_ASSIGNED_CONTEXT((" + length + ",#900003,");
    conflict.insert(conflict.lastIndexOf("ENDSEC;"),
        "#900003=(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT($,.METRE.));\n");
    rejectFixture(writeBytes("conflicting-length.step", conflict.toLatin1()), closed, "STEP length unit");
    auto missing = degreeText;
    missing.replace(assignment, "GLOBAL_UNIT_ASSIGNED_CONTEXT((");
    rejectFixture(writeBytes("missing-length.step", missing.toLatin1()), closed, "STEP length unit");
    auto wrongSI = degreeText;
    wrongSI.replace(mm.capturedStart(), mm.capturedLength(),
        length + "=(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT($,.RADIAN.));");
    rejectFixture(writeBytes("radian-as-length.step", wrongSI.toLatin1()), closed, "STEP length unit");

    auto metres = degreeText;
    metres.replace(mm.capturedStart(), mm.capturedLength(),
        length + "=(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT($,.METRE.));");
    const auto metre = instance(importFile(writeBytes("metre-box.step", metres.toLatin1())));
    require(verifyBinding(metre)->definitions->front().points.size() == 8 &&
        checkClosedMesh(metre->parts().front(), {0, 20000, 0, 30000, 0, 4000}, 1e-6) == 12,
        "metre conversion changed mesh dimensions or source bindings");
    undoImport();

    auto inches = degreeText;
    inches.replace(mm.capturedStart(), mm.capturedLength(),
        length + "=(CONVERSION_BASED_UNIT('INCH',#900004)LENGTH_UNIT()NAMED_UNIT(#900005));");
    inches.insert(inches.lastIndexOf("ENDSEC;"),
        "#900003=(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.));\n"
        "#900004=LENGTH_MEASURE_WITH_UNIT(LENGTH_MEASURE(25.4),#900003);\n"
        "#900005=DIMENSIONAL_EXPONENTS(1.,0.,0.,0.,0.,0.,0.);\n");
    const QString lengthMeasure = "LENGTH_MEASURE_WITH_UNIT(LENGTH_MEASURE(25.4),#900003)";
    require(inches.contains(lengthMeasure), "missing inch conversion measure fixture");
    const auto withMeasure = [&](const QString& measure) {
        auto fixture = inches;
        return fixture.replace(lengthMeasure, measure).toLatin1();
    };
    rejectFixture(writeBytes("angle-as-length-value.step",
        withMeasure("LENGTH_MEASURE_WITH_UNIT(PLANE_ANGLE_MEASURE(25.4),#900003)")), closed, "STEP length unit");
    rejectFixture(writeBytes("positive-ratio-as-length-value.step",
        withMeasure("LENGTH_MEASURE_WITH_UNIT(POSITIVE_RATIO_MEASURE(25.4),#900003)")), closed, "STEP length unit");
    const auto verifyInches = [&](const QString& file, const QByteArray& bytes) {
        const auto inch = instance(importFile(writeBytes(file, bytes)));
        const auto cad = verifyBinding(inch);
        const auto& points = cad->definitions->front().points;
        require(cad->source->bytes == bytes && points.size() == 8 &&
            checkClosedMesh(inch->parts().front(), {0, 508, 0, 762, 0, 101.6}, 2e-5) == 12,
            "inch conversion changed mesh dimensions or source bindings");
        for (double x : {0.0, 508.0})
            for (double y : {0.0, 762.0})
                for (double z : {0.0, 101.6}) {
                    require(std::any_of(points.begin(), points.end(), [&](const auto& point) {
                        return point.sourceVertex > 0 && std::abs(point.localMm[0] - x) < 1e-6 &&
                            std::abs(point.localMm[1] - y) < 1e-6 && std::abs(point.localMm[2] - z) < 1e-6;
                    }), "inch conversion did not scale a source vertex to millimetres");
                }
        undoImport();
    };
    for (const QString scalarType : {"LENGTH_MEASURE", "POSITIVE_LENGTH_MEASURE"}) {
        const auto suffix = "-" + scalarType.toLower() + ".step";
        const auto scalarAndUnit = scalarType + "(25.4),#900003";
        const auto lengthFactor = withMeasure("LENGTH_MEASURE_WITH_UNIT(" + scalarAndUnit + ")");
        for (const QString type : {"PLANE_ANGLE", "SOLID_ANGLE", "MASS", "TIME", "RATIO"}) {
            const auto bytes = withMeasure(type + "_MEASURE_WITH_UNIT(" + scalarAndUnit + ")");
            rejectFixture(writeBytes(type.toLower() + "-as-length-factor" + suffix, bytes), closed, "STEP length unit");
        }
        for (const QString number : {"0.0", "-25.4", "1.0E+999"}) {
            const auto bytes = withMeasure("LENGTH_MEASURE_WITH_UNIT(" + scalarType + "(" + number + "),#900003)");
            rejectFixture(writeBytes("invalid-scale-" + number + suffix, bytes), closed, "STEP length unit");
        }
        auto wrongBase = lengthFactor;
        wrongBase.replace("#900003=(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.));",
                          "#900003=(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.));");
        rejectFixture(writeBytes("wrong-length-base" + suffix, wrongBase), closed, "STEP length unit");
        auto wrongDimension = lengthFactor;
        wrongDimension.replace("DIMENSIONAL_EXPONENTS(1.,0.,0.,0.,0.,0.,0.)",
                               "DIMENSIONAL_EXPONENTS(1.,1.,0.,0.,0.,0.,0.)");
        rejectFixture(writeBytes("wrong-length-dimension" + suffix, wrongDimension), closed, "STEP length unit");
        verifyInches("inch-box" + suffix, lengthFactor);
        verifyInches("inch-generic-measure" + suffix, withMeasure("MEASURE_WITH_UNIT(" + scalarAndUnit + ")"));
        verifyInches("inch-uncertainty-measure" + suffix,
            withMeasure("UNCERTAINTY_MEASURE_WITH_UNIT(" + scalarAndUnit + ",'','')"));
    }
    rejectFixture(writeBytes("wrong-dimensions.step", degreeFixture("42", "1.745329251994E-2", "#900002")),
        closed, "Unresolved or invalid STEP entity");
    rejectFixture(writeBytes("wrong-factor.step", degreeFixture("*", "1.", "#900002")),
        closed, "Unresolved or invalid STEP entity");
    rejectFixture(writeBytes("missing-radian.step", degreeFixture("*", "1.745329251994E-2", "#900003")),
        closed, "Invalid STEP model");
    auto wrongGeometry = degree;
    require(wrongGeometry.contains("CARTESIAN_POINT('',("), "missing source point for corrupt fixture");
    wrongGeometry.replace("CARTESIAN_POINT('',(", "CARTESIAN_POINT($,(");
    rejectFixture(writeBytes("bad-geometry.step", wrongGeometry), closed, "Unresolved or invalid STEP entity");

    BRep_Builder builder;
    TopoDS_Compound mixed;
    builder.MakeCompound(mixed);
    builder.Add(mixed, first);
    gp_Trsf placement;
    placement.SetTranslation(gp_Vec(43, -8, 2));
    builder.Add(mixed, BRepPrimAPI_MakeBox(12, 9, 6).Shape().Moved(TopLoc_Location(placement)));
    const auto surface = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(60, 0, 20), gp_Dir(0, 0, 1)), 0, 8, 0, 5).Shape();
    builder.Add(mixed, surface);
    const auto mixedPath = writeOptionFixture(output.filePath("mixed-product.step"), mixed);
    rejectFixture(mixedPath, {}, "surface geometry outside solids");
    rejectFixture(mixedPath, {{"splitCompound", true}}, "surface geometry outside solids");
    const auto accepted = importFile(mixedPath, false, false, closed);
    const auto model = instance(accepted);
    const auto cad = verifyBinding(model);
    const auto details = accepted.value("result").toMap();
    require(details.value("excludedSurfaceFaces").toInt() == 1 &&
        !details.value("surfaceWarning").toString().isEmpty() &&
        details.value("meshSettings").toMap().value("closedSolidsOnly").toBool() &&
        cad->definitions->front().points.size() == 16 &&
        checkClosedMesh(model->parts().front(), {0, 55, -8, 30, 0, 8}, 1e-6) == 24,
        "mixed leaf did not retain only the two source solids, points, and bounds");
    undoImport();
    const QVariantMap both{{"closedSolidsOnly", true}, {"splitCompound", true}};
    const auto split = instance(importFile(mixedPath, false, false, both));
    const auto splitCad = CadAssemblyDB::forObject(split->object()->getDBInstanceID())->read();
    require(split->parts().size() == 2 && splitCad->bindings.size() == 2 &&
        splitCad->source->sha256 == cad->source->sha256 &&
        std::all_of(splitCad->bindings.begin(), splitCad->bindings.end(), [&](const auto& binding) {
            const auto* def = splitCad->definitionFor(binding);
            return binding.solidIndex > 0 && def && def->points.size() == 8 && def->sourceSolidEntities.size() == 1;
        }), "closed-only import changed split solid bindings");
    undoImport();

    QFile mixedFixture(mixedPath);
    require(mixedFixture.open(QIODevice::ReadOnly), "could not read mixed STEP fixture");
    const auto mixedText = QString::fromLatin1(mixedFixture.readAll());
    const QRegularExpression openShell(R"(OPEN_SHELL\('',\((#\d+)\)\))");
    const auto open = openShell.match(mixedText);
    require(open.hasMatch(), "missing independent open shell fixture");
    auto falseClosure = mixedText;
    falseClosure.replace(open.capturedStart(), open.capturedLength(), "CLOSED_SHELL('',(" + open.captured(1) + "))");
    rejectFixture(writeBytes("false-closed-shell.step", falseClosure.toLatin1()), closed, "Declared closed STEP shell");
    auto emptyShell = mixedText;
    emptyShell.replace(open.capturedStart(), open.capturedLength(), "OPEN_SHELL('',())");
    rejectFixture(writeBytes("empty-open-shell.step", emptyShell.toLatin1()), closed, "STEP");
    auto emptyBoundary = mixedText;
    const QRegularExpression surfaceBoundary(R"(SHELL_BASED_SURFACE_MODEL\('',\(#\d+\)\))");
    require(surfaceBoundary.match(emptyBoundary).hasMatch(), "missing shell-based surface fixture");
    emptyBoundary.replace(surfaceBoundary, "SHELL_BASED_SURFACE_MODEL('',())");
    rejectFixture(writeBytes("empty-surface-boundary.step", emptyBoundary.toLatin1()), closed, "STEP surface model");
    const QRegularExpression representation(
        R"(#(\d+)\s*=\s*SHAPE_REPRESENTATION\('',\((#\d+),(#\d+,#\d+),(#\d+)\),(#\d+)\);)");
    const auto representationMatch = representation.match(mixedText);
    require(representationMatch.hasMatch(), "mixed fixture changed representation layout");
    const auto rootRep = "#" + representationMatch.captured(1);
    const auto axis = representationMatch.captured(2);
    const auto solidItems = representationMatch.captured(3);
    const auto surfaceItem = representationMatch.captured(4);
    const auto context = representationMatch.captured(5);
    auto hybrid = mixedText;
    hybrid.replace(representationMatch.capturedStart(), representationMatch.capturedLength(), rootRep +
        "=SHAPE_REPRESENTATION('',(" + axis + ")," + context + ");");
    hybrid.insert(hybrid.lastIndexOf("ENDSEC;"),
        "#900101=ADVANCED_BREP_SHAPE_REPRESENTATION('',(" + solidItems + ")," + context + ");\n"
        "#900102=MANIFOLD_SURFACE_SHAPE_REPRESENTATION('',(" + surfaceItem + ")," + context + ");\n"
        "#900103=SHAPE_REPRESENTATION_RELATIONSHIP('',''," + rootRep + ",#900101);\n"
        "#900104=SHAPE_REPRESENTATION_RELATIONSHIP('',''," + rootRep + ",#900102);\n");
    const auto hybridPath = writeBytes("related-representations.step", hybrid.toLatin1());
    rejectFixture(hybridPath, {}, "surface geometry outside solids");
    const auto linked = instance(importFile(hybridPath, false, false, closed));
    const auto linkedCad = verifyBinding(linked);
    require(linkedCad->occurrences->size() == 1 && linkedCad->definitions->front().points.size() == 16 &&
        checkClosedMesh(linked->parts().front(), {0, 55, -8, 30, 0, 8}, 1e-6) == 24,
        "related representations did not retain one source product and one closed mesh");
    undoImport();

    auto mixedUnits = hybrid;
    const auto secondSolid = solidItems.section(',', 1);
    mixedUnits.replace("#900101=ADVANCED_BREP_SHAPE_REPRESENTATION('',(" + solidItems + ")," + context + ");",
                       "#900101=ADVANCED_BREP_SHAPE_REPRESENTATION('',(" + solidItems.section(',', 0, 0) +
                           ")," + context + ");");
    mixedUnits.insert(mixedUnits.lastIndexOf("ENDSEC;"),
        "#900105=ADVANCED_BREP_SHAPE_REPRESENTATION('',(" + secondSolid + "),#900107);\n"
        "#900106=SHAPE_REPRESENTATION_RELATIONSHIP('',''," + rootRep + ",#900105);\n"
        "#900107=(GEOMETRIC_REPRESENTATION_CONTEXT(3) GLOBAL_UNIT_ASSIGNED_CONTEXT((#900108,#900109,#900110))"
        "REPRESENTATION_CONTEXT('inch','3D'));\n"
        "#900108=(CONVERSION_BASED_UNIT('INCH',#900111)LENGTH_UNIT()NAMED_UNIT(#900112));\n"
        "#900109=(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.));\n"
        "#900110=(NAMED_UNIT(*)SI_UNIT($,.STERADIAN.)SOLID_ANGLE_UNIT());\n"
        "#900111=LENGTH_MEASURE_WITH_UNIT(LENGTH_MEASURE(25.4),#900113);\n"
        "#900112=DIMENSIONAL_EXPONENTS(1.,0.,0.,0.,0.,0.,0.);\n"
        "#900113=(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.));\n"
        "#900114=REPRESENTATION('unrelated',(),#900115);\n"
        "#900115=(GEOMETRIC_REPRESENTATION_CONTEXT(3) GLOBAL_UNIT_ASSIGNED_CONTEXT((#900109,#900110))"
        "REPRESENTATION_CONTEXT('unused','3D'));\n");
    const auto differentUnits = instance(importFile(writeBytes("mixed-units.step", mixedUnits.toLatin1()),
        false, false, closed));
    require(verifyBinding(differentUnits)->definitions->front().points.size() == 16 &&
        checkClosedMesh(differentUnits->parts().front(), {0, 1397, -203.2, 30, 0, 203.2}, 2e-5) == 24,
        "related millimetre and inch solids did not retain their own dimensions and source points");
    undoImport();

    auto incompleteSolid = mixedText;
    const QRegularExpression closedShell(R"(CLOSED_SHELL\('',\((#\d+,))");
    const auto removedFace = closedShell.match(mixedText);
    require(removedFace.hasMatch(), "could not find a face to remove from the declared closed shell");
    incompleteSolid.remove(removedFace.capturedStart(1), removedFace.capturedLength(1));
    rejectFixture(writeBytes("missing-solid-face.step", incompleteSolid.toLatin1()), closed, "STEP");

    const auto multiRoot = output.filePath("mixed-roots.step");
    STEPControl_Writer writer;
    require(writer.Transfer(first, STEPControl_AsIs) == IFSelect_RetDone &&
        writer.Transfer(surface, STEPControl_AsIs) == IFSelect_RetDone &&
        writer.Write(multiRoot.toUtf8().constData()) == IFSelect_RetDone, "mixed root fixture STEP write failed");
    const auto roots = instance(importFile(multiRoot, false, false, closed));
    const auto rootCad = CadAssemblyDB::forObject(roots->object()->getDBInstanceID())->read();
    require(roots->parts().size() == 1 && rootCad->definitions->size() == 1 &&
        rootCad->occurrences->size() == 2 && rootCad->occurrences->back().sourceRoot > 0,
        "surface-only root left a published CAD leaf or displaced the solid");
    undoImport();

    const auto assemblyPath = output.filePath("mixed-assembly.step");
    STEPControl_Writer assemblyWriter;
    StepData_ConfParameters parameters;
    parameters.InitFromStatic();
    parameters.WriteAssembly = StepData_ConfParameters::WriteMode_Assembly_On;
    require(assemblyWriter.Transfer(mixed, STEPControl_AsIs, parameters) == IFSelect_RetDone &&
        assemblyWriter.Write(assemblyPath.toUtf8().constData()) == IFSelect_RetDone, "mixed assembly fixture STEP write failed");
    const auto assembly = instance(importFile(assemblyPath, false, false, closed));
    const auto assemblyCad = CadAssemblyDB::forObject(assembly->object()->getDBInstanceID())->read();
    const auto bounds = assembly->object()->localBounds();
    require(assemblyCad->occurrences->size() == 3 && assemblyCad->definitions->size() == 3 &&
        assembly->parts().size() == 2 &&
        bounds.min.x == 0 && bounds.min.y == -8 && bounds.min.z == 0 &&
        bounds.max.x == 55 && bounds.max.y == 30 && bounds.max.z == 8 &&
        std::any_of(assemblyCad->occurrences->begin(), assemblyCad->occurrences->end(), [](const auto& occurrence) {
            return occurrence.sourceUsagePath.size() == 1 &&
                occurrence.localToParent.col(3).isApprox(Eigen::Vector4d(43, -8, 2, 1));
        }), "filtering changed assembly placement or retained the surface component");
    undoImport();

    rejectFixture(writeOptionFixture(output.filePath("surface.step"), surface), closed, "no printable closed solids");
    const auto cancelled = importFile(mixedPath, true, false, closed);
    require(!cancelled.value("success").toBool() && cancelled.value("status") == "cancelled",
        "cancelled closed-solid import published");
    requireEmpty(*doc, empty, "cancelled mixed STEP");
}
}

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
        if (arguments.size() >= 2 && arguments[1] == "--compatibility") {
            QTemporaryDir temporary;
            const QDir output(arguments.size() == 3 ? arguments[2] : temporary.path());
            require(output.exists(), "STEP fixture output directory does not exist");
            checkCompatibility(output);
            return 0;
        }
        if (arguments.size() >= 2 && arguments[1] == "--vertex-edit") {
            checkVertexEdits(arguments.value(2));
            return 0;
        }
        if (arguments.size() >= 2 && arguments[1] == "--face-edit") {
            checkFaceEdits(arguments.value(2));
            return 0;
        }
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
            checkCadEditPublication(path);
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
