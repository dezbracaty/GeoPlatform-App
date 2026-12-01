#include "CadVertexEdit.hpp"

#include "CadEditGeometry.hpp"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Check.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_FindPlane.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepFill.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <Geom_Curve.hxx>
#include <Geom_Plane.hxx>
#include <Precision.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_DataMapOfShapeShape.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pln.hxx>

#include <vtkPolyData.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>

namespace CadVertexEdit {
namespace {
using namespace CadEditGeometry;
using CadPointEdit::Field;
using CadPointEdit::Preview;
using CadPointEdit::Values;

bool linear(const TopoDS_Edge& edge) {
    // Ruled patches can represent straight trims as two-pole spline curves.
    const BRepAdaptor_Curve curve(edge);
    return curve.GetType() == GeomAbs_Line ||
        ((curve.GetType() == GeomAbs_BSplineCurve || curve.GetType() == GeomAbs_BezierCurve) &&
         curve.Degree() == 1 && curve.NbPoles() == 2);
}

std::vector<TopoDS_Face> incidentFaces(const TopoDS_Solid& solid, const TopoDS_Vertex& vertex) {
    TopTools_IndexedDataMapOfShapeListOfShape ancestors;
    TopExp::MapShapesAndUniqueAncestors(solid, TopAbs_VERTEX, TopAbs_FACE, ancestors);
    std::vector<TopoDS_Face> faces;
    if (ancestors.Contains(vertex))
        for (const auto& face : ancestors.FindFromKey(vertex)) faces.push_back(TopoDS::Face(face));
    return faces;
}

bool hasInnerBoundary(const TopoDS_Face& face) {
    TopExp_Explorer wires(face, TopAbs_WIRE);
    if (!wires.More()) return false;
    wires.Next();
    return wires.More();
}

Eigen::Matrix3d dragProjection(const std::vector<TopoDS_Face>& faces) {
    std::vector<Eigen::Vector3d> normals;
    Eigen::Matrix3d projection = Eigen::Matrix3d::Identity();
    for (const auto& face : faces) {
        if (!hasInnerBoundary(face)) continue;
        const auto normal = BRepAdaptor_Surface(face).Plane().Axis().Direction();
        Eigen::Vector3d constraint(normal.X(), normal.Y(), normal.Z());
        for (const auto& unit : normals) constraint -= constraint.dot(unit) * unit;
        if (constraint.norm() <= Precision::Angular()) continue;
        constraint.normalize();
        normals.push_back(constraint);
        projection -= constraint * constraint.transpose();
    }
    return projection;
}

bool supported(const TopoDS_Solid& solid, const TopoDS_Vertex& vertex, const std::vector<TopoDS_Face>& faces) {
    TopTools_IndexedDataMapOfShapeListOfShape ancestors;
    TopExp::MapShapesAndUniqueAncestors(solid, TopAbs_VERTEX, TopAbs_EDGE, ancestors);
    if (!ancestors.Contains(vertex) || ancestors.FindFromKey(vertex).Extent() < 3) return false;
    for (const auto& item : ancestors.FindFromKey(vertex)) {
        const auto edge = TopoDS::Edge(item);
        if (BRep_Tool::Degenerated(edge) || BRep_Tool::IsClosed(edge) || !linear(edge)) return false;
    }
    return !faces.empty() && std::all_of(faces.begin(), faces.end(), [](const auto& face) {
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() == GeomAbs_Plane) return true;
        // A four-sided bilinear patch is editable again under the same boundary
        // constraints. Analytic curved faces and general freeform supports have
        // different editing semantics and retain their source points.
        return !hasInnerBoundary(face) &&
            (surface.GetType() == GeomAbs_BSplineSurface || surface.GetType() == GeomAbs_BezierSurface) &&
            surface.UDegree() == 1 && surface.VDegree() == 1 &&
            surface.NbUPoles() == 2 && surface.NbVPoles() == 2;
    });
}

using EdgeChanges = TopTools_DataMapOfShapeShape;

TopoDS_Wire rebuildWire(const TopoDS_Wire& wire, const TopoDS_Face& owner, const EdgeChanges& changes) {
    BRepBuilderAPI_MakeWire maker;
    int count = 0;
    for (BRepTools_WireExplorer it(wire, owner); it.More(); it.Next()) {
        const auto edge = it.Current();
        const auto replacement = changes.IsBound(edge)
            ? TopoDS::Edge(changes.Find(edge).Oriented(edge.Orientation())) : edge;
        maker.Add(replacement);
        if (!maker.IsDone()) throw std::runtime_error("The new face boundary cannot be connected.");
        ++count;
    }
    int expected = 0;
    for (TopExp_Explorer it(wire, TopAbs_EDGE); it.More(); it.Next()) ++expected;
    if (count != expected || !maker.IsDone() || !BRep_Tool::IsClosed(maker.Wire()))
        throw std::runtime_error("The new face boundary is open.");
    return maker.Wire();
}

TopoDS_Face rebuildFace(const TopoDS_Face& original, const EdgeChanges& changes, const gp_Pnt& target) {
    const auto face = TopoDS::Face(original.Oriented(TopAbs_FORWARD));
    const auto oldOuter = BRepTools::OuterWire(face);
    if (oldOuter.IsNull()) throw std::runtime_error("The adjacent face has no outer boundary.");
    const auto outer = rebuildWire(oldOuter, face, changes);
    std::vector<TopoDS_Wire> holes;
    for (TopExp_Explorer it(face, TopAbs_WIRE); it.More(); it.Next()) {
        if (!oldOuter.IsSame(it.Current())) holes.push_back(rebuildWire(TopoDS::Wire(it.Current()), face, changes));
    }

    const BRepAdaptor_Surface originalSurface(face);
    if (originalSurface.GetType() == GeomAbs_Plane &&
        originalSurface.Plane().Distance(target) <= Precision::Confusion()) {
        BRepBuilderAPI_MakeFace maker(originalSurface.Plane(), outer, true);
        for (const auto& hole : holes) maker.Add(hole);
        if (!maker.IsDone()) throw std::runtime_error("The adjacent planar face could not be rebuilt.");
        return maker.Face();
    }
    if (!holes.empty())
        throw std::runtime_error("This move would take a face with inner boundaries off its plane.");

    const BRepBuilderAPI_FindPlane plane(outer, Precision::Confusion());
    if (plane.Found()) {
        BRepBuilderAPI_MakeFace maker(plane.Plane()->Pln(), outer, true);
        if (!maker.IsDone()) throw std::runtime_error("The adjacent planar face could not be rebuilt.");
        return maker.Face();
    }

    std::vector<TopoDS_Edge> boundary;
    for (BRepTools_WireExplorer it(outer); it.More(); it.Next()) boundary.push_back(it.Current());
    // Same OCCT ruled-surface primitive used by FreeCAD Part. Opposite edges
    // follow the same direction so their end connectors are the two other edges.
    if (boundary.size() == 4 && std::all_of(boundary.begin(), boundary.end(), linear))
        return BRepFill::Face(boundary[0], TopoDS::Edge(boundary[2].Reversed()));

    throw std::runtime_error("This boundary cannot be rebuilt as an editable planar or bilinear face.");
}

std::vector<int> matchVertices(const TopTools_IndexedMapOfShape& before,
    const TopTools_IndexedMapOfShape& after, const TopoDS_Vertex& selected, const gp_Pnt& target) {
    if (before.Extent() != after.Extent())
        throw std::runtime_error("The edit changed the number of CAD vertices.");
    struct Candidate {
        gp_Pnt position;
        int index;
    };
    std::vector<Candidate> ordered;
    ordered.reserve(after.Extent());
    for (int i = 1; i <= after.Extent(); ++i)
        ordered.push_back({BRep_Tool::Pnt(TopoDS::Vertex(after(i))), i});
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        return a.position.X() < b.position.X();
    });
    std::vector<int> mapping(before.Extent() + 1);
    std::vector<bool> used(after.Extent() + 1);
    for (int i = 1; i <= before.Extent(); ++i) {
        const auto vertex = TopoDS::Vertex(before(i));
        const auto expected = vertex.IsSame(selected) ? target : BRep_Tool::Pnt(vertex);
        const auto start = std::lower_bound(ordered.begin(), ordered.end(), expected.X() - tolerance,
            [](const auto& candidate, double x) { return candidate.position.X() < x; });
        for (auto it = start; it != ordered.end() && it->position.X() <= expected.X() + tolerance; ++it) {
            if (it->position.Distance(expected) > tolerance) continue;
            if (mapping[i] || used[it->index])
                throw std::runtime_error("The edit cannot preserve unique CAD vertex identities.");
            mapping[i] = it->index;
        }
        if (!mapping[i])
            throw std::runtime_error("The edited solid does not preserve the expected vertex positions.");
        used[mapping[i]] = true;
    }
    return mapping;
}

