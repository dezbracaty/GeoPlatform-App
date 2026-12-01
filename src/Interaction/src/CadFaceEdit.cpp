#include "CadFaceEdit.hpp"
#include "StepImportReader.hpp"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepOffset_MakeOffset.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <GProp_GProps.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Iterator.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>

#include <QCoreApplication>
#include <vtkCellArray.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>

namespace CadFaceEdit {
namespace {
using CadPointEdit::Field;
using CadPointEdit::Preview;
using CadPointEdit::Result;
using CadPointEdit::Values;

constexpr double tolerance = 1e-5;
constexpr double pi = 3.14159265358979323846;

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

struct Hole {
    gp_Cylinder cylinder;
    double low{}, high{};
};

double axisParameter(const gp_Cylinder& cylinder, const gp_Pnt& point) {
    return gp_Vec(cylinder.Location(), point).Dot(gp_Vec(cylinder.Axis().Direction()));
}

gp_Pnt onAxis(const gp_Cylinder& cylinder, double z) {
    return cylinder.Location().Translated(gp_Vec(cylinder.Axis().Direction()) * z);
}

std::optional<Hole> throughHole(const TopoDS_Solid& solid, const TopoDS_Face& face) {
    const BRepAdaptor_Surface surface(face);
    if (surface.GetType() != GeomAbs_Cylinder || face.Orientation() != TopAbs_REVERSED ||
        std::abs(surface.LastUParameter() - surface.FirstUParameter() - 2 * pi) > tolerance)
        return std::nullopt;
    const auto cylinder = surface.Cylinder();
    TopTools_IndexedDataMapOfShapeListOfShape owners;
    TopExp::MapShapesAndUniqueAncestors(solid, TopAbs_EDGE, TopAbs_FACE, owners);
    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(face, TopAbs_EDGE, edges);
    std::vector<double> rims;
    for (int i = 1; i <= edges.Extent(); ++i) {
        const auto edge = TopoDS::Edge(edges(i));
        if (BRep_Tool::IsClosed(edge, face)) continue; // Parametric seam.
        const BRepAdaptor_Curve curve(edge);
        if (curve.GetType() != GeomAbs_Circle ||
            std::abs(curve.LastParameter() - curve.FirstParameter() - 2 * pi) > tolerance)
            return std::nullopt;
        const auto circle = curve.Circle();
        const auto z = axisParameter(cylinder, circle.Location());
        if (onAxis(cylinder, z).Distance(circle.Location()) > tolerance ||
            std::abs(circle.Radius() - cylinder.Radius()) > tolerance)
            return std::nullopt;
        const auto& adjacent = owners.FindFromKey(edge);
        if (adjacent.Extent() != 2) return std::nullopt;
        for (const auto& owner : adjacent) {
            if (owner.IsSame(face)) continue;
            const BRepAdaptor_Surface cap(TopoDS::Face(owner));
            if (cap.GetType() != GeomAbs_Plane ||
                !cap.Plane().Axis().Direction().IsParallel(cylinder.Axis().Direction(), tolerance))
                return std::nullopt;
        }
        rims.push_back(z);
    }
    if (rims.size() != 2) return std::nullopt;
    const double low = std::min(rims[0], rims[1]), high = std::max(rims[0], rims[1]);
    if (!(high - low > tolerance)) return std::nullopt;
    const gp_Lin axis(cylinder.Location(), cylinder.Axis().Direction());
    IntCurvesFace_ShapeIntersector opening;
    opening.Load(solid, Precision::Confusion());
    opening.Perform(axis, low - tolerance, high + tolerance);
    if (!opening.IsDone() || opening.NbPnt() != 0 ||
        BRepClass3d_SolidClassifier(solid, onAxis(cylinder, (low + high) / 2), tolerance).State() != TopAbs_OUT)
        return std::nullopt;
    return Hole{cylinder, low, high};
}

Preview region(const std::vector<TopoDS_Face>& faces, double deflection) {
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
        for (TopExp_Explorer it(face, TopAbs_EDGE); it.More(); it.Next())
            if (!BRep_Tool::IsClosed(TopoDS::Edge(it.Current()), face)) edges.Add(it.Current());
    }
    for (int i = 1; i <= edges.Extent(); ++i) {
        const auto edge = TopoDS::Edge(edges(i));
        if (BRep_Tool::Degenerated(edge)) continue;
        const BRepAdaptor_Curve curve(edge);
        if (curve.GetType() == GeomAbs_Line) {
            result.outline.push_back({xyz(curve.Value(curve.FirstParameter())), xyz(curve.Value(curve.LastParameter()))});
            continue;
        }
        const GCPnts_QuasiUniformDeflection sample(curve, deflection);
        if (sample.IsDone())
            for (int j = 2; j <= sample.NbPoints(); ++j)
                result.outline.push_back({xyz(sample.Value(j - 1)), xyz(sample.Value(j))});
    }
    if (cells->GetNumberOfCells()) {
        result.surface = vtkSmartPointer<vtkPolyData>::New();
        result.surface->SetPoints(points);
        result.surface->SetPolys(cells);
    }
    return result;
}

TopoDS_Face findPlane(const TopoDS_Solid& solid, const gp_Pln& plane) {
    TopoDS_Face match;
    for (TopExp_Explorer it(solid, TopAbs_FACE); it.More(); it.Next()) {
        auto face = TopoDS::Face(it.Current());
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() != GeomAbs_Plane) continue;
        const auto candidate = surface.Plane();
        if (!candidate.Axis().Direction().IsParallel(plane.Axis().Direction(), tolerance) ||
            plane.Distance(candidate.Location()) > tolerance) continue;
        if (!match.IsNull()) throw std::runtime_error("The offset face could not be identified uniquely.");
        match = face;
    }
    if (match.IsNull()) throw std::runtime_error("The offset face could not be identified.");
    return match;
}

