#include "DebugActorDBSync.hpp"
#include <AppDBTypes.hpp>
#include "VtkDBSyncFactory.hpp"

REGISTER_VTK_DBSYNC(AppDBTypes::DEBUG_ACTOR_DB, DebugActorDBSync,
                        GeoPlatform::Rendering::RendererRoleSets::Prepare)
