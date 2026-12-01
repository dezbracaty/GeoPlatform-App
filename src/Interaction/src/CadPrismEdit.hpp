#pragma once

#include "CadPointOperation.hpp"

#include <atomic>
#include <array>

namespace CadPrismEdit {

struct Profile;

struct Plan {
    std::shared_ptr<const Profile> profile;
    Eigen::Vector3d normal;
    Eigen::Vector3d anchor;
};

using CadPointEdit::Preview;
using CadPointEdit::Result;

std::shared_ptr<const CadPointEdit::Operation> makeOperation(
    const CadAssemblyDB::Definition& definition, int sourceVertex);
std::optional<Plan> prepare(const CadAssemblyDB::Definition& definition, int sourceVertex);
Preview preview(const Plan& plan, const Eigen::Vector3d& target);
Result rebuild(const CadAssemblyDB::Definition& definition, const Plan& plan,
               const Eigen::Vector3d& target, const std::atomic_bool& cancelled,
               const CadAssemblyDB::MeshSettings& settings);

} // namespace CadPrismEdit
