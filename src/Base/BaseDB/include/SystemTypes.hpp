#pragma once

#include "BaseID.hpp"
#include <TransDBTypes.hpp>
#include <Geometry.hpp>
#include <QString>
#include <QVariant>
#include <chrono>



/**
 * @brief 渲染目标类型
 */
enum class RenderTargets : uint32_t {
    NONE = 0,
    GEOMETRY = 1 << 0, // 几何体渲染
    MATERIAL = 1 << 1, // 材质渲染
    LIGHTING = 1 << 2, // 光照渲染
    CAMERA = 1 << 3,   // 相机更新
    ALL = 0xFFFFFFFF   // 全部重新渲染
};

// 位运算支持
inline RenderTargets operator|(RenderTargets a, RenderTargets b) {
    return static_cast<RenderTargets>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline RenderTargets operator&(RenderTargets a, RenderTargets b) {
    return static_cast<RenderTargets>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

/**
 * @brief 时间戳类型
 */
using Timestamp = std::chrono::steady_clock::time_point;

inline Timestamp getCurrentTimestamp() {
    return std::chrono::steady_clock::now();
}

/**
 * @brief 属性值类型（支持多种数据类型）
 */
using PropertyValue = QVariant;

/**
 * @brief 属性映射表
 */
using PropertyMap = QVariantMap;
