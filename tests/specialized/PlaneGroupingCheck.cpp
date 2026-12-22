// App place-on-face contract. Numerical extraction is additionally
// checked against the original GLGizmoFlatten Git object by OrcaFlattenSourceCheck.
#include "TestRoundMeshFixture.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

GeoPlatform::Interaction::FlattenResult build(GeoPlatform::Geometry::TriangleMesh mesh) {
    GeoPlatform::Interaction::FlattenRequest request;
    request.volumes.push_back(std::move(mesh));
    const auto result = GeoPlatform::Interaction::buildFlattenPlanes(request);
    require(result.success, result.error.c_str());
    return result;
}

void checkCaps(const GeoPlatform::Interaction::FlattenResult& result, int expected, float radius,
               int sides, float height) {
    int caps = 0;
    const double expectedArea = .5 * sides * radius * radius * std::sin(2. * std::acos(-1.) / sides);
    float previousArea = std::numeric_limits<float>::max();
    require(result.planes.size() <= 254, "Orca candidate count exceeds its 254-plane contract");
    for (const auto& plane : result.planes) {
        require(plane.area_mm2 <= previousArea, "Orca planes are not ranked largest first");
        previousArea = plane.area_mm2;
        const auto& n = plane.normal;
        require(std::abs(n[0]*n[0] + n[1]*n[1] + n[2]*n[2] - 1.) < 1.e-6,
                "Output plane normal is not normalized");
        require(plane.vertices.size() >= 3, "Empty or degenerate selectable polygon");
        for (const auto& p : plane.vertices)
            require(std::all_of(p.begin(), p.end(), [](double v) { return std::isfinite(v); }),
                    "Non-finite polygon vertex");
        if (std::abs(n[2]) < .9999) continue;
        ++caps;
        for (const auto& p : plane.vertices)
            require(std::abs(p[2] - (n[2] < 0. ? -.1 : height + .1)) < .001,
                    "Cap offset differs from Orca's outward 0.1 mm lift");
        if (n[2] < 0.) require(std::abs(plane.area_mm2 - expectedArea) < .02,
                              "Bottom cap lost area during hull/group construction");
    }
    require(caps == expected, "A solid of revolution lost its placeable cap");
}
}

