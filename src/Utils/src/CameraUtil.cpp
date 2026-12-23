#include "CameraUtil.hpp"
#include <AppDBTypes.hpp>
#include <DocumentManager.hpp>
#include <CameraDB.hpp>
#include <ActorDB.hpp>
#include <SystemTypes.hpp>
#include "Foundation/Log.h"
#include <cmath>
#include <algorithm>
#include <vector>

#if defined(__APPLE__) && defined(__clang__)
// Import framing must agree with the camera's subsequent orbit calculation.
#pragma clang fp contract(off)
#endif

void CameraUtil::smartFitCamera(std::shared_ptr<CameraDB> camera, void* renderer) {
    if (!camera) {
        LOG_WARN("CameraUtil::smartFitCamera - Camera is null");
        return;
    }

    // 获取所有模型的边界
    float bounds[6] = {0, 0, 0, 0, 0, 0}; // 初始化为0
    bool hasModels = false;
    int totalModels = 0;

    // 通过DocumentManager获取所有几何体模型
    auto docManager = DocumentManager::instance();
    if (docManager) {

        // 获取所有几何体类型的模型
        std::vector<trans::TypeID> geometryTypes = {
            AppDBTypes::MODEL_INSTANCE_DB,
            AppDBTypes::GLB_DB,
            AppDBTypes::PRINT_BED_DB};
        for (auto type : geometryTypes) {
            auto instances = docManager->getDBInstancesByType(type);

            for (auto& instance : instances) {
                if (auto actorDB = std::dynamic_pointer_cast<ActorDB>(instance)) {
                    totalModels++;
                    const auto bbox = actorDB->worldBounds();

                    if (!hasModels) {
                        // 第一个模型，初始化边界
                        bounds[0] = bbox.min.x; // minX
                        bounds[1] = bbox.max.x; // maxX
                        bounds[2] = bbox.min.y; // minY
                        bounds[3] = bbox.max.y; // maxY
                        bounds[4] = bbox.min.z; // minZ
                        bounds[5] = bbox.max.z; // maxZ
                        hasModels = true;
                    } else {
                        // 扩展边界以包含这个模型
                        bounds[0] = std::min(bounds[0], bbox.min.x);
                        bounds[1] = std::max(bounds[1], bbox.max.x);
                        bounds[2] = std::min(bounds[2], bbox.min.y);
                        bounds[3] = std::max(bounds[3], bbox.max.y);
                        bounds[4] = std::min(bounds[4], bbox.min.z);
                        bounds[5] = std::max(bounds[5], bbox.max.z);
                    }
                }
            }
        }
        LOG_DEBUG("CameraUtil::smartFitCamera - Processed {} models", totalModels);
    } else {
        LOG_WARN("CameraUtil::smartFitCamera - DocumentManager not found!");
    }

    // 如果没有模型，使用默认的小边界
    if (!hasModels) {
        bounds[0] = -1;
        bounds[1] = 1; // X: -1 to 1
        bounds[2] = -1;
        bounds[3] = 1; // Y: -1 to 1
        bounds[4] = -1;
        bounds[5] = 1; // Z: -1 to 1
    }

    // 计算模型中心
    float center[3] = {
        (bounds[0] + bounds[1]) / 2.0f, // X中心
        (bounds[2] + bounds[3]) / 2.0f, // Y中心
        (bounds[4] + bounds[5]) / 2.0f  // Z中心
    };

    // 计算模型的最大尺寸
    float size[3] = {
        bounds[1] - bounds[0], // X尺寸
        bounds[3] - bounds[2], // Y尺寸
        bounds[5] - bounds[4]  // Z尺寸
    };
    float maxSize = std::max({size[0], size[1], size[2]});
    float plateSize = std::max(size[0], size[1]);
    float sceneSize = std::max(plateSize, maxSize);

    // 计算合适的距离（基于场景大小和视野角度）
    float viewAngle = camera->getFieldOfView();
    // 确保视野角度在合理范围内
    if (viewAngle <= 0.0f || viewAngle > 180.0f) {
        viewAngle = 45.0f; // 默认45度视野
    }

    // Fit the full FlashForge STL outline, not only the printable grid.
    float distance = sceneSize / (2.0f * std::tan(viewAngle * M_PI / 360.0f)) * 1.6f;

    // Match the default OrcaSlicer screenshot view provided by the user.
    float horizontal = -M_PI * 0.4f;
    float vertical = M_PI * 0.25f;

    float cosV = std::cos(vertical);
    Vector3 newPos;
    newPos.x = center[0] + distance * cosV * std::cos(horizontal);
    newPos.y = center[1] + distance * cosV * std::sin(horizontal);
    newPos.z = center[2] + distance * std::sin(vertical);

    LOG_DEBUG("CameraUtil::smartFitCamera - bounds X[{:.3f},{:.3f}] Y[{:.3f},{:.3f}] Z[{:.3f},{:.3f}], center=({:.3f},{:.3f},{:.3f}), size=({:.3f},{:.3f},{:.3f}), distance={:.3f}, horizontalDeg={:.3f}, verticalDeg={:.3f}",
             bounds[0], bounds[1], bounds[2], bounds[3], bounds[4], bounds[5],
             center[0], center[1], center[2],
             size[0], size[1], size[2],
             distance,
             horizontal * 180.0f / static_cast<float>(M_PI),
             vertical * 180.0f / static_cast<float>(M_PI));
    LOG_DEBUG("CameraUtil::smartFitCamera - setting CameraDB position=({:.3f},{:.3f},{:.3f}), target=({:.3f},{:.3f},{:.3f}), up=(-0.219,0.672,0.707)",
             newPos.x, newPos.y, newPos.z,
             center[0], center[1], center[2]);

    // 设置相机
    camera->setPosition(newPos);
    camera->setTarget(Vector3(center[0], center[1], center[2]));
    camera->setUpVector(Vector3(-0.21850801f, 0.67249851f, 0.70710678f));

    // 同步orbit参数，防止旋转时跳变
    camera->syncOrbitParametersFromPosition();

    LOG_DEBUG("CameraUtil::smartFitCamera - Camera positioned to fit {} models", totalModels);
}

