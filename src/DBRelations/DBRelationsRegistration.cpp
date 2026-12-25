#include "DBRelationsRegistration.hpp"

namespace GeoPlatform::DBRelations {

ModuleRegistrationList& moduleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerModule() {
    moduleRegistrations().execute();
}

} // namespace GeoPlatform::DBRelations
