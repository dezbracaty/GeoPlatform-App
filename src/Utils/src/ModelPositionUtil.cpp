#include "ModelPositionUtil.hpp"
#include <AppDBTypes.hpp>
#include "ActorDB.hpp"
#include "Foundation/Log.h"
#include "PrintBedDB.hpp"
#include "DocumentManager.hpp"
#include <algorithm>
#include <limits>
#include <cmath>

// === 辅助函数：获取平台尺寸 ===
namespace {
    ModelPositionUtil::PlacementArea getDefaultPlacementArea() {
        // 默认值
        const float DEFAULT_WIDTH = 400.0f;
        const float DEFAULT_HEIGHT = 400.0f;
        const Vector3 DEFAULT_CENTER(0.0f, 0.0f, 0.0f);

        auto docManager = DocumentManager::instance();
        if (!docManager) {
            LOG_DEBUG("DocumentManager 不可用，使用默认平台尺寸 {}x{}", DEFAULT_WIDTH, DEFAULT_HEIGHT);
            return {DEFAULT_WIDTH, DEFAULT_HEIGHT, DEFAULT_CENTER};
        }

        auto printBeds = docManager->getDBInstancesByType(AppDBTypes::PRINT_BED_DB);
        if (printBeds.empty()) {
            LOG_DEBUG("未找到 PrintBedDB，使用默认平台尺寸 {}x{}", DEFAULT_WIDTH, DEFAULT_HEIGHT);
            return {DEFAULT_WIDTH, DEFAULT_HEIGHT, DEFAULT_CENTER};
        }

        auto printBed = std::dynamic_pointer_cast<PrintBedDB>(printBeds[0]);
        if (!printBed) {
            LOG_DEBUG("PrintBedDB 转换失败，使用默认平台尺寸 {}x{}", DEFAULT_WIDTH, DEFAULT_HEIGHT);
            return {DEFAULT_WIDTH, DEFAULT_HEIGHT, DEFAULT_CENTER};
        }

        float width = printBed->getWidth();
        float height = printBed->getHeight();
        Vector3 center = printBed->getCenter();

        LOG_DEBUG("从 PrintBedDB 获取平台尺寸: {}x{}, 中心({:.1f}, {:.1f}, {:.1f})",
                 width, height, center.x, center.y, center.z);

        return {width, height, center};
    }
}

Vector3 ModelPositionUtil::adjustPositionToBed(const Vector3& basePosition,
                                                const Vector3& boundingBoxMin,
                                                const Vector3& boundingBoxMax) {
    Vector3 adjustedPosition = basePosition;

    // 🎯 要求1：basePosition是目标模型中心点
    // 🔧 要求2：计算让模型底部贴在打印床上需要的偏移

    // 计算模型的几何中心（相对于原始包围盒）
    Vector3 geometryCenter = calculateGeometryCenter(boundingBoxMin, boundingBoxMax);

    // 计算从几何中心到底部的距离
    float centerToBottom = geometryCenter.z - boundingBoxMin.z;

    // 如果我们将模型中心放在basePosition.z，那么模型底部将在：
    float modelBottomZ = basePosition.z - centerToBottom;

    // 计算让模型底部贴在打印床上（Z=0）需要的偏移
    float zOffset = 0.0f - modelBottomZ;

    // 应用偏移
    adjustedPosition.z = basePosition.z + zOffset;

    // 确保最终Z坐标不小于0（模型不在平台下方）
    if (adjustedPosition.z < 0.0f) {
        LOG_WARN("调整后Z坐标仍小于0，强制设为0: {} -> 0", adjustedPosition.z);
        adjustedPosition.z = 0.0f;
    }

    LOG_DEBUG("贴合托盘位置计算: 基础位置({:.3f}, {:.3f}, {:.3f}) -> 调整后({:.3f}, {:.3f}, {:.3f})",
             basePosition.x, basePosition.y, basePosition.z,
             adjustedPosition.x, adjustedPosition.y, adjustedPosition.z);

    return adjustedPosition;
}

