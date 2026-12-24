#pragma once

#include "ModuleRegistration.hpp"
#include "QmlRegistration.hpp"

namespace GeoPlatform::Document {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::Document

#define REGISTER_DOCUMENT_QML_SINGLETON_CUSTOM(ClassName, QmlName, Creator)       \
    GEOPLATFORM_QML_SINGLETON_CUSTOM_REGISTRATION(                                  \
        GeoPlatform::Document::moduleRegistrations, "GeoPlatform", 1, 0,             \
        ClassName, QmlName, Creator)
