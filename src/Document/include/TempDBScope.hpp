#pragma once

#include <AutoRegisterDB.hpp>

#include <memory>
#include <utility>
#include <vector>

/**
 * Owns the registration lifetime of a group of temporary DB instances.
 * Instances use their normal concrete DB types and the normal DocumentManager;
 * only their negative instance IDs distinguish their lifetime.
 */
class TempDBScope final {
public:
    TempDBScope() = default;
    ~TempDBScope();

    TempDBScope(const TempDBScope&) = delete;
    TempDBScope& operator=(const TempDBScope&) = delete;

    template <typename T, typename... Args>
    std::shared_ptr<T> create(Args&&... args) {
        return AutoRegisterDB::createTempTracked<T>(
            m_registrations, std::forward<Args>(args)...);
    }

    void clear();
    std::vector<DBInstanceID> ids() const;

private:
    std::vector<AutoRegisterDB::TemporaryRegistration> m_registrations;
};