Vector3 ModelPositionUtil::adjustPositionToBed(const Vector3& basePosition,
                                                std::shared_ptr<ActorDB> actor) {
    if (!actor) {
        LOG_WARN("ModelPositionUtil::adjustPositionToBed: actor为空，返回原始位置");
        return basePosition;
    }

    try {
        // 🔧 关键修复：使用原始几何包围盒而不是变换后包围盒
        // 这样可以正确计算模型相对于中心点的底部位置
        const auto originBounds = actor->localBounds();

        LOG_DEBUG("使用原始几何包围盒: min({:.3f}, {:.3f}, {:.3f}) max({:.3f}, {:.3f}, {:.3f})",
                  originBounds.min.x, originBounds.min.y, originBounds.min.z,
                  originBounds.max.x, originBounds.max.y, originBounds.max.z);

        return adjustPositionToBed(basePosition, originBounds.min, originBounds.max);

    } catch (const std::exception& e) {
        LOG_ERROR("获取ActorDB包围盒失败: {}, 返回原始位置", e.what());
        return basePosition;
    }
}

Vector3 ModelPositionUtil::calculateGeometryCenter(const Vector3& boundingBoxMin,
                                                    const Vector3& boundingBoxMax) {
    return Vector3(
        (boundingBoxMin.x + boundingBoxMax.x) / 2.0f,
        (boundingBoxMin.y + boundingBoxMax.y) / 2.0f,
        (boundingBoxMin.z + boundingBoxMax.z) / 2.0f
    );
}

float ModelPositionUtil::calculateBedSnapOffset(const Vector3& boundingBoxMin) {
    // 🔧 核心算法：从UnifiedModelImportHandler中提取的贴合托盘逻辑
    // 如果模型最低点在Z=0以下，需要上移让底部贴在打印床上

    float minZ = boundingBoxMin.z;
    float zOffset = 0.0f;

    if (minZ < 0.0f) {
        zOffset = -minZ;  // 平移量等于最低点z坐标的绝对值
        LOG_DEBUG("贴合托盘算法: minZ={:.3f} < 0, 计算Z偏移量: {:.3f}", minZ, zOffset);
    }

    return zOffset;
}

Vector3 ModelPositionUtil::findAvailablePosition(const Vector3& objectSize,
                                                const std::vector<ExistingObject>& existingObjects,
                                                float margin) {
    return findAvailablePosition(objectSize, existingObjects, getDefaultPlacementArea(), margin);
}

