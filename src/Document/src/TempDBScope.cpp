#include "TempDBScope.hpp"

#include "DocumentManager.hpp"

TempDBScope::~TempDBScope() {
    clear();
}

void TempDBScope::clear() {
    auto* document = DocumentManager::instance();
    for (auto it = m_registrations.rbegin(); it != m_registrations.rend(); ++it)
        document->removeTemporaryInstance(it->second.lock());
    m_registrations.clear();
}

std::vector<DBInstanceID> TempDBScope::ids() const {
    std::vector<DBInstanceID> result;
    result.reserve(m_registrations.size());
    for (const auto& entry : m_registrations) result.push_back(entry.first);
    return result;
}
