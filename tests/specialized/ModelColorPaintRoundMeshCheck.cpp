#include "DBRelationsRegistration.hpp"
#include "ManualSupportOrcaScaffold.hpp"
#include "ModelSurfaceColorCodec.hpp"
#include "OrcaIndexedMeshBuilder.hpp"
#include "SurfaceColorRenderProjection.hpp"
#include "TestModelGraphFixture.hpp"
#include "TestRoundMeshFixture.hpp"

#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

QVector3D qt(const Vector3& p) { return {p.x, p.y, p.z}; }
Vector3 vec(const QVector3D& p) { return {p.x(), p.y(), p.z()}; }
QVector3D transformed(const Transform::Matrix4& matrix, const QVector3D& p) {
    const Eigen::Vector4f v = matrix * Eigen::Vector4f(p.x(), p.y(), p.z(), 1);
    return {v.x(), v.y(), v.z()};
}

bool contains(const ManualSupportOrcaScaffold::LeafTriangle& leaf,
              const QVector3D& point) {
    const auto a = leaf.vertices[0];
    const auto u = leaf.vertices[1] - a;
    const auto v = leaf.vertices[2] - a;
    const auto w = point - a;
    const double uu = QVector3D::dotProduct(u, u);
    const double uv = QVector3D::dotProduct(u, v);
    const double vv = QVector3D::dotProduct(v, v);
    const double wu = QVector3D::dotProduct(w, u);
    const double wv = QVector3D::dotProduct(w, v);
    const double denominator = uu * vv - uv * uv;
    if (denominator <= 1e-18) return false;
    const double s = (vv * wu - uv * wv) / denominator;
    const double t = (uu * wv - uv * wu) / denominator;
    return s >= -1e-4 && t >= -1e-4 && s + t <= 1.0001 &&
        (w - float(s) * u - float(t) * v).length() < 1e-3f;
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    GeoPlatform::DBRelations::registerModule();
    struct Shape { const char* name; int sides; float top; bool open; };
    const Shape shapes[] = {
        {"cone32", 32, 0, false}, {"cone128", 128, 0, false},
        {"cone512", 512, 0, false}, {"cone1024", 1024, 0, false},
        {"cone_open128", 128, 0, true},
        {"cylinder128", 128, 20, false},
        {"frustum128", 128, 10, false}, {"frustum512", 512, 10, false}};
    std::size_t rayCount = 0;
    try {
        for (const auto& shape : shapes) {
            auto mesh = testRoundMesh(shape.sides, 20, shape.top, 40);
            if (shape.open) mesh.triangles.resize(shape.sides);
            std::vector<GeomTriangle> source;
            for (const auto& face : mesh.triangles) {
                const auto& a = mesh.vertices[face.vertex_a];
                const auto& b = mesh.vertices[face.vertex_b];
                const auto& c = mesh.vertices[face.vertex_c];
                source.emplace_back(Vector3(a.x, a.y, a.z),
                                    Vector3(b.x, b.y, b.z), Vector3(c.x, c.y, c.z));
            }
            // The real Journals must import the geometry tested here, rather
            // than an unexamined mesh with a matching filename.
            QFile asset(QStringLiteral(ROUND_MESH_ASSET_DIR "/") + shape.name + ".stl");
            require(asset.open(QIODevice::ReadOnly), "Journal mesh fixture missing");
            QDataStream stream(&asset);
            stream.setByteOrder(QDataStream::LittleEndian);
            stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
            require(stream.skipRawData(80) == 80, "STL header truncated");
            quint32 count = 0;
            stream >> count;
            require(count == source.size(), "Journal mesh facet count differs from analytic fixture");
            std::vector<GeomTriangle> importedSource;
            std::vector<bool> matched(source.size(), false);
            for (quint32 i = 0; i < count; ++i) {
                require(stream.skipRawData(12) == 12, "STL normal truncated");
                QVector3D actual[3];
                for (auto& point : actual) {
                    float x, y, z;
                    stream >> x >> y >> z;
                    point = {x, y, z};
                }
                // STL export orders the top/bottom fans differently. Match
                // oriented triangles, then test picks using actual file IDs.
                bool found = false;
                for (std::size_t j = 0; j < source.size() && !found; ++j) {
                    if (matched[j]) continue;
                    const QVector3D expected[] = {qt(source[j].vertex1),
                        qt(source[j].vertex2), qt(source[j].vertex3)};
                    for (int rotation = 0; rotation < 3; ++rotation) {
                        if ((actual[0] - expected[rotation]).length() < 1e-5f &&
                            (actual[1] - expected[(rotation + 1) % 3]).length() < 1e-5f &&
                            (actual[2] - expected[(rotation + 2) % 3]).length() < 1e-5f) {
                            matched[j] = true;
                            found = true;
                            break;
                        }
                    }
                }
                require(found, "Journal mesh geometry differs from analytic fixture");
                importedSource.emplace_back(vec(actual[0]), vec(actual[1]), vec(actual[2]));
                quint16 attribute;
                stream >> attribute;
            }
            require(stream.status() == QDataStream::Ok && asset.atEnd(), "Invalid binary STL length");
            source = std::move(importedSource);
            const auto graph = createTestModelGraph(source, shape.name);
            require(bool(graph), "round model graph creation failed");
            // The expected hit is each source facet's centroid, reached from its
            // outward normal. Convexity makes this an independent nearest-hit oracle.
            for (bool posed : {false, true}) {
                Transform pose;
                if (posed) {
                    auto matrix = Transform::Matrix4::Identity().eval();
                    matrix(0, 0) = 0; matrix(0, 1) = -0.75f;
                    matrix(1, 0) = 1.5f; matrix(1, 1) = 0;
                    matrix(2, 2) = 1.25f;
                    matrix(0, 3) = 110; matrix(1, 3) = 75; matrix(2, 3) = 6;
                    pose.setMatrix(matrix);
                }
                graph.instance->setTransform(pose);
                const auto matrix = pose.getMatrix();
                for (std::size_t i = 0; i < source.size(); ++i) {
                    const auto& triangle = source[i];
                    const auto a = transformed(matrix, qt(triangle.vertex1));
                    const auto b = transformed(matrix, qt(triangle.vertex2));
                    const auto c = transformed(matrix, qt(triangle.vertex3));
                    const auto center = (a + b + c) / 3;
                    const auto normal = QVector3D::normal(b - a, c - a);
                    const auto origin = center + 100 * normal;
                    const auto hit = graph.instance->intersectWorldRay(vec(origin), vec(-normal));
                    require(hit.has_value(), "ray missed a round-model facet");
                    require(hit->partId == graph.part->getDBInstanceID() &&
                            hit->primitiveIndex == i, "ray selected a different facet or part");
                    require((qt(hit->worldPosition) - center).length() < 0.003f,
                            "ray world hit differs from expected facet centroid");
                    const auto localCenter = (qt(triangle.vertex1) + qt(triangle.vertex2) +
                                              qt(triangle.vertex3)) / 3;
                    require((qt(hit->partLocalPosition) - localCenter).length() < 0.003f,
                            "instance transform corrupted local paint coordinates");
                    require(!graph.instance->intersectWorldRay(vec(origin), vec(-normal), 50),
                            "ray ignored its maximum distance");
                    ++rayCount;
                }
                require(!graph.instance->intersectWorldRay({1000, 1000, 1000}, {0, 0, 1}),
                        "background ray unexpectedly hit the model");
            }

            OrcaIndexedMesh indexed;
            QString error;
            require(build_orca_indexed_mesh_for_manual_support(source, indexed, &error),
                    "round model connectivity failed");
            ManualSupportOrcaScaffold engine;
            engine.load_mesh(indexed.vertices, indexed.triangles,
                             indexed.neighbors, indexed.faceNormals);
            const int sourceFacet = shape.sides / 8;
            const int facet = indexed.sourceFacetToIndexedFacet[sourceFacet];
            const auto& triangle = indexed.triangles[facet];
            const auto center = (indexed.vertices[triangle[0]] + indexed.vertices[triangle[1]] +
                                 indexed.vertices[triangle[2]]) / 3;
            require(engine.paint_triangle(facet, center, 1), "triangle tool did not paint");
            auto leaves = engine.collect_leaf_triangles();
            require(leaves.size() == 1 && leaves[0].sourceTriangle == facet &&
                    leaves[0].state == 1, "triangle tool painted an unrelated source facet");
            require(engine.paint_triangle(facet, center, 0) &&
                    engine.collect_leaf_triangles().empty(), "triangle erase left colored geometry");

            engine.set_cursor_type(ManualSupportOrcaScaffold::CursorType::Sphere);
            engine.set_cursor_radius(1.5f);
            engine.set_triangle_splitting_enabled(true);
            engine.set_active_paint_state(2);
            const QPoint screen(100, 100);
            engine.update_external_hit({true, screen, 0, facet, center,
                                       center + 100 * indexed.faceNormals[facet]});
            require(engine.on_mouse_left_down({screen}) && engine.on_mouse_left_up({screen}),
                    "sphere brush did not accept a round-model stroke");
            leaves = engine.collect_leaf_triangles();
            bool hitPainted = false;
            for (const auto& leaf : leaves) {
                if (leaf.state == 2 && contains(leaf, center)) hitPainted = true;
                for (const auto& vertex : leaf.vertices)
                    require((vertex - center).length() < 3.0f,
                            "small sphere brush painted a distant surface");
            }
            require(hitPainted, "sphere brush did not color the exact picked point");
            std::string encoded;
            require(ModelSurfaceColorCodec::encode(engine.snapshot_state(), &encoded),
                    "round model paint could not be encoded");
            ManualSupportOrcaScaffold::TriangleSplittingData restored;
            require(ModelSurfaceColorCodec::decode(encoded, &restored), "paint restore failed");
            std::string reencoded;
            require(ModelSurfaceColorCodec::encode(restored, &reencoded) && reencoded == encoded,
                    "paint state changed during serialization round trip");
            const auto projection = buildSurfaceColorRenderProjection({
                source, encoded, ModelSurfaceColorCodec::topologyFingerprint(source),
                static_cast<int>(indexed.triangles.size())});
            require(projection.valid, "round model paint render projection failed");
            bool colored = false, uncolored = false;
            for (const auto label : projection.labels) {
                colored |= label == 2; uncolored |= label == 0;
            }
            require(colored && uncolored, "paint projection lost the colored or uncolored surface");
            double paintedArea = 0, projectedArea = 0;
            for (const auto& leaf : leaves)
                paintedArea += 0.5 * QVector3D::crossProduct(
                    leaf.vertices[1] - leaf.vertices[0], leaf.vertices[2] - leaf.vertices[0]).length();
            for (std::size_t i = 0; i < projection.labels.size(); ++i) {
                if (projection.labels[i] != 2) continue;
                QVector3D vertices[3];
                for (int j = 0; j < 3; ++j) {
                    const auto p = 3 * projection.connectivity[projection.cellOffsets[i] + j];
                    vertices[j] = {projection.points[p], projection.points[p + 1], projection.points[p + 2]};
                }
                projectedArea += 0.5 * QVector3D::crossProduct(
                    vertices[1] - vertices[0], vertices[2] - vertices[0]).length();
            }
            require(std::abs(projectedArea - paintedArea) < 1e-4 * std::max(1.0, paintedArea),
                    "restored render projection changed the painted surface area");

            ManualSupportOrcaScaffold fill;
            fill.load_mesh(indexed.vertices, indexed.triangles, indexed.neighbors, indexed.faceNormals);
            const int sideCount = shape.sides * (shape.top > 0 ? 2 : 1);
            require(fill.paint_fill(facet, center, 1, 30, true), "connected fill did not paint");
            require(fill.collect_leaf_triangles().size() == std::size_t(sideCount),
                    "edge-limited fill crossed a cap boundary or missed side facets");
            for (const auto& leaf : fill.collect_leaf_triangles())
                require(leaf.sourceTriangle < sideCount && leaf.state == 1,
                        "fill selected a cap instead of the connected side surface");
            ManualSupportOrcaScaffold unrestrictedFill;
            unrestrictedFill.load_mesh(indexed.vertices, indexed.triangles,
                                       indexed.neighbors, indexed.faceNormals);
            require(unrestrictedFill.paint_fill(facet, center, 1, 30, false) &&
                    unrestrictedFill.collect_leaf_triangles().size() == source.size(),
                    "fill without edge detection failed to cover the connected surface");

            // A tiny erased patch is a positive gap case for every shape,
            // independent of original facet size or camera magnification.
            fill.set_cursor_type(ManualSupportOrcaScaffold::CursorType::Sphere);
            fill.set_cursor_radius(0.15f);
            fill.set_triangle_splitting_enabled(true);
            fill.set_active_paint_state(1);
            fill.update_external_hit({true, screen, 0, facet, center,
                                      center + 100 * indexed.faceNormals[facet]});
            ManualSupportOrcaScaffold::MouseInput erase{screen};
            erase.shiftDown = true;
            require(fill.on_mouse_left_down(erase) && fill.on_mouse_left_up(erase),
                    "small gap could not be constructed by erasing");
            std::string beforePreview, afterPreview;
            require(ModelSurfaceColorCodec::encode(fill.snapshot_state(), &beforePreview),
                    "gap preview setup could not serialize");
            const auto gap = fill.collect_gap_fill_preview(5);
            require(!gap.empty(), "gap preview missed a small erased patch");
            for (const auto& leaf : gap) require(leaf.state == 1, "gap inherited an unrelated color");
            require(ModelSurfaceColorCodec::encode(fill.snapshot_state(), &afterPreview) &&
                    beforePreview == afterPreview, "gap preview mutated formal paint data");
            require(fill.fill_small_gaps(5), "gap fill did not apply previewed candidates");
            require(fill.collect_leaf_triangles().size() == std::size_t(sideCount) &&
                    fill.collect_gap_fill_preview(5).empty(), "gap fill did not restore the uniform side");

            ManualSupportOrcaScaffold height;
            height.load_mesh(indexed.vertices, indexed.triangles, indexed.neighbors, indexed.faceNormals);
            require(height.paint_height_range(12, 8, 3, true), "height-range tool did not paint");
            double bandArea = 0, sideArea = 0;
            for (int i = 0; i < sideCount; ++i) {
                const auto& triangle = source[i];
                sideArea += 0.5 * QVector3D::crossProduct(qt(triangle.vertex2) - qt(triangle.vertex1),
                                                         qt(triangle.vertex3) - qt(triangle.vertex1)).length();
            }
            const auto bandLeaves = height.collect_leaf_triangles();
            require(!bandLeaves.empty(), "height-range tool left no colored geometry");
            for (const auto& leaf : bandLeaves) {
                require(leaf.state == 3, "height-range tool used an unrelated color");
                for (const auto& vertex : leaf.vertices)
                    require(vertex.z() >= 11.85f && vertex.z() <= 20.15f,
                            "height-range tool painted outside its subdivision tolerance");
                bandArea += 0.5 * QVector3D::crossProduct(
                    leaf.vertices[1] - leaf.vertices[0], leaf.vertices[2] - leaf.vertices[0]).length();
            }
            const double lowerRadius = 20 + (shape.top - 20) * 12 / 40;
            const double upperRadius = 20 + (shape.top - 20) * 20 / 40;
            const double expectedBandArea = sideArea * (lowerRadius + upperRadius) * 8 /
                ((20 + shape.top) * 40);
            require(std::abs(bandArea - expectedBandArea) < expectedBandArea * 0.03,
                    "height-range painted area differs from the analytic band");
            std::cout << shape.name << ": facets=" << source.size()
                      << " sphereLeaves=" << leaves.size() << " gapCandidates=" << gap.size()
                      << " bandArea=" << bandArea << "/" << expectedBandArea << " passed\n";
        }
        std::cout << "Verified " << rayCount << " exact facet hits in identity and transformed poses\n";
    } catch (const std::exception& error) {
        std::cerr << "Round-model paint check failed after " << rayCount << " hits: "
                  << error.what() << '\n';
        return 1;
    }
    return 0;
}
