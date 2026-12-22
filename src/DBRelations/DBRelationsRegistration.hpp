#pragma once

#include "ModuleRegistration.hpp"

namespace GeoPlatform::DBRelations {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::DBRelations

#define REGISTER_DB_RELATIONS(RegistrationCall)                                  \
    GEOPLATFORM_ADD_MODULE_REGISTRATION(                                            \
        GeoPlatform::DBRelations::moduleRegistrations, RegistrationCall)
