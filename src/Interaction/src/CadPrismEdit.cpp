#include "CadPrismEdit.hpp"
#include "StepImportReader.hpp"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <ElCLib.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>

#include <vtkCellArray.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>

#include <QCoreApplication>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace CadPrismEdit {

struct Profile {
    struct Hole {
        gp_Circ circle;
        gp_Pnt seam;
    };

    TopoDS_Solid original;
    std::vector<gp_Pnt> corners;
    std::vector<Hole> holes;
    gp_Dir direction;
    double height{};
    std::size_t movedCorner{};
};

namespace {

constexpr double kTolerance = 1e-5;
constexpr double kTwoPi = 6.2831853071795864769;

Eigen::Vector3d vector(const gp_Pnt& point) {
    return {point.X(), point.Y(), point.Z()};
}

int matchVertex(const TopTools_IndexedMapOfShape& vertices, const gp_Pnt& point) {
    int match = 0;
    for (int i = 1; i <= vertices.Extent(); ++i) {
        if (BRep_Tool::Pnt(TopoDS::Vertex(vertices(i))).Distance(point) > kTolerance) continue;
        if (match) return 0;
        match = i;
    }
    return match;
}

double signedArea(const Profile& profile) {
    const gp_Vec normal(profile.direction);
    const auto& origin = profile.corners.front();
    double area = 0;
    for (std::size_t i = 1; i + 1 < profile.corners.size(); ++i)
        area += gp_Vec(origin, profile.corners[i]).Crossed(
            gp_Vec(origin, profile.corners[i + 1])).Dot(normal) / 2;
    return area;
}

bool validSection(const Profile& profile) {
    const auto& points = profile.corners;
    const gp_Vec normal(profile.direction);
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto next = (i + 1) % points.size();
        const gp_Vec edge(points[i], points[next]);
        if (edge.Magnitude() <= kTolerance) return false;
        const auto inward = normal.Crossed(edge).Normalized();
        // Strict support lines establish a simple convex polygon, including
        // the case where an attempted drag crosses a non-adjacent edge.
        for (std::size_t j = 0; j < points.size(); ++j)
            if (j != i && j != next && gp_Vec(points[i], points[j]).Dot(inward) <= kTolerance)
                return false;
        for (const auto& hole : profile.holes)
            if (gp_Vec(points[i], hole.circle.Location()).Dot(inward) <= hole.circle.Radius() + kTolerance)
                return false;
    }
    for (std::size_t i = 0; i < profile.holes.size(); ++i) {
        const auto& a = profile.holes[i].circle;
        for (std::size_t j = i + 1; j < profile.holes.size(); ++j) {
            const auto& b = profile.holes[j].circle;
            if (a.Location().Distance(b.Location()) <= a.Radius() + b.Radius() + kTolerance)
                return false;
        }
    }
    return true;
}

