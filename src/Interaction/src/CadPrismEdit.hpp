#pragma once

#include "CadAssemblyDB.hpp"

#include <atomic>

namespace CadPrismEdit {

struct Profile;

struct Plan {
    std::shared_ptr<const Profile> profile;
    Eigen::Vector3d normal;
    Eigen::Vector3d anchor;
};

struct Result {
    std::shared_ptr<const CadAssemblyDB::Definition> definition;
    vtkSmartPointer<vtkPolyData> mesh;
    QString error;
};

std::optional<Plan> prepare(const CadAssemblyDB::Definition& definition, int sourceVertex);
Result rebuild(const CadAssemblyDB::Definition& definition, const Plan& plan,
               const Eigen::Vector3d& target, const std::atomic_bool& cancelled);

} // namespace CadPrismEdit
