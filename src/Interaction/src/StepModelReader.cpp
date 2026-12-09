#include "StepModelReader.hpp"

#include <QFileInfo>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <BRep_Tool.hxx>
#include <Message_ProgressIndicator.hxx>
#include <NCollection_DataMap.hxx>
#include <Poly_Triangulation.hxx>
#include <Quantity_Color.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPConstruct_ExternRefs.hxx>
#include <Standard_Failure.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeUpgrade_ClosedFaceDivide.hxx>
#include <TDF_LabelMap.hxx>
#include <TDF_LabelSequence.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <vtkCellArray.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>

namespace {
void checkCancellation(const std::atomic_bool& cancelled) {
    if (cancelled.load(std::memory_order_acquire))
        throw std::runtime_error("STEP import cancelled.");
}

class StepProgress final : public Message_ProgressIndicator {
public:
    explicit StepProgress(const std::atomic_bool& cancelled) : m_cancelled(cancelled) {}
private:
    Standard_Boolean UserBreak() override { return m_cancelled.load(std::memory_order_acquire); }
    void Show(const Message_ProgressScope&, Standard_Boolean) override {}
    const std::atomic_bool& m_cancelled;
};

std::string labelName(const TDF_Label& label) {
    Handle(TDataStd_Name) name;
    if (!label.FindAttribute(TDataStd_Name::GetID(), name)) return {};
    const auto& value = name->Get();
    std::string utf8(static_cast<std::size_t>(value.LengthOfCString()) + 1, '\0');
    auto* buffer = utf8.data();
    utf8.resize(value.ToUTF8CString(buffer));
    return utf8;
}

std::optional<Vector3> labelColor(const TDF_Label& label) {
    Quantity_Color color;
    if (!XCAFDoc_ColorTool::GetColor(label, XCAFDoc_ColorSurf, color) &&
        !XCAFDoc_ColorTool::GetColor(label, XCAFDoc_ColorGen, color)) return {};
    double r, g, b;
    color.Values(r, g, b, Quantity_TOC_sRGB);
    return Vector3(r, g, b);
}

Transform partTransform(const TopLoc_Location& location) {
    const auto& source = location.Transformation();
    Transform result;
    auto matrix = Transform::Matrix4::Identity().eval();
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 4; ++column)
            matrix(row, column) = static_cast<float>(source.Value(row + 1, column + 1));
    if (!matrix.allFinite() || !matrix.inverse().allFinite())
        throw std::runtime_error("STEP contains an invalid occurrence placement.");
    result.setMatrix(matrix);
    return result;
}

bool hasTriangulation(const TopoDS_Shape& shape) {
    TopLoc_Location location;
    const auto& mesh = BRep_Tool::Triangulation(TopoDS::Face(shape), location);
    return !mesh.IsNull() && mesh->NbTriangles() > 0;
}

double surfaceArea(const TopoDS_Shape& shape) {
    GProp_GProps properties;
    BRepGProp::SurfaceProperties(shape, properties, 1.0e-6);
    return properties.Mass();
}

// Accept a retry only if every source face still maps into the candidate,
// previously covered faces remain covered, and subdivisions conserve area.
template<class MapFace>
std::optional<std::vector<int>> recoveryCoverage(const TopTools_IndexedMapOfShape& sourceFaces,
    const TopoDS_Shape& candidate, MapFace mapFace) {
    TopTools_IndexedMapOfShape candidateFaces;
    TopExp::MapShapes(candidate, TopAbs_FACE, candidateFaces);
    TopTools_MapOfShape accountedFor;
    std::vector<int> missing;
    for (int index = 1; index <= sourceFaces.Extent(); ++index) {
        const auto& source = sourceFaces(index);
        const auto replacement = mapFace(source);
        int faceCount = 0;
        bool covered = true;
        for (TopExp_Explorer it(replacement, TopAbs_FACE); it.More(); it.Next()) {
            const auto& face = it.Current();
            if (!candidateFaces.Contains(face) || !accountedFor.Add(face)) return {};
            ++faceCount;
            covered &= hasTriangulation(face);
        }
        if (faceCount == 0 || (!covered && hasTriangulation(source))) return {};
        if (faceCount > 1) {
            const double expected = surfaceArea(source), actual = surfaceArea(replacement);
            if (!std::isfinite(expected) || !std::isfinite(actual) ||
                std::abs(expected - actual) > std::max(1.0e-7, 1.0e-4 * expected)) return {};
        }
        if (!covered) missing.push_back(index);
    }
    if (accountedFor.Extent() != candidateFaces.Extent()) return {};
    return missing;
}

