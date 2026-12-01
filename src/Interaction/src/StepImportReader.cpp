#include "StepImportReader.hpp"
#include <Foundation/Log.h>

#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepLib.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <Interface_Check.hxx>
#include <Interface_EntityIterator.hxx>
#include <Interface_Graph.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPConstruct_ExternRefs.hxx>
#include <STEPConstruct_Tool.hxx>
#include <STEPConstruct_UnitContext.hxx>
#include <Standard_Failure.hxx>
#include <StepBasic_ProductDefinition.hxx>
#include <StepData_Factors.hxx>
#include <StepData_StepModel.hxx>
#include <StepGeom_CartesianPoint.hxx>
#include <StepGeom_GeomRepContextAndGlobUnitAssCtxAndGlobUncertaintyAssCtx.hxx>
#include <StepGeom_GeometricRepresentationContextAndGlobalUnitAssignedContext.hxx>
#include <StepRepr_GlobalUnitAssignedContext.hxx>
#include <StepRepr_NextAssemblyUsageOccurrence.hxx>
#include <StepRepr_ProductDefinitionShape.hxx>
#include <StepRepr_ShapeRepresentationRelationship.hxx>
#include <StepShape_ManifoldSolidBrep.hxx>
#include <StepShape_ShapeDefinitionRepresentation.hxx>
#include <StepShape_ShapeRepresentation.hxx>
#include <StepShape_VertexPoint.hxx>
#include <TColStd_SequenceOfAsciiString.hxx>
#include <TDF_LabelSequence.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Solid.hxx>
#include <TransferBRep.hxx>
#include <Transfer_TransientProcess.hxx>
#include <UnitsMethods_LengthUnit.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <XSControl_TransferReader.hxx>
#include <XSControl_WorkSession.hxx>

#include <QCryptographicHash>
#include <QFile>
#include <vtkCellArray.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

#include "SliceVertexWelder.hpp"

#include <algorithm>
#include <limits>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace StepImport {
namespace {
using Matrix = CadAssemblyDB::Matrix;
using Entity = Handle(Standard_Transient);
using Product = Handle(StepBasic_ProductDefinition);
using Usage = Handle(StepRepr_NextAssemblyUsageOccurrence);
using Representation = Handle(StepRepr_Representation);

[[noreturn]] void reject(const std::string& message, int entity = 0) {
    throw std::runtime_error(message + (entity ? " (STEP #" + std::to_string(entity) + ")" : ""));
}

class Progress final : public Message_ProgressIndicator {
public:
    explicit Progress(const std::atomic_bool& cancelled) : m_cancelled(cancelled) {}
    bool isCancelled() const { return m_cancelled.load(); }
private:
    Standard_Boolean UserBreak() override { return isCancelled(); }
    void Show(const Message_ProgressScope&, const Standard_Boolean) override {}
    const std::atomic_bool& m_cancelled;
};

struct SourceProduct {
    Product entity;
    std::vector<Representation> representations;
    std::vector<Usage> components;
    TDF_Label label;
    TopoDS_Shape localShape;
    TopLoc_Location definitionLocation;
    std::vector<vtkSmartPointer<vtkPolyData>> meshes;
};

Matrix matrix(const TopLoc_Location& located) {
    const auto& transform = located.Transformation();
    Matrix result = Matrix::Identity();
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 4; ++column)
            result(row, column) = transform.Value(row + 1, column + 1);
    if (!result.allFinite()) reject("Non-finite STEP placement");
    return result;
}

std::string name(const TDF_Label& label, const std::string& fallback) {
    Handle(TDataStd_Name) value;
    if (label.FindAttribute(TDataStd_Name::GetID(), value)) {
        const auto& input = value->Get();
        if (input.Length())
            return QString::fromUtf16(reinterpret_cast<const char16_t*>(input.ToExtString()),
                input.Length()).toStdString();
    }
    return fallback;
}

std::array<double, 6> bounds(const TopoDS_Shape& shape) {
    Bnd_Box box;
    BRepBndLib::AddOptimal(shape, box, false, false);
    if (box.IsVoid() || box.IsOpen()) reject("STEP shape has no finite bounds");
    std::array<double, 6> value;
    box.Get(value[0], value[1], value[2], value[3], value[4], value[5]);
    if (std::any_of(value.begin(), value.end(), [](double coordinate) { return !std::isfinite(coordinate); }))
        reject("STEP shape has no finite bounds");
    return value;
}

void verifyBounds(const TopoDS_Shape& expected, const TopoDS_Shape& rebuilt, int id) {
    const auto first = bounds(expected);
    const auto second = bounds(rebuilt);
    for (std::size_t i = 0; i < first.size(); ++i)
        if (std::abs(first[i] - second[i]) > 1e-5)
            reject("Rebuilt STEP leaf positions differ from XDE", id);
}

