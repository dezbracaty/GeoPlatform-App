#pragma once

#include "CadAssemblyDB.hpp"
#include "ModelGraphUtil.hpp"

#include <QString>
#include <atomic>

namespace StepImport {
struct Leaf {
    std::string occurrenceId;
    std::size_t solidIndex{};
    ModelGraphUtil::PartCreateInfo part;
};
struct Prepared {
    CadAssemblyDB::Version cad;
    std::vector<Leaf> leaves;
    ActorDB::BoundingBox bounds;
    QString error;
};
Prepared read(const QString& path, const std::atomic_bool& cancelled,
              const CadAssemblyDB::MeshSettings& settings = {});
vtkSmartPointer<vtkPolyData> meshSolid(const TopoDS_Shape& shape, const std::atomic_bool& cancelled,
                                     const CadAssemblyDB::MeshSettings& settings = {});
}
