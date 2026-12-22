#pragma once

#include "IFilamentDBSync.hpp"

#include <memory>

namespace GeoPlatform::Rendering {

class FilamentSceneAdapter;

std::unique_ptr<IFilamentDBSync> createFilamentSkyboxDBSync(
    DBInstanceID id,
    FilamentSceneAdapter& adapter);

} // namespace GeoPlatform::Rendering