Vector3 ModelPositionUtil::findAvailablePosition(const Vector3& objectSize,
                                                const std::vector<ExistingObject>& existingObjects,
                                                const PlacementArea& placementArea,
                                                float margin) {
    LOG_INFO("开始智能摆放 (行列式算法): 对象尺寸({:.1f}, {:.1f}, {:.1f}), 边距{:.0f}mm, 现有对象{}个",
             objectSize.x, objectSize.y, objectSize.z, margin, existingObjects.size());

    const float platformWidth = placementArea.width;
    const float platformHeight = placementArea.height;
    const Vector3 platformCenter = placementArea.center;

    // 计算平台边界（考虑边距）
    float halfWidth = platformWidth / 2.0f - margin;
    float halfHeight = platformHeight / 2.0f - margin;

    // Z坐标：物体底部在 Z=0
    float zPos = objectSize.z * 0.5f;

    // 起始位置：平台中心 (0, 0)
    float originX = platformCenter.x;
    float originY = platformCenter.y;

    // 打印现有对象信息（调试）
    for (size_t i = 0; i < existingObjects.size(); ++i) {
        const auto& obj = existingObjects[i];
        LOG_DEBUG("现有对象[{}]: 位置({:.1f}, {:.1f}, {:.1f}) 尺寸({:.1f}, {:.1f}, {:.1f})",
                 i, obj.position.x, obj.position.y, obj.position.z,
                 obj.size.x, obj.size.y, obj.size.z);
    }

    // === 情况1：没有现有对象，放在原点 (0, 0) ===
    if (existingObjects.empty()) {
        Vector3 centerPos(originX, originY, zPos);
        LOG_DEBUG("无现有对象，放置在原点: ({:.1f}, {:.1f}, {:.1f})",
                 centerPos.x, centerPos.y, centerPos.z);
        return centerPos;
    }

    // === 情况2：有现有对象，使用行列式排列 ===
    // 策略：从原点开始，先沿 X 轴正方向排列，满了换到下一行（Y 轴负方向）

    // 步长：模型宽度 + 边距
    float stepX = objectSize.x + margin;
    float stepY = objectSize.y + margin;

    LOG_DEBUG("行列式搜索: 平台{}x{}, 步长({:.1f}, {:.1f})mm, 原点({:.1f}, {:.1f})",
             platformWidth, platformHeight, stepX, stepY, originX, originY);

    // 检查位置是否有效的 lambda
    // 注意：步长已包含边距，碰撞检测时不需要再加 margin
    auto isPositionValid = [&](const Vector3& pos) -> bool {
        // 边界检查
        float objMinX = pos.x - objectSize.x / 2.0f;
        float objMaxX = pos.x + objectSize.x / 2.0f;
        float objMinY = pos.y - objectSize.y / 2.0f;
        float objMaxY = pos.y + objectSize.y / 2.0f;

        if (objMinX < originX - halfWidth || objMaxX > originX + halfWidth ||
            objMinY < originY - halfHeight || objMaxY > originY + halfHeight) {
            return false;
        }

        // 碰撞检测（margin=0，因为步长已包含边距）
        for (const auto& existing : existingObjects) {
            if (checkBoundingBoxOverlap(pos, objectSize, existing.position, existing.size, 0.0f)) {
                return false;
            }
        }
        return true;
    };

    // === 行列式搜索：从原点开始，优先沿 X 轴排列 ===
    // 搜索顺序：
    // 第1行: (0,0) → (1,0) → (2,0) → ... → 边界（X 正方向）
    // 第2行: (0,1) → (1,1) → (2,1) → ... → 边界（Y 正方向）
    // 同时也检查 X 负方向和 Y 负方向

    int maxRows = static_cast<int>(platformHeight / stepY) + 1;
    int maxCols = static_cast<int>(platformWidth / stepX) + 1;

    // 先检查原点位置是否可用（可能被删除后空出来）
    Vector3 originPos(originX, originY, zPos);
    if (isPositionValid(originPos)) {
        LOG_DEBUG("原点位置可用: ({:.1f}, {:.1f}, {:.1f})", originPos.x, originPos.y, originPos.z);
        return originPos;
    }

    // 搜索候选位置，按离原点距离排序
    std::vector<std::pair<float, Vector3>> candidates;

    // 优先 X 方向：外层循环是行（Y），内层循环是列（X）
    for (int row = 0; row <= maxRows; ++row) {
        for (int col = 0; col <= maxCols; ++col) {
            // 跳过原点（已检查）
            if (row == 0 && col == 0) continue;

            // X 正方向（向右）
            float x = originX + col * stepX;
            float y = originY + row * stepY;

            Vector3 pos(x, y, zPos);
            if (isPositionValid(pos)) {
                float dist = std::sqrt(static_cast<float>(col * col + row * row));
                candidates.push_back({dist, pos});
            }

            // X 负方向（向左）
            if (col > 0) {
                float xLeft = originX - col * stepX;
                Vector3 posLeft(xLeft, y, zPos);
                if (isPositionValid(posLeft)) {
                    float dist = std::sqrt(static_cast<float>(col * col + row * row));
                    candidates.push_back({dist, posLeft});
                }
            }

            // Y 负方向（下方）
            if (row > 0) {
                float yBottom = originY - row * stepY;
                Vector3 posBottom(x, yBottom, zPos);
                if (isPositionValid(posBottom)) {
                    float dist = std::sqrt(static_cast<float>(col * col + row * row));
                    candidates.push_back({dist, posBottom});
                }

                // 左下方
                if (col > 0) {
                    float xLeft = originX - col * stepX;
                    Vector3 posBottomLeft(xLeft, yBottom, zPos);
                    if (isPositionValid(posBottomLeft)) {
                        float dist = std::sqrt(static_cast<float>(col * col + row * row));
                        candidates.push_back({dist, posBottomLeft});
                    }
                }
            }
        }
    }

    // 按距离排序，选择最近的
    if (!candidates.empty()) {
        std::sort(candidates.begin(), candidates.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });

        const Vector3& bestPos = candidates[0].second;
        LOG_DEBUG("找到可用位置: ({:.1f}, {:.1f}, {:.1f}), 距离原点 {:.1f}",
                 bestPos.x, bestPos.y, bestPos.z, candidates[0].first);
        return bestPos;
    }

    // === 备选方案：细粒度搜索 ===
    LOG_DEBUG("行列式搜索未找到位置，尝试细粒度搜索...");

    float fineStep = std::min(stepX, stepY) * 0.5f;
    for (float dy = 0; dy <= halfHeight; dy += fineStep) {
        for (float dx = 0; dx <= halfWidth; dx += fineStep) {
            // 四个象限都检查
            std::vector<Vector3> checkPositions = {
                Vector3(originX + dx, originY - dy, zPos),  // 右下
                Vector3(originX - dx, originY - dy, zPos),  // 左下
                Vector3(originX + dx, originY + dy, zPos),  // 右上
                Vector3(originX - dx, originY + dy, zPos),  // 左上
            };

            for (const auto& pos : checkPositions) {
                if (isPositionValid(pos)) {
                    LOG_DEBUG("细粒度搜索找到位置: ({:.1f}, {:.1f}, {:.1f})",
                             pos.x, pos.y, pos.z);
                    return pos;
                }
            }
        }
    }

    // 如果仍然找不到，返回原点（会覆盖现有模型）
    LOG_ERROR("智能摆放失败: 平台空间不足，返回原点位置");
    return Vector3(originX, originY, zPos);
}

