#include "DocumentRegistration.hpp"

namespace GeoPlatform::Document {

ModuleRegistrationList& moduleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerModule() {
    moduleRegistrations().execute();
}

} // namespace GeoPlatform::Document
