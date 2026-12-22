#pragma once

#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::BaseUI {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::BaseUI

#define REGISTER_BASE_UI_QML_SINGLETON_CUSTOM(ClassName, QmlName, Creator)       \
    GEOPLATFORM_QML_SINGLETON_CUSTOM_REGISTRATION(                                 \
        GeoPlatform::BaseUI::moduleRegistrations, "GeoPlatform", 1, 0,             \
        ClassName, QmlName, Creator)
