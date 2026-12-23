#include "VtkBackendRegistration.hpp"

namespace GPlatform::Rendering {

ModuleRegistrationList& vtkBackendModuleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerVtkBackendModule() {
    vtkBackendModuleRegistrations().execute();
}

} // namespace GPlatform::Rendering
