#include "TessellationService.hpp"
#include "ParametricErrors.hpp"

#include <QCryptographicHash>
#include <QByteArray>

namespace GeoPlatform::Parametric {

TessellationOutput TessellationService::tessellate(const FeatureBuildOutput& buildOutput) const {
    TessellationOutput output;
    output.triangles = buildOutput.triangles;
    output.strategy = buildOutput.buildStrategy;
    output.meshHash = computeMeshHash(buildOutput.triangles);
    return output;
}

QString TessellationService::computeMeshHash(const std::vector<GeomTriangle>& triangles) const {
    QByteArray bytes;
    bytes.reserve(static_cast<int>(triangles.size() * 9 * sizeof(float)));

    auto appendVertex = [&bytes](const Vector3& v) {
        bytes.append(reinterpret_cast<const char*>(&v.x), sizeof(float));
        bytes.append(reinterpret_cast<const char*>(&v.y), sizeof(float));
        bytes.append(reinterpret_cast<const char*>(&v.z), sizeof(float));
    };

    for (const auto& tri : triangles) {
        appendVertex(tri.vertex1);
        appendVertex(tri.vertex2);
        appendVertex(tri.vertex3);
    }

    return QString::fromUtf8(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

} // namespace GeoPlatform::Parametric