struct FaceChange {
    TopoDS_Face before;
    TopoDS_Face after;
    bool edited;
};
struct Rebuilt {
    TopoDS_Solid solid;
    std::vector<FaceChange> faces;
};

using EdgeEnds = std::pair<int, int>;
using WireEdges = std::vector<EdgeEnds>;

EdgeEnds edgeEnds(const TopoDS_Edge& edge, const TopTools_IndexedMapOfShape& vertices,
                  const std::vector<int>& mapping) {
    TopoDS_Vertex first, last;
    TopExp::Vertices(edge, first, last);
    auto a = vertices.FindIndex(first), b = vertices.FindIndex(last);
    if (!mapping.empty()) {
        a = mapping[a];
        b = mapping[b];
    }
    return {std::min(a, b), std::max(a, b)};
}

auto wireLayout(const TopoDS_Face& face, const TopTools_IndexedMapOfShape& vertices,
                const std::vector<int>& mapping) {
    const auto outer = BRepTools::OuterWire(face);
    WireEdges border;
    std::vector<WireEdges> holes;
    for (TopExp_Explorer wire(face, TopAbs_WIRE); wire.More(); wire.Next()) {
        WireEdges edges;
        for (TopExp_Explorer edge(wire.Current(), TopAbs_EDGE); edge.More(); edge.Next())
            edges.push_back(edgeEnds(TopoDS::Edge(edge.Current()), vertices, mapping));
        std::sort(edges.begin(), edges.end());
        if (wire.Current().IsSame(outer)) border = std::move(edges);
        else holes.push_back(std::move(edges));
    }
    std::sort(holes.begin(), holes.end());
    return std::make_pair(std::move(border), std::move(holes));
}

