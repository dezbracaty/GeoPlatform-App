#include "FilamentDBSyncFactory.hpp"
#include <AppDBTypes.hpp>

#include "FilamentCameraDBSync.hpp"
#include "FilamentLightDBSync.hpp"
#include "FilamentGlbDBSync.hpp"
#include "FilamentManualSupportDBSync.hpp"
#include "FilamentPolyDataDBSync.hpp"
#include "FilamentModelInstanceDBSync.hpp"
#include "FilamentPrintBedDBSync.hpp"
#include "FilamentSkyboxDBSync.hpp"

#include "FilamentEnvironmentController.hpp"
#include "FilamentSceneAdapter.hpp"
#include <ActorDB.hpp>
#include <IDocumentReadView.hpp>
#include <SkyboxDB.hpp>
#include <ThemeDB.hpp>
#include <StudioBackgroundResource.hpp>
#include <mutex>

namespace GeoPlatform::Rendering {
namespace {
constexpr RendererRoleMask kSceneRoles = RendererRoleSets::PrepareAndPreview | RendererRole::Realistic;
constexpr RendererRoleMask kPrepareRoles = RendererRoleSets::Prepare | RendererRole::Realistic;

void synchronizeDefaultEnvironment(FilamentSceneAdapter& adapter) {
    const auto& document = adapter.document();
    if (!document || !document->getDBs(AppDBTypes::SKYBOX_DB).empty()) return;
    const auto themes = document->getDBs(AppDBTypes::THEME_DB);
    const auto theme = themes.empty() ? nullptr :
        std::dynamic_pointer_cast<const ThemeDB>(themes.front());
    auto settings = FilamentEnvironmentController::defaultSettings();
    settings.backgroundPath = resolveStudioBackgroundResource(
        kPrintStudioEnvironmentUri, theme && theme->theme() == ThemeDB::Mode::Dark);
    adapter.environmentController().apply(settings);
}
}
static void registerFilamentSyncs() {
    auto& factory = FilamentDBSyncFactory::instance();
    factory.registerDBSync(AppDBTypes::TRANSIENT_POLY_DATA_ACTOR_DB,
                   createFilamentPolyDataDBSync, RendererRoleSets::Prepare);
    factory.registerDBSync(
        AppDBTypes::GLB_DB,
        [](DBInstanceID id, FilamentSceneAdapter& adapter) {
            return createFilamentGlbDBSync(id, adapter);
        },
        kSceneRoles);
    factory.registerDBSync(
        AppDBTypes::MODEL_INSTANCE_DB,
        [](DBInstanceID id, FilamentSceneAdapter& adapter) {
            return createFilamentModelInstanceDBSync(id, adapter);
        },
        kSceneRoles);
    factory.registerDBSync(
        AppDBTypes::MANUAL_SUPPORT_DB,
        createFilamentManualSupportDBSync,
        kPrepareRoles);
    factory.registerDBSync(
        AppDBTypes::PRINT_BED_DB,
        createFilamentPrintBedDBSync,
        kSceneRoles);
    factory.registerDBSync(
        AppDBTypes::LIGHT_DB,
        createFilamentLightDBSync,
        kSceneRoles);
    factory.registerDBSync(
        AppDBTypes::CAMERA_DB,
        createFilamentCameraDBSync,
        kSceneRoles,
        [](const RendererInstanceContext& context,
           const std::shared_ptr<const AutoRegisterDB>& db) {
            return db && db->getDBInstanceID() == context.cameraId;
        });
    factory.registerDBSync(
        AppDBTypes::SKYBOX_DB,
        createFilamentSkyboxDBSync,
        kSceneRoles);
    factory.setEnvironmentSynchronizer(synchronizeDefaultEnvironment);
    factory.setPropertyChangeFilter([](const DocumentChange& change) {
        // App pickability is checked at native completion without rebuilding
        // the scene or waking the renderer for this property on its own.
        return change.propertyName != ActorDB::PROP_Pickable().nameView();
    });
}

void registerAppFilamentSyncs() {
    static std::once_flag once;
    std::call_once(once, registerFilamentSyncs);
}
} // namespace GeoPlatform::Rendering