TopoDS_Shape recoverTriangulation(const TopoDS_Shape& source,
    const TopTools_IndexedMapOfShape& faces, IMeshTools_Parameters parameters,
    const Handle(Message_ProgressIndicator)& progress, const std::atomic_bool& cancelled,
    std::vector<int>& missing) {
    TopoDS_Shape best = source;
    try {
        BRepBuilderAPI_Copy copy(source, true, false);
        Handle(ShapeBuild_ReShape) context = new ShapeBuild_ReShape;
        ShapeUpgrade_ClosedFaceDivide divider;
        divider.SetContext(context);
        divider.SetNbSplitPoints(1);
        divider.SetSurfaceSegmentMode(true);
        divider.SetWireDivideTool({});
        bool split = false;
        for (int index : missing) {
            checkCancellation(cancelled);
            const auto face = context->Apply(copy.ModifiedShape(faces(index))).Oriented(TopAbs_FORWARD);
            if (face.IsNull() || face.ShapeType() != TopAbs_FACE) continue;
            divider.Init(TopoDS::Face(face));
            if (divider.Perform() && divider.Status(ShapeExtend_DONE2)) {
                context->Replace(face, divider.Result());
                split = true;
            }
        }
        if (split) {
            const auto candidate = context->Apply(copy.Shape());
            BRepMesh_IncrementalMesh mesher(candidate, parameters, progress->Start());
            checkCancellation(cancelled);
            if (mesher.IsDone()) {
                const auto coverage = recoveryCoverage(faces, candidate, [&](const auto& face) {
                    return context->Apply(copy.ModifiedShape(face));
                });
                if (coverage && coverage->size() < missing.size() && BRepCheck_Analyzer(candidate).IsValid()) {
                    missing = *coverage;
                    best = candidate;
                }
            }
        }
    } catch (const Standard_Failure&) {
        // A failed retry never replaces the original triangulation.
    }
    checkCancellation(cancelled);
    const auto retry = [&](const IMeshTools_Parameters& settings) {
        if (missing.empty()) return;
        try {
            BRepBuilderAPI_Copy copy(source, false, false);
            const auto candidate = copy.Shape();
            BRepMesh_IncrementalMesh mesher(candidate, settings, progress->Start());
            checkCancellation(cancelled);
            if (mesher.IsDone()) {
                const auto coverage = recoveryCoverage(faces, candidate, [&](const auto& face) {
                    return copy.ModifiedShape(face);
                });
                if (coverage && coverage->size() < missing.size()) {
                    missing = *coverage;
                    best = candidate;
                }
            }
        } catch (const Standard_Failure&) {}
        checkCancellation(cancelled);
    };
    auto alternate = parameters;
    alternate.MeshAlgo = IMeshTools_MeshAlgoType_Delabella;
    retry(alternate);
    parameters.Deflection *= .3;
    retry(parameters);
    return best;
}