std::optional<Profile> readCap(const TopoDS_Solid& solid, const TopoDS_Face& cap,
                              const TopTools_IndexedMapOfShape& vertices, int faceCount,
                              const gp_Pnt& selected) {
    const BRepAdaptor_Surface surface(cap);
    if (surface.GetType() != GeomAbs_Plane) return std::nullopt;
    const auto plane = surface.Plane();
    Profile profile;
    profile.original = solid;
    profile.direction = plane.Axis().Direction();
    const gp_Vec normal(profile.direction);
    double minDepth = 0, maxDepth = 0;
    for (int i = 1; i <= vertices.Extent(); ++i) {
        const auto p = BRep_Tool::Pnt(TopoDS::Vertex(vertices(i)));
        const auto depth = gp_Vec(plane.Location(), p).Dot(normal);
        minDepth = std::min(minDepth, depth);
        maxDepth = std::max(maxDepth, depth);
    }
    if (minDepth < -kTolerance && maxDepth > kTolerance) return std::nullopt;
    if (minDepth < -kTolerance) profile.direction.Reverse();
    profile.height = std::max(maxDepth, -minDepth);
    if (profile.height <= kTolerance) return std::nullopt;
    const auto sweep = gp_Vec(profile.direction) * profile.height;

    const auto outer = BRepTools::OuterWire(cap);
    if (outer.IsNull()) return std::nullopt;
    for (BRepTools_WireExplorer it(outer, cap); it.More(); it.Next()) {
        if (BRepAdaptor_Curve(it.Current()).GetType() != GeomAbs_Line || it.CurrentVertex().IsNull())
            return std::nullopt;
        profile.corners.push_back(BRep_Tool::Pnt(it.CurrentVertex()));
    }
    if (profile.corners.size() < 3) return std::nullopt;
    if (signedArea(profile) < 0) std::reverse(profile.corners.begin(), profile.corners.end());

    for (TopExp_Explorer it(cap, TopAbs_WIRE); it.More(); it.Next()) {
        const auto wire = TopoDS::Wire(it.Current());
        if (wire.IsSame(outer)) continue;
        TopExp_Explorer edges(wire, TopAbs_EDGE);
        if (!edges.More()) return std::nullopt;
        const auto edge = TopoDS::Edge(edges.Current());
        edges.Next();
        if (edges.More()) return std::nullopt;
        const BRepAdaptor_Curve curve(edge);
        const auto seam = TopExp::FirstVertex(edge);
        if (curve.GetType() != GeomAbs_Circle || seam.IsNull() ||
            !seam.IsSame(TopExp::LastVertex(edge)) ||
            std::abs(curve.LastParameter() - curve.FirstParameter() - kTwoPi) > kTolerance)
            return std::nullopt;
        const auto circle = curve.Circle();
        if (!circle.Axis().Direction().IsParallel(profile.direction, kTolerance) ||
            circle.Radius() <= kTolerance) return std::nullopt;
        profile.holes.push_back({circle, BRep_Tool::Pnt(seam)});
    }

    if (faceCount != int(2 + profile.corners.size() + profile.holes.size()) ||
        vertices.Extent() != int(2 * (profile.corners.size() + profile.holes.size())) ||
        !validSection(profile)) return std::nullopt;

    const auto hasPair = [&](const gp_Pnt& point) {
        return matchVertex(vertices, point) && matchVertex(vertices, point.Translated(sweep));
    };
    for (const auto& hole : profile.holes)
        if (!hasPair(hole.seam)) return std::nullopt;
    std::optional<std::size_t> corner;
    for (std::size_t i = 0; i < profile.corners.size(); ++i) {
        const auto& point = profile.corners[i];
        if (!hasPair(point)) return std::nullopt;
        if (point.Distance(selected) <= kTolerance || point.Translated(sweep).Distance(selected) <= kTolerance) {
            if (corner) return std::nullopt;
            corner = i;
        }
    }
    if (!corner) return std::nullopt;
    profile.movedCorner = *corner;
    return profile;
}

TopoDS_Shape sweep(const Profile& profile) {
    BRepBuilderAPI_MakePolygon outer;
    for (const auto& point : profile.corners) outer.Add(point);
    outer.Close();
    if (!outer.IsDone()) throw std::runtime_error("Cannot close the edited CAD outline.");

    const gp_Pln plane(profile.corners.front(), profile.direction);
    BRepBuilderAPI_MakeFace section(plane, outer.Wire(), true);
    if (!section.IsDone()) throw std::runtime_error("Cannot build the edited CAD section.");
    for (const auto& hole : profile.holes) {
        const auto angle = ElCLib::Parameter(hole.circle, hole.seam);
        BRepBuilderAPI_MakeEdge edge(hole.circle, angle, angle + kTwoPi);
        if (!edge.IsDone()) throw std::runtime_error("Cannot rebuild the preserved CAD hole.");
        TopoDS_Wire wire = BRepBuilderAPI_MakeWire(edge.Edge()).Wire();
        if (hole.circle.Axis().Direction().Dot(profile.direction) > 0) wire.Reverse();
        section.Add(wire);
    }
    if (!BRepCheck_Analyzer(section.Face(), true).IsValid())
        throw std::runtime_error("The CAD section is invalid.");
    BRepPrimAPI_MakePrism prism(section.Face(), gp_Vec(profile.direction) * profile.height, false, true);
    const auto shape = prism.Shape();
    if (!prism.IsDone() || shape.ShapeType() != TopAbs_SOLID ||
        !BRepCheck_Analyzer(shape, true).IsValid())
        throw std::runtime_error("The edited CAD body is not a valid closed solid.");
    return shape;
}

double volume(const TopoDS_Shape& solid) {
    GProp_GProps properties;
    BRepGProp::VolumeProperties(solid, properties, true);
    return properties.Mass();
}

bool sameVolume(double first, double second) {
    return first > 0 && second > 0 &&
        std::abs(first - second) <= std::max(first, second) * 1e-7;
}

