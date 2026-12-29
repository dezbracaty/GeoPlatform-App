#pragma once

#include "IDBSync.hpp"
#include <memory>
#include <unordered_map>
#include <functional>
#include <vector>
#include "Foundation/Log.h"
#include "RendererInstanceContext.hpp"
#include "VtkBackendRegistration.hpp"
#include <TransDBTypes.hpp>

class AutoRegisterDB;

/**
 * @brief Registers VTK DBSync implementations by DB type and renderer role.
 *
 * AppRendering supplies concrete implementations of IDBSync. Registered
 * module entries run through the VTK backend registration function.
 */
class VtkDBSyncFactory {
public:
    using DBSyncCreator = std::function<std::shared_ptr<IDBSync>()>;
    using InstancePredicate = std::function<bool(
        const GeoPlatform::Rendering::RendererInstanceContext&,
        const std::shared_ptr<const AutoRegisterDB>&)>;

    struct ViewPolicy {
        // Read-only membership test on the render worker.
        std::function<bool(const GeoPlatform::Rendering::RendererInstanceContext&,
                           const IDocumentReadView&, const AutoRegisterDB&)> includes;
        // Classifies notifications for the bound view. May run on the
        // document notifier; must not access GUI or renderer state.
        std::function<std::vector<trans::TypeID>(
            const GeoPlatform::Rendering::RendererInstanceContext&,
            const DocumentChange&)> affectedTypes;
    };

    struct DBSyncRegistration {
        DBSyncCreator creator;
        GeoPlatform::Rendering::RendererRoleMask rendererRoles{
            GeoPlatform::Rendering::RendererRoleSets::Compatibility};
        InstancePredicate instancePredicate;
    };
    
    static VtkDBSyncFactory& getInstance();

    // Configure during module registration, before opening sessions. Each
    // adapter copies the policy; empty predicates impose no view filter.
    void setViewPolicy(ViewPolicy policy);
    ViewPolicy viewPolicy() const;
    
    /**
     * @brief 注册DBSync创建器（动态注册）
     * @param typeId DB类型ID
     * @param creator DBSync创建函数
     * @return 注册成功返回 true；重复 TypeID 返回 false，原注册保持不变
     */
    bool registerDBSync(
        trans::TypeID typeId,
        DBSyncCreator creator,
        GeoPlatform::Rendering::RendererRoleMask rendererRoles,
        InstancePredicate instancePredicate = {});
    
    /**
     * @brief 创建DBSync对象
     * @param dbType 数据库对象的类型ID
     * @return 对应的DBSync智能指针，如果不支持则返回nullptr
     */
    std::shared_ptr<IDBSync> createDBSync(
        trans::TypeID dbType,
        GeoPlatform::Rendering::RendererRole rendererRole,
        const std::shared_ptr<const AutoRegisterDB>& dbInstance) const;
    
    /**
     * @brief 获取所有已注册的DB类型
     * @return 支持的DB类型列表
     */
    std::vector<trans::TypeID> getRegisteredTypes(
        GeoPlatform::Rendering::RendererRole rendererRole) const;
    
    /**
     * @brief 检查是否有注册的DBSync
     * @param typeId DB类型ID
     * @return 是否已注册
     */
    bool hasDBSync(
        trans::TypeID typeId,
        GeoPlatform::Rendering::RendererRole rendererRole) const;

    bool acceptsDBInstance(
        trans::TypeID typeId,
        const GeoPlatform::Rendering::RendererInstanceContext& rendererContext,
        const std::shared_ptr<const AutoRegisterDB>& dbInstance) const;
    
private:
    VtkDBSyncFactory() = default;
    ~VtkDBSyncFactory() = default;
    VtkDBSyncFactory(const VtkDBSyncFactory&) = delete;
    VtkDBSyncFactory& operator=(const VtkDBSyncFactory&) = delete;

    const DBSyncRegistration* findRegistration(trans::TypeID typeId) const;
    
    std::unordered_map<trans::TypeID, DBSyncRegistration> m_registrations;
    ViewPolicy m_viewPolicy;
};

#define REGISTER_VTK_DBSYNC(TypeIdValue, SyncClass, RendererRoles)                       \
    void register##SyncClass() {                                                         \
        auto& factory = VtkDBSyncFactory::getInstance();                                 \
        factory.registerDBSync(                                                          \
            TypeIdValue,                           \
            [] { return std::make_shared<SyncClass>(); },                               \
            RendererRoles);                                                              \
    }                                                                                    \
    REGISTER_VTK_BACKEND_ENTRY(register##SyncClass())

#define REGISTER_VTK_DBSYNC_FILTERED(TypeIdValue, SyncClass, RendererRoles, Predicate)     \
    void register##SyncClass() {                                                           \
        auto& factory = VtkDBSyncFactory::getInstance();                                   \
        factory.registerDBSync(                                                            \
            TypeIdValue,                             \
            [] { return std::make_shared<SyncClass>(); },                                 \
            RendererRoles,                                                                 \
            Predicate);                                                                    \
    }                                                                                      \
    REGISTER_VTK_BACKEND_ENTRY(register##SyncClass())
