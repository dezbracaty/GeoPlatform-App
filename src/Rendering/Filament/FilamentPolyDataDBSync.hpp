#pragma once
#include "IFilamentDBSync.hpp"
namespace GeoPlatform::Rendering {
class FilamentSceneAdapter;
std::unique_ptr<IFilamentDBSync> createFilamentPolyDataDBSync(DBInstanceID id,
                                                              FilamentSceneAdapter& adapter);
} // namespace GeoPlatform::Rendering
