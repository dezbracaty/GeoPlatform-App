#pragma once

#include "CadPointOperation.hpp"

#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Pnt.hxx>

#include <functional>

class BRepBuilderAPI_Copy;

namespace CadEditGeometry {

inline constexpr double tolerance = 1e-5;

QString message(const char* text);
Eigen::Vector3d xyz(const gp_Pnt& point);
TopoDS_Solid singleSolid(const TopoDS_Shape& shape);
TopoDS_Solid validSolid(const TopoDS_Shape& shape);
double volume(const TopoDS_Shape& shape);
std::vector<std::array<Eigen::Vector3d, 2>> sampleEdges(const TopTools_ListOfShape& edges, double deflection);
CadPointEdit::Preview region(const std::vector<TopoDS_Face>& faces, double deflection,
                             const TopoDS_Vertex& selected = {});

using SourceVertexIndex = std::function<int(const CadAssemblyDB::Point&)>;
CadPointEdit::Result finish(const CadAssemblyDB::Definition& definition, const TopoDS_Solid& output,
    const TopTools_IndexedMapOfShape& vertices, const SourceVertexIndex& index,
    const std::atomic_bool& cancelled, const CadAssemblyDB::MeshSettings& settings);

using PointMap = std::function<gp_Pnt(const gp_Pnt&, const TopoDS_Vertex&)>;
using VertexHistory = std::function<int(const TopoDS_Vertex&, const TopTools_IndexedMapOfShape&)>;
CadPointEdit::Result finish(const CadAssemblyDB::Definition& definition, const BRepBuilderAPI_Copy& copy,
    const TopoDS_Solid& output, const PointMap& project, const VertexHistory& history,
    const std::atomic_bool& cancelled, const CadAssemblyDB::MeshSettings& settings);

} // namespace CadEditGeometry
