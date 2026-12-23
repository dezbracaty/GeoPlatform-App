#pragma once

#include <RenderPickTypes.hpp>
#include <RendererRole.hpp>
#include <QObject>
#include <QString>
#include <memory>

namespace GPlatform::Rendering {
void registerAppRendererFactories();
void registerAppRendering();
std::unique_ptr<QObject> createAppVtkAntialiasingPreferences();
PickEligibility appPickEligibility();
QString appRendererBackendId(RendererRole role);
}
