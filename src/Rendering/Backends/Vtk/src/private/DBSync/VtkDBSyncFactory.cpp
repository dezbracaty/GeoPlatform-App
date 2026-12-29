#include "VtkDBSyncFactory.hpp"
#include "Foundation/Log.h"

#include <utility>

void VtkDBSyncFactory::setViewPolicy(ViewPolicy policy) {
    m_viewPolicy = std::move(policy);
}

VtkDBSyncFactory::ViewPolicy VtkDBSyncFactory::viewPolicy() const {
    return m_viewPolicy;
}

bool VtkDBSyncFactory::registerDBSync(
    trans::TypeID typeId,
    DBSyncCreator creator,
    GeoPlatform::Rendering::RendererRoleMask rendererRoles,
    InstancePredicate instancePredicate) {
    uint32_t typeValue = typeId.getValue();
    if (m_registrations.find(typeId) != m_registrations.end()) {
        LOG_ERROR("VtkDBSyncFactory: duplicate TypeID registration rejected: {}",
                  typeValue);
        return false;
    }
    m_registrations.emplace(
        typeId,
        DBSyncRegistration{
            std::move(creator), rendererRoles, std::move(instancePredicate)});
    // LOG_INFO("VtkDBSyncFactory: Registered DBSync for TypeID value: {}", typeValue);
    return true;
}

std::shared_ptr<IDBSync> VtkDBSyncFactory::createDBSync(
    trans::TypeID dbType,
    GeoPlatform::Rendering::RendererRole rendererRole,
    const std::shared_ptr<const AutoRegisterDB>& dbInstance) const {
    uint32_t typeValue = dbType.getValue();
    LOG_DEBUG("VtkDBSyncFactory::createDBSync - Request for type: {}", typeValue);

    const auto* registration = findRegistration(dbType);
    if (registration && GeoPlatform::Rendering::supportsRendererRole(
                            registration->rendererRoles, rendererRole)) {
        LOG_DEBUG("VtkDBSyncFactory::createDBSync - Creating DBSync for registered type: {}", typeValue);
        return registration->creator();
    }

    LOG_DEBUG("VtkDBSyncFactory::createDBSync - Type {} is not registered for renderer role {}",
              typeValue, static_cast<std::uint32_t>(rendererRole));
    return nullptr;
}

std::vector<trans::TypeID> VtkDBSyncFactory::getRegisteredTypes(
    GeoPlatform::Rendering::RendererRole rendererRole) const {
    std::vector<trans::TypeID> types;
    for (const auto& [typeId, registration] : m_registrations) {
        if (GeoPlatform::Rendering::supportsRendererRole(
                registration.rendererRoles, rendererRole)) {
            types.push_back(typeId);
        }
    }
    return types;
}

bool VtkDBSyncFactory::hasDBSync(
    trans::TypeID typeId,
    GeoPlatform::Rendering::RendererRole rendererRole) const {
    const auto* registration = findRegistration(typeId);
    return registration && GeoPlatform::Rendering::supportsRendererRole(
                               registration->rendererRoles, rendererRole);
}

bool VtkDBSyncFactory::acceptsDBInstance(
    trans::TypeID typeId,
    const GeoPlatform::Rendering::RendererInstanceContext& rendererContext,
    const std::shared_ptr<const AutoRegisterDB>& dbInstance) const {
    const auto* registration = findRegistration(typeId);
    if (!registration || !dbInstance ||
        !GeoPlatform::Rendering::supportsRendererRole(
            registration->rendererRoles, rendererContext.role)) {
        return false;
    }

    return !registration->instancePredicate ||
           registration->instancePredicate(rendererContext, dbInstance);
}

const VtkDBSyncFactory::DBSyncRegistration*
VtkDBSyncFactory::findRegistration(trans::TypeID typeId) const {
    const auto it = m_registrations.find(typeId);
    return it == m_registrations.end() ? nullptr : &it->second;
}

VtkDBSyncFactory& VtkDBSyncFactory::getInstance() {
    static VtkDBSyncFactory factory;
    return factory;
}
