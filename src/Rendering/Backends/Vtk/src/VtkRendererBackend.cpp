#include "VtkRendererSession.hpp"
#include "VtkBackendRegistration.hpp"

#include <IRendererBackendFactory.hpp>
#include <RendererBackendCatalog.hpp>
#include <stdexcept>

namespace GPlatform::Rendering {
namespace {

class VtkRendererBackendFactory final : public IRendererBackendFactory {
public:
    RendererBackendDescriptor descriptor() const override {
        return {
            QStringLiteral("vtk"),
            QStringLiteral("VTK"),
            {GraphicsApi::OpenGL}
        };
    }

    std::shared_ptr<IRendererSession> createSession(
        const RendererSessionCreateInfo& createInfo) const override {
        if (createInfo.graphicsRuntime.api != GraphicsApi::OpenGL) {
            return {};
        }
        return VtkRendererSession::create(createInfo);
    }
};

} // namespace

void registerVtkRendererBackend(RendererBackendCatalog& catalog) {
    registerVtkBackendModule();
    if (!catalog.registerFactory(std::make_shared<VtkRendererBackendFactory>())) {
        throw std::runtime_error(
            "Cannot register the built-in VTK provider: renderer ID 'vtk' is already in use");
    }
}

} // namespace GPlatform::Rendering
