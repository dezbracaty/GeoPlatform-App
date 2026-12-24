#pragma once

#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::Core {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::Core

#define REGISTER_CORE_QML_SINGLETON(ClassName, QmlName)                         \
    GEOPLATFORM_QML_SINGLETON_REGISTRATION(                                       \
        GeoPlatform::Core::moduleRegistrations, "GeoPlatform", 1, 0,               \
        ClassName, QmlName)

#define REGISTER_CORE_QML_SINGLETON_CUSTOM(ClassName, QmlName, Creator)         \
    GEOPLATFORM_QML_SINGLETON_CUSTOM_REGISTRATION(                                \
        GeoPlatform::Core::moduleRegistrations, "GeoPlatform", 1, 0,               \
        ClassName, QmlName, Creator)
