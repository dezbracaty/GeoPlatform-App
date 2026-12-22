#pragma once

#include "ModuleRegistration.hpp"

#include <TransDBSerialization.hpp>

namespace GeoPlatform::AppDB {

ModuleRegistrationList& moduleRegistrations();
void registerModule();

} // namespace GeoPlatform::AppDB

// A FIELD value codec belongs to its data module, not to a DB constructor.
// Keep the stable type key first so template types containing commas can be
// passed through __VA_ARGS__ without aliases made only for the macro.
#define REGISTER_APPDB_FIELD_VALUE_CODEC(StableTypeKey, ...)                    \
    GEOPLATFORM_ADD_MODULE_REGISTRATION(                                          \
        GeoPlatform::AppDB::moduleRegistrations,                                  \
        trans::registerPropertyType<__VA_ARGS__>(StableTypeKey))
