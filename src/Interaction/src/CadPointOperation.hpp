#pragma once

#include "CadAssemblyDB.hpp"

#include <QMap>
#include <array>
#include <atomic>

namespace CadPointEdit {

using Values = QMap<QString, double>;

struct Field {
    QString id;
    QString label;
    QString unit;
    double value{};
};

struct Preview {
    bool valid{};
    vtkSmartPointer<vtkPolyData> surface;
    std::vector<std::array<Eigen::Vector3d, 2>> outline;
    std::optional<Eigen::Vector3d> marker;
    QString error;
};

struct Result {
    std::shared_ptr<const CadAssemblyDB::Definition> definition;
    vtkSmartPointer<vtkPolyData> mesh;
    QString error;
};

// An operation owns the meaning of its parameters. The input handlers and
// property panel share this contract and never reconstruct CAD constraints.
class Operation {
public:
    virtual ~Operation() = default;
    virtual QString label() const = 0;
    virtual QString constraintDescription() const = 0;
    virtual const std::vector<Field>& fields() const = 0;
    virtual Values fromLocalPosition(const Eigen::Vector3d& position) const = 0;
    virtual bool isUnchanged(const Values& values) const = 0;
    virtual Preview preview(const Values& values) const = 0;
    virtual Result rebuild(const CadAssemblyDB::Definition& definition, const Values& values,
                           const std::atomic_bool& cancelled,
                           const CadAssemblyDB::MeshSettings& settings) const = 0;
};

} // namespace CadPointEdit
