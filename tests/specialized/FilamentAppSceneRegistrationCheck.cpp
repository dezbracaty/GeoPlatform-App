#include <AppRenderingRegistration.hpp>
#include <AppDBTypes.hpp>
#include <FilamentDBSyncFactory.hpp>

#include <iostream>

int main() {
    using namespace GeoPlatform::Rendering;
    registerAppRendering();
    auto& factory = FilamentDBSyncFactory::instance();
    const auto types = factory.registeredTypes(RendererRole::Compatibility);
    if (types.size() != 8 ||
        !factory.supports(AppDBTypes::MODEL_INSTANCE_DB, RendererRole::Compatibility) ||
        !factory.supports(AppDBTypes::GLB_DB, RendererRole::Compatibility) ||
        !factory.supports(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB, RendererRole::Compatibility) ||
        !factory.supports(AppDBTypes::SKYBOX_DB, RendererRole::Realistic)) {
        std::cerr << "App Filament scene mappings are incomplete\n";
        return 1;
    }
    return 0;
}