bool ModelPositionUtil::checkBoundingBoxOverlap(const Vector3& pos1, const Vector3& size1,
                                                const Vector3& pos2, const Vector3& size2,
                                                float margin) {
    // AABB 碰撞检测算法
    // 将位置视为对象中心，计算包围盒边界

    Vector3 min1 = pos1 - size1 * 0.5f;
    Vector3 max1 = pos1 + size1 * 0.5f;

    Vector3 min2 = pos2 - size2 * 0.5f;
    Vector3 max2 = pos2 + size2 * 0.5f;

    // 应用边距
    min1.x -= margin; min1.y -= margin; min1.z -= margin;
    max1.x += margin; max1.y += margin; max1.z += margin;

    // AABB 重叠检测：如果任意轴上没有重叠，则整体不重叠
    bool overlapX = (max1.x >= min2.x) && (max2.x >= min1.x);
    bool overlapY = (max1.y >= min2.y) && (max2.y >= min1.y);
    bool overlapZ = (max1.z >= min2.z) && (max2.z >= min1.z);

    bool hasOverlap = overlapX && overlapY && overlapZ;

    LOG_DEBUG("碰撞检测: pos1({:.1f},{:.1f},{:.1f}) size1({:.1f},{:.1f},{:.1f}) vs "
             "pos2({:.1f},{:.1f},{:.1f}) size2({:.1f},{:.1f},{:.1f}) margin={:.0f} -> {}",
             pos1.x, pos1.y, pos1.z, size1.x, size1.y, size1.z,
             pos2.x, pos2.y, pos2.z, size2.x, size2.y, size2.z, margin,
             hasOverlap ? "重叠" : "无重叠");

    return hasOverlap;
}

// 私有辅助方法：检查位置是否在平台边界内
bool ModelPositionUtil::isPositionWithinPlatformBounds(const Vector3& position, const Vector3& objectSize) {
    const PlacementArea placementArea = getDefaultPlacementArea();
    const float platformWidth = placementArea.width;
    const float platformHeight = placementArea.height;
    const Vector3 platformCenter = placementArea.center;

    // 计算对象的包围盒边界
    Vector3 objectMin = position - objectSize * 0.5f;
    Vector3 objectMax = position + objectSize * 0.5f;

    // 计算平台边界（以平台中心为基准）
    float halfWidth = platformWidth / 2.0f;
    float halfHeight = platformHeight / 2.0f;

    // 边界检查（考虑平台中心位置）
    bool xMinOk = objectMin.x >= platformCenter.x - halfWidth;
    bool xMaxOk = objectMax.x <= platformCenter.x + halfWidth;
    bool yMinOk = objectMin.y >= platformCenter.y - halfHeight;
    bool yMaxOk = objectMax.y <= platformCenter.y + halfHeight;
    bool zOk = objectMin.z >= 0.0f;

    bool withinBounds = xMinOk && xMaxOk && yMinOk && yMaxOk && zOk;

    LOG_DEBUG("边界检查: 平台{}x{}, 位置({:.1f}, {:.1f}) 尺寸({:.1f}, {:.1f}) -> {}",
             platformWidth, platformHeight, position.x, position.y, objectSize.x, objectSize.y,
             withinBounds ? "通过" : "超出边界");

    return withinBounds;
}
