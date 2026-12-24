#pragma once

#include "IFilamentDBSync.hpp"

#include <memory>

namespace GeoPlatform::Rendering {

class FilamentSceneAdapter;

std::unique_ptr<IFilamentDBSync> createFilamentGlbDBSync(
    DBInstanceID id,
    TypeID type,
    FilamentSceneAdapter& adapter);

} // namespace GeoPlatform::Rendering
