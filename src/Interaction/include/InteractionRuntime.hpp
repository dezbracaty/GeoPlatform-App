#pragma once

#include <memory>

namespace GeoPlatform::Rendering {
class IRenderViewLifecycleSink;
}

namespace GeoPlatform::Interaction { class SnapService; }

class PickService;

// Composition-root hook: installs Interaction implementations behind the
// BaseInteraction/BaseRender ports before QML creates render items.
void registerInteractionRuntime();

std::shared_ptr<GeoPlatform::Rendering::IRenderViewLifecycleSink>
interactionRenderViewLifecycleSink();
PickService& interactionPickService();
const GeoPlatform::Interaction::SnapService& interactionSnapService();

// Starts process-wide default interaction handlers after module registration.
// Renderer backends must never own this lifecycle responsibility.
bool startDefaultInteractionHandlers();
