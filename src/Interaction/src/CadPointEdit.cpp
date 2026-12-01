#include "CadPointEdit.hpp"
#include "CadPrismEdit.hpp"

#include <DocumentManager.hpp>
#include <ModelGraphUtil.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPartDB.hpp>
#include <PrintBedDB.hpp>
#include <ScopedTransactionContextMetadata.hpp>
#include <TransactionManager.hpp>

#include "Foundation/Log.h"
#include <BRepAdaptor_Curve.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <cmath>
#include <ViewportCoordinateSystem.hpp>
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkUnsignedCharArray.h>
#include <algorithm>
#include <stdexcept>

namespace CadPointEdit {
namespace {

auto findLeaf(const CadAssemblyDB::Version& version, const std::string& bindingKey) {
    return std::find_if(version.bindings.begin(), version.bindings.end(),
        [&](const auto& leaf) { return leaf.valid && leaf.key() == bindingKey; });
}

QString failureMessage() {
    try { throw; }
    catch (const std::exception& error) { return QString::fromUtf8(error.what()); }
    catch (...) { return QStringLiteral("Unexpected CAD publication failure."); }
}

} // namespace

std::shared_ptr<const Capture> capture(const std::shared_ptr<ModelInstanceDB>& instance,
    CadAssemblyDB::VersionPtr version, const std::string& bindingKey, int sourceVertex) {
    const auto leaf = findLeaf(*version, bindingKey);
    if (leaf == version->bindings.end()) return {};
    const auto* definition = version->definitionFor(*leaf);
    if (!definition) return {};
    // Imports and their derived working definitions keep the B-Rep and mesh
    // in part-local coordinates. Reject a different binding convention.
    if (!leaf->definitionToPart.isIdentity(1e-12)) return {};
    auto* document = DocumentManager::instance();
    const auto part = document->getDB<ModelPartDB>(leaf->partId);
    const auto geometry = part ? part->geometry() : nullptr;
    const auto mesh = geometry ? geometry->read() : ModelGeometryDB::ReadHandle{};
    if (!mesh || geometry->getDBInstanceID() != leaf->geometryId ||
        CadAssemblyDB::fingerprint(mesh) != leaf->meshFingerprint) return {};
    auto operation = CadPrismEdit::makeOperation(*definition, sourceVertex);
    if (!operation) return {};
    auto edit = std::make_shared<Capture>();
    edit->projectGeneration = document->projectGeneration();
    edit->instance = instance;
    edit->part = part;
    edit->instanceId = instance->getDBInstanceID();
    edit->partId = leaf->partId;
    edit->geometryId = leaf->geometryId;
    edit->bedId = instance->getParentPrintBedDBId();
    edit->geometryRevision = mesh.revision();
    edit->occurrenceId = leaf->occurrenceId;
    edit->bindingKey = bindingKey;
    edit->sourceVertex = sourceVertex;
    edit->version = std::move(version);
    edit->definition = definition;
    edit->operation = std::move(operation);
    edit->instanceTransform = instance->getTransformMatrix().cast<double>();
    edit->partTransform = part->getLocalTransform().getMatrix().cast<double>();
    edit->definitionToWorld = edit->instanceTransform * edit->partTransform * leaf->definitionToPart;
    if (!edit->definitionToWorld.allFinite() ||
        !edit->definitionToWorld.fullPivLu().isInvertible()) return {};
    edit->worldToDefinition = edit->definitionToWorld.inverse();
    return edit;
}

std::vector<std::array<Eigen::Vector3d, 2>> relatedEdges(
    const CadAssemblyDB::Definition& definition, const CadAssemblyDB::Point& point, double deflectionMm) {
    if (!definition.localShape || point.topologyVertex <= 0) return {};
    TopTools_IndexedMapOfShape vertices;
    TopExp::MapShapes(*definition.localShape, TopAbs_VERTEX, vertices);
    if (point.topologyVertex > vertices.Extent()) return {};

    const auto& vertex = vertices(point.topologyVertex);
    TopTools_IndexedDataMapOfShapeListOfShape neighbors;
    TopExp::MapShapesAndUniqueAncestors(*definition.localShape, TopAbs_VERTEX, TopAbs_EDGE, neighbors);
    if (!neighbors.Contains(vertex)) return {};

    std::vector<std::array<Eigen::Vector3d, 2>> segments;
    const auto append = [&](const gp_Pnt& a, const gp_Pnt& b) {
        const Eigen::Vector3d from(a.X(), a.Y(), a.Z()), to(b.X(), b.Y(), b.Z());
        if (from.allFinite() && to.allFinite() && from != to) segments.push_back({from, to});
    };
    for (const auto& shape : neighbors.FindFromKey(vertex)) {
        try {
            const auto edge = TopoDS::Edge(shape);
            if (BRep_Tool::Degenerated(edge)) continue;
            const BRepAdaptor_Curve curve(edge);
            if (!std::isfinite(curve.FirstParameter()) || !std::isfinite(curve.LastParameter())) continue;
            if (curve.GetType() == GeomAbs_Line) {
                append(curve.Value(curve.FirstParameter()), curve.Value(curve.LastParameter()));
                continue;
            }
            const GCPnts_QuasiUniformDeflection sampled(curve, deflectionMm);
            if (sampled.IsDone())
                for (int i = 2; i <= sampled.NbPoints(); ++i)
                    append(sampled.Value(i - 1), sampled.Value(i));
        } catch (const Standard_Failure&) {
            // An edge without a usable curve contributes no display geometry.
        }
    }
    return segments;
}

vtkSmartPointer<vtkPolyData> previewGeometry(
    const Preview& preview, const CadAssemblyDB::Matrix& toWorld,
    const ViewportProjectionSnapshot& projection, const std::optional<Eigen::Vector3d>& marker,
    double markerRadius) {
    if (!projection.isValid()) return {};
    using Color = std::array<unsigned char, 4>;
    constexpr Color edgeColor{0, 120, 212, 248};
    constexpr Color invalidColor{196, 43, 28, 248};
    constexpr Color wallColor{20, 148, 247, 132};
    constexpr Color ringColor{255, 255, 255, 252};
    constexpr float depthBias = 6.e-7f;
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    vtkNew<vtkCellArray> polygons;
    vtkNew<vtkUnsignedCharArray> colors;
    colors->SetNumberOfComponents(4);

    const auto worldPoint = [&](const Eigen::Vector3d& local) {
        const Eigen::Vector3d world = (toWorld * local.homogeneous()).head<3>();
        return Vector3(float(world.x()), float(world.y()), float(world.z()));
    };
    const auto pointOnScreen = [&](const Eigen::Vector3d& local) -> std::optional<Vector3> {
        const auto world = worldPoint(local);
        if (projection.clipFromWorld(world).w <= 0) return std::nullopt;
        const auto screen = projection.screenFromWorld(world);
        if (!(std::isfinite(screen.x) && std::isfinite(screen.y) &&
              screen.z >= 0 && screen.z <= 1)) return std::nullopt;
        return screen;
    };
    const auto insertAtPixel = [&](const QPointF& position, float depth) {
        const auto world = projection.worldFromScreen(position, std::max(0.f, depth));
        return points->InsertNextPoint(world.x, world.y, world.z);
    };
    const auto triangle = [&](vtkIdType a, vtkIdType b, vtkIdType c, const Color& color) {
        const vtkIdType ids[]{a, b, c};
        polygons->InsertNextCell(3, ids);
        colors->InsertNextTypedTuple(color.data());
    };

    if (const auto& surface = preview.surface) {
        for (vtkIdType i = 0; i < surface->GetNumberOfPoints(); ++i) {
            Eigen::Vector3d local;
            surface->GetPoint(i, local.data());
            const auto world = worldPoint(local);
            points->InsertNextPoint(world.x, world.y, world.z);
        }
        // The edit preview supplies planar convex faces, so a triangle fan preserves each face.
        for (vtkIdType i = 0; i < surface->GetNumberOfPolys(); ++i) {
            vtkIdType count{};
            const vtkIdType* ids{};
            surface->GetPolys()->GetCellAtId(i, count, ids);
            for (vtkIdType j = 2; j < count; ++j) triangle(ids[0], ids[j - 1], ids[j], wallColor);
        }
    }

    const auto color = preview.valid ? edgeColor : invalidColor;
    // Both backends consume the same triangles. Offset across the projected edge and
    // back-project at each endpoint to keep a two-logical-pixel stroke at any zoom.
    for (const auto& edge : preview.outline) {
        const auto a = pointOnScreen(edge[0]), b = pointOnScreen(edge[1]);
        if (!a || !b) continue;
        const QPointF start(a->x, a->y), end(b->x, b->y);
        const auto delta = end - start;
        const auto length = std::hypot(delta.x(), delta.y());
        if (length < 0.01) continue;
        const QPointF halfWidth(-delta.y() / length, delta.x() / length);
        const auto a0 = insertAtPixel(start - halfWidth, a->z - depthBias);
        const auto a1 = insertAtPixel(start + halfWidth, a->z - depthBias);
        const auto b0 = insertAtPixel(end - halfWidth, b->z - depthBias);
        const auto b1 = insertAtPixel(end + halfWidth, b->z - depthBias);
        triangle(a0, a1, b0, color);
        triangle(b0, a1, b1, color);
    }

    if (auto screen = marker ? pointOnScreen(*marker) : std::nullopt) {
        const QPointF center(screen->x, screen->y);
        const auto disk = [&](double radius, float depth, const Color& fill) {
            constexpr int segments = 16;
            constexpr double step = 6.283185307179586 / segments;
            const auto middle = insertAtPixel(center, depth);
            const auto first = points->GetNumberOfPoints();
            for (int i = 0; i < segments; ++i) {
                const auto angle = i * step;
                insertAtPixel(center + QPointF(radius * std::cos(angle), radius * std::sin(angle)), depth);
            }
            for (int i = 0; i < segments; ++i)
                triangle(middle, first + (i + 1) % segments, first + i, fill);
        };
        disk(markerRadius, screen->z - 2 * depthBias, ringColor);
        disk(markerRadius - 2., screen->z - 3 * depthBias, color);
    }

    if (!polygons->GetNumberOfCells()) return {};
    auto geometry = vtkSmartPointer<vtkPolyData>::New();
    geometry->SetPoints(points);
    geometry->SetPolys(polygons);
    geometry->GetCellData()->SetScalars(colors);
    return geometry;
}

bool stillCurrent(const Capture& edit) {
    auto* document = DocumentManager::instance();
    if (document->projectGeneration() != edit.projectGeneration) return false;
    const auto instance = document->getDB<ModelInstanceDB>(edit.instanceId);
    if (!instance || instance != edit.instance.lock() || !instance->isVisible() ||
        instance->getParentPrintBedDBId() != edit.bedId ||
        instance->getTransformMatrix().cast<double>() != edit.instanceTransform) return false;
    const auto object = instance->object();
    const auto cad = object ? CadAssemblyDB::forObject(object->getDBInstanceID()) : nullptr;
    if (!cad || cad->read() != edit.version) return false;
    const auto part = document->getDB<ModelPartDB>(edit.partId);
    const auto geometry = part ? part->geometry() : nullptr;
    return part && part == edit.part.lock() &&
        document->getOwner(edit.partId) == object->getDBInstanceID() &&
        geometry && geometry->getDBInstanceID() == edit.geometryId &&
        geometry->read().revision() == edit.geometryRevision &&
        part->getLocalTransform().getMatrix().cast<double>() == edit.partTransform;
}

Values valuesFromWorld(const Capture& edit, const Vector3& world) {
    const Eigen::Vector4d local = edit.worldToDefinition * Eigen::Vector4d(world.x, world.y, world.z, 1.);
    if (!local.allFinite()) return {};
    return edit.operation->fromLocalPosition(local.head<3>());
}

Values initialValues(const Operation& operation) {
    Values values;
    for (const auto& field : operation.fields()) values.insert(field.id, field.value);
    return values;
}

bool publish(const Capture& edit, Result result, QString& error) {
    if (!result.definition || !result.mesh) {
        error = result.error.isEmpty() ? QStringLiteral("No valid CAD edit was prepared.") : result.error;
        return false;
    }
    if (!stillCurrent(edit)) {
        error = QStringLiteral("The CAD model changed during the edit.");
        return false;
    }

    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    std::unique_ptr<DocumentManager::ImportPublication> publication;
    const auto before = history.getUndoTransactionSummary().id;
    const auto workingId = result.definition->workingDefinitionId.toString(QUuid::WithoutBraces);
    QByteArray editedMeshFingerprint;
    bool committed = false;
    try {
        publication = std::make_unique<DocumentManager::ImportPublication>(*document);
        if (!stillCurrent(edit)) throw std::runtime_error("The CAD model changed during the edit.");
        const ScopedTransactionContextMetadata scope("edit.cadPoint", {});
        history.beginTransaction("Move CAD control point");
        if (!history.isInTransaction()) throw std::runtime_error("Cannot start the CAD edit transaction.");
        const auto unique = ModelGraphUtil::ensureUniqueObjectForInstance(edit.instanceId);
        const auto partId = unique.mapPart(edit.partId);
        const auto cad = unique ? CadAssemblyDB::forObject(unique.objectId) : nullptr;
        const auto version = cad ? cad->read() : nullptr;
        if (!version || !partId.isValid())
            throw std::runtime_error(unique.error.empty() ? "Cannot isolate the edited CAD instance." : unique.error);

        const auto leaf = findLeaf(*version, edit.bindingKey);
        if (leaf == version->bindings.end() || leaf->partId != partId)
            throw std::runtime_error("Cannot resolve the target CAD leaf after isolation.");
        auto updated = std::make_shared<CadAssemblyDB::Version>(*version);
        auto& binding = updated->bindings[std::distance(version->bindings.begin(), leaf)];
        std::string meshError;
        if (!ModelGraphUtil::replacePartGeometry(partId, result.mesh, &meshError))
            throw std::runtime_error(meshError);
        const auto part = document->getDB<ModelPartDB>(partId);
        const auto geometry = part ? part->geometry() : nullptr;
        if (!geometry) throw std::runtime_error("The edited CAD part lost its mesh.");
        binding.geometryId = geometry->getDBInstanceID();
        binding.meshFingerprint = CadAssemblyDB::fingerprint(geometry->read());
        if (binding.meshFingerprint.isEmpty()) throw std::runtime_error("Cannot fingerprint the edited CAD mesh.");
        editedMeshFingerprint = binding.meshFingerprint;
        binding.workingDefinition = std::move(result.definition);
        cad->publish(std::move(updated));
        publication->drainNotifications();
        if (!publication->observerError().empty())
            throw std::runtime_error(publication->observerError());
        history.commitTransaction();
        committed = true;
    } catch (...) {
        error = failureMessage();
        if (publication) {
            committed = history.getUndoTransactionSummary().id != before;
            if (committed) {
                history.commitTransaction();
                try {
                    publication->refreshHistoryState();
                } catch (...) {
                    error += QStringLiteral("\n") + failureMessage();
                }
            } else {
                try {
                    history.rollbackTransaction();
                    publication->compensateRegistration();
                    publication->drainNotifications();
                    if (!publication->matchesBefore() || !stillCurrent(edit))
                        throw std::runtime_error("CAD rollback did not restore the captured data.");
                } catch (...) {
                    publication->requireRecovery();
                    error = QStringLiteral("CAD edit recovery failed. Reopen the application before editing again.");
                }
            }
        }
    }
    if (committed) {
        try {
            publication->drainNotifications();
        } catch (...) {
            publication->requireRecovery();
            error += QStringLiteral("\n") + failureMessage();
        }
        if (!error.isEmpty()) LOG_WARN("CAD edit committed with a publication warning: {}", error.toStdString());
        LOG_INFO("CAD control point committed instance={} occurrence={} sourceProduct={} sourceVertex={} workingDefinition={} meshSha256={}",
            edit.instanceId.getValue(), edit.occurrenceId, edit.definition->productDefinition,
            edit.sourceVertex, workingId.toStdString(), editedMeshFingerprint.toHex().toStdString());
    }
    return committed;
}

} // namespace CadPointEdit