double lengthFactor(const Representation& representation) {
    const auto context = representation->ContextOfItems();
    Handle(StepRepr_GlobalUnitAssignedContext) units;
    if (auto combined = Handle(StepGeom_GeomRepContextAndGlobUnitAssCtxAndGlobUncertaintyAssCtx)::DownCast(context))
        units = combined->GlobalUnitAssignedContext();
    else if (auto combined = Handle(StepGeom_GeometricRepresentationContextAndGlobalUnitAssignedContext)::DownCast(context))
        units = combined->GlobalUnitAssignedContext();
    else
        units = Handle(StepRepr_GlobalUnitAssignedContext)::DownCast(context);
    if (units.IsNull()) return 0;
    StepData_Factors factors;
    factors.SetCascadeUnit(1.0);
    STEPConstruct_UnitContext calculator;
    calculator.ComputeFactors(units, factors);
    return calculator.LengthDone() ? calculator.LengthFactor() : 0;
}

void requireSolidFaces(const TopoDS_Shape& shape, int entity) {
    if (TopExp_Explorer(shape, TopAbs_FACE, TopAbs_SOLID).More())
        reject("STEP mesh contains faces outside a solid", entity);
}

vtkSmartPointer<vtkPolyData> triangulate(const TopoDS_Shape& shape,
                                        const Handle(Progress)& progress, int entity,
                                        const CadAssemblyDB::MeshSettings& settings) {
    requireSolidFaces(shape, entity);
    // Orient shallow copies for meshing. The source solid and its control
    // point associations keep the orientation and topology from STEP.
    BRep_Builder builder;
    TopoDS_Compound oriented;
    builder.MakeCompound(oriented);
    std::size_t reorientedSolids = 0;
    bool hasSolid = false;
    for (TopExp_Explorer it(shape, TopAbs_SOLID); it.More(); it.Next()) {
        auto solid = TopoDS::Solid(it.Current());
        if (!BRepLib::OrientClosedSolid(solid))
            reject("Cannot determine the inside of a STEP solid", entity);
        if (solid.Orientation() != it.Current().Orientation()) ++reorientedSolids;
        builder.Add(oriented, solid);
        hasSolid = true;
    }
    if (!hasSolid) reject("STEP mesh has no solid", entity);

    const TopoDS_Shape& meshShape = reorientedSolids ? oriented : shape;
    BRepMesh_IncrementalMesh mesher;
    mesher.SetShape(meshShape);
    mesher.ChangeParameters().Deflection = settings.linearDeflectionMm;
    mesher.ChangeParameters().Angle = settings.angularDeflectionRad;
    mesher.Perform(progress->Start());
    if (progress->isCancelled()) reject("STEP import cancelled");
    if (!mesher.IsDone()) reject("STEP meshing failed", entity);

    GPlatform::SliceVertexWelder welder(0);
    struct WeldedPosition {
        std::array<double, 3> point;
        bool exactlyCoincident = true;
    };
    std::vector<WeldedPosition> weldedPositions;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::pair<int, int>> edgeUses;
    vtkNew<vtkCellArray> cells;
    for (TopExp_Explorer it(meshShape, TopAbs_FACE); it.More(); it.Next()) {
        if (progress->isCancelled()) reject("STEP import cancelled");
        const auto face = TopoDS::Face(it.Current());
        TopLoc_Location location;
        const auto& mesh = BRep_Tool::Triangulation(face, location);
        if (mesh.IsNull() || !mesh->NbTriangles()) reject("A STEP face has no mesh", entity);
        std::vector<std::uint32_t> indices(static_cast<std::size_t>(mesh->NbNodes()) + 1);
        std::vector<Eigen::Vector3d> coordinates(indices.size());
        for (int index = 1; index <= mesh->NbNodes(); ++index) {
            const auto p = mesh->Node(index).Transformed(location.Transformation());
            const libslicer::SliceVertex vertex{
                static_cast<float>(p.X()), static_cast<float>(p.Y()), static_cast<float>(p.Z())};
            if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.z))
                reject("STEP mesh contains a non-finite vertex", entity);
            coordinates[index] = Eigen::Vector3d(vertex.x, vertex.y, vertex.z);
            const auto id = welder.indexFor(vertex);
            indices[index] = id;
            const std::array<double, 3> original{p.X(), p.Y(), p.Z()};
            if (id == weldedPositions.size())
                weldedPositions.push_back({original});
            else if (weldedPositions[id].point != original)
                weldedPositions[id].exactlyCoincident = false;
        }
        const auto firstCell = cells->GetNumberOfCells();
        for (int index = 1; index <= mesh->NbTriangles(); ++index) {
            int a, b, c;
            mesh->Triangle(index).Get(a, b, c);
            if (face.Orientation() == TopAbs_REVERSED) std::swap(b, c);
            const std::uint32_t tri[] = {indices[a], indices[b], indices[c]};
            // A STEP surface can have a singularity such as a sphere pole.
            // The parameter-space triangulation can repeat a 3D vertex there.
            bool collapsed = false;
            const int nodes[] = {a, b, c};
            for (int corner = 0; corner < 3; ++corner) {
                const auto next = (corner + 1) % 3;
                if (tri[corner] != tri[next]) continue;
                if (mesh->Node(nodes[corner]).Distance(mesh->Node(nodes[next])) > Precision::Confusion())
                    reject("A STEP edge collapsed during conversion to printable coordinates", entity);
                collapsed = true;
            }
            if (collapsed) continue;
            if ((coordinates[b] - coordinates[a]).cross(coordinates[c] - coordinates[a]).squaredNorm() == 0.0)
                reject("STEP mesh contains a degenerate triangle after slicing weld", entity);
            const vtkIdType vtkIds[] = {tri[0], tri[1], tri[2]};
            cells->InsertNextCell(3, vtkIds);
            for (int corner = 0; corner < 3; ++corner) {
                const auto start = tri[corner], end = tri[(corner + 1) % 3];
                auto& [count, direction] = edgeUses[std::minmax(start, end)];
                ++count;
                direction += start < end ? 1 : -1;
            }
        }
        if (cells->GetNumberOfCells() == firstCell)
            reject("A STEP face collapsed during slicing weld", entity);
    }
    if (!cells->GetNumberOfCells()) reject("STEP solid has no triangles", entity);
    std::size_t coincidentEdges = 0;
    for (const auto& [edge, uses] : edgeUses) {
        const auto [count, direction] = uses;
        if (direction != 0)
            reject("STEP mesh has an unpaired oriented edge after slicing weld", entity);
        if (count == 2) continue;
        // The slicer's its_face_edge_ids pairs opposite uses even when two
        // B-Rep edges occupy the same segment. A float-only coincidence may
        // erase a real gap, so require coincidence before conversion too.
        if (!weldedPositions[edge.first].exactlyCoincident ||
            !weldedPositions[edge.second].exactlyCoincident)
            reject("STEP mesh edges coincide only after conversion to printable coordinates", entity);
        ++coincidentEdges;
    }
    if (coincidentEdges || reorientedSolids) {
        if (!BRepCheck_Analyzer(meshShape).IsValid())
            reject("STEP compatibility requires a valid closed B-Rep", entity);
        if (progress->isCancelled()) reject("STEP import cancelled");
        LOG_INFO("STEP #{} mesh: {} triangles, {} coincident edges with paired directions, {} reoriented solids",
                 entity, cells->GetNumberOfCells(), coincidentEdges, reorientedSolids);
    }
    const auto vertices = welder.takeVertices();
    vtkNew<vtkPoints> points;
    points->SetDataTypeToFloat();
    points->SetNumberOfPoints(static_cast<vtkIdType>(vertices.size()));
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto& v = vertices[i];
        points->SetPoint(static_cast<vtkIdType>(i), v.x, v.y, v.z);
    }
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetPolys(cells);
    return data;
}

