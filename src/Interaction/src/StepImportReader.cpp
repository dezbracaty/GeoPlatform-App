#include "StepImportReader.hpp"
#include <Foundation/Log.h>

#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepCheck_Shell.hxx>
#include <BRepLib.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <IFSelect_WorkLibrary.hxx>
#include <Interface_Check.hxx>
#include <Interface_EntityIterator.hxx>
#include <Interface_Graph.hxx>
#include <Interface_ReportEntity.hxx>
#include <Interface_UndefinedContent.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPConstruct_ExternRefs.hxx>
#include <STEPConstruct_Tool.hxx>
#include <STEPConstruct_UnitContext.hxx>
#include <Standard_Failure.hxx>
#include <StepBasic_ConversionBasedUnitAndLengthUnit.hxx>
#include <StepBasic_ConversionBasedUnitAndPlaneAngleUnit.hxx>
#include <StepBasic_DimensionalExponents.hxx>
#include <StepBasic_LengthMeasureWithUnit.hxx>
#include <StepBasic_MeasureValueMember.hxx>
#include <StepBasic_PlaneAngleMeasureWithUnit.hxx>
#include <StepBasic_ProductDefinition.hxx>
#include <StepBasic_SiUnitAndLengthUnit.hxx>
#include <StepBasic_SiUnitAndPlaneAngleUnit.hxx>
#include <StepBasic_UncertaintyMeasureWithUnit.hxx>
#include <StepData_Factors.hxx>
#include <StepData_StepModel.hxx>
#include <StepData_UndefinedEntity.hxx>
#include <StepGeom_CartesianPoint.hxx>
#include <StepGeom_Axis2Placement3d.hxx>
#include <StepGeom_GeomRepContextAndGlobUnitAssCtxAndGlobUncertaintyAssCtx.hxx>
#include <StepGeom_GeometricRepresentationContextAndGlobalUnitAssignedContext.hxx>
#include <StepGeom_Surface.hxx>
#include <StepRepr_ConstructiveGeometryRepresentation.hxx>
#include <StepRepr_ConstructiveGeometryRepresentationRelationship.hxx>
#include <StepRepr_GlobalUnitAssignedContext.hxx>
#include <StepRepr_MappedItem.hxx>
#include <StepRepr_NextAssemblyUsageOccurrence.hxx>
#include <StepRepr_ProductDefinitionShape.hxx>
#include <StepRepr_RepresentationMap.hxx>
#include <StepRepr_ShapeRepresentationRelationship.hxx>
#include <StepRepr_ShapeRepresentationRelationshipWithTransformation.hxx>
#include <StepShape_BrepWithVoids.hxx>
#include <StepShape_ContextDependentShapeRepresentation.hxx>
#include <StepShape_FaceBasedSurfaceModel.hxx>
#include <StepShape_FaceSurface.hxx>
#include <StepShape_FacetedBrepAndBrepWithVoids.hxx>
#include <StepShape_GeometricSet.hxx>
#include <StepShape_ManifoldSolidBrep.hxx>
#include <StepShape_OrientedClosedShell.hxx>
#include <StepShape_OrientedOpenShell.hxx>
#include <StepShape_ShapeDefinitionRepresentation.hxx>
#include <StepShape_ShapeRepresentation.hxx>
#include <StepShape_ShellBasedSurfaceModel.hxx>
#include <StepShape_VertexPoint.hxx>
#include <TColStd_SequenceOfAsciiString.hxx>
#include <TDF_LabelSequence.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Solid.hxx>
#include <TransferBRep.hxx>
#include <Transfer_TransientProcess.hxx>
#include <UnitsMethods_LengthUnit.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <XSControl_TransferReader.hxx>
#include <XSControl_WorkSession.hxx>

#include <QCryptographicHash>
#include <QCoreApplication>
#include <QFile>
#include <vtkCellArray.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

#include "SliceVertexWelder.hpp"

#include <algorithm>
#include <limits>
#include <cmath>
#include <cstring>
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
    TopoDS_Shape printableShape;
    qlonglong excludedSurfaceFaces{};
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

void verifyRepresentationGroup(const TopoDS_Shape& transferred, const TopoDS_Shape& xde, int entity) {
    // XDE can label the compound for one product's related representations
    // as an assembly. Match every member to its transferred shape and placement.
    if (transferred.ShapeType() != TopAbs_COMPOUND || xde.ShapeType() != TopAbs_COMPOUND ||
        transferred.NbChildren() != xde.NbChildren())
        reject("XDE representation group differs from its STEP product", entity);
    std::vector<TopoDS_Shape> members;
    for (TopoDS_Iterator it(transferred); it.More(); it.Next()) members.push_back(it.Value());
    for (TopoDS_Iterator it(xde); it.More(); it.Next()) {
        const auto& actual = it.Value();
        const auto match = std::find_if(members.begin(), members.end(), [&](const auto& source) {
            return actual.IsPartner(source) && actual.Orientation() == source.Orientation() &&
                matrix(actual.Location()).isApprox(matrix(source.Location()), 1e-10);
        });
        if (match == members.end())
            reject("XDE representation group differs from its STEP product", entity);
        members.erase(match);
    }
}

