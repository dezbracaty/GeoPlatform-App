#include "FilamentDBSyncFactory.hpp"


#include "Foundation/Log.h"

#include <AutoRegisterDB.hpp>

#include <algorithm>
#include <utility>

namespace GeoPlatform::Rendering {
FilamentDBSyncFactory& FilamentDBSyncFactory::instance() {
    static FilamentDBSyncFactory factory;
    return factory;
}
void FilamentDBSyncFactory::setEnvironmentSynchronizer(EnvironmentSynchronizer synchronizer) {
    m_environmentSynchronizer = std::move(synchronizer);
}
void FilamentDBSyncFactory::synchronizeEnvironment(FilamentSceneAdapter& adapter) const {
    if (m_environmentSynchronizer) m_environmentSynchronizer(adapter);
}

void FilamentDBSyncFactory::setPropertyChangeFilter(PropertyChangeFilter filter) {
    m_propertyChangeFilter = std::move(filter);
}

FilamentDBSyncFactory::PropertyChangeFilter
FilamentDBSyncFactory::propertyChangeFilter() const {
    return m_propertyChangeFilter;
}

bool FilamentDBSyncFactory::registerDBSync(
    trans::TypeID type,
    Creator creator,
    RendererRoleMask rendererRoles,
    InstancePredicate instancePredicate) {
    if (!creator || rendererRoles == 0) return false;
    const auto [it, inserted] = m_registrations.emplace(
        type,
        Registration{
            std::move(creator), rendererRoles,
            std::move(instancePredicate)});
    if (!inserted) {
        LOG_ERROR(
            "FilamentDBSyncFactory: duplicate TypeID registration rejected: {}",
            type.getValue());
    }
    return inserted;
}

std::unique_ptr<IFilamentDBSync> FilamentDBSyncFactory::createDBSync(
    DBInstanceID id,
    trans::TypeID type,
    const RendererInstanceContext& rendererContext,
    const std::shared_ptr<const AutoRegisterDB>& db,
    FilamentSceneAdapter& adapter) const {
    const auto* registration = find(type);
    if (!registration ||
        !supportsRendererRole(registration->rendererRoles, rendererContext.role) ||
        (registration->instancePredicate &&
         !registration->instancePredicate(rendererContext, db))) {
        return {};
    }
    return registration->creator(id, adapter);
}

std::vector<trans::TypeID> FilamentDBSyncFactory::registeredTypes(
    RendererRole role) const {
    std::vector<trans::TypeID> result;
    result.reserve(m_registrations.size());
    for (const auto& [type, registration] : m_registrations) {
        if (supportsRendererRole(registration.rendererRoles, role)) {
            result.push_back(type);
        }
    }
    std::sort(
        result.begin(), result.end(),
        [](trans::TypeID lhs, trans::TypeID rhs) {
            return lhs < rhs;
        });
    return result;
}

bool FilamentDBSyncFactory::supports(trans::TypeID type, RendererRole role) const {
    const auto* registration = find(type);
    return registration &&
        supportsRendererRole(registration->rendererRoles, role);
}

const FilamentDBSyncFactory::Registration*
FilamentDBSyncFactory::find(trans::TypeID type) const {
    const auto found = m_registrations.find(type);
    return found == m_registrations.end() ? nullptr : &found->second;
}

} // namespace GeoPlatform::Rendering
