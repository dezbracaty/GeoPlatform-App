#pragma once

#include "IFilamentDBSync.hpp"

#include <RendererInstanceContext.hpp>

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

class AutoRegisterDB;
namespace GeoPlatform::Document { struct DocumentChange; }

namespace GeoPlatform::Rendering {

class FilamentSceneAdapter;

class FilamentDBSyncFactory final {
public:
    using Creator = std::function<std::unique_ptr<IFilamentDBSync>(
        DBInstanceID,
        FilamentSceneAdapter&)>;
    using InstancePredicate = std::function<bool(
        const RendererInstanceContext&,
        const std::shared_ptr<const AutoRegisterDB>&)>;

    struct Registration {
        Creator creator;
        RendererRoleMask rendererRoles{0};
        InstancePredicate instancePredicate;
    };

    FilamentDBSyncFactory() = default;
    static FilamentDBSyncFactory& instance();
    using EnvironmentSynchronizer = std::function<void(FilamentSceneAdapter&)>;
    void setEnvironmentSynchronizer(EnvironmentSynchronizer synchronizer);
    void synchronizeEnvironment(FilamentSceneAdapter& adapter) const;

    // Configure during registration, before creating sessions. Runs on the
    // document's notification thread for properties only. Empty forwards all.
    using PropertyChangeFilter = std::function<bool(const Document::DocumentChange&)>;
    void setPropertyChangeFilter(PropertyChangeFilter filter);
    PropertyChangeFilter propertyChangeFilter() const;

    bool registerDBSync(
        trans::TypeID type,
        Creator creator,
        RendererRoleMask rendererRoles,
        InstancePredicate instancePredicate = {});
    std::unique_ptr<IFilamentDBSync> createDBSync(
        DBInstanceID id,
        trans::TypeID type,
        const RendererInstanceContext& rendererContext,
        const std::shared_ptr<const AutoRegisterDB>& db,
        FilamentSceneAdapter& adapter) const;
    std::vector<trans::TypeID> registeredTypes(RendererRole role) const;
    bool supports(trans::TypeID type, RendererRole role) const;

private:
    const Registration* find(trans::TypeID type) const;

    std::unordered_map<trans::TypeID, Registration> m_registrations;
    EnvironmentSynchronizer m_environmentSynchronizer;
    PropertyChangeFilter m_propertyChangeFilter;
};

} // namespace GeoPlatform::Rendering