void verifyPrism(const Profile& profile) {
    const auto reconstructed = sweep(profile);
    // Boolean operations act on independent topology, even when the input
    // definition is shared across occurrences or stored in undo history.
    auto original = TopoDS::Solid(BRepBuilderAPI_Copy(profile.original, true, false).Shape());
    if (!BRepLib::OrientClosedSolid(original) || !BRepCheck_Analyzer(original, true).IsValid())
        throw std::runtime_error("The source CAD body is invalid.");
    const auto sourceVolume = volume(original);
    TopTools_ListOfShape arguments, tools;
    arguments.Append(original);
    tools.Append(reconstructed);
    BRepAlgoAPI_Common common;
    common.SetArguments(arguments);
    common.SetTools(tools);
    common.SetNonDestructive(true);
    common.Build();
    if (!common.IsDone() || common.HasErrors() ||
        !sameVolume(sourceVolume, volume(reconstructed)) ||
        !sameVolume(sourceVolume, volume(common.Shape())))
        throw std::runtime_error("The source body is not a supported straight extrusion.");
}

} // namespace

std::optional<Plan> prepare(const CadAssemblyDB::Definition& definition, int sourceVertex) {
    const auto point = std::find_if(definition.points.begin(), definition.points.end(),
        [&](const auto& item) { return item.sourceVertex == sourceVertex; });
    if (point == definition.points.end() || !point->topologyVertex || !definition.localShape)
        return std::nullopt;
    try {
        TopTools_IndexedMapOfShape solids, vertices, faces;
        TopExp::MapShapes(*definition.localShape, TopAbs_SOLID, solids);
        TopExp::MapShapes(*definition.localShape, TopAbs_VERTEX, vertices);
        TopExp::MapShapes(*definition.localShape, TopAbs_FACE, faces);
        if (solids.Extent() != 1 || point->topologyVertex > vertices.Extent()) return std::nullopt;
        const auto vertex = TopoDS::Vertex(vertices(point->topologyVertex));
        const auto selected = BRep_Tool::Pnt(vertex);
        const auto& xyz = point->localMm;
        if (selected.Distance(gp_Pnt(xyz[0], xyz[1], xyz[2])) > kTolerance) return std::nullopt;
        const auto solid = TopoDS::Solid(solids(1));
        std::optional<Profile> best;
        bool ambiguous = false;
        for (int i = 1; i <= faces.Extent(); ++i) {
            const auto face = TopoDS::Face(faces(i));
            TopExp_Explorer faceVertex(face, TopAbs_VERTEX);
            while (faceVertex.More() && !faceVertex.Current().IsSame(vertex)) faceVertex.Next();
            if (!faceVertex.More()) continue;
            auto cap = readCap(solid, face, vertices, faces.Extent(), selected);
            if (!cap) continue;
            if (!best || cap->height < best->height - kTolerance) {
                best = std::move(cap);
                ambiguous = false;
            } else if (std::abs(best->height - cap->height) <= kTolerance &&
                       !best->direction.IsParallel(cap->direction, kTolerance)) {
                ambiguous = true;
            }
        }
        if (!best || ambiguous) return std::nullopt;
        const auto dir = best->direction;
        return Plan{std::make_shared<const Profile>(std::move(*best)),
                    {dir.X(), dir.Y(), dir.Z()}, vector(selected)};
    } catch (const Standard_Failure&) {
        return std::nullopt;
    }
}

Preview preview(const Plan& plan, const Eigen::Vector3d& target) {
    Preview result;
    const Eigen::Vector3d delta = target - plan.anchor;
    if (!delta.allFinite() || std::abs(delta.dot(plan.normal)) > kTolerance) return result;

    auto profile = *plan.profile;
    profile.corners[profile.movedCorner].Translate(gp_Vec(delta.x(), delta.y(), delta.z()));
    result.valid = validSection(profile);
    const auto count = profile.corners.size();
    const auto corner = profile.movedCorner;
    const Eigen::Vector3d extrusion = plan.normal * profile.height;
    const Eigen::Vector3d moved = vector(profile.corners[corner]);
    const Eigen::Vector3d previous = vector(profile.corners[(corner + count - 1) % count]);
    const Eigen::Vector3d next = vector(profile.corners[(corner + 1) % count]);
    result.outline = {{previous, moved}, {moved, next}, {moved, moved + extrusion},
                      {previous + extrusion, moved + extrusion}, {moved + extrusion, next + extrusion}};
    if (!result.valid) return result;

    // Only the two walls meeting at the moving corner change their surface.
    // The caps keep their planes; their changed boundary edges are in outline.
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    vtkNew<vtkCellArray> cells;
    const auto append = [&](const Eigen::Vector3d& p) {
        return points->InsertNextPoint(p.x(), p.y(), p.z());
    };
    const auto wall = [&](const Eigen::Vector3d& a, const Eigen::Vector3d& b) {
        const vtkIdType quad[] = {append(a), append(b), append(b + extrusion), append(a + extrusion)};
        cells->InsertNextCell(4, quad);
    };
    wall(previous, moved);
    wall(moved, next);
    result.surface = vtkSmartPointer<vtkPolyData>::New();
    result.surface->SetPoints(points);
    result.surface->SetPolys(cells);
    return result;
}

