#pragma once

#include "FlattenGeometry.hpp"
#include <cmath>

// Closed regular solids of revolution, in mm, with outward winding. The same
// analytic fixtures exercise the App geometry calculation and the real App Handler.
inline GeoPlatform::Geometry::TriangleMesh testRoundMesh(int sides, float bottomRadius,
                                                float topRadius, float height) {
    GeoPlatform::Geometry::TriangleMesh mesh;
    for (int ring = 0; ring < (topRadius > 0.f ? 2 : 1); ++ring) {
        const float radius = ring ? topRadius : bottomRadius;
        for (int i = 0; i < sides; ++i) {
            const double angle = 2. * std::acos(-1.) * i / sides;
            mesh.vertices.push_back({float(radius * std::cos(angle)),
                                     float(radius * std::sin(angle)), ring ? height : 0.f});
        }
    }
    if (topRadius == 0.f) mesh.vertices.push_back({0.f, 0.f, height});
    const auto triangle = [&](int a, int b, int c) {
        mesh.triangles.push_back({std::uint32_t(a), std::uint32_t(b), std::uint32_t(c)});
    };
    for (int i = 0; i < sides; ++i) {
        const int next = (i + 1) % sides;
        if (topRadius == 0.f) triangle(i, next, sides);
        else {
            triangle(i, next, sides + next);
            triangle(i, sides + next, sides + i);
        }
    }
    for (int i = 1; i + 1 < sides; ++i) {
        triangle(0, i + 1, i);
        if (topRadius > 0.f) triangle(sides, sides + i, sides + i + 1);
    }
    return mesh;
}
