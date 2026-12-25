#include "FilamentSpace.hpp"

#include <cmath>

namespace GeoPlatform::Rendering {

filament::math::float3 toFilamentSpace(const Vector3& value) {
    return {value.x, value.z, -value.y};
}

filament::math::quatf toFilamentTangentFrame(
    const Vector3& sourceNormal) {
    using namespace filament::math;
    float3 normal = toFilamentSpace(sourceNormal);
    normal = length2(normal) < 1.0e-12f
        ? float3{0.0f, 0.0f, 1.0f}
        : normalize(normal);
    const float3 reference = std::abs(normal.z) < 0.999f
        ? float3{0.0f, 0.0f, 1.0f}
        : float3{0.0f, 1.0f, 0.0f};
    const float3 tangent = normalize(cross(reference, normal));
    return mat3f::packTangentFrame(
        mat3f{tangent, cross(normal, tangent), normal}, sizeof(float));
}

filament::math::mat4f toFilamentTransform(
    const Transform::Matrix4& matrix) {
    filament::math::mat4f source;
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            source[column][row] = matrix(row, column);
        }
    }
    const filament::math::mat4f appToFilament{
        filament::math::float4{1.0f, 0.0f, 0.0f, 0.0f},
        filament::math::float4{0.0f, 0.0f, -1.0f, 0.0f},
        filament::math::float4{0.0f, 1.0f, 0.0f, 0.0f},
        filament::math::float4{0.0f, 0.0f, 0.0f, 1.0f}};
    const filament::math::mat4f filamentToApp{
        filament::math::float4{1.0f, 0.0f, 0.0f, 0.0f},
        filament::math::float4{0.0f, 0.0f, 1.0f, 0.0f},
        filament::math::float4{0.0f, -1.0f, 0.0f, 0.0f},
        filament::math::float4{0.0f, 0.0f, 0.0f, 1.0f}};
    return appToFilament * source * filamentToApp;
}

} // namespace GeoPlatform::Rendering