Result rebuild(const CadAssemblyDB::Definition& definition, const Plan& plan,
               const Eigen::Vector3d& target, const std::atomic_bool& cancelled,
               const CadAssemblyDB::MeshSettings& settings) {
    try {
        const Eigen::Vector3d delta = target - plan.anchor;
        if (!delta.allFinite() || std::abs(delta.dot(plan.normal)) > kTolerance)
            throw std::runtime_error("The target must lie in the CAD section plane.");
        if (cancelled.load()) return {};
        auto profile = *plan.profile;
        const auto from = profile.corners[profile.movedCorner];
        const gp_Vec offset(delta.x(), delta.y(), delta.z());
        profile.corners[profile.movedCorner].Translate(offset);
        if (!validSection(profile))
            throw std::runtime_error("The target would cross an edge or hole, or collapse the CAD outline.");
        verifyPrism(*plan.profile);
        if (cancelled.load()) return {};
        auto shape = sweep(profile);
        double sectionArea = signedArea(profile);
        for (const auto& hole : profile.holes)
            sectionArea -= kTwoPi / 2 * std::pow(hole.circle.Radius(), 2);
        if (!sameVolume(volume(shape), sectionArea * profile.height))
            throw std::runtime_error("The edited CAD body does not preserve its section and holes.");

        TopTools_IndexedMapOfShape vertices;
        TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);
        auto edited = std::make_shared<CadAssemblyDB::Definition>(definition);
        const auto opposite = from.Translated(gp_Vec(profile.direction) * profile.height);
        for (auto& point : edited->points) {
            gp_Pnt expected(point.localMm[0], point.localMm[1], point.localMm[2]);
            if (expected.Distance(from) <= kTolerance || expected.Distance(opposite) <= kTolerance)
                expected.Translate(offset);
            point.topologyVertex = matchVertex(vertices, expected);
            if (!point.topologyVertex)
                throw std::runtime_error("The edited solid lost a source vertex correspondence.");
            const auto actual = BRep_Tool::Pnt(TopoDS::Vertex(vertices(point.topologyVertex)));
            point.localMm = {actual.X(), actual.Y(), actual.Z()};
        }
        auto mesh = StepImport::meshSolid(shape, cancelled, settings);
        if (cancelled.load()) return {};
        edited->localShape = std::make_shared<const TopoDS_Shape>(shape);
        edited->workingDefinitionId = QUuid::createUuid();
        return {std::move(edited), std::move(mesh), {}};
    } catch (const Standard_Failure& error) {
        return {{}, {}, QString::fromUtf8(error.GetMessageString() ? error.GetMessageString() : "Open CASCADE rejected the CAD edit")};
    } catch (const std::exception& error) {
        return {{}, {}, QString::fromUtf8(error.what())};
    }
}