template<class Boolean>
TopoDS_Solid applyBoolean(const TopoDS_Solid& solid, const TopoDS_Shape& tool) {
    TopTools_ListOfShape arguments, tools;
    arguments.Append(solid);
    tools.Append(tool);
    Boolean operation;
    operation.SetArguments(arguments);
    operation.SetTools(tools);
    operation.SetNonDestructive(true);
    operation.Build();
    if (!operation.IsDone() || operation.HasErrors())
        throw std::runtime_error("Open CASCADE could not replace the through-hole.");
    operation.SimplifyResult(true, true);
    return validSolid(operation.Shape());
}

bool volumeMatches(double actual, double expected) {
    return std::abs(actual - expected) <= std::max(tolerance, std::abs(expected) * 1e-7);
}

TopoDS_Solid resize(const TopoDS_Solid& solid, const Hole& hole, double radius) {
    const auto& cylinder = hole.cylinder;
    const auto oldRadius = cylinder.Radius();
    const auto span = hole.high - hole.low;
    const auto cutter = [&](double r) {
        const auto& axis = cylinder.Position();
        BRepPrimAPI_MakeCylinder tool(gp_Ax2(onAxis(cylinder, hole.low),
            axis.Direction(), axis.XDirection()), r, span);
        return tool.Shape();
    };
    const auto before = volume(solid);
    auto body = solid;
    if (radius < oldRadius) {
        // Slight radial overlap joins the plug across the old wall.
        body = applyBoolean<BRepAlgoAPI_Fuse>(solid, cutter(oldRadius + tolerance * 10));
        if (!volumeMatches(volume(body) - before, pi * oldRadius * oldRadius * span))
            throw std::runtime_error("Filling the bore would change geometry outside the through-hole.");
    }
    body = applyBoolean<BRepAlgoAPI_Cut>(body, cutter(radius));
    if (!volumeMatches(volume(body) - before, pi * (oldRadius * oldRadius - radius * radius) * span))
        throw std::runtime_error("The diameter would intersect another feature or break through the part.");
    return body;
}