struct CurveTrim {
    Handle(Geom_Curve) curve;
    TopLoc_Location location;
    double first{}, last{};

    bool operator==(const CurveTrim& other) const {
        return curve == other.curve && location.IsEqual(other.location) &&
            std::abs(first - other.first) <= Precision::PConfusion() &&
            std::abs(last - other.last) <= Precision::PConfusion();
    }
};

using EdgeIncidence = std::map<std::pair<EdgeEnds, std::vector<int>>, std::vector<CurveTrim>>;

EdgeIncidence edgeIncidence(const TopoDS_Solid& solid, const TopTools_IndexedMapOfShape& faces,
    const TopTools_IndexedMapOfShape& vertices, const std::vector<int>& mapping) {
    TopTools_IndexedDataMapOfShapeListOfShape owners;
    TopExp::MapShapesAndUniqueAncestors(solid, TopAbs_EDGE, TopAbs_FACE, owners);
    EdgeIncidence result;
    for (int i = 1; i <= owners.Extent(); ++i) {
        const auto edge = TopoDS::Edge(owners.FindKey(i));
        std::vector<int> incident;
        for (const auto& face : owners.FindFromIndex(i)) incident.push_back(faces.FindIndex(face));
        std::sort(incident.begin(), incident.end());
        CurveTrim trim;
        // Untouched curved boundaries must retain their exact curve and span.
        // A straight edge is already determined by its two end vertices.
        if (!BRep_Tool::Degenerated(edge) && !linear(edge))
            trim.curve = BRep_Tool::Curve(edge, trim.location, trim.first, trim.last);
        result[{edgeEnds(edge, vertices, mapping), std::move(incident)}].push_back(std::move(trim));
    }
    return result;
}

