#include "VtkBackendRegistration.hpp"

namespace GeoPlatform::Rendering {

ModuleRegistrationList& vtkBackendModuleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerVtkBackendModule() {
    vtkBackendModuleRegistrations().execute();
}

} // namespace GeoPlatform::Rendering