TopoDS_Face resizedWall(const TopoDS_Solid& solid, const Hole& old, double radius) {
    TopoDS_Face match;
    for (TopExp_Explorer it(solid, TopAbs_FACE); it.More(); it.Next()) {
        const auto face = TopoDS::Face(it.Current());
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() != GeomAbs_Cylinder) continue;
        const auto cylinder = surface.Cylinder();
        if (std::abs(cylinder.Radius() - radius) > tolerance ||
            gp_Lin(old.cylinder.Location(), old.cylinder.Axis().Direction()).Distance(cylinder.Location()) > tolerance ||
            !cylinder.Axis().Direction().IsParallel(old.cylinder.Axis().Direction(), tolerance)) continue;
        const auto bore = throughHole(solid, face);
        if (!bore) continue;
        const auto z1 = axisParameter(old.cylinder, onAxis(bore->cylinder, bore->low));
        const auto z2 = axisParameter(old.cylinder, onAxis(bore->cylinder, bore->high));
        if (std::abs(std::min(z1, z2) - old.low) > tolerance ||
            std::abs(std::max(z1, z2) - old.high) > tolerance) continue;
        if (!match.IsNull()) throw std::runtime_error("The resulting through-hole is ambiguous.");
        match = face;
    }
    if (match.IsNull()) throw std::runtime_error("The result does not retain a complete through-hole.");
    return match;
}

using PointMap = std::function<gp_Pnt(const gp_Pnt&, const TopoDS_Vertex&)>;
using VertexHistory = std::function<int(const TopoDS_Vertex&, const TopTools_IndexedMapOfShape&)>;

int findVertex(const TopTools_IndexedMapOfShape& vertices, const gp_Pnt& position) {
    int match = 0;
    for (int i = 1; i <= vertices.Extent(); ++i) {
        if (BRep_Tool::Pnt(TopoDS::Vertex(vertices(i))).Distance(position) > tolerance) continue;
        if (match) return 0;
        match = i;
    }
    return match;
}

Result finish(const CadAssemblyDB::Definition& definition, const BRepBuilderAPI_Copy& copy,
    const TopoDS_Solid& output, const PointMap& project, const VertexHistory& history,
    const std::atomic_bool& cancelled, const CadAssemblyDB::MeshSettings& settings) {
    if (cancelled.load()) return {};
    TopTools_IndexedMapOfShape original, updated;
    TopExp::MapShapes(*definition.localShape, TopAbs_VERTEX, original);
    TopExp::MapShapes(output, TopAbs_VERTEX, updated);
    std::vector<bool> claimed(updated.Extent() + 1);
    auto edited = std::make_shared<CadAssemblyDB::Definition>(definition);
    for (auto& point : edited->points) {
        if (point.topologyVertex <= 0 || point.topologyVertex > original.Extent())
            throw std::runtime_error("A source vertex does not resolve in the CAD solid.");
        const auto previous = TopoDS::Vertex(copy.ModifiedShape(original(point.topologyVertex)));
        const auto& p = point.localMm;
        auto match = findVertex(updated, project(gp_Pnt(p[0], p[1], p[2]), previous));
        if (!match && history) match = history(previous, updated);
        if (!match || claimed[match])
            throw std::runtime_error("The edit does not preserve a unique mapping for the STEP source points.");
        claimed[match] = true;
        point.topologyVertex = match;
        const auto pos = BRep_Tool::Pnt(TopoDS::Vertex(updated(match)));
        point.localMm = {pos.X(), pos.Y(), pos.Z()};
    }
    auto mesh = StepImport::meshSolid(output, cancelled, settings);
    if (cancelled.load()) return {};
    edited->localShape = std::make_shared<const TopoDS_Shape>(output);
    edited->workingDefinitionId = QUuid::createUuid();
    return {std::move(edited), std::move(mesh), {}};
}

std::vector<TopoDS_Face> facesTouching(const TopoDS_Solid& solid, const TopoDS_Face& face) {
    TopTools_IndexedDataMapOfShapeListOfShape owners;
    TopExp::MapShapesAndUniqueAncestors(solid, TopAbs_EDGE, TopAbs_FACE, owners);
    TopTools_IndexedMapOfShape selected;
    selected.Add(face);
    for (TopExp_Explorer it(face, TopAbs_EDGE); it.More(); it.Next())
        for (const auto& owner : owners.FindFromKey(it.Current())) selected.Add(owner);
    std::vector<TopoDS_Face> faces;
    for (int i = 1; i <= selected.Extent(); ++i) faces.push_back(TopoDS::Face(selected(i)));
    return faces;
}

