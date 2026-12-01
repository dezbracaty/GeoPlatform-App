#pragma once

#include "CadPointOperation.hpp"

namespace CadFaceEdit {

// Face ordinals are scoped to the captured definition, including its revision.
int pickFace(const CadAssemblyDB::Definition& definition, const Eigen::Vector3d& origin,
             const Eigen::Vector3d& direction);
std::shared_ptr<const CadPointEdit::Operation> makeOperation(
    const CadAssemblyDB::Definition& definition, int faceIndex,
    const CadAssemblyDB::MeshSettings& settings);

} // namespace CadFaceEdit
