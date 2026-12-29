#include "GraphMeshExecutor.hpp"

#include "ParametricErrors.hpp"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>
#include <stdexcept>
#include <utility>

#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Tool.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopAbs.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>
#include <gp_Ax2.hxx>
#include <gp.hxx>

namespace GeoPlatform::Parametric {

QStringList GraphMeshExecutor::supportedOperators() {
    return {
        "primitive.box",
        "primitive.cylinder",
        "primitive.triangle",
        "primitive.rounded_box",
        "transform.translate",
        "boolean.fuse",
        "boolean.cut",
    };
}

namespace {

void appendDiagnostic(QVector<CommandDiagnostics>& diagnostics,
                      const QString& severity,
                      const QString& code,
                      const QString& message) {
    diagnostics.push_back(CommandDiagnostics{severity, code, message});
}

QString computeGraphHash(const QVariantMap& graph, const QVariantMap& parameters) {
    QJsonObject hashObject;
    hashObject.insert("graph", QJsonObject::fromVariantMap(graph));
    hashObject.insert("parameters", QJsonObject::fromVariantMap(parameters));
    const QByteArray digest =
        QCryptographicHash::hash(QJsonDocument(hashObject).toJson(QJsonDocument::Compact),
                                 QCryptographicHash::Sha1)
            .toHex();
    return QString::fromUtf8(digest);
}

bool resolveNumber(const QVariant& raw,
                   const QVariantMap& parameters,
                   double& outValue,
                   QString& error) {
    error.clear();

    if (raw.canConvert<double>() &&
        (raw.typeId() == QMetaType::Double ||
         raw.typeId() == QMetaType::Float ||
         raw.typeId() == QMetaType::Int ||
         raw.typeId() == QMetaType::LongLong ||
         raw.typeId() == QMetaType::UInt ||
         raw.typeId() == QMetaType::ULongLong)) {
        outValue = raw.toDouble();
        return true;
    }

    const QString text = raw.toString().trimmed();
    if (text.startsWith("$") && text.size() > 1) {
        const QString key = text.sliced(1);
        if (!parameters.contains(key)) {
            error = QString("parameter placeholder '%1' was not found").arg(text);
            return false;
        }
        if (!parameters.value(key).canConvert<double>()) {
            error = QString("parameter '%1' cannot convert to numeric value").arg(key);
            return false;
        }
        outValue = parameters.value(key).toDouble();
        return true;
    }

    bool ok = false;
    const double parsed = text.toDouble(&ok);
    if (ok) {
        outValue = parsed;
        return true;
    }

    error = QString("value '%1' is not numeric").arg(text);
    return false;
}

bool resolveOptionalNumber(const QVariantMap& args,
                           const QString& key,
                           const QVariantMap& parameters,
                           double& outValue,
                           QString& error,
                           double defaultValue = 0.0) {
    if (!args.contains(key)) {
        outValue = defaultValue;
        return true;
    }
    return resolveNumber(args.value(key), parameters, outValue, error);
}

TopoDS_Shape makeCenteredBox(double width,
                             double depth,
                             double height,
                             const gp_Pnt& center) {
    return BRepPrimAPI_MakeBox(gp_Pnt(center.X() - width * 0.5,
                                      center.Y() - depth * 0.5,
                                      center.Z() - height * 0.5),
                               width,
                               depth,
                               height)
        .Shape();
}

TopoDS_Shape makeCenteredCylinder(double radius,
                                  double height,
                                  const gp_Pnt& center) {
    const gp_Ax2 axis(gp_Pnt(center.X(), center.Y(), center.Z() - height * 0.5), gp::DZ());
    return BRepPrimAPI_MakeCylinder(axis, radius, height).Shape();
}

TopoDS_Shape makeCenteredTrianglePrism(double width,
                                       double height,
                                       double depth,
                                       const gp_Pnt& center) {
    const double centroidOffsetBottom = -height / 3.0;
    const double centroidOffsetTop = 2.0 * height / 3.0;
    const double zBottom = center.Z() - depth * 0.5;

    const gp_Pnt p1(center.X() - width * 0.5, center.Y() + centroidOffsetBottom, zBottom);
    const gp_Pnt p2(center.X() + width * 0.5, center.Y() + centroidOffsetBottom, zBottom);
    const gp_Pnt p3(center.X(), center.Y() + centroidOffsetTop, zBottom);

    BRepBuilderAPI_MakePolygon polygonBuilder;
    polygonBuilder.Add(p1);
    polygonBuilder.Add(p2);
    polygonBuilder.Add(p3);
    polygonBuilder.Close();

    const TopoDS_Wire baseWire = polygonBuilder.Wire();
    const TopoDS_Face baseFace = BRepBuilderAPI_MakeFace(baseWire);
    return BRepPrimAPI_MakePrism(baseFace, gp_Vec(0.0, 0.0, depth)).Shape();
}

TopoDS_Shape translateShape(const TopoDS_Shape& shape, const gp_Vec& offset) {
    gp_Trsf trsf;
    trsf.SetTranslation(offset);
    BRepBuilderAPI_Transform transformer(shape, trsf, true);
    return transformer.Shape();
}

TopoDS_Shape applyVerticalFillet(const TopoDS_Shape& shape, double radius) {
    if (radius <= 0.0) {
        return shape;
    }

    BRepFilletAPI_MakeFillet fillet(shape);
    int addedEdges = 0;
    for (TopExp_Explorer ex(shape, TopAbs_EDGE); ex.More(); ex.Next()) {
        const TopoDS_Edge edge = TopoDS::Edge(ex.Current());
        TopoDS_Vertex v1;
        TopoDS_Vertex v2;
        TopExp::Vertices(edge, v1, v2);
        if (v1.IsNull() || v2.IsNull()) {
            continue;
        }

        const gp_Pnt p1 = BRep_Tool::Pnt(v1);
        const gp_Pnt p2 = BRep_Tool::Pnt(v2);
        const double dx = std::fabs(p1.X() - p2.X());
        const double dy = std::fabs(p1.Y() - p2.Y());
        const double dz = std::fabs(p1.Z() - p2.Z());

        if (dx <= Precision::Confusion() && dy <= Precision::Confusion() && dz > Precision::Confusion()) {
            fillet.Add(radius, edge);
            ++addedEdges;
        }
    }

    if (addedEdges == 0) {
        return shape;
    }

    fillet.Build();
    if (!fillet.IsDone()) {
        throw std::runtime_error("OCC fillet failed in primitive.rounded_box");
    }
    return fillet.Shape();
}

bool appendShapeTriangles(const TopoDS_Shape& shape,
                          std::vector<GeomTriangle>& triangles,
                          QString& error) {
    if (shape.IsNull()) {
        error = "OCC produced null shape";
        return false;
    }

    BRepCheck_Analyzer analyzer(shape);
    if (!analyzer.IsValid()) {
        error = "BRepCheck_Analyzer reported invalid shape";
        return false;
    }

    BRepMesh_IncrementalMesh mesher(shape, 0.8, false, 0.5, true);
    if (!mesher.IsDone()) {
        error = "BRepMesh_IncrementalMesh failed";
        return false;
    }

    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face face = TopoDS::Face(ex.Current());
        TopLoc_Location location;
        Handle(Poly_Triangulation) triangulation = BRep_Tool::Triangulation(face, location);
        if (triangulation.IsNull()) {
            continue;
        }

        const int triCount = triangulation->NbTriangles();
        for (int triIdx = 1; triIdx <= triCount; ++triIdx) {
            int n1 = 0;
            int n2 = 0;
            int n3 = 0;
            triangulation->Triangle(triIdx).Get(n1, n2, n3);
            if (face.Orientation() == TopAbs_REVERSED) {
                std::swap(n2, n3);
            }

            const gp_Pnt p1 = triangulation->Node(n1).Transformed(location.Transformation());
            const gp_Pnt p2 = triangulation->Node(n2).Transformed(location.Transformation());
            const gp_Pnt p3 = triangulation->Node(n3).Transformed(location.Transformation());

            triangles.emplace_back(
                Vector3(static_cast<float>(p1.X()), static_cast<float>(p1.Y()), static_cast<float>(p1.Z())),
                Vector3(static_cast<float>(p2.X()), static_cast<float>(p2.Y()), static_cast<float>(p2.Z())),
                Vector3(static_cast<float>(p3.X()), static_cast<float>(p3.Y()), static_cast<float>(p3.Z())));
        }
    }