void verifyTopology(const TopoDS_Solid& input, const Rebuilt& output,
    const TopTools_IndexedMapOfShape& copiedVertices, const TopTools_IndexedMapOfShape& updatedVertices,
    const std::vector<int>& mapping) {
    TopTools_IndexedMapOfShape beforeFaces, afterFaces;
    for (const auto& face : output.faces) {
        beforeFaces.Add(face.before);
        afterFaces.Add(face.after);
        if (wireLayout(face.before, copiedVertices, mapping) != wireLayout(face.after, updatedVertices, {}))
            throw std::runtime_error("The move would change the face boundaries or holes.");
        if (!face.edited) {
            TopLoc_Location before, after;
            const auto oldSurface = BRep_Tool::Surface(face.before, before);
            const auto newSurface = BRep_Tool::Surface(face.after, after);
            if (oldSurface != newSurface || !before.IsEqual(after))
                throw std::runtime_error("The move would change an unrelated CAD face.");
        }
    }
    const auto before = edgeIncidence(input, beforeFaces, copiedVertices, mapping);
    auto after = edgeIncidence(output.solid, afterFaces, updatedVertices, {});
    if (before.size() != after.size())
        throw std::runtime_error("The move would change the edge-to-face connections.");
    for (const auto& [key, curves] : before) {
        const auto entry = after.find(key);
        if (entry == after.end() || entry->second.size() != curves.size())
            throw std::runtime_error("The move would change the edge-to-face connections.");
        for (const auto& trim : curves) {
            const auto paired = std::find(entry->second.begin(), entry->second.end(), trim);
            if (paired == entry->second.end())
                throw std::runtime_error("The move would change an untouched curved boundary.");
            entry->second.erase(paired);
        }
    }
}

Rebuilt rebuild(const TopoDS_Solid& input, const TopoDS_Vertex& selected,
    const gp_Pnt& target, const std::atomic_bool& cancelled) {
    const auto replacement = BRepBuilderAPI_MakeVertex(target).Vertex();
    const auto affectedFaces = incidentFaces(input, selected);
    TopTools_IndexedDataMapOfShapeListOfShape neighbors;
    TopExp::MapShapesAndUniqueAncestors(input, TopAbs_VERTEX, TopAbs_EDGE, neighbors);
    EdgeChanges changes;
    for (const auto& item : neighbors.FindFromKey(selected)) {
        const auto edge = TopoDS::Edge(item.Oriented(TopAbs_FORWARD));
        TopoDS_Vertex first, last;
        TopExp::Vertices(edge, first, last);
        if (first.IsSame(selected)) first = replacement;
        else last = replacement;
        BRepBuilderAPI_MakeEdge maker(first, last);
        if (!maker.IsDone()) throw std::runtime_error("The move would collapse an adjacent edge.");
        changes.Bind(edge, maker.Edge());
    }

    BRepBuilderAPI_Sewing sewing(tolerance);
    std::vector<FaceChange> faces;
    for (TopExp_Explorer it(input, TopAbs_FACE); it.More(); it.Next()) {
        if (cancelled.load()) return {};
        const auto face = TopoDS::Face(it.Current());
        const bool edited = std::any_of(affectedFaces.begin(), affectedFaces.end(),
            [&](const auto& affected) { return affected.IsSame(face); });
        const auto replacement = edited ? rebuildFace(face, changes, target) : face;
        faces.push_back({face, replacement, edited});
        sewing.Add(replacement);
    }
    sewing.Perform();
    if (cancelled.load()) return {};
    const auto& shell = sewing.SewedShape();
    if (shell.IsNull() || shell.ShapeType() != TopAbs_SHELL ||
        sewing.NbFreeEdges() || sewing.NbMultipleEdges() || sewing.NbDeletedFaces())
        throw std::runtime_error("The edited faces do not form a single closed shell.");
    BRepBuilderAPI_MakeSolid maker(TopoDS::Shell(shell));
    auto body = validSolid(maker.Solid());
    if (!BRepAlgoAPI_Check(body, false, true).IsValid())
        throw std::runtime_error("The move would make the solid self-intersect.");
    if (cancelled.load()) return {};
    TopTools_IndexedMapOfShape outputFaces;
    TopExp::MapShapes(body, TopAbs_FACE, outputFaces);
    TopTools_MapOfShape traced;
    for (auto& face : faces) {
        const auto& sewed = sewing.IsModified(face.after) ? sewing.Modified(face.after) : face.after;
        const auto index = outputFaces.FindIndex(sewed);
        if (!index || !traced.Add(outputFaces(index)))
            throw std::runtime_error("The replacement face could not be traced uniquely after sewing.");
        face.after = TopoDS::Face(outputFaces(index));
    }
    if (traced.Extent() != outputFaces.Extent())
        throw std::runtime_error("The move would change the number of CAD faces.");
    return {std::move(body), std::move(faces)};
}

