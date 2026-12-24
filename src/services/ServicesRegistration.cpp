#include "ServicesRegistration.hpp"

namespace GeoPlatform::Services {

ModuleRegistrationList& moduleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerModule() {
    moduleRegistrations().execute();
}

} // namespace GeoPlatform::Services
