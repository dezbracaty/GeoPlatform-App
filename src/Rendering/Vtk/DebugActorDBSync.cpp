#include "DebugActorDBSync.hpp"
#include "VtkDBSyncFactory.hpp"

REGISTER_VTK_DBSYNC(TypeID::DEBUG_ACTOR_DB, DebugActorDBSync,
                        GeoPlatform::Rendering::RendererRoleSets::Prepare)