class FaceOperation final : public CadPointEdit::Operation {
public:
    FaceOperation(TopoDS_Face face, const CadAssemblyDB::MeshSettings& settings, std::optional<Hole> hole)
        : m_face(std::move(face)), m_settings(settings), m_hole(std::move(hole)),
          m_fields{{m_hole ? QStringLiteral("diameter") : QStringLiteral("offset"),
            m_hole ? QStringLiteral("Ø") : QStringLiteral("Δ"), QStringLiteral("mm"),
            m_hole ? 2 * m_hole->cylinder.Radius() : 0.}} {}

    QString id() const override { return m_hole ? QStringLiteral("holeDiameter") : QStringLiteral("faceOffset"); }
    QString label() const override { return m_hole ? message("Hole diameter") : message("Plane offset"); }
    const std::vector<Field>& fields() const override { return m_fields; }
    bool isUnchanged(const Values& values) const override {
        return std::abs(values.value(m_fields.front().id) - m_fields.front().value) <= tolerance;
    }
    Preview selectionRegion() const override {
        try {
            return region({m_face}, m_settings.linearDeflectionMm);
        } catch (const Standard_Failure&) {
            return {};
        }
    }
    // Face previews use the exact same result that is committed. Use the
    // captured definition and a cancellable background job.
    Preview preparePreview(const CadAssemblyDB::Definition& definition, const Values& values,
                           const std::atomic_bool& cancelled) const override {
        Preview preview;
        try {
            const auto it = values.constFind(m_fields.front().id);
            if (it == values.cend() || !std::isfinite(*it) || (m_hole && *it <= tolerance * 2)) {
                preview.error = m_hole ? message("Enter a positive hole diameter.") : message("Enter a valid plane offset.");
                return preview;
            }
            if (cancelled.load()) return {};
            const auto original = singleSolid(*definition.localShape);
            if (original.IsNull()) return {};
            BRepBuilderAPI_Copy copy(original, true, false);
            const auto input = validSolid(copy.Shape());
            const auto face = TopoDS::Face(copy.ModifiedShape(m_face));
            Result result;
            std::vector<TopoDS_Face> changed;
            if (m_hole) {
                const auto radius = *it / 2;
                const auto output = resize(input, *m_hole, radius);
                const auto wall = resizedWall(output, *m_hole, radius);
                TopTools_IndexedMapOfShape seamVertices;
                TopExp::MapShapes(face, TopAbs_VERTEX, seamVertices);
                result = finish(definition, copy, output, [&](const auto& p, const auto& v) {
                    if (!seamVertices.Contains(v)) return p;
                    const auto center = onAxis(m_hole->cylinder, axisParameter(m_hole->cylinder, p));
                    return center.Translated(gp_Vec(center, p) * (radius / m_hole->cylinder.Radius()));
                }, {}, cancelled, m_settings);
                changed = facesTouching(output, wall);
            } else {
                const auto plane = BRepAdaptor_Surface(m_face).Plane();
                gp_Vec normal(plane.Axis().Direction());
                if (m_face.Orientation() == TopAbs_REVERSED) normal.Reverse();
                const auto shift = normal * *it;
                BRepOffset_MakeOffset offset;
                offset.Initialize(input, *it, Precision::Confusion(), BRepOffset_Skin,
                    false, false, GeomAbs_Intersection, false);
                for (TopExp_Explorer f(input, TopAbs_FACE); f.More(); f.Next())
                    if (!f.Current().IsSame(face)) offset.SetOffsetOnFace(TopoDS::Face(f.Current()), 0.);
                offset.MakeOffsetShape();
                if (!offset.IsDone()) throw std::runtime_error("Open CASCADE could not offset the selected plane.");
                auto output = validSolid(offset.Shape());
                if ((volume(output) - volume(input)) * *it <= 0)
                    throw std::runtime_error("The offset would collapse or invert the part.");
                const auto movedFace = findPlane(output, plane.Translated(shift));
                TopTools_IndexedMapOfShape movedVertices;
                TopExp::MapShapes(face, TopAbs_VERTEX, movedVertices);
                result = finish(definition, copy, output, [&](const auto& p, const auto& v) {
                    return movedVertices.Contains(v) ? p.Translated(shift) : p;
                }, [&](const auto& vertex, const auto& vertices) {
                    TopTools_IndexedMapOfShape candidates;
                    for (const auto& v : offset.Generated(vertex))
                        if (v.ShapeType() == TopAbs_VERTEX && vertices.Contains(v)) candidates.Add(v);
                    for (const auto& v : offset.Modified(vertex))
                        if (v.ShapeType() == TopAbs_VERTEX && vertices.Contains(v)) candidates.Add(v);
                    return candidates.Extent() == 1 ? vertices.FindIndex(candidates(1)) : 0;
                }, cancelled, m_settings);
                changed = facesTouching(output, movedFace);
            }
            if (!result.definition || !result.mesh || cancelled.load()) return {};
            preview = region(changed, m_settings.linearDeflectionMm);
            preview.valid = true;
            preview.prepared = std::make_shared<Result>(std::move(result));
        } catch (const Standard_Failure& failure) {
            preview.error = QString::fromUtf8(failure.GetMessageString());
            if (preview.error.isEmpty()) preview.error = message("Open CASCADE rejected the CAD edit.");
        } catch (const std::exception& failure) {
            preview.error = QString::fromUtf8(failure.what());
        }
        return preview;
    }

private:
    TopoDS_Face m_face;
    CadAssemblyDB::MeshSettings m_settings;
    std::optional<Hole> m_hole;
    std::vector<Field> m_fields;
};
} // namespace

