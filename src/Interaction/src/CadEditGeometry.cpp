#include "CadEditGeometry.hpp"
#include "StepImportReader.hpp"

#include <BRepAdaptor_Curve.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <GProp_GProps.hxx>
#include <Poly_Triangulation.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Iterator.hxx>

#include <QCoreApplication>
#include <vtkCellArray.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace CadEditGeometry {
using CadPointEdit::Preview;
using CadPointEdit::Result;

QString message(const char* text) {
    return QCoreApplication::translate("CadPointEdit", text);
}

Eigen::Vector3d xyz(const gp_Pnt& p) { return {p.X(), p.Y(), p.Z()}; }

TopoDS_Solid singleSolid(const TopoDS_Shape& shape) {
    if (shape.IsNull()) return {};
    TopTools_IndexedMapOfShape solids;
    TopExp::MapShapes(shape, TopAbs_SOLID, solids);
    if (solids.Extent() != 1) return {};
    auto solid = TopoDS::Solid(solids(1));
    // Reject tools producing extra geometry outside the solid.
    for (TopoDS_Iterator child(shape); shape.ShapeType() == TopAbs_COMPOUND && child.More(); child.Next())
        if (!child.Value().IsSame(solid)) return {};
    return solid;
}

double volume(const TopoDS_Shape& shape) {
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props, true);
    return props.Mass();
}

TopoDS_Solid validSolid(const TopoDS_Shape& shape) {
    auto solid = singleSolid(shape);
    if (solid.IsNull() || !BRepLib::OrientClosedSolid(solid) ||
        !BRepCheck_Analyzer(solid, true).IsValid() || !(volume(solid) > tolerance))
        throw std::runtime_error("The edit did not produce one valid closed solid.");
    return solid;
}

std::vector<std::array<Eigen::Vector3d, 2>> sampleEdges(const TopTools_ListOfShape& edges, double deflection) {
    std::vector<std::array<Eigen::Vector3d, 2>> outline;
    const auto append = [&](const gp_Pnt& a, const gp_Pnt& b) {
        const auto from = xyz(a), to = xyz(b);
        if (from.allFinite() && to.allFinite() && from != to) outline.push_back({from, to});
    };
    for (const auto& shape : edges) {
        try {
            const auto edge = TopoDS::Edge(shape);
            if (BRep_Tool::Degenerated(edge)) continue;
            const BRepAdaptor_Curve curve(edge);
            if (!std::isfinite(curve.FirstParameter()) || !std::isfinite(curve.LastParameter())) continue;
            if (curve.GetType() == GeomAbs_Line) {
                append(curve.Value(curve.FirstParameter()), curve.Value(curve.LastParameter()));
                continue;
            }
            const GCPnts_QuasiUniformDeflection sampled(curve, deflection);
            if (sampled.IsDone())
                for (int i = 2; i <= sampled.NbPoints(); ++i)
                    append(sampled.Value(i - 1), sampled.Value(i));
        } catch (const Standard_Failure&) {
            // A curve unavailable to the sampler has no display stroke.
        }
    }
    return outline;
}

Preview region(const std::vector<TopoDS_Face>& faces, double deflection, const TopoDS_Vertex& selected) {
    Preview result;
    result.valid = true;
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    vtkNew<vtkCellArray> cells;
    TopTools_IndexedMapOfShape edges;
    for (const auto& face : faces) {
        TopLoc_Location location;
        const auto triangles = BRep_Tool::Triangulation(face, location);
        if (!triangles.IsNull()) {
            const auto base = points->GetNumberOfPoints();
            for (int i = 1; i <= triangles->NbNodes(); ++i)
                points->InsertNextPoint(xyz(triangles->Node(i).Transformed(location.Transformation())).data());
            for (int i = 1; i <= triangles->NbTriangles(); ++i) {
                int a, b, c;
                triangles->Triangle(i).Get(a, b, c);
                if (face.Orientation() == TopAbs_REVERSED) std::swap(b, c);
                const vtkIdType triangle[]{base + a - 1, base + b - 1, base + c - 1};
                cells->InsertNextCell(3, triangle);
            }
        }
        for (TopExp_Explorer it(face, TopAbs_EDGE); it.More(); it.Next()) {
            const auto edge = TopoDS::Edge(it.Current());
            if (selected.IsNull()) {
                if (!BRep_Tool::IsClosed(edge, face)) edges.Add(edge);
            } else {
                TopoDS_Vertex first, last;
                TopExp::Vertices(edge, first, last);
                if (selected.IsSame(first) || selected.IsSame(last)) edges.Add(edge);
            }
        }
    }
    TopTools_ListOfShape outlineEdges;
    for (int i = 1; i <= edges.Extent(); ++i) outlineEdges.Append(edges(i));
    result.outline = sampleEdges(outlineEdges, deflection);
    if (cells->GetNumberOfCells()) {
        result.surface = vtkSmartPointer<vtkPolyData>::New();
        result.surface->SetPoints(points);
        result.surface->SetPolys(cells);
    }
    return result;
}

Result finish(const CadAssemblyDB::Definition& definition, const TopoDS_Solid& output,
    const TopTools_IndexedMapOfShape& vertices, const SourceVertexIndex& index,
    const std::atomic_bool& cancelled, const CadAssemblyDB::MeshSettings& settings) {
    if (cancelled.load()) return {};
    std::vector<bool> claimed(vertices.Extent() + 1);
    auto edited = std::make_shared<CadAssemblyDB::Definition>(definition);
    for (auto& point : edited->points) {
        if (cancelled.load()) return {};
        const auto match = index(point);
        if (match <= 0 || match > vertices.Extent() || claimed[match])
            throw std::runtime_error("The edit does not preserve a unique mapping for the STEP source points.");
        claimed[match] = true;
        point.topologyVertex = match;
        const auto pos = BRep_Tool::Pnt(TopoDS::Vertex(vertices(match)));
        point.localMm = {pos.X(), pos.Y(), pos.Z()};
    }
    auto mesh = StepImport::meshSolid(output, cancelled, settings);
    if (cancelled.load()) return {};
    edited->localShape = std::make_shared<const TopoDS_Shape>(output);
    edited->workingDefinitionId = QUuid::createUuid();
    return {std::move(edited), std::move(mesh), {}};
}

Result finish(const CadAssemblyDB::Definition& definition, const BRepBuilderAPI_Copy& copy,
    const TopoDS_Solid& output, const PointMap& project, const VertexHistory& history,
    const std::atomic_bool& cancelled, const CadAssemblyDB::MeshSettings& settings) {
    if (cancelled.load()) return {};
    TopTools_IndexedMapOfShape original, updated;
    TopExp::MapShapes(*definition.localShape, TopAbs_VERTEX, original);
    TopExp::MapShapes(output, TopAbs_VERTEX, updated);
    return finish(definition, output, updated, [&](const auto& point) {
        if (point.topologyVertex <= 0 || point.topologyVertex > original.Extent()) return 0;
        const auto previous = TopoDS::Vertex(copy.ModifiedShape(original(point.topologyVertex)));
        const auto& p = point.localMm;
        const auto expected = project(gp_Pnt(p[0], p[1], p[2]), previous);
        int match = 0;
        for (int i = 1; i <= updated.Extent(); ++i) {
            if (BRep_Tool::Pnt(TopoDS::Vertex(updated(i))).Distance(expected) > tolerance) continue;
            if (match) return history ? history(previous, updated) : 0;
            match = i;
        }
        return !match && history ? history(previous, updated) : match;
    }, cancelled, settings);
}

} // namespace CadEditGeometry