class VertexOperation final : public CadPointEdit::Operation {
public:
    VertexOperation(TopoDS_Vertex vertex, const CadAssemblyDB::MeshSettings& settings,
                    Eigen::Matrix3d projection)
        : m_vertex(std::move(vertex)), m_settings(settings), m_position(xyz(BRep_Tool::Pnt(m_vertex))),
          m_dragProjection(std::move(projection)),
          m_fields{{QStringLiteral("x"), QStringLiteral("X"), QStringLiteral("mm"), m_position.x()},
                   {QStringLiteral("y"), QStringLiteral("Y"), QStringLiteral("mm"), m_position.y()},
                   {QStringLiteral("z"), QStringLiteral("Z"), QStringLiteral("mm"), m_position.z()}} {}

    QString id() const override { return QStringLiteral("vertex"); }
    QString label() const override { return message("Move CAD vertex"); }
    const std::vector<Field>& fields() const override { return m_fields; }
    Preview selectionRegion() const override { return {}; }
    Values fromLocalPosition(const Eigen::Vector3d& position) const override {
        const Eigen::Vector3d target = m_position + m_dragProjection * (position - m_position);
        return {{m_fields[0].id, target.x()}, {m_fields[1].id, target.y()}, {m_fields[2].id, target.z()}};
    }
    bool isUnchanged(const Values& values) const override {
        const auto target = position(values);
        return target && ((*target - m_position).norm() <= tolerance ||
                          target->cast<float>() == m_position.cast<float>());
    }

