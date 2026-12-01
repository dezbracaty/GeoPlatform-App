#pragma once

#include "CadPointOperation.hpp"

class ModelInstanceDB;
class ModelPartDB;
class ViewportProjectionSnapshot;

namespace CadPointEdit {

struct Capture {
    std::uint64_t projectGeneration{};
    std::weak_ptr<ModelInstanceDB> instance;
    std::weak_ptr<ModelPartDB> part;
    DBInstanceID instanceId, partId, geometryId, bedId;
    std::uint64_t geometryRevision{};
    std::string occurrenceId;
    std::string bindingKey;
    int faceIndex{};
    int sourceVertex{};
    CadAssemblyDB::VersionPtr version;
    const CadAssemblyDB::Definition* definition{};
    std::shared_ptr<const Operation> operation;
    CadAssemblyDB::Matrix instanceTransform, partTransform;
};

std::shared_ptr<const Capture> captureFace(const std::shared_ptr<ModelInstanceDB>& instance,
    CadAssemblyDB::VersionPtr version, const std::string& bindingKey, int faceIndex);
std::shared_ptr<const Capture> captureVertex(const std::shared_ptr<ModelInstanceDB>& instance,
    CadAssemblyDB::VersionPtr version, const std::string& bindingKey, int sourceVertex);
std::vector<std::array<Eigen::Vector3d, 2>> relatedEdges(
    const CadAssemblyDB::Definition& definition, const CadAssemblyDB::Point& point, double deflectionMm);
vtkSmartPointer<vtkPolyData> previewGeometry(
    const Preview& preview, const CadAssemblyDB::Matrix& toWorld,
    const ViewportProjectionSnapshot& projection, double markerRadius = 6.5);
bool stillCurrent(const Capture& capture);
Values initialValues(const Operation& operation);
bool publish(const Capture& capture, Result result, QString& error);

} // namespace CadPointEdit
