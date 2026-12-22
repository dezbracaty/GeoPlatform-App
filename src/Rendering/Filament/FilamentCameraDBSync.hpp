#pragma once

#include "IFilamentDBSync.hpp"

#include <memory>

namespace GeoPlatform::Rendering {

class FilamentSceneAdapter;

std::unique_ptr<IFilamentDBSync> createFilamentCameraDBSync(
    DBInstanceID id,
    FilamentSceneAdapter& adapter);

} // namespace GeoPlatform::Rendering