class Reader {
public:
    Reader(const std::atomic_bool& cancelled, const CadAssemblyDB::MeshSettings& settings)
        : m_cancelled(cancelled), m_progress(new Progress(cancelled)),
          m_session(new XSControl_WorkSession), m_reader(m_session) {
        m_result.cad.meshSettings = settings;
        if (!m_session->SelectNorm("STEP")) reject("Open CASCADE STEP protocol is unavailable");
        m_reader.SetColorMode(false);
        m_reader.SetLayerMode(false);
        m_reader.SetPropsMode(false);
        m_reader.SetGDTMode(false);
        m_reader.SetMatMode(false);
        m_reader.SetViewMode(false);
    }
    Prepared prepare(const QString& path);

private:
    int id(const Entity& entity) const { return entity.IsNull() ? 0 : m_model->IdentLabel(entity); }
    void checkCancelled() const { if (m_cancelled.load()) reject("STEP import cancelled"); }
    TopoDS_Shape transferred(const Entity& entity) const {
        return TransferBRep::ShapeResult(m_transfer->Find(entity));
    }
    void readSourceGraph();
    void verifyDefinition(SourceProduct& product, const TDF_Label& label);
    void bindSourceGeometry(const SourceProduct& product, CadAssemblyDB::Definition& definition);
    void visit(int productId, const TDF_Label& occurrence, const std::optional<std::string>& parent,
               int root, std::vector<int> path, std::set<int>& ancestors,
               const TopLoc_Location& parentLocation, TopoDS_Compound& rebuilt);