vtkSmartPointer<vtkPolyData> triangulate(TopoDS_Shape shape,
    const Handle(Message_ProgressIndicator)& progress, const std::atomic_bool& cancelled,
    std::size_t& missingFaces, std::size_t& recoveredFaces) {
    // The walk owns the definition's placement; retain internal face locations.
    shape.Location(TopLoc_Location{});
    TopTools_IndexedMapOfShape sourceFaces;
    TopExp::MapShapes(shape, TopAbs_FACE, sourceFaces);
    if (sourceFaces.IsEmpty()) return {};
    IMeshTools_Parameters parameters;
    parameters.Deflection = 0.1; // millimeters
    parameters.Angle = 0.5;
    parameters.InParallel = true;
    BRepMesh_IncrementalMesh mesher(shape, parameters, progress->Start());
    checkCancellation(cancelled);
    // Like Orca's STEP reader, retain the faces that actually produced
    // triangles. Meshing status alone does not make a usable part unusable.

    std::vector<int> missing;
    for (int index = 1; index <= sourceFaces.Extent(); ++index)
        if (!hasTriangulation(sourceFaces(index))) missing.push_back(index);
    const auto originalMissing = missing.size();
    if (!missing.empty())
        shape = recoverTriangulation(shape, sourceFaces, parameters, progress, cancelled, missing);
    missingFaces += missing.size();
    recoveredFaces += originalMissing - missing.size();

    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    vtkNew<vtkCellArray> triangles;
    constexpr auto limit = std::numeric_limits<std::int32_t>::max();
    for (TopExp_Explorer faces(shape, TopAbs_FACE); faces.More(); faces.Next()) {
        checkCancellation(cancelled);
        const auto& face = TopoDS::Face(faces.Current());
        TopLoc_Location faceLocation;
        const auto& mesh = BRep_Tool::Triangulation(face, faceLocation);
        if (mesh.IsNull() || mesh->NbTriangles() == 0) continue;
        const auto offset = points->GetNumberOfPoints();
        if (mesh->NbNodes() > limit - offset ||
            mesh->NbTriangles() > limit - triangles->GetNumberOfCells())
            throw std::runtime_error("STEP part exceeds the mesh index range.");
        const auto& placement = faceLocation.Transformation();
        for (int i = 1; i <= mesh->NbNodes(); ++i) {
            const auto p = mesh->Node(i).Transformed(placement);
            if (!std::isfinite(float(p.X())) || !std::isfinite(float(p.Y())) || !std::isfinite(float(p.Z())))
                throw std::runtime_error("STEP contains a non-finite mesh point.");
            points->InsertNextPoint(p.X(), p.Y(), p.Z());
        }
        const bool reverse = (face.Orientation() == TopAbs_REVERSED) != placement.IsNegative();
        for (int i = 1; i <= mesh->NbTriangles(); ++i) {
            int a, b, c;
            mesh->Triangle(i).Get(a, b, c);
            if (a < 1 || b < 1 || c < 1 || a > mesh->NbNodes() || b > mesh->NbNodes() || c > mesh->NbNodes())
                throw std::runtime_error("STEP contains an invalid triangle index.");
            if (reverse) std::swap(b, c);
            const vtkIdType ids[]{offset + a - 1, offset + b - 1, offset + c - 1};
            triangles->InsertNextCell(3, ids);
        }
    }
    if (triangles->GetNumberOfCells() == 0) return {};
    auto data = vtkSmartPointer<vtkPolyData>::New();
    data->SetPoints(points);
    data->SetPolys(triangles);
    return data;
}

class AssemblyReader {
public:
    explicit AssemblyReader(const std::atomic_bool& cancelled)
        : m_cancelled(cancelled), m_progress(new StepProgress(cancelled)) {}

