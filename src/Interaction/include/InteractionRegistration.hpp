#pragma once

#include "ActionRegistration.hpp"
#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::Interaction {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::Interaction

#define REGISTER_INTERACTION_ACTION(HandlerClass, ...)                            \
    GEOPLATFORM_ACTION_REGISTRATION(                                                \
        GeoPlatform::Interaction::moduleRegistrations, HandlerClass, __VA_ARGS__)

#define REGISTER_PERSISTENT_INTERACTION_ACTION(HandlerClass, ...)                 \
    GEOPLATFORM_PERSISTENT_ACTION_REGISTRATION(                                     \
        GeoPlatform::Interaction::moduleRegistrations, HandlerClass, __VA_ARGS__)

#define REGISTER_INTERACTION_QML_SINGLETON(ClassName, QmlName)                    \
    GEOPLATFORM_QML_SINGLETON_REGISTRATION(                                         \
        GeoPlatform::Interaction::moduleRegistrations, "GeoPlatform", 1, 0,          \
        ClassName, QmlName)

#define REGISTER_INTERACTION_QML_SINGLETON_CUSTOM(ClassName, QmlName, Creator)    \
    GEOPLATFORM_QML_SINGLETON_CUSTOM_REGISTRATION(                                  \
        GeoPlatform::Interaction::moduleRegistrations, "GeoPlatform", 1, 0,         \
        ClassName, QmlName, Creator)
