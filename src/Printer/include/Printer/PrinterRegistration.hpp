#pragma once

#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::Printer {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::Printer

#define REGISTER_PRINTER_QML_SINGLETON_CUSTOM(ClassName, QmlName, Creator)        \
    GEOPLATFORM_QML_SINGLETON_CUSTOM_REGISTRATION(                                  \
        GeoPlatform::Printer::moduleRegistrations,                                  \
        "GeoPlatform", 1, 0, ClassName, QmlName, Creator)