Handle(StepRepr_GlobalUnitAssignedContext) assignedUnits(const Representation& representation) {
    const auto& context = representation->ContextOfItems();
    if (auto combined = Handle(StepGeom_GeomRepContextAndGlobUnitAssCtxAndGlobUncertaintyAssCtx)::DownCast(context))
        return combined->GlobalUnitAssignedContext();
    if (auto combined = Handle(StepGeom_GeometricRepresentationContextAndGlobalUnitAssignedContext)::DownCast(context))
        return combined->GlobalUnitAssignedContext();
    return {};
}

bool isLengthDimension(const Handle(StepBasic_DimensionalExponents)& dimensions) {
    return !dimensions.IsNull() && dimensions->LengthExponent() == 1.0 &&
        dimensions->MassExponent() == 0.0 && dimensions->TimeExponent() == 0.0 &&
        dimensions->ElectricCurrentExponent() == 0.0 && dimensions->ThermodynamicTemperatureExponent() == 0.0 &&
        dimensions->AmountOfSubstanceExponent() == 0.0 && dimensions->LuminousIntensityExponent() == 0.0;
}

bool isSiLength(const Handle(StepBasic_NamedUnit)& unit) {
    const auto si = Handle(StepBasic_SiUnitAndLengthUnit)::DownCast(unit);
    // OCCT derives no Dimensions() object for SI units. METRE defines the dimension.
    return !si.IsNull() && si->Name() == StepBasic_sunMetre;
}

bool isConversionLength(const Handle(StepBasic_ConversionBasedUnitAndLengthUnit)& unit) {
    const auto& factor = unit->ConversionFactor();
    if (!isLengthDimension(unit->Dimensions()) || factor.IsNull() ||
        !isSiLength(factor->UnitComponent().NamedUnit())) return false;
    // Generic and uncertainty measures take their dimension from the value and unit.
    if (!factor->IsInstance(STANDARD_TYPE(StepBasic_MeasureWithUnit)) &&
        !factor->IsKind(STANDARD_TYPE(StepBasic_LengthMeasureWithUnit)) &&
        !factor->IsKind(STANDARD_TYPE(StepBasic_UncertaintyMeasureWithUnit))) return false;
    const auto value = factor->ValueComponentMember();
    if (value.IsNull()) return false;
    // OCCT's measure-value select recognizes these two length scalar types.
    const auto name = value->Name();
    const double scale = factor->ValueComponent();
    return (std::strcmp(name, "LENGTH_MEASURE") == 0 || std::strcmp(name, "POSITIVE_LENGTH_MEASURE") == 0) &&
        std::isfinite(scale) && scale > 0.0;
}

bool isDegreeFactor(double factor) {
    constexpr double radiansPerDegree = 0.017453292519943295;
    return std::isfinite(factor) && std::abs(factor - radiansPerDegree) <= 1e-12;
}

bool hasDerivedDimensions(const Handle(StepData_StepModel)& model, int number) {
    const auto report = model->ReportEntity(number);
    if (report.IsNull()) return false;
    for (auto record = Handle(StepData_UndefinedEntity)::DownCast(report->Content());
         !record.IsNull(); record = record->Next()) {
        if (std::strcmp(record->StepType(), "NAMED_UNIT") != 0 &&
            std::strcmp(record->StepType(), "NMDUNT") != 0) continue;
        const auto fields = record->UndefinedContent();
        if (fields.IsNull() || fields->NbParams() != 1 || fields->IsParamEntity(1)) return false;
        const auto value = fields->ParamValue(1);
        return !value.IsNull() && std::strcmp(value->ToCString(), "*") == 0;
    }
    return false;
}

bool recoverableDegreeUnit(const Handle(StepData_StepModel)& model, int number) {
    const auto check = model->Check(number, true);
    if (check->NbFails() != 1 || std::strcmp(check->CFail(1), "Parameter n0.1 (dimensions) not an Entity"))
        return false;
    using Degree = Handle(StepBasic_ConversionBasedUnitAndPlaneAngleUnit);
    using Radian = Handle(StepBasic_SiUnitAndPlaneAngleUnit);
    const auto degree = Degree::DownCast(model->Value(number));
    if (degree.IsNull() || !degree->Dimensions().IsNull() || degree->Name().IsNull() ||
        std::strcmp(degree->Name()->ToCString(), "DEGREE") || !hasDerivedDimensions(model, number)) return false;
    const auto measure = Handle(StepBasic_PlaneAngleMeasureWithUnit)::DownCast(degree->ConversionFactor());
    if (measure.IsNull() || !model->Number(measure)) return false;
    const auto value = measure->ValueComponentMember();
    if (value.IsNull() || std::strcmp(value->Name(), "PLANE_ANGLE_MEASURE")) return false;
    const auto radian = Radian::DownCast(measure->UnitComponent().NamedUnit());
    if (radian.IsNull() || !model->Number(radian) || radian->HasPrefix() ||
        radian->Name() != StepBasic_sunRadian) return false;
    return isDegreeFactor(measure->ValueComponent());
}

