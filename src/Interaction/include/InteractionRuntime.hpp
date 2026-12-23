#pragma once

namespace GPlatform::Interaction { class SnapService; }

class PickService;

// Initialize interaction services before QML creates render items.
void registerInteractionRuntime();

PickService& interactionPickService();
const GPlatform::Interaction::SnapService& interactionSnapService();

// Starts process-wide default interaction handlers after module registration.
// Renderer backends must never own this lifecycle responsibility.
bool startDefaultInteractionHandlers();