    const std::atomic_bool& m_cancelled;
    Handle(Progress) m_progress;
    Handle(XSControl_WorkSession) m_session;
    STEPCAFControl_Reader m_reader;
    Handle(StepData_StepModel) m_model;
    Handle(Transfer_TransientProcess) m_transfer;
    Handle(XCAFDoc_ShapeTool) m_shapes;
    std::map<int, SourceProduct> m_products;
    std::map<int, CadAssemblyDB::Definition> m_definitions;
    std::vector<CadAssemblyDB::Occurrence> m_occurrences;
    Prepared m_result;
};

void Reader::readSourceGraph() {
    for (int i = 1; i <= m_model->NbEntities(); ++i) {
        checkCancelled();
        const auto entity = m_model->Value(i);
        if (m_model->Check(i, true)->NbFails())
            reject("Unresolved or invalid STEP entity", id(entity));
        if (const auto product = Product::DownCast(entity))
            m_products[id(product)].entity = product;
    }
    for (int i = 1; i <= m_model->NbEntities(); ++i) {
        checkCancelled();
        const auto entity = m_model->Value(i);
        if (const auto edge = Usage::DownCast(entity)) {
            const int owner = id(edge->RelatingProductDefinition());
            const int child = id(edge->RelatedProductDefinition());
            if (!m_products.count(owner) || !m_products.count(child))
                reject("Unresolved STEP assembly component", id(edge));
            m_products.at(owner).components.push_back(edge);
        } else if (const auto relation = Handle(StepShape_ShapeDefinitionRepresentation)::DownCast(entity)) {
            const auto productShape = Handle(StepRepr_ProductDefinitionShape)::DownCast(relation->Definition().PropertyDefinition());
            if (productShape.IsNull()) continue;
            const auto product = productShape->Definition().ProductDefinition();
            if (product.IsNull()) continue;
            const auto representation = relation->UsedRepresentation();
            if (!m_products.count(id(product)) || representation.IsNull() || !id(representation))
                reject("Unresolved STEP definition representation", id(relation));
            m_products.at(id(product)).representations.push_back(representation);
        }
    }
}

void Reader::verifyDefinition(SourceProduct& product, const TDF_Label& label) {
    const int entityId = id(product.entity);
    if (!product.label.IsNull()) {
        if (product.label != label) reject("STEP definition maps to multiple XDE labels", entityId);
        return;
    }
    const TopoDS_Shape definitionShape = XCAFDoc_ShapeTool::GetShape(label);
    const auto pdShape = transferred(product.entity);
    if (definitionShape.IsNull() || pdShape.IsNull())
        reject("XDE definition has no matching STEP product binder", entityId);
    const auto normalized = pdShape.Located(TopLoc_Location());
    const auto& labels = m_reader.GetShapeLabelMap();
    const bool mapped = (labels.IsBound(pdShape) && labels.Find(pdShape) == label) ||
        (labels.IsBound(normalized) && labels.Find(normalized) == label);
    // XDE rebuilds assembly compounds from component labels. Its assembly
    // TShape is therefore different from the original STEP transfer binder.
    if (!mapped && (!product.components.empty() || !pdShape.IsPartner(definitionShape)))
        reject("XDE definition has no matching STEP product label", entityId);
    if (product.representations.empty())
        reject("STEP product has no source representation", entityId);
    if (XCAFDoc_ShapeTool::IsAssembly(label) != !product.components.empty())
        reject("STEP and XDE disagree on assembly structure", entityId);
    product.label = label;
    product.definitionLocation = definitionShape.Location();
    product.localShape = definitionShape.Located(TopLoc_Location());
}