TopoDS_Shape selectSolids(const TopoDS_Shape& shape, int entity, qlonglong& excludedFaces) {
    switch (shape.ShapeType()) {
    case TopAbs_SOLID:
        return shape;
    case TopAbs_COMPOUND:
    case TopAbs_COMPSOLID: {
        BRep_Builder builder;
        TopoDS_Compound kept;
        builder.MakeCompound(kept);
        for (TopoDS_Iterator it(shape); it.More(); it.Next()) {
            const auto child = selectSolids(it.Value(), entity, excludedFaces);
            if (!child.IsNull()) builder.Add(kept, child);
        }
        return kept.NbChildren() ? TopoDS_Shape(kept) : TopoDS_Shape{};
    }
    case TopAbs_SHELL:
    case TopAbs_FACE:
        if (!BRepCheck_Analyzer(shape).IsValid())
            reject("Invalid STEP surface geometry", entity);
        for (TopExp_Explorer faces(shape, TopAbs_FACE); faces.More(); faces.Next()) ++excludedFaces;
        return {};
    default:
        reject("Unsupported STEP geometry outside a solid", entity);
    }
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
    Reader(const std::atomic_bool& cancelled, const Options& options)
        : m_cancelled(cancelled), m_progress(new Progress(cancelled)),
          m_session(new XSControl_WorkSession), m_reader(m_session),
          m_closedSolidsOnly(options.closedSolidsOnly) {
        m_result.cad.meshSettings = options.mesh;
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
    void validateSourceModel();
    void readSourceGraph();
    void validateUnits();
    void expandLeafRepresentations(SourceProduct& product);
    void verifySourceTopology(const SourceProduct& product);
    void verifySurfaceModel(const std::vector<Handle(StepShape_ConnectedFaceSet)>& sets,
                            const TopoDS_Shape& result, int entity);
    void verifyFaceSet(const Handle(StepShape_ConnectedFaceSet)& source, const TopoDS_Shape& shell);
    void verifyDefinition(SourceProduct& product, const TDF_Label& label);
    void bindSourceGeometry(const SourceProduct& product, CadAssemblyDB::Definition& definition);
    bool visit(int productId, const TDF_Label& occurrence, const std::optional<std::string>& parent,
               int root, std::vector<int> path, std::set<int>& ancestors,
               const TopLoc_Location& parentLocation, TopoDS_Compound& rebuilt, TopoDS_Compound& printable);

    const std::atomic_bool& m_cancelled;
    Handle(Progress) m_progress;
    Handle(XSControl_WorkSession) m_session;
    STEPCAFControl_Reader m_reader;
    Handle(StepData_StepModel) m_model;
    Handle(Transfer_TransientProcess) m_transfer;
    Handle(XCAFDoc_ShapeTool) m_shapes;
    const bool m_closedSolidsOnly;
    std::vector<int> m_recoveredAngleUnits;
    std::map<Handle(StepRepr_GlobalUnitAssignedContext), double> m_lengthFactors;
    std::map<int, SourceProduct> m_products;
    std::map<int, CadAssemblyDB::Definition> m_definitions;
    std::vector<CadAssemblyDB::Occurrence> m_occurrences;
    Prepared m_result;
};

void Reader::validateSourceModel() {
    for (int i = 1; i <= m_model->NbEntities(); ++i) {
        checkCancelled();
        const auto entity = m_model->Value(i);
        if (m_model->Check(i, true)->NbFails()) {
            if (!recoverableDegreeUnit(m_model, i))
                reject("Unresolved or invalid STEP entity", id(entity));
            m_recoveredAngleUnits.push_back(id(entity));
        }
        // The reference graph enumerates the boundary via NbSbsmBoundary(),
        // which dereferences the array even when the parser left it null.
        if (const auto surface = Handle(StepShape_ShellBasedSurfaceModel)::DownCast(entity)) {
            const auto boundary = surface->SbsmBoundary();
            if (boundary.IsNull() || boundary->Length() == 0)
                reject("STEP surface model has an empty shell boundary", id(surface));
            for (const auto& shell : *boundary)
                if (shell.CaseNumber() == 0)
                    reject("Unresolved STEP surface model shell", id(surface));
        }
        if (const auto shell = Handle(StepShape_OrientedClosedShell)::DownCast(entity)) {
            if (shell->ClosedShellElement().IsNull() ||
                shell->ClosedShellElement()->IsKind(STANDARD_TYPE(StepShape_OrientedClosedShell)))
                reject("Unresolved STEP oriented closed shell", id(shell));
        }
        if (const auto shell = Handle(StepShape_OrientedOpenShell)::DownCast(entity)) {
            if (shell->OpenShellElement().IsNull() ||
                shell->OpenShellElement()->IsKind(STANDARD_TYPE(StepShape_OrientedOpenShell)))
                reject("Unresolved STEP oriented open shell", id(shell));
        }
    }
}

void Reader::readSourceGraph() {
    for (int i = 1; i <= m_model->NbEntities(); ++i) {
        checkCancelled();
        const auto entity = m_model->Value(i);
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

void Reader::validateUnits() {
    const auto& graph = m_session->Graph();
    std::set<Representation> pending;
    std::set<Representation> seen;
    std::set<Representation> placement;
    for (const auto& [number, product] : m_products) {
        for (const auto& rep : product.representations)
            if (rep->IsKind(STANDARD_TYPE(StepShape_ShapeRepresentation))) pending.insert(rep);
        for (const auto& usage : product.components) {
            for (auto refs = graph.Sharings(usage); refs.More(); refs.Next()) {
                const auto shape = Handle(StepRepr_ProductDefinitionShape)::DownCast(refs.Value());
                if (shape.IsNull()) continue;
                for (auto uses = graph.Sharings(shape); uses.More(); uses.Next()) {
                    const auto dependent = Handle(StepShape_ContextDependentShapeRepresentation)::DownCast(uses.Value());
                    if (dependent.IsNull()) continue;
                    const auto relation = dependent->RepresentationRelation();
                    if (relation.IsNull() || relation->Rep1().IsNull() || relation->Rep2().IsNull())
                        reject("Unresolved STEP placement representation", id(dependent));
                    if (relation->IsKind(STANDARD_TYPE(StepRepr_ShapeRepresentationRelationshipWithTransformation))) {
                        placement.insert(relation->Rep1());
                        placement.insert(relation->Rep2());
                    }
                    pending.insert(relation->Rep1());
                    pending.insert(relation->Rep2());
                }
            }
        }
    }

    const std::set<int> recovered(m_recoveredAngleUnits.begin(), m_recoveredAngleUnits.end());
    std::set<int> verifiedDegrees;
    while (!pending.empty()) {
        checkCancelled();
        const auto rep = *pending.begin();
        pending.erase(pending.begin());
        if (!seen.insert(rep).second) continue;

        bool needsLength = placement.count(rep);
        for (int i = 1; i <= rep->NbItems(); ++i) {
            const auto item = rep->ItemsValue(i);
            if (item.IsNull()) reject("Unresolved STEP representation item", id(rep));
            if (const auto mapped = Handle(StepRepr_MappedItem)::DownCast(item)) {
                const auto origin = mapped->MappingSource();
                if (origin.IsNull() || origin->MappedRepresentation().IsNull())
                    reject("Unresolved STEP mapped representation", id(item));
                const auto target = origin->MappedRepresentation();
                if (placement.insert(target).second) seen.erase(target);
                pending.insert(target);
                needsLength = true;
            } else if ((item->IsKind(STANDARD_TYPE(StepGeom_GeometricRepresentationItem)) &&
                        !item->IsKind(STANDARD_TYPE(StepGeom_Axis2Placement3d))) ||
                       item->IsKind(STANDARD_TYPE(StepShape_FaceSurface))) {
                needsLength = true;
            }
        }
        if (m_model->InternalParameters.ReadRelationship) {
            for (auto refs = graph.Sharings(rep); refs.More(); refs.Next()) {
                const auto entity = refs.Value();
                const auto type = entity->DynamicType();
                const bool constructive = m_model->InternalParameters.ReadConstrRelation &&
                    type == STANDARD_TYPE(StepRepr_ConstructiveGeometryRepresentationRelationship);
                if (type != STANDARD_TYPE(StepRepr_ShapeRepresentationRelationship) && !constructive)
                    continue;
                const auto relation = Handle(StepRepr_RepresentationRelationship)::DownCast(entity);
                const auto related = relation->Rep1() == rep ? relation->Rep2() : relation->Rep1();
                if (related.IsNull()) reject("Unresolved related STEP representation", id(relation));
                if (related->IsKind(STANDARD_TYPE(StepShape_ShapeRepresentation)) ||
                    (constructive && related->IsKind(STANDARD_TYPE(StepRepr_ConstructiveGeometryRepresentation)))) {
                    if (constructive && placement.insert(related).second) seen.erase(related);
                    pending.insert(related);
                }
            }
        }
        if (!needsLength && !placement.count(rep)) continue;
        const auto units = assignedUnits(rep);
        if (units.IsNull()) reject("STEP geometry has no length unit context", id(rep));
        if (m_lengthFactors.count(units)) continue;

        StepData_Factors factors;
        factors.SetCascadeUnit(1.0); // Same output unit as the XDE document.
        STEPConstruct_UnitContext converter;
        int lengthUnits = 0;
        int recoveredDegree = 0;
        int angleUnits = 0;
        bool invalidUnit = false;
        for (int i = 1; i <= units->NbUnits(); ++i) {
            const auto unit = units->UnitsValue(i);
            if (unit.IsNull()) reject("Unresolved STEP unit", id(rep));
            const auto si = Handle(StepBasic_SiUnitAndLengthUnit)::DownCast(unit);
            const auto conversion = Handle(StepBasic_ConversionBasedUnitAndLengthUnit)::DownCast(unit);
            const int status = converter.ComputeFactors(unit, factors);
            if (!si.IsNull() || !conversion.IsNull()) {
                if (++lengthUnits != 1 || status != 0 ||
                    (!si.IsNull() ? !isSiLength(si) : !isConversionLength(conversion)))
                    reject("Invalid or conflicting STEP length unit", id(rep));
            }
            if (unit->IsKind(STANDARD_TYPE(StepBasic_ConversionBasedUnitAndPlaneAngleUnit)) ||
                unit->IsKind(STANDARD_TYPE(StepBasic_SiUnitAndPlaneAngleUnit))) {
                ++angleUnits;
                if (recovered.count(id(unit))) recoveredDegree = id(unit);
            }
            invalidUnit |= status != 0;
        }
        const double scale = converter.LengthFactor();
        if (lengthUnits != 1 || !converter.LengthDone() || !std::isfinite(scale) || scale <= 0.0)
            reject("Missing or invalid STEP length unit", id(rep));
        if (recoveredDegree) {
            if (invalidUnit || angleUnits != 1 || !converter.PlaneAngleDone() ||
                !isDegreeFactor(converter.PlaneAngleFactor()))
                reject("Unresolved or invalid STEP DEGREE unit", recoveredDegree);
            verifiedDegrees.insert(recoveredDegree);
        }
        m_lengthFactors.emplace(units, scale);
    }
    for (const int degree : recovered)
        if (!verifiedDegrees.count(degree))
            reject("Unresolved or invalid STEP DEGREE unit", degree);
}

void Reader::verifyFaceSet(const Handle(StepShape_ConnectedFaceSet)& source, const TopoDS_Shape& shell) {
    if (source.IsNull() || source->NbCfsFaces() == 0 || shell.IsNull() || shell.ShapeType() != TopAbs_SHELL)
        reject("Incomplete STEP shell transfer", id(source));
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(shell, TopAbs_FACE, faces);
    if (faces.Extent() != source->NbCfsFaces())
        reject("STEP shell lost source faces in transfer", id(source));
    std::set<int> matched;
    for (int i = 1; i <= source->NbCfsFaces(); ++i) {
        checkCancelled();
        const auto face = transferred(source->CfsFacesValue(i));
        if (face.IsNull() || face.ShapeType() != TopAbs_FACE)
            reject("STEP shell face did not transfer", id(source));
        const int index = faces.FindIndex(face);
        if (!index || !matched.insert(index).second)
            reject("STEP shell face does not map to its source shell", id(source));
    }
    BRepCheck_Shell check(TopoDS::Shell(shell));
    const auto closure = check.Closed();
    if (source->IsKind(STANDARD_TYPE(StepShape_ClosedShell)) && closure != BRepCheck_NoError)
        reject("Declared closed STEP shell is not closed", id(source));
    if ((closure != BRepCheck_NoError && closure != BRepCheck_NotClosed) ||
        check.Orientation() != BRepCheck_NoError || !BRepCheck_Analyzer(shell).IsValid())
        reject("Invalid STEP shell orientation or geometry", id(source));
}

void Reader::verifySurfaceModel(const std::vector<Handle(StepShape_ConnectedFaceSet)>& sets,
                                const TopoDS_Shape& result, int entity) {
    if (sets.empty() || result.IsNull())
        reject("STEP surface model did not transfer", entity);
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(result, TopAbs_FACE, faces);
    std::set<int> matched;
    for (const auto& source : sets) {
        if (source.IsNull() || source->NbCfsFaces() == 0)
            reject("STEP surface model has an empty face set", entity);
        for (int i = 1; i <= source->NbCfsFaces(); ++i) {
            checkCancelled();
            const auto face = transferred(source->CfsFacesValue(i));
            const int index = face.IsNull() ? 0 : faces.FindIndex(face);
            if (!index || !matched.insert(index).second)
                reject("STEP surface model lost source faces in transfer", id(source));
        }
        if (!source->IsKind(STANDARD_TYPE(StepShape_ClosedShell))) continue;

        // Shape healing may split a disconnected OPEN_SHELL into multiple
        // shapes. A declared CLOSED_SHELL must still map to one complete shell.
        const auto first = transferred(source->CfsFacesValue(1));
        TopExp_Explorer shell(result, TopAbs_SHELL);
        for (; shell.More(); shell.Next()) {
            TopTools_IndexedMapOfShape localFaces;
            TopExp::MapShapes(shell.Current(), TopAbs_FACE, localFaces);
            if (localFaces.Contains(first)) break;
        }
        if (!shell.More()) reject("Declared closed STEP shell did not transfer", id(source));
        verifyFaceSet(source, shell.Current());
    }
    if (static_cast<int>(matched.size()) != faces.Extent())
        reject("STEP surface model contains faces without a source face set", entity);
}

void Reader::expandLeafRepresentations(SourceProduct& product) {
    const auto& graph = m_session->Graph();
    std::set<Representation> seen(product.representations.begin(), product.representations.end());
    for (std::size_t i = 0; i < product.representations.size(); ++i) {
        checkCancelled();
        const auto rep = product.representations[i];
        for (auto refs = graph.Sharings(rep); refs.More(); refs.Next()) {
            const auto entity = refs.Value();
            // Relationships with transformations describe placements in other products.
            if (entity->DynamicType() != STANDARD_TYPE(StepRepr_ShapeRepresentationRelationship))
                continue;
            const auto relation = Handle(StepRepr_ShapeRepresentationRelationship)::DownCast(entity);
            const auto related = relation->Rep1() == rep ? relation->Rep2() : relation->Rep1();
            if (related.IsNull()) reject("Unresolved related STEP representation", id(relation));
            if (!related->IsKind(STANDARD_TYPE(StepShape_ShapeRepresentation))) continue;
            if (transferred(relation).IsNull()) reject("Incomplete STEP representation transfer", id(relation));
            if (seen.insert(related).second) product.representations.push_back(related);
        }
    }
}

void Reader::verifySourceTopology(const SourceProduct& product) {
    TopTools_IndexedMapOfShape productSolids, productSurfaces;
    for (TopExp_Explorer it(product.localShape, TopAbs_SOLID); it.More(); it.Next())
        productSolids.Add(it.Current().Located(TopLoc_Location()));
    for (TopExp_Explorer it(product.localShape, TopAbs_FACE, TopAbs_SOLID); it.More(); it.Next())
        productSurfaces.Add(it.Current().Located(TopLoc_Location()));
    TopTools_IndexedMapOfShape confirmedSurfaces;
    const auto confirmSurface = [&](const TopoDS_Shape& result, int entity) {
        if (result.IsNull() || !TopExp_Explorer(result, TopAbs_FACE).More() ||
            TopExp_Explorer(result, TopAbs_SOLID).More() || !BRepCheck_Analyzer(result).IsValid())
            reject("Invalid or incomplete STEP surface transfer", entity);
        for (TopExp_Explorer it(result, TopAbs_SHELL); it.More(); it.Next()) {
            BRepCheck_Shell check(TopoDS::Shell(it.Current()));
            if (check.Orientation() != BRepCheck_NoError)
                reject("Invalid STEP surface shell orientation", entity);
        }
        for (TopExp_Explorer it(result, TopAbs_FACE); it.More(); it.Next()) {
            const auto local = it.Current().Located(TopLoc_Location());
            if (!productSurfaces.Contains(local))
                reject("STEP surface is missing from its XDE product", entity);
            confirmedSurfaces.Add(local);
        }
    };

    for (const auto& rep : product.representations) {
        checkCancelled();
        for (int i = 1; i <= rep->NbItems(); ++i) {
            const auto item = rep->ItemsValue(i);
            if (item.IsNull()) reject("Unresolved STEP representation item", id(rep));
            if (const auto solid = Handle(StepShape_ManifoldSolidBrep)::DownCast(item)) {
                const auto result = transferred(solid);
                if (result.IsNull() || result.ShapeType() != TopAbs_SOLID)
                    reject("STEP solid did not transfer", id(solid));
                if (!productSolids.Contains(result.Located(TopLoc_Location())))
                    reject("STEP solid is missing from its XDE product", id(solid));
                std::vector<Handle(StepShape_ConnectedFaceSet)> shells{solid->Outer()};
                Handle(StepShape_HArray1OfOrientedClosedShell) voids;
                const auto brep = Handle(StepShape_BrepWithVoids)::DownCast(solid);
                const auto faceted = Handle(StepShape_FacetedBrepAndBrepWithVoids)::DownCast(solid);
                if (!brep.IsNull()) voids = brep->Voids();
                if (!faceted.IsNull()) voids = faceted->Voids();
                if (!brep.IsNull() || !faceted.IsNull()) {
                    if (voids.IsNull() || voids->Length() == 0)
                        reject("STEP solid has no declared void shells", id(solid));
                    for (const auto& shell : *voids) shells.push_back(shell);
                }
                if (result.NbChildren() != static_cast<int>(shells.size()))
                    reject("STEP solid lost source shells in transfer", id(solid));
                for (const auto& shell : shells) {
                    const auto mapped = transferred(shell);
                    TopoDS_Iterator child(result);
                    for (; child.More(); child.Next())
                        if (!mapped.IsNull() && child.Value().IsPartner(mapped)) break;
                    if (!child.More()) reject("STEP solid shell did not transfer", id(shell));
                    verifyFaceSet(shell, child.Value().Located(mapped.Location()));
                }
                if (!BRepCheck_Analyzer(result).IsValid())
                    reject("Invalid STEP solid geometry", id(solid));
            } else if (const auto surface = Handle(StepShape_ShellBasedSurfaceModel)::DownCast(item)) {
                std::vector<Handle(StepShape_ConnectedFaceSet)> sets;
                for (const auto& entry : *surface->SbsmBoundary())
                    sets.push_back(Handle(StepShape_ConnectedFaceSet)::DownCast(entry.Value()));
                const auto result = transferred(surface);
                verifySurfaceModel(sets, result, id(surface));
                confirmSurface(result, id(surface));
            } else if (const auto surface = Handle(StepShape_FaceBasedSurfaceModel)::DownCast(item)) {
                const auto faces = surface->FbsmFaces();
                if (faces.IsNull()) reject("STEP surface model has no face sets", id(surface));
                const std::vector<Handle(StepShape_ConnectedFaceSet)> sets(faces->begin(), faces->end());
                const auto result = transferred(surface);
                verifySurfaceModel(sets, result, id(surface));
                confirmSurface(result, id(surface));
            } else if (const auto shell = Handle(StepShape_ConnectedFaceSet)::DownCast(item)) {
                const auto result = transferred(shell);
                verifyFaceSet(shell, result);
                confirmSurface(result, id(shell));
            } else if (item->IsKind(STANDARD_TYPE(StepShape_FaceSurface))) {
                confirmSurface(transferred(item), id(item));
            } else if (const auto set = Handle(StepShape_GeometricSet)::DownCast(item)) {
                for (int j = 1; j <= set->NbElements(); ++j) {
                    const auto member = set->ElementsValue(j).Surface();
                    if (!member.IsNull()) confirmSurface(transferred(member), id(member));
                }
            }
        }
    }
    if (confirmedSurfaces.Extent() != productSurfaces.Extent())
        reject("Independent STEP surface has no proven source representation", id(product.entity));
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
    const bool xdeAssembly = XCAFDoc_ShapeTool::IsAssembly(label);
    if (!xdeAssembly && !product.components.empty())
        reject("STEP and XDE disagree on assembly structure", entityId);
    if (xdeAssembly && product.components.empty()) {
        if (!mapped) reject("XDE representation group has no matching STEP product", entityId);
        verifyRepresentationGroup(pdShape, definitionShape, entityId);
    }
    product.label = label;
    product.definitionLocation = definitionShape.Location();
    product.localShape = definitionShape.Located(TopLoc_Location());
    if (product.components.empty()) {
        expandLeafRepresentations(product);
        verifySourceTopology(product);
        product.printableShape = product.localShape;
        if (TopExp_Explorer(product.localShape, TopAbs_FACE, TopAbs_SOLID).More()) {
            if (m_closedSolidsOnly)
                product.printableShape = selectSolids(product.localShape, entityId, product.excludedSurfaceFaces);
            else
                reject(QCoreApplication::translate("StepImport",
                    "STEP contains surface geometry outside solids. Enable Import closed solids only to try importing the solids.")
                    .toStdString(), entityId);
        }
        if (!product.printableShape.IsNull() && (m_closedSolidsOnly || !m_recoveredAngleUnits.empty()) &&
            !BRepCheck_Analyzer(product.printableShape).IsValid())
            reject("STEP compatibility requires a valid closed B-Rep", entityId);
    }
}

void Reader::bindSourceGeometry(const SourceProduct& product, CadAssemblyDB::Definition& definition) {
    TopTools_IndexedMapOfShape vertices, solids;
    if (!product.printableShape.IsNull()) {
        TopExp::MapShapes(product.printableShape, TopAbs_VERTEX, vertices);
        TopExp::MapShapes(product.printableShape, TopAbs_SOLID, solids);
        if (solids.IsEmpty()) reject("STEP leaf has no printable solid", id(product.entity));
    }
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
    const auto& graph = m_session->Graph();
    for (const auto& representation : product.representations) {
        if (!seenRepresentations.insert(id(representation)).second) continue;
        const auto scale = m_lengthFactors.find(assignedUnits(representation));
        std::vector<Entity> pending;
        for (int item = 1; item <= representation->NbItems(); ++item) {
            const auto source = representation->ItemsValue(item);
            if (source.IsNull()) reject("Unresolved STEP representation item", id(representation));
            const bool solidItem = source->IsKind(STANDARD_TYPE(StepShape_ManifoldSolidBrep));
            if (solidItem) {
                const auto result = transferred(source);
                if (result.IsNull() || !TopExp_Explorer(result, TopAbs_SOLID).More())
                    reject("STEP solid did not transfer", id(source));
                bool matched = false;
                for (TopExp_Explorer solidsInItem(result, TopAbs_SOLID);
                     solidsInItem.More(); solidsInItem.Next()) {
                    for (int solid = 1; solid <= solids.Extent(); ++solid) {
                        if (solids(solid).IsPartner(solidsInItem.Current())) {
                            matchedSolids[solid].insert(id(source));
                            matched = true;
                        }
                    }
                }
                if (!matched) reject("STEP solid is missing from its XDE product", id(source));
            }
            if (!m_closedSolidsOnly || solidItem) pending.push_back(source);
        }
        if (pending.empty()) continue;
        std::set<int> visited;
        while (!pending.empty()) {
            checkCancelled();
            auto entity = std::move(pending.back());
            pending.pop_back();
            const int entityId = id(entity);
            if (!entityId || !visited.insert(entityId).second) continue;
            if (const auto source = Handle(StepShape_VertexPoint)::DownCast(entity)) {
                const auto cartesian = Handle(StepGeom_CartesianPoint)::DownCast(source->VertexGeometry());
                if (cartesian.IsNull()) continue;
                if (cartesian->NbCoordinates() != 3)
                    reject("Invalid STEP source vertex point", entityId);
                if (scale == m_lengthFactors.end())
                    reject("STEP source vertex has no validated length unit", entityId);
                const gp_Pnt expected(cartesian->CoordinatesValue(1) * scale->second,
                                      cartesian->CoordinatesValue(2) * scale->second,
                                      cartesian->CoordinatesValue(3) * scale->second);
                if (!std::isfinite(expected.X()) || !std::isfinite(expected.Y()) ||
                    !std::isfinite(expected.Z())) reject("Invalid STEP source vertex coordinates", entityId);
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

bool Reader::visit(int productId, const TDF_Label& occurrence,
                   const std::optional<std::string>& parent, int root, std::vector<int> path,
                   std::set<int>& ancestors, const TopLoc_Location& parentLocation,
                   TopoDS_Compound& rebuilt, TopoDS_Compound& printable) {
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
    CadAssemblyDB::Definition payload;
    payload.productDefinition = productId;
    payload.name = name(definition, "STEP #" + std::to_string(productId));
    payload.assembly = assembly;
    const auto occurrenceName = name(occurrence, payload.name);
    if (!assembly) {
        BRep_Builder().Add(rebuilt, product.localShape.Located(cumulative));
        m_result.excludedSurfaceFaces += product.excludedSurfaceFaces;
        if (!m_definitions.count(productId)) {
            const auto& settings = m_result.cad.meshSettings;
            const auto& shape = product.printableShape;
            if (shape.IsNull()) {
                // Still prove this omitted leaf had no source solid lost in transfer.
                bindSourceGeometry(product, payload);
                ancestors.erase(productId);
                return false;
            }
            if (settings.splitCompound && (shape.ShapeType() == TopAbs_COMPOUND ||
                                           shape.ShapeType() == TopAbs_COMPSOLID)) {
                requireSolidFaces(shape, productId);
                for (TopExp_Explorer it(shape, TopAbs_SOLID); it.More(); it.Next()) {
                    checkCancelled();
                    auto& solid = payload.solids.emplace_back();
                    solid.productDefinition = productId;
                    solid.name = payload.name + "-SOLID-" + std::to_string(payload.solids.size());
                    solid.localShape = std::make_shared<const TopoDS_Shape>(it.Current());
                }
                if (payload.solids.size() == 1) payload.solids.clear();
            }
            payload.localShape = std::make_shared<const TopoDS_Shape>(shape);
            bindSourceGeometry(product, payload);
            if (payload.solids.empty())
                product.meshes.push_back(triangulate(shape, m_progress, productId, settings));
            else
                for (const auto& solid : payload.solids)
                    product.meshes.push_back(triangulate(*solid.localShape, m_progress, productId, settings));
            m_definitions.emplace(productId, std::move(payload));
        }
    }

    std::string key = std::to_string(root);
    for (const int edge : path) key += "/" + std::to_string(edge);
    m_occurrences.push_back({key, parent, productId, occurrenceName, matrix(local), root, path});
    if (!assembly) {
        BRep_Builder().Add(printable, product.printableShape.Located(cumulative));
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
        bool retained = false;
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
            retained |= visit(childId, match, key, root, std::move(childPath),
                              ancestors, cumulative, rebuilt, printable);
        }
        if (!retained) {
            m_occurrences.pop_back();
            ancestors.erase(productId);
            return false;
        }
        m_definitions.try_emplace(productId, std::move(payload));
    }
    ancestors.erase(productId);
    return true;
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
    constexpr auto streamName = "local.step";
    m_model = new StepData_StepModel;
    m_model->InternalParameters.InitFromStatic();
    m_model->SetSourceCodePage(m_model->InternalParameters.ReadCodePage);
    const auto library = m_session->WorkLibrary();
    const auto protocol = m_session->Protocol();
    if (library.IsNull() || protocol.IsNull())
        reject("Open CASCADE STEP reader is unavailable");
    Handle(Interface_InterfaceModel) sourceModel = m_model;
    const int readStatus = library->ReadStream(streamName, stream, sourceModel, protocol);
    if (readStatus != 0)
        reject("Invalid STEP file (OCCT status " + std::to_string(readStatus) + ")");
    m_model = Handle(StepData_StepModel)::DownCast(sourceModel);
    if (m_model.IsNull() || m_model->GlobalCheck()->NbFails())
        reject("Invalid STEP model");
    validateSourceModel();
    m_session->SetModel(m_model);
    m_session->SetLoadedFile(streamName);
    m_session->InitTransferReader(4);
    STEPConstruct_ExternRefs external(m_session);
    external.LoadExternRefs();
    if (external.NbExternRefs()) reject("STEP external references are unsupported");
    readSourceGraph();
    auto& step = m_reader.ChangeReader();
    TColStd_SequenceOfAsciiString lengths, angles, solidAngles;
    validateUnits();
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
        visit(root, label, parent, root, {}, ancestors, TopLoc_Location(), rebuilt, all);
        verifyBounds(XCAFDoc_ShapeTool::GetShape(label), rebuilt, root);
    }
    for (const auto& [number, product] : m_products) {
        if ((!product.representations.empty() || !product.components.empty()) &&
            product.label.IsNull())
            reject("Source STEP product was omitted by transfer", number);
    }
    if (m_result.leaves.empty()) reject("STEP file has no printable closed solids");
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
    for (const auto unit : m_recoveredAngleUnits)
        LOG_INFO("STEP #{} accepted derived dimensions for verified DEGREE unit", unit);
    return std::move(m_result);
}
} // namespace

vtkSmartPointer<vtkPolyData> meshSolid(const TopoDS_Shape& shape, const std::atomic_bool& cancelled,
                                      const CadAssemblyDB::MeshSettings& settings) {
    if (!settings.isValid()) reject("Invalid STEP mesh settings");
    return triangulate(shape, new Progress(cancelled), 0, settings);
}

Prepared read(const QString& path, const std::atomic_bool& cancelled,
              const Options& options) {
    Prepared result;
    try {
        if (!options.mesh.isValid()) reject("Invalid STEP mesh settings");
        return Reader(cancelled, options).prepare(path);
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