int pickFace(const CadAssemblyDB::Definition& definition, const Eigen::Vector3d& origin,
             const Eigen::Vector3d& direction) {
    if (!definition.localShape || !origin.allFinite() || !direction.allFinite() ||
        direction.squaredNorm() <= Precision::SquareConfusion()) return 0;
    try {
        IntCurvesFace_ShapeIntersector hit;
        hit.Load(*definition.localShape, Precision::Confusion());
        hit.PerformNearest(gp_Lin(gp_Pnt(origin.x(), origin.y(), origin.z()),
            gp_Dir(direction.x(), direction.y(), direction.z())), 0., Precision::Infinite());
        if (!hit.IsDone() || !hit.NbPnt()) return 0;
        TopTools_IndexedMapOfShape faces;
        TopExp::MapShapes(*definition.localShape, TopAbs_FACE, faces);
        return faces.FindIndex(hit.Face(1));
    } catch (const Standard_Failure&) {
        return 0;
    }
}

std::shared_ptr<const CadPointEdit::Operation> makeOperation(
    const CadAssemblyDB::Definition& definition, int faceIndex, const CadAssemblyDB::MeshSettings& settings) {
    if (!definition.localShape || faceIndex <= 0) return {};
    try {
        auto solid = singleSolid(*definition.localShape);
        if (solid.IsNull() || !BRepLib::OrientClosedSolid(solid)) return {};
        TopTools_IndexedMapOfShape faces, orientedFaces;
        TopExp::MapShapes(*definition.localShape, TopAbs_FACE, faces);
        TopExp::MapShapes(solid, TopAbs_FACE, orientedFaces);
        if (faceIndex > faces.Extent() || !orientedFaces.Contains(faces(faceIndex))) return {};
        const auto face = TopoDS::Face(orientedFaces(orientedFaces.FindIndex(faces(faceIndex))));
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() == GeomAbs_Plane) return std::make_shared<FaceOperation>(face, settings, std::nullopt);
        const auto hole = throughHole(solid, face);
        return hole ? std::make_shared<FaceOperation>(face, settings, hole) : nullptr;
    } catch (const Standard_Failure&) {
        return {};
    }
}
} // namespace CadFaceEdit
