#pragma once

#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::BaseInteraction {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::BaseInteraction

#define REGISTER_BASE_INTERACTION_QML_SINGLETON(ClassName, QmlName)               \
    GEOPLATFORM_QML_SINGLETON_REGISTRATION(                                         \
        GeoPlatform::BaseInteraction::moduleRegistrations,                          \
        "GeoPlatform", 1, 0, ClassName, QmlName)
