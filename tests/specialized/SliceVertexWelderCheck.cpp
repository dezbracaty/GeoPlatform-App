#include "SliceVertexWelder.hpp"

#include <array>
#include <cstdlib>
#include <iostream>

namespace {

int fail(const char* message) {
    std::cerr << "SliceVertexWelderCheck: " << message << '\n';
    return EXIT_FAILURE;
}

} // namespace

int main() {
    GeoPlatform::SliceVertexWelder welder(6);
    const std::array<libslicer::SliceVertex, 6> triangleSoup{{
        {0.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f},
    }};
    const std::array<std::uint32_t, 6> expected{{0, 1, 2, 0, 2, 3}};
    for (std::size_t index = 0; index < triangleSoup.size(); ++index) {
        if (welder.indexFor(triangleSoup[index]) != expected[index]) {
            return fail("duplicate triangle-soup vertices were not welded stably");
        }
    }
    if (welder.size() != 4) {
        return fail("unexpected welded vertex count");
    }
    const auto vertices = welder.takeVertices();
    if (vertices.size() != 4 || vertices[3].x != -1.0f) {
        return fail("first-seen vertex order was not preserved");
    }
    return EXIT_SUCCESS;
}
