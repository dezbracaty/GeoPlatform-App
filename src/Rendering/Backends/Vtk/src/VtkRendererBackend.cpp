#include "VtkRendererSession.hpp"
#include "VtkBackendRegistration.hpp"

#include <utility>

namespace GeoPlatform::Rendering {

void registerVtkRendererBackend(const RegisterAppRendererBackend& registerBackend) {
    registerVtkBackendModule();
    registerBackend({QStringLiteral("vtk"), QStringLiteral("VTK"), {GraphicsApi::OpenGL}},
        [](const RendererSessionCreateInfo& info, std::shared_ptr<IDocumentReadView> document,
           AppPickEligibility) {
            return VtkRendererSession::create(info, std::move(document));
        });
}

} // namespace GeoPlatform::Rendering