int main() {
    try {
        for (int sides : {32, 128, 512}) {
            for (float top : {0.f, 10.f, 20.f}) {
                const auto mesh = testRoundMesh(sides, 20.f, top, 40.f);
                const auto result = build(mesh);
                checkCaps(result, top > 0.f ? 2 : 1, 20.f, sides, 40.f);
                if (top == 0.f && sides == 32)
                    require(result.planes.size() == 33, "Coarse cone lost supporting side facets");
                if (top == 0.f && sides >= 128)
                    require(result.planes.size() == 1, "Fine cone filtering differs from original Orca");
                std::printf("round sides=%d top_radius=%.0f: %zu Orca planes, caps retained\n",
                            sides, top, result.planes.size());

                // Translation must not change grouping, normal or area. Rotation
                // is performed on instance pose, after object-space grouping.
                GeoPlatform::Interaction::FlattenRequest request;
                request.volumes.push_back(mesh);
                constexpr double c = .8660254037844386, s = .5;
                request.model_to_world = {1,0,0,10000, 0,c,-s,-20000, 0,s,c,100, 0,0,0,1};
                const auto placed = GeoPlatform::Interaction::buildFlattenPlanes(request);
                require(placed.success && placed.planes.size() == result.planes.size(),
                        "Instance rotation/translation changed Orca plane grouping");
                std::vector<bool> matchedCaps(placed.planes.size(), false);
                for (std::size_t i = 0; i < result.planes.size(); ++i) {
                    const auto& a = result.planes[i];
                    const auto& b = placed.planes[i];
                    require(std::abs(a.area_mm2 - b.area_mm2) < .03,
                            "Rigid instance pose changed candidate area");
                    // Orca ranks only by area. Equal-area caps, as well as side
                    // planes, can exchange rank after a rigid transform.
                    if (std::abs(a.normal[2]) > .9999) {
                        std::size_t match = placed.planes.size();
                        for (std::size_t j = 0; j < placed.planes.size(); ++j) {
                            const auto& normal = placed.planes[j].normal;
                            if (std::abs(normal[0]) < 1.e-5 &&
                                std::abs(normal[1] + s * a.normal[2]) < 1.e-5 &&
                                std::abs(normal[2] - c * a.normal[2]) < 1.e-5) {
                                require(match == placed.planes.size(),
                                        "Instance rotation produced duplicate cap directions");
                                match = j;
                            }
                        }
                        require(match != placed.planes.size(),
                                "World normal did not follow the instance rotation");
                        require(!matchedCaps[match], "Instance caps did not match one-to-one");
                        matchedCaps[match] = true;
                        const auto& cap = placed.planes[match];
                        require(std::abs(a.area_mm2 - cap.area_mm2) < .03,
                                "Rigid instance pose changed cap area");
                        for (const auto& point : cap.vertices) {
                            const double localZ = -s * (point[1] + 20000.) + c * (point[2] - 100.);
                            require(std::abs(localZ - (a.normal[2] < 0. ? -.1 : 40.1)) < .001,
                                    "World polygon received the instance transform twice");
                        }
                    }
                }
            }
        }
        // Scale/mirror must preserve outward normals, world-space filtering
        // and the outward offset; translation is deliberately large.
        GeoPlatform::Interaction::FlattenRequest mirrored;
        mirrored.volumes.push_back(testRoundMesh(128, 20, 0, 40));
        mirrored.model_to_world = {-2,0,0,10000, 0,1,0,20000, 0,0,-.5,50, 0,0,0,1};
        const auto mirrorResult = GeoPlatform::Interaction::buildFlattenPlanes(mirrored);
        require(mirrorResult.success && !mirrorResult.planes.empty(), "Scaled/mirrored cone has no planes");
        const auto& cap = mirrorResult.planes.front();
        require(cap.normal[2] > .9999, "Mirroring did not flip the cap's outward normal");
        for (const auto& p : cap.vertices)
            require(std::abs(p[2] - 50.1) < .001, "Mirrored cap offset is not in world millimeters");

        // Some imported meshes have large coordinates in their source geometry,
        // rather than in the instance pose. The normalized hull predicate must
        // not overflow on their signed fixed-point coordinates.
        for (float offset : {-200000.f, 200000.f}) {
            auto shifted = testRoundMesh(128, 20, 0, 40);
            for (auto& point : shifted.vertices) { point.x += offset; point.y -= offset; }
            const auto result = build(std::move(shifted));
            require(result.planes.size() == 1 && result.planes.front().normal[2] < -.9999,
                    "Off-origin source geometry lost its bottom cap");
            require(std::abs(result.planes.front().area_mm2 - 1256.13246) < 2.,
                    "Off-origin source geometry changed its cap area");
        }

        const auto tiny = build(testRoundMesh(32, .5f, 0, 1.2f));
        require(tiny.planes.empty(), "Sub-5mm2 faces bypassed Orca area filtering");
        GeoPlatform::Interaction::FlattenRequest bad;
        bad.volumes.push_back(testRoundMesh(32, 20, 0, 40));
        bad.volumes[0].triangles[0].vertex_a = 999999;
        require(!GeoPlatform::Interaction::buildFlattenPlanes(bad).success, "Invalid triangle index was accepted");
        bad.volumes[0] = testRoundMesh(32, 20, 0, 40);
        bad.model_to_world[0] = 0.;
        require(!GeoPlatform::Interaction::buildFlattenPlanes(bad).success, "Singular instance pose was accepted");
        bad = {};
        require(!GeoPlatform::Interaction::buildFlattenPlanes(bad).success, "Empty geometry was accepted");
        bad.volumes.push_back(testRoundMesh(32, 20, 0, 40));
        bad.volumes[0].vertices[0].x = std::numeric_limits<float>::quiet_NaN();
        require(!GeoPlatform::Interaction::buildFlattenPlanes(bad).success, "Non-finite geometry was accepted");
        bad.volumes[0] = testRoundMesh(32, 20, 0, 40);
        for (auto& point : bad.volumes[0].vertices) point.z = 0;
        require(!GeoPlatform::Interaction::buildFlattenPlanes(bad).success, "A planar mesh was accepted as a solid hull");
        std::puts("Orca flatten solids, transforms, offsets, filters and invalid inputs passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