void Reader::bindSourceGeometry(const SourceProduct& product, CadAssemblyDB::Definition& definition) {
    TopTools_IndexedMapOfShape vertices, solids;
    TopExp::MapShapes(product.localShape, TopAbs_VERTEX, vertices);
    TopExp::MapShapes(product.localShape, TopAbs_SOLID, solids);
    if (solids.IsEmpty()) reject("STEP leaf has no printable solid", id(product.entity));
    std::map<int, std::set<int>> matchedSolids;
    using Points = std::map<int, CadAssemblyDB::Point>;
    Points points;
    std::vector<Points> splitPoints(definition.solids.size());
    struct SolidVertex { std::size_t solid; int vertex; };
    std::vector<std::vector<SolidVertex>> solidVertices;
    if (!definition.solids.empty()) {
        solidVertices.resize(vertices.Extent() + 1);
        for (std::size_t index = 0; index < definition.solids.size(); ++index) {
            TopTools_IndexedMapOfShape localVertices;
            TopExp::MapShapes(*definition.solids[index].localShape, TopAbs_VERTEX, localVertices);
            for (int vertex = 1; vertex <= localVertices.Extent(); ++vertex) {
                const int parentVertex = vertices.FindIndex(localVertices(vertex));
                if (!parentVertex) reject("STEP solid vertex is absent from its source definition", id(product.entity));
                solidVertices[parentVertex].push_back({index, vertex});
            }
        }
    }
    const auto addPoint = [](Points& target, int entityId, const gp_Pnt& p, int position) {
        const auto [item, inserted] = target.emplace(entityId,
            CadAssemblyDB::Point{entityId, {p.X(), p.Y(), p.Z()}, position});
        if (!inserted && item->second.topologyVertex != position)
            item->second.topologyVertex = 0;
    };
    std::set<int> seenRepresentations;
    auto representations = product.representations;
    const auto& graph = m_session->Graph();
    for (std::size_t index = 0; index < representations.size(); ++index) {
        auto representation = representations[index];
        if (!seenRepresentations.insert(id(representation)).second) continue;
        const double scale = lengthFactor(representation);
        // A plain shape representation relationship can carry the leaf's
        // geometry in a separate representation. Placement relationships are
        // distinct subtypes and must not cross into another product's items.
        for (auto relatives = graph.Sharings(representation); relatives.More(); relatives.Next()) {
            const auto entity = relatives.Value();
            if (entity->DynamicType() != STANDARD_TYPE(StepRepr_ShapeRepresentationRelationship))
                continue;
            const auto relation = Handle(StepRepr_ShapeRepresentationRelationship)::DownCast(entity);
            auto related = relation->Rep1() == representation ? relation->Rep2() : relation->Rep1();
            if (related.IsNull()) reject("Unresolved related STEP representation", id(relation));
            if (!related->IsKind(STANDARD_TYPE(StepShape_ShapeRepresentation))) continue;
            if (transferred(relation).IsNull()) reject("Incomplete STEP representation transfer", id(relation));
            representations.push_back(related);
        }
        std::vector<Entity> pending;
        for (int item = 1; item <= representation->NbItems(); ++item) {
            const auto source = representation->ItemsValue(item);
            if (source.IsNull()) reject("Unresolved STEP representation item", id(representation));
            if (source->IsKind(STANDARD_TYPE(StepShape_ManifoldSolidBrep))) {
                const auto result = transferred(source);
                if (result.IsNull()) reject("STEP solid did not transfer", id(source));
                for (TopExp_Explorer solidsInItem(result, TopAbs_SOLID);
                     solidsInItem.More(); solidsInItem.Next()) {
                    for (int solid = 1; solid <= solids.Extent(); ++solid)
                        if (solids(solid).IsPartner(solidsInItem.Current()))
                            matchedSolids[solid].insert(id(source));
                }
            }
            pending.push_back(source);
        }
        std::set<int> visited;
        while (!pending.empty()) {
            checkCancelled();
            auto entity = std::move(pending.back());
            pending.pop_back();
            const int entityId = id(entity);
            if (!entityId || !visited.insert(entityId).second) continue;
            if (const auto source = Handle(StepShape_VertexPoint)::DownCast(entity)) {
                const auto cartesian = Handle(StepGeom_CartesianPoint)::DownCast(source->VertexGeometry());
                if (cartesian.IsNull() || cartesian->NbCoordinates() != 3 || !(scale > 0.0)) continue;
                const gp_Pnt expected(cartesian->CoordinatesValue(1) * scale,
                                      cartesian->CoordinatesValue(2) * scale,
                                      cartesian->CoordinatesValue(3) * scale);
                if (!std::isfinite(expected.X()) || !std::isfinite(expected.Y()) ||
                    !std::isfinite(expected.Z())) continue;
                for (auto binder = m_transfer->Find(source); !binder.IsNull(); binder = binder->NextResult()) {
                    const auto found = TransferBRep::ShapeResult(binder);
                    if (found.IsNull() || found.ShapeType() != TopAbs_VERTEX) continue;
                    for (int position = 1; position <= vertices.Extent(); ++position) {
                        const auto vertex = TopoDS::Vertex(vertices(position));
                        if (!vertex.IsPartner(found)) continue;
                        const auto p = BRep_Tool::Pnt(vertex);
                        if (p.Distance(expected) <= 1e-6) {
                            addPoint(points, entityId, p, position);
                            if (!solidVertices.empty())
                                for (const auto& member : solidVertices[position])
                                    addPoint(splitPoints[member.solid], entityId, p, member.vertex);
                        }
                    }
                }
                continue;
            }
            for (auto members = graph.Shareds(entity); members.More(); members.Next())
                pending.push_back(members.Value());
        }
    }
    if (static_cast<int>(matchedSolids.size()) != solids.Extent())
        reject("XDE solid has no proven source representation", id(product.entity));
    for (const auto& entry : points) definition.points.push_back(entry.second);
    for (std::size_t i = 0; i < definition.solids.size(); ++i) {
        auto& solid = definition.solids[i];
        const auto& sourceEntities = matchedSolids.at(solids.FindIndex(*solid.localShape));
        solid.sourceSolidEntities.assign(sourceEntities.begin(), sourceEntities.end());
        for (const auto& entry : splitPoints[i]) solid.points.push_back(entry.second);
    }
}

