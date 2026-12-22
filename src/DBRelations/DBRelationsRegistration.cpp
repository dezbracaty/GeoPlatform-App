#include "DBRelationsRegistration.hpp"
#include "ModelGraphRelations.hpp"

namespace GeoPlatform::DBRelations {

ModuleRegistrationList& moduleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerModule() {
    ModelGraphRelations::registerRelations();
    moduleRegistrations().execute();
}

} // namespace GeoPlatform::DBRelations
