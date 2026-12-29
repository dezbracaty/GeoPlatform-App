#pragma once

#include <InteractionRuntime.hpp>
#include <PickService.hpp>
#include <RenderPickViewportHost.hpp>

#include <map>

namespace TestPickViewport {

struct Attachment {
    DBInstanceID viewId{INVALID_DB_ID};
    std::uint64_t generation{};
    QSizeF logicalSize;
    std::shared_ptr<GeoPlatform::Rendering::IRenderPickCapability> pickCapability;
    GeoPlatform::Rendering::RendererRole role{GeoPlatform::Rendering::RendererRole::Compatibility};
};

inline auto& ids() {
    static std::map<DBInstanceID, GeoPlatform::Rendering::RenderViewId> views;
    return views;
}

inline void attach(const Attachment& view) {
    using GeoPlatform::Rendering::RenderPickViewportHost;
    auto entry = ids().find(view.viewId);
    if (entry == ids().end()) {
        entry = ids().emplace(view.viewId, RenderPickViewportHost::allocateViewId()).first;
    }
    interactionPickService().setRenderViewLookup([](DBInstanceID dbId) {
        const auto view = ids().find(dbId);
        return view == ids().end() ? 0 : view->second;
    });
    RenderPickViewportHost::attach({entry->second, view.viewId, view.generation, view.role,
        {view.logicalSize, view.logicalSize.toSize(), 1}, true, view.pickCapability});
}

inline void detach(DBInstanceID dbId, std::uint64_t generation) {
    const auto view = ids().find(dbId);
    if (view == ids().end()) return;
    GeoPlatform::Rendering::RenderPickViewportHost::detach(view->second, generation);
    ids().erase(view);
    if (ids().empty()) interactionPickService().setRenderViewLookup({});
}

} // namespace TestPickViewport
