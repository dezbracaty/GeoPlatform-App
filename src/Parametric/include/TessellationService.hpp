#pragma once

#include "ParametricModelTypes.hpp"

namespace GeoPlatform::Parametric {

class TessellationService {
public:
    TessellationOutput tessellate(const FeatureBuildOutput& buildOutput) const;

private:
    QString computeMeshHash(const std::vector<GeomTriangle>& triangles) const;
};

} // namespace GeoPlatform::Parametric
