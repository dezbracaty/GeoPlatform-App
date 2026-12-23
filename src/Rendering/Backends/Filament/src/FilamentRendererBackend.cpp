#include "FilamentRendererSession.hpp"

#include <IRendererBackendFactory.hpp>
#include "Foundation/Log.h"
#include <RendererBackendCatalog.hpp>

namespace GPlatform::Rendering {
namespace {

class FilamentRendererBackendFactory final : public IRendererBackendFactory {
public:
    RendererBackendDescriptor descriptor() const override {
        return {
            QStringLiteral("filament"),
            QStringLiteral("Google Filament"),
            {GraphicsApi::OpenGL}
        };
    }

    std::shared_ptr<IRendererSession> createSession(
        const RendererSessionCreateInfo& createInfo) const override {
        if (createInfo.graphicsRuntime.api != GraphicsApi::OpenGL) {
            return {};
        }
        return FilamentRendererSession::create(createInfo);
    }
};

} // namespace

void registerFilamentRendererBackend(RendererBackendCatalog& catalog) {
    if (!catalog.registerFactory(std::make_shared<FilamentRendererBackendFactory>())) {
        LOG_ERROR("Cannot register the built-in Filament provider: renderer ID 'filament' is already in use");
    }
}

} // namespace GPlatform::Rendering