void CameraUtil::fitCameraToBounds(std::shared_ptr<CameraDB> camera, const float* sceneBounds) {
    if (!camera || !sceneBounds) {
        LOG_WARN("CameraUtil::fitCameraToBounds - Invalid parameters");
        return;
    }

    // 计算场景中心
    float center[3] = {
        (sceneBounds[0] + sceneBounds[1]) / 2.0f,
        (sceneBounds[2] + sceneBounds[3]) / 2.0f,
        (sceneBounds[4] + sceneBounds[5]) / 2.0f};

    // 计算场景的最大尺寸
    float size[3] = {
        sceneBounds[1] - sceneBounds[0],
        sceneBounds[3] - sceneBounds[2],
        sceneBounds[5] - sceneBounds[4]};
    float maxSize = std::max({size[0], size[1], size[2]});

    // 保持当前相机的角度，只调整距离
    auto currentPos = camera->getPosition();
    auto currentTarget = camera->getTarget();
    auto currentUp = camera->getUpVector();

    // 计算从当前相机位置到焦点的方向（相机的朝向）
    auto direction = currentTarget - currentPos;

    // 归一化方向向量
    float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (length > 0) {
        direction.x /= length;
        direction.y /= length;
        direction.z /= length;
    }

    // 计算合适的距离（基于场景大小和视野角度）
    float viewAngle = camera->getFieldOfView();
    float distance = maxSize / (2.0f * std::tan(viewAngle * M_PI / 360.0f)) * 1.5f; // 1.5倍边距

    // 设置新的相机位置（保持角度，调整距离）
    auto newPos = Vector3(center[0], center[1], center[2]) + Vector3(direction.x * distance, direction.y * distance, direction.z * distance);

    camera->setPosition(newPos);
    camera->setTarget(Vector3(center[0], center[1], center[2]));
    camera->setUpVector(currentUp); // 保持上向量

    LOG_DEBUG("CameraUtil::fitCameraToBounds - Adjusted camera distance to {} for scene size {}", distance, maxSize);
}
