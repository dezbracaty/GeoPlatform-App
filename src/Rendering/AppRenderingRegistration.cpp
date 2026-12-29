#include "AppRenderingRegistration.hpp"
#include <ActorDB.hpp>
#include <PlatePreviewView.hpp>
#include <VtkBackendRegistration.hpp>
#include <VtkDBSyncFactory.hpp>
#include "VtkAntialiasingController.hpp"
#include <QtQml/qqml.h>
#ifdef GEOPLATFORM_ENABLE_FILAMENT
namespace GeoPlatform::Rendering { void registerAppFilamentSyncs(); }
#endif

namespace GeoPlatform::Rendering {
namespace {
void registerVtkPreviewPolicy() {
    VtkDBSyncFactory::getInstance().setViewPolicy({
        [](const RendererInstanceContext& context, const IDocumentReadView& document,
           const AutoRegisterDB& object) {
            if (context.role != RendererRole::Preview) return true;
            const auto view = document.get<WindowDB>(context.windowId);
            return !view || includesPlatePreviewObject(view->platePreview(), object);
        },
        [](const RendererInstanceContext& context, const DocumentChange& change) -> std::vector<trans::TypeID> {
            if (context.role != RendererRole::Preview || change.id != context.windowId ||
                change.changeType != ChangeType::PROPERTY_CHANGED ||
                change.propertyName != WindowDB::PlatePreviewChanged) return {};
            return {platePreviewTypes.begin(), platePreviewTypes.end()};
        },
    });
}
}

REGISTER_VTK_BACKEND_ENTRY(registerVtkPreviewPolicy())

QString appRendererBackendId(RendererRole role) {
    switch (role) {
    case RendererRole::Compatibility:
    case RendererRole::Prepare:
    case RendererRole::Preview:
        return QStringLiteral("vtk");
    case RendererRole::Realistic:
        return QStringLiteral("filament");
    case RendererRole::None:
        return {};
    }
    return {};
}

AppPickEligibility appPickEligibility() {
    return [](const AutoRegisterDB& object) {
        const auto* actor = dynamic_cast<const ActorDB*>(&object);
        return actor && actor->isPickable();
    };
}

std::unique_ptr<QObject> createAppVtkAntialiasingPreferences() {
    auto settings = std::make_unique<VtkAntialiasingSettings>();
    static const int registration = qmlRegisterType<VtkAntialiasingController>(
        "GeoPlatform", 1, 0, "VtkAntialiasingController");
    Q_UNUSED(registration);
    return settings;
}

void registerAppRendering() {
    if (!registerAppRendererFactories().isEmpty()) return;
    registerVtkBackendModule();
#ifdef GEOPLATFORM_ENABLE_FILAMENT
    registerAppFilamentSyncs();
#endif
}
}