void Reader::visit(int productId, const TDF_Label& occurrence,
                   const std::optional<std::string>& parent, int root, std::vector<int> path,
                   std::set<int>& ancestors, const TopLoc_Location& parentLocation,
                   TopoDS_Compound& rebuilt) {
    checkCancelled();
    if (!ancestors.insert(productId).second) reject("Cyclic STEP assembly", productId);
    auto& product = m_products.at(productId);
    TDF_Label definition;
    TopLoc_Location componentLocation;
    if (XCAFDoc_ShapeTool::IsReference(occurrence)) {
        if (!XCAFDoc_ShapeTool::GetReferredShape(occurrence, definition))
            reject("Unresolved XDE reference", productId);
        componentLocation = XCAFDoc_ShapeTool::GetLocation(occurrence);
    } else {
        definition = occurrence;
    }
    verifyDefinition(product, definition);
    const auto local = componentLocation * product.definitionLocation;
    const auto cumulative = parentLocation * local;
    const bool assembly = !product.components.empty();
    if (!m_definitions.count(productId)) {
        CadAssemblyDB::Definition payload;
        payload.productDefinition = productId;
        payload.name = name(definition, "STEP #" + std::to_string(productId));
        payload.assembly = assembly;
        if (!assembly) {
            const auto& settings = m_result.cad.meshSettings;
            if (settings.splitCompound && (product.localShape.ShapeType() == TopAbs_COMPOUND ||
                                           product.localShape.ShapeType() == TopAbs_COMPSOLID)) {
                requireSolidFaces(product.localShape, productId);
                for (TopExp_Explorer it(product.localShape, TopAbs_SOLID); it.More(); it.Next()) {
                    checkCancelled();
                    auto& solid = payload.solids.emplace_back();
                    solid.productDefinition = productId;
                    solid.name = payload.name + "-SOLID-" + std::to_string(payload.solids.size());
                    solid.localShape = std::make_shared<const TopoDS_Shape>(it.Current());
                }
                if (payload.solids.size() == 1) payload.solids.clear();
            }
            payload.localShape = std::make_shared<const TopoDS_Shape>(product.localShape);
            bindSourceGeometry(product, payload);
            if (payload.solids.empty())
                product.meshes.push_back(triangulate(product.localShape, m_progress, productId, settings));
            else
                for (const auto& solid : payload.solids)
                    product.meshes.push_back(triangulate(*solid.localShape, m_progress, productId, settings));
        }
        m_definitions.emplace(productId, std::move(payload));
    }

    std::string key = std::to_string(root);
    for (const int edge : path) key += "/" + std::to_string(edge);
    const auto occurrenceName = name(occurrence, m_definitions.at(productId).name);
    m_occurrences.push_back({key, parent, productId, occurrenceName, matrix(local), root, path});
    if (!assembly) {
        const auto positioned = product.localShape.Located(cumulative);
        BRep_Builder().Add(rebuilt, positioned);
        const auto placement = matrix(cumulative).cast<float>().eval();
        if (!placement.allFinite())
            reject("STEP placement exceeds printable coordinate range", productId);
        const bool split = !m_definitions.at(productId).solids.empty();
        for (std::size_t index = 0; index < product.meshes.size(); ++index) {
            checkCancelled();
            ModelGraphUtil::PartCreateInfo part;
            part.name = split ? occurrenceName + "-SOLID-" + std::to_string(index + 1) : occurrenceName;
            part.geometry = product.meshes[index];
            part.localTransform.setMatrix(placement);
            part.orderIndex = static_cast<int>(m_result.leaves.size());
            m_result.leaves.push_back({key, split ? index + 1 : 0, std::move(part)});
        }
    } else {
        TDF_LabelSequence actual;
        XCAFDoc_ShapeTool::GetComponents(definition, actual, false);
        if (actual.Length() != static_cast<int>(product.components.size()))
            reject("STEP assembly transfer lost components or contains unbound geometry", productId);
        std::vector<TDF_Label> consumed;
        std::vector<TDF_Label> components;
        for (int i = 1; i <= actual.Length(); ++i) components.push_back(actual.Value(i));
        STEPConstruct_Tool tool(m_session);
        for (const auto& edge : product.components) {
            const int childId = id(edge->RelatedProductDefinition());
            const auto expected = transferred(edge);
            const auto child = transferred(m_products.at(childId).entity);
            if (expected.IsNull() || child.IsNull() || !expected.IsPartner(child))
                reject("Missing STEP occurrence binder for its product", id(edge));
            const auto normalized = child.Located(TopLoc_Location());
            const auto& labels = m_reader.GetShapeLabelMap();
            const auto childDefinition = labels.IsBound(normalized) ? labels.Find(normalized) : TDF_Label();
            // FindInstance can return a label under a different parent when
            // identical shapes share a placement. Prove identity within this parent.
            const auto mapped = STEPCAFControl_Reader::FindInstance(edge, m_shapes, tool,
                m_reader.GetShapeLabelMap());
            TDF_Label match;
            for (const auto& label : components) {
                const auto shape = XCAFDoc_ShapeTool::GetShape(label);
                TDF_Label referred;
                if (!XCAFDoc_ShapeTool::GetReferredShape(label, referred) || shape.IsNull() ||
                    (!shape.IsPartner(expected) && (childDefinition.IsNull() || referred != childDefinition)) ||
                    !matrix(shape.Location()).isApprox(matrix(expected.Location()), 1e-10)) continue;
                if (!match.IsNull()) reject("Ambiguous STEP occurrences under the same parent", id(edge));
                match = label;
            }
            if (match.IsNull() || (std::find(components.begin(), components.end(), mapped) != components.end() && mapped != match) ||
                std::find(consumed.begin(), consumed.end(), match) != consumed.end())
                reject("STEP occurrence does not map uniquely to an XDE component", id(edge));
            consumed.push_back(match);
            auto childPath = path;
            childPath.push_back(id(edge));
            visit(childId, match, key, root, std::move(childPath),
                  ancestors, cumulative, rebuilt);
        }
    }
    ancestors.erase(productId);
}

