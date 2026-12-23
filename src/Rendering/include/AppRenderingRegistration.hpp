#pragma once

#include <RenderPickTypes.hpp>
#include <RendererRole.hpp>
#include <QString>

namespace GPlatform::Rendering {
void registerAppRendererFactories();
void registerAppRendering();
PickEligibility appPickEligibility();
QString appRendererBackendId(RendererRole role);
}
