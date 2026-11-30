#pragma once

#include "CadPrismEdit.hpp"

class ModelInstanceDB;
class ModelPartDB;

namespace CadPointEdit {

struct Capture {
    std::uint64_t projectGeneration{};
    std::weak_ptr<ModelInstanceDB> instance;
    std::weak_ptr<ModelPartDB> part;
    DBInstanceID instanceId, partId, geometryId, bedId;
    std::uint64_t geometryRevision{};
    std::string occurrenceId;
    int sourceVertex{};
    CadAssemblyDB::VersionPtr version;
    const CadAssemblyDB::Definition* definition{};
    CadPrismEdit::Plan plan;
    CadAssemblyDB::Matrix instanceTransform, partTransform, definitionToWorld, worldToDefinition;
};

std::shared_ptr<const Capture> capture(const std::shared_ptr<ModelInstanceDB>& instance,
    CadAssemblyDB::VersionPtr version, const std::string& occurrenceId, int sourceVertex);
bool stillCurrent(const Capture& capture);
Eigen::Vector3d constrainedTarget(const Capture& capture, const Vector3& world);
Vector3 previewWorld(const Capture& capture, const Eigen::Vector3d& target);
bool publish(const Capture& capture, CadPrismEdit::Result result, QString& error);

} // namespace CadPointEdit
