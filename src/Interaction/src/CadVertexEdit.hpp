#pragma once

#include "CadPointOperation.hpp"

namespace CadVertexEdit {

std::shared_ptr<const CadPointEdit::Operation> makeOperation(
    const CadAssemblyDB::Definition& definition, int sourceVertex,
    const CadAssemblyDB::MeshSettings& settings);

} // namespace CadVertexEdit