Prepared Reader::prepare(const QString& path) {
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly)) reject("Cannot read the STEP file");
    auto source = std::make_shared<CadAssemblyDB::Source>();
    source->bytes = input.readAll();
    if (source->bytes.isEmpty() || input.error() != QFile::NoError)
        reject("Cannot read complete STEP file");
    source->sha256 = QCryptographicHash::hash(source->bytes, QCryptographicHash::Sha256).toHex();
    checkCancelled();
    std::istringstream stream(source->bytes.toStdString());
    const auto readStatus = m_reader.ReadStream("local.step", stream);
    if (readStatus != IFSelect_RetDone)
        reject("Invalid STEP file (OCCT status " + std::to_string(readStatus) + ")");
    m_model = m_reader.ChangeReader().StepModel();
    if (m_model.IsNull() || m_model->GlobalCheck()->NbFails())
        reject("Invalid STEP model");
    STEPConstruct_ExternRefs external(m_session);
    external.LoadExternRefs();
    if (external.NbExternRefs()) reject("STEP external references are unsupported");
    readSourceGraph();
    auto& step = m_reader.ChangeReader();
    TColStd_SequenceOfAsciiString lengths, angles, solidAngles;
    step.FileUnits(lengths, angles, solidAngles);
    for (int i = 1; i <= lengths.Length(); ++i)
        source->lengthUnits.push_back(QString::fromLatin1(lengths.Value(i).ToCString()));
    const int count = step.NbRootsForTransfer();
    if (!count) reject("STEP file has no transferable roots");
    std::vector<int> roots;
    for (int i = 1; i <= count; ++i) {
        const int root = id(step.RootForTransfer(i));
        if (!m_products.count(root) || std::find(roots.begin(), roots.end(), root) != roots.end())
            reject("STEP root has no unique product identity", root);
        roots.push_back(root);
    }

    Handle(TDocStd_Document) document = new TDocStd_Document("BinXCAF");
    XCAFDoc_DocumentTool::SetLengthUnit(document, 1.0, UnitsMethods_LengthUnit_Millimeter);
    if (!m_reader.Transfer(document, m_progress->Start())) reject("STEP transfer failed");
    checkCancelled();
    double unit = 0;
    if (!XCAFDoc_DocumentTool::GetLengthUnit(document, unit, UnitsMethods_LengthUnit_Millimeter) ||
        std::abs(unit - 1.0) > 1e-12 || !m_reader.ExternFiles().IsEmpty())
        reject("STEP transfer did not produce a self-contained millimetre document");
    m_transfer = m_session->TransferReader()->TransientProcess();
    for (int i = 1; i <= m_transfer->NbMapped(); ++i) {
        for (auto binder = m_transfer->MapItem(i); !binder.IsNull(); binder = binder->NextResult())
            if (binder->Check()->NbFails())
                reject("Incomplete STEP entity transfer", id(m_transfer->Mapped(i)));
    }
    m_shapes = XCAFDoc_DocumentTool::ShapeTool(document->Main());
    TDF_LabelSequence free;
    m_shapes->GetFreeShapes(free);
    if (step.NbShapes() != count || free.Length() != count)
        reject("Incomplete STEP root transfer");

    std::optional<std::string> parent;
    if (count > 1) {
        parent = "roots";
        m_occurrences.push_back({*parent, {}, 0, "STEP roots"});
    }
    std::vector<TDF_Label> matched;
    BRep_Builder builder;
    TopoDS_Compound all;
    builder.MakeCompound(all);
    for (int i = 1; i <= count; ++i) {
        const auto rootShape = step.Shape(i);
        const int root = roots[static_cast<std::size_t>(i - 1)];
        TDF_Label label;
        const auto& labels = m_reader.GetShapeLabelMap();
        const auto mapped = labels.IsBound(rootShape) ? labels.Find(rootShape) : TDF_Label();
        for (int j = 1; j <= free.Length(); ++j) {
            const auto candidate = XCAFDoc_ShapeTool::GetShape(free.Value(j));
            if (!candidate.IsNull() && (free.Value(j) == mapped || candidate.IsPartner(rootShape)) &&
                matrix(candidate.Location()).isApprox(matrix(rootShape.Location()), 1e-10)) {
                if (!label.IsNull()) reject("Ambiguous XDE root", root);
                label = free.Value(j);
            }
        }
        if (label.IsNull() || std::find(matched.begin(), matched.end(), label) != matched.end())
            reject("Expected STEP root not found in XDE", root);
        matched.push_back(label);
        TopoDS_Compound rebuilt;
        builder.MakeCompound(rebuilt);
        std::set<int> ancestors;
        visit(root, label, parent, root, {}, ancestors, TopLoc_Location(), rebuilt);
        verifyBounds(XCAFDoc_ShapeTool::GetShape(label), rebuilt, root);
        builder.Add(all, rebuilt);
    }
    for (const auto& [number, product] : m_products) {
        if ((!product.representations.empty() || !product.components.empty()) &&
            !m_definitions.count(number))
            reject("Source STEP product was omitted by transfer", number);
    }
    const auto box = bounds(all);
    const auto coordinateLimit = static_cast<double>(std::numeric_limits<float>::max()) / 2;
    if (std::any_of(box.begin(), box.end(), [coordinateLimit](double value) {
        return std::abs(value) >= coordinateLimit;
    })) reject("STEP bounds exceed printable coordinate range");
    m_result.bounds.min = {static_cast<float>(box[0]), static_cast<float>(box[1]), static_cast<float>(box[2])};
    m_result.bounds.max = {static_cast<float>(box[3]), static_cast<float>(box[4]), static_cast<float>(box[5])};
    m_result.bounds.valid = true;
    m_result.cad.assemblyUuid = QUuid::createUuid();
    m_result.cad.source = std::move(source);
    std::vector<CadAssemblyDB::Definition> definitions;
    for (auto& entry : m_definitions) definitions.push_back(std::move(entry.second));
    m_result.cad.definitions = std::make_shared<const std::vector<CadAssemblyDB::Definition>>(std::move(definitions));
    m_result.cad.occurrences = std::make_shared<const std::vector<CadAssemblyDB::Occurrence>>(std::move(m_occurrences));
    return std::move(m_result);
}
} // namespace

vtkSmartPointer<vtkPolyData> meshSolid(const TopoDS_Shape& shape, const std::atomic_bool& cancelled,
                                      const CadAssemblyDB::MeshSettings& settings) {
    if (!settings.isValid()) reject("Invalid STEP mesh settings");
    return triangulate(shape, new Progress(cancelled), 0, settings);
}

Prepared read(const QString& path, const std::atomic_bool& cancelled,
              const CadAssemblyDB::MeshSettings& settings) {
    Prepared result;
    try {
        if (!settings.isValid()) reject("Invalid STEP mesh settings");
        return Reader(cancelled, settings).prepare(path);
    } catch (const Standard_Failure& error) {
        result.error = QString::fromUtf8(error.GetMessageString());
        if (result.error.isEmpty()) result.error = QStringLiteral("Open CASCADE STEP transfer failed");
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
    } catch (...) {
        result.error = QStringLiteral("Unexpected STEP transfer failure");
    }
    return result;
}
} // namespace StepImport
