#include <AppRenderingRegistration.hpp>
#include <FilamentDBSyncFactory.hpp>

#include <iostream>

int main() {
    using namespace GeoPlatform::Rendering;
    registerAppRendering();
    auto& factory = FilamentDBSyncFactory::instance();
    const auto types = factory.registeredTypes(RendererRole::Compatibility);
    if (types.size() != 8 ||
        !factory.supports(TypeID::MODEL_INSTANCE_DB, RendererRole::Compatibility) ||
        !factory.supports(TypeID::GLB_DB, RendererRole::Compatibility) ||
        !factory.supports(TypeID::TRANSIENT_POLY_DATA_ACTOR_DB, RendererRole::Compatibility) ||
        !factory.supports(TypeID::SKYBOX_DB, RendererRole::Realistic)) {
        std::cerr << "App Filament scene mappings are incomplete\n";
        return 1;
    }
    return 0;
}
