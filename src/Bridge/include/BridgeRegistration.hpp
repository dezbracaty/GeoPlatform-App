#pragma once

#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::Bridge {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::Bridge

#define REGISTER_BRIDGE_QML_SINGLETON_CUSTOM(ClassName, QmlName, Creator)         \
    GEOPLATFORM_QML_SINGLETON_CUSTOM_REGISTRATION(                                  \
        GeoPlatform::Bridge::moduleRegistrations, "GeoPlatform", 1, 0,               \
        ClassName, QmlName, Creator)

#define REGISTER_BRIDGE_QML_TYPE(ClassName, QmlName)                              \
    GEOPLATFORM_QML_TYPE_REGISTRATION(                                              \
        GeoPlatform::Bridge::moduleRegistrations, "GeoPlatform", 1, 0,               \
        ClassName, QmlName)
