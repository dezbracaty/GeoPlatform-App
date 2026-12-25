#pragma once

namespace GeoPlatform::Interaction { class SnapService; }

class PickService;

// Initialize interaction services before QML creates render items.
void registerInteractionRuntime();

PickService& interactionPickService();
const GeoPlatform::Interaction::SnapService& interactionSnapService();

// Starts process-wide default interaction handlers after module registration.
// Renderer backends must never own this lifecycle responsibility.
bool startDefaultInteractionHandlers();
