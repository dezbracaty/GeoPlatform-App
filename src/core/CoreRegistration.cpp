#include "CoreRegistration.hpp"

namespace GeoPlatform::Core {

ModuleRegistrationList& moduleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerModule() {
    moduleRegistrations().execute();
}

} // namespace GeoPlatform::Core
