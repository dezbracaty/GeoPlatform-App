#pragma once

#include "ModuleRegistration.hpp"

namespace GeoPlatform::Rendering {

ModuleRegistrationList& vtkBackendModuleRegistrations();
// Registers every VTK DBSync factory entry exactly once.
void registerVtkBackendModule();

} // namespace GeoPlatform::Rendering

#define REGISTER_VTK_BACKEND_ENTRY(RegistrationCall)                             \
    GEOPLATFORM_ADD_MODULE_REGISTRATION(                                            \
        GeoPlatform::Rendering::vtkBackendModuleRegistrations, RegistrationCall)
