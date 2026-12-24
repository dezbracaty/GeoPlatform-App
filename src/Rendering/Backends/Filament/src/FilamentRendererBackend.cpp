#include "FilamentRendererSession.hpp"

#include <utility>

namespace GPlatform::Rendering {

void registerFilamentRendererBackend(const RegisterAppRendererBackend& registerBackend) {
    registerBackend({QStringLiteral("filament"), QStringLiteral("Google Filament"), {GraphicsApi::OpenGL}},
        [](const RendererSessionCreateInfo& info, std::shared_ptr<IDocumentReadView> document,
           AppPickEligibility eligibility) {
            return FilamentRendererSession::create(info, std::move(document), std::move(eligibility));
        });
}

} // namespace GPlatform::Rendering
