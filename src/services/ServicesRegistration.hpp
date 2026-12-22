#pragma once

#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::Services {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::Services

#define REGISTER_SERVICES_QML_SINGLETON_CUSTOM(                                 \
    ClassName, QmlName, Creator)                                                \
    GEOPLATFORM_QML_SINGLETON_CUSTOM_REGISTRATION(                                \
        GeoPlatform::Services::moduleRegistrations, "GeoPlatform", 1, 0,           \
        ClassName, QmlName, Creator)

#define REGISTER_SERVICES_QML_TYPE(ClassName, QmlName)                          \
    GEOPLATFORM_QML_TYPE_REGISTRATION(                                             \
        GeoPlatform::Services::moduleRegistrations, "GeoPlatform", 1, 0,            \
        ClassName, QmlName)