    StepModelReadResult read(const QString& path) {
        checkCancellation(m_cancelled);
        const QFileInfo file(path);
        std::ifstream stream(file.filesystemFilePath(), std::ios::binary);
        if (!stream) throw std::runtime_error("Could not open STEP file.");
        STEPCAFControl_Reader reader;
        reader.SetNameMode(true);
        reader.SetColorMode(true);
        reader.SetLayerMode(false);
        reader.SetPropsMode(false);
        reader.SetGDTMode(false);
        reader.SetMatMode(false);
        reader.SetViewMode(false);
        if (reader.ReadStream(file.fileName().toUtf8().constData(), stream) != IFSelect_RetDone)
            throw std::runtime_error("Could not read STEP file.");
        checkCancellation(m_cancelled);
        STEPConstruct_ExternRefs references(reader.Reader().WS());
        references.LoadExternRefs();
        if (references.NbExternRefs() != 0)
            throw std::runtime_error("STEP files with external references are unsupported.");
        const int roots = reader.NbRootsForTransfer();
        if (roots <= 0) throw std::runtime_error("STEP contains no transferable roots.");
        Handle(TDocStd_Document) document = new TDocStd_Document("BinXCAF");
        XCAFDoc_DocumentTool::Set(document->Main());
        XCAFDoc_DocumentTool::SetLengthUnit(document, 1.0, UnitsMethods_LengthUnit_Millimeter);
        if (!reader.Transfer(document, m_progress->Start()) || reader.Reader().NbShapes() != roots)
            throw std::runtime_error("Could not transfer all STEP roots.");
        checkCancellation(m_cancelled);
        double unit = 0;
        if (!XCAFDoc_DocumentTool::GetLengthUnit(document, unit, UnitsMethods_LengthUnit_Millimeter) ||
            unit != 1.0 || reader.Reader().SystemLengthUnit() != 1.0)
            throw std::runtime_error("STEP transfer did not use millimeters.");
        TDF_LabelSequence labels;
        XCAFDoc_DocumentTool::ShapeTool(document->Main())->GetFreeShapes(labels);
        for (int i = 1; i <= labels.Length(); ++i) visit(labels.Value(i), {}, {});
        if (m_result.parts.empty()) throw std::runtime_error("STEP contains no usable part mesh.");
        return std::move(m_result);
    }
private:
    void visit(const TDF_Label& occurrence, const TopLoc_Location& parent,
               std::optional<Vector3> inheritedColor) {
        checkCancellation(m_cancelled);
        auto definition = occurrence;
        auto location = parent;
        if (XCAFDoc_ShapeTool::IsReference(occurrence)) {
            if (!XCAFDoc_ShapeTool::GetReferredShape(occurrence, definition) ||
                definition.IsNull() || XCAFDoc_ShapeTool::IsReference(definition))
                throw std::runtime_error("STEP contains a broken occurrence reference.");
            location = location * XCAFDoc_ShapeTool::GetLocation(occurrence);
        }
        if (definition.IsNull() || !m_ancestors.Add(definition))
            throw std::runtime_error("STEP contains an invalid assembly hierarchy.");
        TopoDS_Shape shape;
        if (!XCAFDoc_ShapeTool::GetShape(definition, shape) || shape.IsNull())
            throw std::runtime_error("STEP contains a missing part definition.");
        location = location * shape.Location();
        auto color = labelColor(occurrence);
        if (!color && occurrence != definition) color = labelColor(definition);
        if (!color) color = inheritedColor;
        if (XCAFDoc_ShapeTool::IsAssembly(definition)) {
            TDF_LabelSequence components;
            if (!XCAFDoc_ShapeTool::GetComponents(definition, components) || components.IsEmpty())
                throw std::runtime_error("STEP contains an empty assembly.");
            for (int i = 1; i <= components.Length(); ++i) visit(components.Value(i), location, color);
        } else {
            if (!m_meshes.IsBound(definition))
                m_meshes.Bind(definition, triangulate(shape, m_progress, m_cancelled,
                    m_result.unmeshedDefinitionFaces, m_result.recoveredDefinitionFaces));
            if (const auto& mesh = m_meshes.Find(definition)) {
                ModelGraphUtil::PartCreateInfo part;
                part.name = labelName(occurrence);
                if (part.name.empty() || part.name.rfind("=>", 0) == 0) part.name = labelName(definition);
                if (part.name.empty()) part.name = "Part " + std::to_string(m_result.parts.size() + 1);
                part.geometry = mesh;
                part.localTransform = partTransform(location);
                part.orderIndex = static_cast<int>(m_result.parts.size());
                for (vtkIdType i = 0; i < mesh->GetNumberOfPoints(); ++i) {
                    double p[3]; mesh->GetPoint(i, p);
                    const auto world = (part.localTransform.getMatrix() * Eigen::Vector4f(p[0], p[1], p[2], 1)).eval();
                    if (!world.allFinite()) throw std::runtime_error("STEP occurrence coordinates overflow.");
                    if (!m_hasBounds) { m_result.minimum = m_result.maximum = {world.x(), world.y(), world.z()}; m_hasBounds = true; }
                    m_result.minimum.x = std::min(m_result.minimum.x, world.x());
                    m_result.minimum.y = std::min(m_result.minimum.y, world.y());
                    m_result.minimum.z = std::min(m_result.minimum.z, world.z());
                    m_result.maximum.x = std::max(m_result.maximum.x, world.x());
                    m_result.maximum.y = std::max(m_result.maximum.y, world.y());
                    m_result.maximum.z = std::max(m_result.maximum.z, world.z());
                }
                m_result.parts.push_back({std::move(part), color});
                m_result.vertexCount += mesh->GetNumberOfPoints();
                m_result.faceCount += mesh->GetNumberOfCells();
            } else {
                ++m_result.skippedPartOccurrences;
            }
        }
        m_ancestors.Remove(definition);
    }
    const std::atomic_bool& m_cancelled;
    Handle(Message_ProgressIndicator) m_progress;
    TDF_LabelMap m_ancestors;
    NCollection_DataMap<TDF_Label, vtkSmartPointer<vtkPolyData>> m_meshes;
    StepModelReadResult m_result;
    bool m_hasBounds{false};
};
}

StepModelReadResult readStepModel(const QString& path, const std::atomic_bool& cancelled) {
    try {
        // OCCT translators use shared state, including abandoned background jobs.
        static std::mutex translator;
        const std::lock_guard lock(translator);
        return AssemblyReader(cancelled).read(path);
    } catch (const Standard_Failure& error) {
        StepModelReadResult result;
        result.error = QStringLiteral("STEP conversion failed: %1").arg(QString::fromUtf8(error.GetMessageString()));
        return result;
    } catch (const std::exception& error) {
        StepModelReadResult result;
        result.error = QString::fromUtf8(error.what());
        return result;
    }
}
