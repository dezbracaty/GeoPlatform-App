#include "AppRenderingRegistration.hpp"
#include <ActorDB.hpp>
#include <VtkBackendRegistration.hpp>
#ifdef GPLATFORM_ENABLE_FILAMENT
namespace GPlatform::Rendering { void registerAppFilamentSyncs(); }
#endif

namespace GPlatform::Rendering {
PickEligibility appPickEligibility() {
    return [](const AutoRegisterDB& object) {
        const auto* actor = dynamic_cast<const ActorDB*>(&object);
        return actor && actor->isPickable();
    };
}

void registerAppRendering() {
    registerVtkBackendModule();
#ifdef GPLATFORM_ENABLE_FILAMENT
    registerAppFilamentSyncs();
#endif
}
}
