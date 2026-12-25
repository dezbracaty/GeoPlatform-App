#pragma once

#include <Geometry.hpp>
#include <WindowDB.hpp>
#include <vtkCamera.h>
#include <vtkMath.h>
#include <vtkRenderer.h>
#include <algorithm>
#include <cmath>

namespace GeoPlatform::Rendering::OrcaGizmoSizing {

// Orca v2.4.1 GLGizmoBase::Grabber uses these sizes with inverse camera zoom.
inline constexpr double cubeSize = 16.0;
inline constexpr double extension = 0.75 * cubeSize;
inline constexpr double coneRadius = 0.75 * extension;
inline constexpr double moveConeHeight = 2.0 * extension;
inline constexpr double moveGap = 20.0;
inline constexpr int coneResolution = 36;

inline double worldPerLogicalPixel(vtkRenderer* renderer, const WindowDB* window,
                                   const Vector3& point) {
    if (!renderer || !renderer->IsActiveCameraCreated()) return 0.0;

    auto* camera = renderer->GetActiveCamera();
    const int* size = renderer->GetSize();
    const bool parallel = camera->GetParallelProjection();
    const int extent = size[!parallel && camera->GetUseHorizontalViewAngle() ? 0 : 1];
    if (extent <= 0) return 0.0;

    const double dpr = window ? std::max(1.0, double(window->getDevicePixelRatio())) : 1.0;
    if (parallel) return 2.0 * camera->GetParallelScale() * dpr / extent;

    const double* position = camera->GetPosition();
    const double* forward = camera->GetDirectionOfProjection();
    const double displacement[] = {point.x - position[0], point.y - position[1], point.z - position[2]};
    const double depth = vtkMath::Dot(displacement, forward);
    if (depth <= 0.0) return 0.0;
    return 2.0 * depth * std::tan(vtkMath::RadiansFromDegrees(camera->GetViewAngle()) / 2.0)
        * dpr / extent;
}

} // namespace GeoPlatform::Rendering::OrcaGizmoSizing
