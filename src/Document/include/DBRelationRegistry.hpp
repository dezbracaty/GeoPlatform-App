#pragma once

#include <DBRelationTypes.hpp>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

class DBRelationRegistry {
public:
    static DBRelationRegistry& instance();

    bool registerOwnership(trans::TypeID sourceType,
                           trans::TypeID targetType,
                           const std::string& relationName,
                           bool many,
                           DBRelationDeletePolicy deletePolicy);

    bool registerDependency(trans::TypeID sourceType,
                            trans::TypeID targetType,
                            const std::string& relationName,
                            const std::string& ruleName,
                            std::set<std::string> watchedProperties,
                            DBRelationUpdateFunction update,
                            DBRelationAttachFunction attach = nullptr,
                            DBRelationDetachFunction detach = nullptr);

    bool registerParentReference(trans::TypeID childType,
                                 const std::string& fieldName,
                                 trans::TypeID parentType,
                                 const std::string& relationName);
    bool registerDependencyReference(trans::TypeID targetType,
                                     const std::string& fieldName,
                                     trans::TypeID sourceType,
                                     const std::string& relationName);

    std::optional<DBOwnershipRule> findOwnershipRule(trans::TypeID parentType,
                                                     trans::TypeID childType,
                                                     const std::string& relationName) const;

    std::vector<DBDependencyRule> findDependencyRules(trans::TypeID sourceType,
                                                      trans::TypeID targetType,
                                                      const std::string& relationName) const;

    std::optional<DBRelationReferenceRule> findRelationReferenceRule(trans::TypeID childType,
                                                                     const std::string& fieldName) const;

    std::vector<DBRelationReferenceRule> relationReferenceRules() const;

    bool wouldCreateTypeCycle(trans::TypeID sourceType, trans::TypeID targetType) const;

    void clear();

private:
    DBRelationRegistry() = default;

    bool hasTypePath(trans::TypeID current, trans::TypeID target, std::set<trans::TypeID>& visited) const;
    bool registerRelationReference(trans::TypeID childType,
                                   const std::string& fieldName,
                                   trans::TypeID parentType,
                                   const std::string& relationName,
                                   bool ownsChild,
                                   bool attachesDependency);
    const DBOwnershipRule* findOwnershipRulePtr(trans::TypeID parentType,
                                                trans::TypeID childType,
                                                const std::string& relationName) const;
    const DBDependencyRule* findDependencyRulePtr(trans::TypeID sourceType,
                                                  trans::TypeID targetType,
                                                  const std::string& relationName,
                                                  const std::string& ruleName) const;

    uint64_t m_nextRuleId = 1;
    std::vector<DBOwnershipRule> m_ownershipRules;
    std::vector<DBDependencyRule> m_dependencyRules;
    std::vector<DBRelationReferenceRule> m_relationReferenceRules;
    std::unordered_map<trans::TypeID, std::set<trans::TypeID>> m_typeDependencyGraph;
};
