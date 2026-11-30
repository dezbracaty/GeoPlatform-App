#pragma once

#include "CadAssemblyDB.hpp"
#include "ModelGraphUtil.hpp"

#include <QString>
#include <atomic>

namespace StepImport {
struct Leaf {
    std::string occurrenceId;
    ModelGraphUtil::PartCreateInfo part;
};
struct Prepared {
    CadAssemblyDB::Version cad;
    std::vector<Leaf> leaves;
    ActorDB::BoundingBox bounds;
    QString error;
};
Prepared read(const QString& path, const std::atomic_bool& cancelled);
vtkSmartPointer<vtkPolyData> meshSolid(TopoDS_Shape& shape, const std::atomic_bool& cancelled);
}