    Preview preparePreview(const CadAssemblyDB::Definition& definition, const Values& values,
                           const std::atomic_bool& cancelled) const override {
        Preview preview;
        try {
            const auto next = position(values);
            if (!next) {
                preview.error = message("Enter valid X, Y and Z coordinates.");
                return preview;
            }
            if (cancelled.load() || isUnchanged(values)) return {};
            const gp_Pnt target(next->x(), next->y(), next->z());
            BRepBuilderAPI_Copy copy(singleSolid(*definition.localShape), true, false);
            const auto input = validSolid(copy.Shape());
            const auto selected = TopoDS::Vertex(copy.ModifiedShape(m_vertex));
            auto updated = rebuild(input, selected, target, cancelled);
            if (updated.solid.IsNull() || cancelled.load()) return {};
            TopTools_IndexedMapOfShape originalVertices, copiedVertices, updatedVertices;
            TopExp::MapShapes(*definition.localShape, TopAbs_VERTEX, originalVertices);
            TopExp::MapShapes(updated.solid, TopAbs_VERTEX, updatedVertices);
            const auto mapping = matchVertices(originalVertices, updatedVertices, m_vertex, target);
            for (int i = 1; i <= originalVertices.Extent(); ++i)
                copiedVertices.Add(copy.ModifiedShape(originalVertices(i)));
            verifyTopology(input, updated, copiedVertices, updatedVertices, mapping);
            const auto movedIndex = mapping[originalVertices.FindIndex(m_vertex)];
            const auto moved = TopoDS::Vertex(updatedVertices(movedIndex));
            std::vector<TopoDS_Face> faces;
            for (const auto& face : updated.faces)
                if (face.edited) faces.push_back(face.after);
            if (!supported(updated.solid, moved, faces))
                throw std::runtime_error("The resulting vertex cannot be edited again.");
            auto result = finish(definition, updated.solid, updatedVertices, [&](const auto& point) {
                if (point.topologyVertex <= 0 || point.topologyVertex > originalVertices.Extent()) return 0;
                return mapping[point.topologyVertex];
            }, cancelled, m_settings);
            if (!result.definition || !result.mesh || cancelled.load()) return {};
            preview = region(faces, m_settings.linearDeflectionMm, moved);
            preview.marker = xyz(BRep_Tool::Pnt(moved));
            preview.prepared = std::make_shared<CadPointEdit::Result>(std::move(result));
        } catch (const Standard_Failure& failure) {
            preview.error = QString::fromUtf8(failure.GetMessageString());
            if (preview.error.isEmpty()) preview.error = message("Open CASCADE rejected the CAD edit.");
        } catch (const std::exception& failure) {
            preview.error = message(failure.what());
        }
        return preview;
    }

private:
    std::optional<Eigen::Vector3d> position(const Values& values) const {
        if (values.size() != 3) return std::nullopt;
        Eigen::Vector3d result;
        for (int i = 0; i < 3; ++i) {
            const auto value = values.constFind(m_fields[i].id);
            if (value == values.cend() || !std::isfinite(*value) || std::abs(*value) > std::numeric_limits<float>::max())
                return std::nullopt;
            result[i] = *value;
        }
        return result;
    }

    TopoDS_Vertex m_vertex;
    CadAssemblyDB::MeshSettings m_settings;
    Eigen::Vector3d m_position;
    Eigen::Matrix3d m_dragProjection;
    std::vector<Field> m_fields;
};
} // namespace

std::shared_ptr<const CadPointEdit::Operation> makeOperation(
    const CadAssemblyDB::Definition& definition, int sourceVertex, const CadAssemblyDB::MeshSettings& settings) {
    const auto point = std::find_if(definition.points.begin(), definition.points.end(),
        [sourceVertex](const auto& p) { return p.sourceVertex == sourceVertex; });
    if (!definition.localShape || point == definition.points.end() || point->topologyVertex <= 0) return {};
    try {
        const auto solid = singleSolid(*definition.localShape);
        if (solid.IsNull()) return {};
        TopExp_Explorer shells(solid, TopAbs_SHELL);
        if (!shells.More()) return {};
        shells.Next();
        if (shells.More()) return {};
        TopTools_IndexedMapOfShape vertices;
        TopExp::MapShapes(*definition.localShape, TopAbs_VERTEX, vertices);
        if (point->topologyVertex > vertices.Extent()) return {};
        const auto vertex = TopoDS::Vertex(vertices(point->topologyVertex));
        const Eigen::Vector3d position(point->localMm.data());
        const auto faces = incidentFaces(solid, vertex);
        if ((xyz(BRep_Tool::Pnt(vertex)) - position).norm() > tolerance || !supported(solid, vertex, faces)) return {};
        return std::make_shared<VertexOperation>(vertex, settings, dragProjection(faces));
    } catch (const Standard_Failure&) {
        return {};
    }
}
} // namespace CadVertexEdit