    if (triangles.empty()) {
        error = "OCC produced empty triangulation";
        return false;
    }

    return true;
}

} // namespace

GraphExecutionResult GraphMeshExecutor::execute(const QVariantMap& graph,
                                                const QVariantMap& parameters,
                                                const QVariantList& constraints) const {
    GraphExecutionResult result;
    result.success = false;
    result.graphHash = computeGraphHash(graph, parameters);

    if (!constraints.isEmpty()) {
        appendDiagnostic(result.diagnostics,
                         "info",
                         ParametricErrors::kValidationFailed,
                         QString("constraints were provided (%1) and will be checked by policy/semantic layer")
                             .arg(constraints.size()));
    }

    const QVariantList nodes = graph.value("nodes").toList();
    const QVariantList outputs = graph.value("outputs").toList();
    if (nodes.isEmpty() || outputs.isEmpty()) {
        result.errorCode = ParametricErrors::kSemanticValidationFailed;
        result.message = "graph requires non-empty nodes and outputs";
        return result;
    }

    try {
        QMap<QString, TopoDS_Shape> nodeShapes;

        for (const auto& nodeValue : nodes) {
            const QVariantMap node = nodeValue.toMap();
            const QString nodeId = node.value("id").toString().trimmed();
            const QString op = node.value("op").toString().trimmed();
            const QVariantMap args = node.value("args").toMap();
            const QVariantList inputs = node.value("inputs").toList();

            if (nodeId.isEmpty() || op.isEmpty()) {
                result.errorCode = ParametricErrors::kSemanticValidationFailed;
                result.message = "graph node requires non-empty id and op";
                return result;
            }

            TopoDS_Shape shape;
            if (op == "primitive.box") {
                QString err;
                double width = 0.0;
                double depth = 0.0;
                double height = 0.0;
                if (!resolveNumber(args.value("width", args.value("w")), parameters, width, err) ||
                    !resolveNumber(args.value("depth", args.value("d")), parameters, depth, err) ||
                    !resolveNumber(args.value("height", args.value("h")), parameters, height, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.box args invalid: %1").arg(err);
                    return result;
                }
                if (width <= 0.0 || depth <= 0.0 || height <= 0.0) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = "primitive.box dimensions must be > 0";
                    return result;
                }

                double cx = 0.0;
                double cy = 0.0;
                double cz = 0.0;
                if (!resolveOptionalNumber(args, "centerX", parameters, cx, err) ||
                    !resolveOptionalNumber(args, "centerY", parameters, cy, err) ||
                    !resolveOptionalNumber(args, "centerZ", parameters, cz, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.box center invalid: %1").arg(err);
                    return result;
                }

                shape = makeCenteredBox(width, depth, height, gp_Pnt(cx, cy, cz));
            } else if (op == "primitive.cylinder") {
                QString err;
                double radius = 0.0;
                double height = 0.0;
                if (!resolveNumber(args.value("radius", args.value("r")), parameters, radius, err) ||
                    !resolveNumber(args.value("height", args.value("h")), parameters, height, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.cylinder args invalid: %1").arg(err);
                    return result;
                }
                if (radius <= 0.0 || height <= 0.0) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = "primitive.cylinder radius/height must be > 0";
                    return result;
                }

                double cx = 0.0;
                double cy = 0.0;
                double cz = 0.0;
                if (!resolveOptionalNumber(args, "centerX", parameters, cx, err) ||
                    !resolveOptionalNumber(args, "centerY", parameters, cy, err) ||
                    !resolveOptionalNumber(args, "centerZ", parameters, cz, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.cylinder center invalid: %1").arg(err);
                    return result;
                }

                shape = makeCenteredCylinder(radius, height, gp_Pnt(cx, cy, cz));
            } else if (op == "primitive.triangle") {
                QString err;
                double width = 40.0;
                double height = width * std::sqrt(3.0) * 0.5;
                double depth = 8.0;
                if (!resolveOptionalNumber(args, "width", parameters, width, err,
                                           args.contains("size") ? args.value("size").toDouble() : 40.0) ||
                    !resolveOptionalNumber(args, "height", parameters, height, err, width * std::sqrt(3.0) * 0.5) ||
                    !resolveOptionalNumber(args, "depth", parameters, depth, err,
                                           args.contains("thickness") ? args.value("thickness").toDouble() : 8.0)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.triangle args invalid: %1").arg(err);
                    return result;
                }
                if (args.contains("size")) {
                    if (!resolveNumber(args.value("size"), parameters, width, err)) {
                        result.errorCode = ParametricErrors::kValidationFailed;
                        result.message = QString("primitive.triangle size invalid: %1").arg(err);
                        return result;
                    }
                }
                if (args.contains("thickness")) {
                    if (!resolveNumber(args.value("thickness"), parameters, depth, err)) {
                        result.errorCode = ParametricErrors::kValidationFailed;
                        result.message = QString("primitive.triangle thickness invalid: %1").arg(err);
                        return result;
                    }
                }
                if (width <= 0.0 || height <= 0.0 || depth <= 0.0) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = "primitive.triangle width/height/depth must be > 0";
                    return result;
                }

                double cx = 0.0;
                double cy = 0.0;
                double cz = 0.0;
                if (!resolveOptionalNumber(args, "centerX", parameters, cx, err) ||
                    !resolveOptionalNumber(args, "centerY", parameters, cy, err) ||
                    !resolveOptionalNumber(args, "centerZ", parameters, cz, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.triangle center invalid: %1").arg(err);
                    return result;
                }

                shape = makeCenteredTrianglePrism(width, height, depth, gp_Pnt(cx, cy, cz));
            } else if (op == "primitive.rounded_box") {
                QString err;
                double width = 0.0;
                double depth = 0.0;
                double height = 0.0;
                double radius = 0.0;
                if (!resolveNumber(args.value("width", args.value("w")), parameters, width, err) ||
                    !resolveNumber(args.value("depth", args.value("d")), parameters, depth, err) ||
                    !resolveNumber(args.value("height", args.value("h")), parameters, height, err) ||
                    !resolveNumber(args.value("radius", args.value("r")), parameters, radius, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.rounded_box args invalid: %1").arg(err);
                    return result;
                }
                if (width <= 0.0 || depth <= 0.0 || height <= 0.0 || radius < 0.0) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = "primitive.rounded_box dimensions must be > 0 and radius >= 0";
                    return result;
                }

                double cx = 0.0;
                double cy = 0.0;
                double cz = 0.0;
                if (!resolveOptionalNumber(args, "centerX", parameters, cx, err) ||
                    !resolveOptionalNumber(args, "centerY", parameters, cy, err) ||
                    !resolveOptionalNumber(args, "centerZ", parameters, cz, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("primitive.rounded_box center invalid: %1").arg(err);
                    return result;
                }

                shape = makeCenteredBox(width, depth, height, gp_Pnt(cx, cy, cz));
                shape = applyVerticalFillet(shape, radius);
            } else if (op == "transform.translate") {
                if (inputs.size() != 1) {
                    result.errorCode = ParametricErrors::kSemanticValidationFailed;
                    result.message = "transform.translate requires exactly one input";
                    return result;
                }

                const QString inputId = inputs.front().toString();
                if (!nodeShapes.contains(inputId)) {
                    result.errorCode = ParametricErrors::kSemanticValidationFailed;
                    result.message = QString("transform.translate input '%1' not found").arg(inputId);
                    return result;
                }

                QString err;
                double dx = 0.0;
                double dy = 0.0;
                double dz = 0.0;
                if (!resolveOptionalNumber(args, "x", parameters, dx, err) ||
                    !resolveOptionalNumber(args, "y", parameters, dy, err) ||
                    !resolveOptionalNumber(args, "z", parameters, dz, err)) {
                    result.errorCode = ParametricErrors::kValidationFailed;
                    result.message = QString("transform.translate args invalid: %1").arg(err);
                    return result;
                }

                shape = translateShape(nodeShapes.value(inputId), gp_Vec(dx, dy, dz));
            } else if (op == "boolean.fuse") {
                if (inputs.size() < 2) {
                    result.errorCode = ParametricErrors::kSemanticValidationFailed;
                    result.message = "boolean.fuse requires at least two inputs";
                    return result;
                }

                const QString firstId = inputs.front().toString();
                if (!nodeShapes.contains(firstId)) {
                    result.errorCode = ParametricErrors::kSemanticValidationFailed;
                    result.message = QString("boolean.fuse input '%1' not found").arg(firstId);
                    return result;
                }
                shape = nodeShapes.value(firstId);

                for (int i = 1; i < inputs.size(); ++i) {
                    const QString inputId = inputs[i].toString();
                    if (!nodeShapes.contains(inputId)) {
                        result.errorCode = ParametricErrors::kSemanticValidationFailed;
                        result.message = QString("boolean.fuse input '%1' not found").arg(inputId);
                        return result;
                    }

                    BRepAlgoAPI_Fuse fuse(shape, nodeShapes.value(inputId));
                    fuse.Build();
                    if (!fuse.IsDone()) {
                        result.errorCode = ParametricErrors::kFeatureBuildFailed;
                        result.message = "OCC boolean.fuse failed";
                        return result;
                    }
                    shape = fuse.Shape();
                }
            } else if (op == "boolean.cut") {
                if (inputs.size() < 2) {
                    result.errorCode = ParametricErrors::kSemanticValidationFailed;
                    result.message = "boolean.cut requires at least two inputs";
                    return result;
                }

                const QString baseId = inputs.front().toString();
                if (!nodeShapes.contains(baseId)) {
                    result.errorCode = ParametricErrors::kSemanticValidationFailed;
                    result.message = QString("boolean.cut base input '%1' not found").arg(baseId);
                    return result;
                }
                shape = nodeShapes.value(baseId);

                for (int i = 1; i < inputs.size(); ++i) {
                    const QString toolId = inputs[i].toString();
                    if (!nodeShapes.contains(toolId)) {
                        result.errorCode = ParametricErrors::kSemanticValidationFailed;
                        result.message = QString("boolean.cut tool input '%1' not found").arg(toolId);
                        return result;
                    }

                    BRepAlgoAPI_Cut cut(shape, nodeShapes.value(toolId));
                    cut.Build();
                    if (!cut.IsDone()) {
                        result.errorCode = ParametricErrors::kFeatureBuildFailed;
                        result.message = "OCC boolean.cut failed";
                        return result;
                    }
                    shape = cut.Shape();
                }
            } else {
                result.errorCode = ParametricErrors::kCapabilityValidationFailed;
                result.message = QString("operator '%1' is not implemented by GraphMeshExecutor").arg(op);
                return result;
            }

            if (shape.IsNull()) {
                result.errorCode = ParametricErrors::kFeatureBuildFailed;
                result.message = QString("operator '%1' produced null shape").arg(op);
                return result;
            }

            nodeShapes.insert(nodeId, shape);
        }

        TopoDS_Shape finalShape;
        if (outputs.size() == 1) {
            const QString outputId = outputs.front().toString();
            if (!nodeShapes.contains(outputId)) {
                result.errorCode = ParametricErrors::kSemanticValidationFailed;
                result.message = QString("graph output '%1' not found").arg(outputId);
                return result;
            }
            finalShape = nodeShapes.value(outputId);
        } else {
            const QString firstId = outputs.front().toString();
            if (!nodeShapes.contains(firstId)) {
                result.errorCode = ParametricErrors::kSemanticValidationFailed;
                result.message = QString("graph output '%1' not found").arg(firstId);
                return result;
            }
            finalShape = nodeShapes.value(firstId);

            for (int i = 1; i < outputs.size(); ++i) {
                const QString outputId = outputs[i].toString();
                if (!nodeShapes.contains(outputId)) {
                    result.errorCode = ParametricErrors::kSemanticValidationFailed;
                    result.message = QString("graph output '%1' not found").arg(outputId);
                    return result;
                }
                BRepAlgoAPI_Fuse fuse(finalShape, nodeShapes.value(outputId));
                fuse.Build();
                if (!fuse.IsDone()) {
                    result.errorCode = ParametricErrors::kFeatureBuildFailed;
                    result.message = "OCC output merge (fuse) failed";
                    return result;
                }
                finalShape = fuse.Shape();
            }
        }

        QString meshError;
        if (!appendShapeTriangles(finalShape, result.triangles, meshError)) {
            result.errorCode = ParametricErrors::kTessellationFailed;
            result.message = meshError;
            return result;
        }

        result.success = true;
        result.message = "GraphMeshExecutor OCC build succeeded";
        return result;
    } catch (const Standard_Failure& occError) {
        result.errorCode = ParametricErrors::kFeatureBuildFailed;
        result.message = QString("OCC exception in GraphMeshExecutor: %1").arg(occError.GetMessageString());
        return result;
    } catch (const std::exception& stdError) {
        result.errorCode = ParametricErrors::kFeatureBuildFailed;
        result.message = QString("std::exception in GraphMeshExecutor: %1").arg(stdError.what());
        return result;
    } catch (...) {
        result.errorCode = ParametricErrors::kFeatureBuildFailed;
        result.message = "Unknown exception in GraphMeshExecutor";
        return result;
    }
}

} // namespace GeoPlatform::Parametric
