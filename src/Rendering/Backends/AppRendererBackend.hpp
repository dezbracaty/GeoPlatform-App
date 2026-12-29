#pragma once

#include <ViewportFactory.hpp>

class AutoRegisterDB;
class IDocumentReadView;

namespace GeoPlatform::Rendering {

// Evaluated on the backend worker using the live object held by the read view.
// The callback must not throw or access GUI state.
using AppPickEligibility = std::function<bool(const AutoRegisterDB&)>;
using AppRendererSessionFactory = std::function<std::shared_ptr<IRendererSession>(
    const RendererSessionCreateInfo&, std::shared_ptr<IDocumentReadView>, AppPickEligibility)>;
using RegisterAppRendererBackend =
    std::function<bool(RendererBackendDescriptor, AppRendererSessionFactory)>;

void registerVtkRendererBackend(const RegisterAppRendererBackend& registerBackend);
void registerFilamentRendererBackend(const RegisterAppRendererBackend& registerBackend);

} // namespace GeoPlatform::Rendering