namespace {

class SectionCornerOperation final : public CadPointEdit::Operation {
public:
    explicit SectionCornerOperation(Plan plan) : m_plan(std::move(plan)) {
        using Eigen::Vector3d;
        Eigen::Index lockedAxis{};
        m_plan.normal.cwiseAbs().maxCoeff(&lockedAxis);
        const auto translate = [](const char* text) { return QCoreApplication::translate("CadPointEdit", text); };
        if (m_plan.normal.cross(Vector3d::Unit(lockedAxis)).norm() < 1.e-10) {
            const std::array<QString, 3> axisNames{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
            std::size_t field = 0;
            for (int axis = 0; axis < 3; ++axis) {
                if (axis == lockedAxis) continue;
                m_axes[field++] = Vector3d::Unit(axis);
                const auto& name = axisNames[axis];
                m_fields.push_back({name.toLower(), name, QStringLiteral("mm"), m_plan.anchor[axis]});
            }
            m_constraint = translate("%1 is fixed. The opposite corner moves with this point.").arg(axisNames[lockedAxis]);
        } else {
            Eigen::Index referenceAxis{};
            m_plan.normal.cwiseAbs().minCoeff(&referenceAxis);
            const auto reference = Vector3d::Unit(referenceAxis);
            const Vector3d normal = m_plan.normal[lockedAxis] < 0 ? -m_plan.normal : m_plan.normal;
            m_axes[0] = (reference - normal * reference.dot(normal)).normalized();
            m_axes[1] = normal.cross(m_axes[0]).normalized();
            m_fields.push_back({QStringLiteral("u"), QStringLiteral("U"), QStringLiteral("mm"), m_plan.anchor.dot(m_axes[0])});
            m_fields.push_back({QStringLiteral("v"), QStringLiteral("V"), QStringLiteral("mm"), m_plan.anchor.dot(m_axes[1])});
            m_constraint = translate("U and V are measured in the local section plane. The opposite corner moves with this point.");
        }
    }

    QString label() const override {
        return QCoreApplication::translate("CadPointEdit", "Move section corner");
    }
    QString constraintDescription() const override { return m_constraint; }
    const std::vector<CadPointEdit::Field>& fields() const override { return m_fields; }

    CadPointEdit::Values fromLocalPosition(const Eigen::Vector3d& point) const override {
        return {{m_fields[0].id, point.dot(m_axes[0])}, {m_fields[1].id, point.dot(m_axes[1])}};
    }

    bool isUnchanged(const CadPointEdit::Values& values) const override {
        const auto point = target(values);
        if (!point) return false;
        const Eigen::Vector3d offset = *point - m_plan.anchor;
        if (offset.norm() <= kTolerance) return true;

        // Both ends of the edited extrusion edge enter the printable mesh
        // as float vertices, before the occurrence and bed transforms.
        const auto& profile = *m_plan.profile;
        const Eigen::Vector3d corner = vector(profile.corners[profile.movedCorner]);
        const Eigen::Vector3d paired = corner + m_plan.normal * profile.height;
        return corner.cast<float>() == (corner + offset).cast<float>() &&
            paired.cast<float>() == (paired + offset).cast<float>();
    }

    Preview preview(const CadPointEdit::Values& values) const override {
        const auto point = target(values);
        if (!point) {
            Preview result;
            result.error = QCoreApplication::translate("CadPointEdit", "Enter a valid value for every field.");
            return result;
        }
        Preview result;
        try {
            result = CadPrismEdit::preview(m_plan, *point);
        } catch (const Standard_Failure&) {
            result.valid = false;
        }
        result.marker = *point;
        if (!result.valid) {
            result.error = QCoreApplication::translate("CadPointEdit",
                "This position would intersect an edge or hole, or collapse the outline.");
        }
        return result;
    }

    Result rebuild(const CadAssemblyDB::Definition& definition, const CadPointEdit::Values& values,
                   const std::atomic_bool& cancelled, const CadAssemblyDB::MeshSettings& settings) const override {
        const auto point = target(values);
        if (!point)
            return {{}, {}, QCoreApplication::translate("CadPointEdit", "Enter a valid value for every field.")};
        return CadPrismEdit::rebuild(definition, m_plan, *point, cancelled, settings);
    }

private:
    std::optional<Eigen::Vector3d> target(const CadPointEdit::Values& values) const {
        if (values.size() != qsizetype(m_fields.size())) return std::nullopt;
        Eigen::Vector3d point = m_plan.anchor;
        for (std::size_t i = 0; i < m_fields.size(); ++i) {
            const auto found = values.constFind(m_fields[i].id);
            if (found == values.cend() || !std::isfinite(*found)) return std::nullopt;
            point += m_axes[i] * (*found - m_fields[i].value);
        }
        if (!point.allFinite() || point.cwiseAbs().maxCoeff() > std::numeric_limits<float>::max())
            return std::nullopt;
        return point;
    }

    Plan m_plan;
    std::array<Eigen::Vector3d, 2> m_axes;
    std::vector<CadPointEdit::Field> m_fields;
    QString m_constraint;
};

} // namespace

std::shared_ptr<const CadPointEdit::Operation> makeOperation(
    const CadAssemblyDB::Definition& definition, int sourceVertex) {
    auto plan = prepare(definition, sourceVertex);
    return plan ? std::make_shared<SectionCornerOperation>(std::move(*plan)) : nullptr;
}

} // namespace CadPrismEdit
