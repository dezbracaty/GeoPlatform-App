#pragma once

#include <memory>
#include <string>

#include "BaseID.hpp"
#include <TransDBTypes.hpp>

class AutoRegisterDB;
namespace GeoPlatform::Document { class BaseDocument; }

// BaseDB-side port implemented by the Document module.
class IDocumentRegistry {
public:
    virtual ~IDocumentRegistry() = default;
    virtual GeoPlatform::Document::BaseDocument* transactionDocumentPort() { return nullptr; }

    virtual DBInstanceID registerDBInstance(std::shared_ptr<AutoRegisterDB> instance,
                                            trans::TypeID dbType, bool recordCreation = false) = 0;
    virtual bool unregisterDBInstance(const DBInstanceID& id) = 0;
    virtual void unregisterDestroyedInstance(const DBInstanceID& id, const AutoRegisterDB* expected) noexcept = 0;
    virtual void notifyPropertyChanged(AutoRegisterDB* object, const std::string& fieldName) = 0;
};

IDocumentRegistry* documentRegistry();
void setDocumentRegistry(IDocumentRegistry* registry);
