#include "AppRenderingRegistration.hpp"
#include <VtkBackendRegistration.hpp>
#ifdef GEOPLATFORM_ENABLE_FILAMENT
namespace GeoPlatform::Rendering { void registerAppFilamentSyncs(); }
#endif

namespace GeoPlatform::Rendering {
void registerAppRendering() {
    registerVtkBackendModule();
#ifdef GEOPLATFORM_ENABLE_FILAMENT
    registerAppFilamentSyncs();
#endif
}
}
