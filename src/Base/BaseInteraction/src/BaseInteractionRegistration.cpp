#include "BaseInteractionRegistration.hpp"

namespace GeoPlatform::BaseInteraction {

ModuleRegistrationList& moduleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerModule() {
    moduleRegistrations().execute();
}

} // namespace GeoPlatform::BaseInteraction
