#pragma once

#include <BaseID.hpp>
#include <IDocumentReadView.hpp>

#include <QSize>

#include <span>

namespace GeoPlatform::Rendering {

class IFilamentDBSync {
public:
    virtual ~IFilamentDBSync() = default;

    virtual DBInstanceID objectId() const noexcept = 0;
    virtual void initialize() = 0;
    virtual void applyChanges(std::span<const DocumentChange> changes) = 0;
    virtual void synchronize(const QSize& viewportSize) = 0;
    virtual void shutdown() noexcept = 0;
};

} // namespace GeoPlatform::Rendering
