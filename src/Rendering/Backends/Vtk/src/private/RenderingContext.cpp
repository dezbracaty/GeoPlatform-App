#include "RenderingContext.hpp"

namespace {
constexpr float kPreviewModelOpacity = 0.25f;
}

RenderingContext RenderingContext::withRendererRole(
    GeoPlatform::Rendering::RendererRole role) const {
    RenderingContext result = clone();
    if (role == GeoPlatform::Rendering::RendererRole::Preview) {
        result.getMaterialOverride().opacity = kPreviewModelOpacity;
    }
    return result;
}

// === 预设配置实现 ===

RenderingContext RenderingContext::createStandardContext() {
    RenderingContext context(RenderingMode::STANDARD);
    
    // 标准材质
    MaterialOverride material;
    material.color = QColor(200, 200, 200);
    material.opacity = 1.0f;
    material.metallic = 0.3f;
    material.roughness = 0.7f;
    material.wireframe = false;
    context.setMaterialOverride(material);
    
    // 标准几何变换（无变换）
    GeometryTransform transform;
    context.setGeometryTransform(transform);
    
    // 标准细节等级
    LevelOfDetail lod;
    lod.tessellationScale = 1.0f;
    context.setLevelOfDetail(lod);
    
    return context;
}

RenderingContext RenderingContext::createWireframeContext() {
    RenderingContext context(RenderingMode::WIREFRAME);
    
    // 线框材质
    MaterialOverride material;
    material.color = QColor(0, 255, 0);  // 绿色线框
    material.opacity = 1.0f;
    material.wireframe = true;
    material.lineWidth = 2.0f;
    material.edgeVisibility = false;  // 线框模式不需要额外边缘
    context.setMaterialOverride(material);
    
    // 标准几何变换
    GeometryTransform transform;
    context.setGeometryTransform(transform);
    
    // 降低细节等级（线框不需要太多细节）
    LevelOfDetail lod;
    lod.tessellationScale = 0.5f;
    context.setLevelOfDetail(lod);
    
    return context;
}

RenderingContext RenderingContext::createBlueprintContext() {
    RenderingContext context(RenderingMode::BLUEPRINT);
    
    // 蓝图风格材质
    MaterialOverride material;
    material.color = QColor(0, 120, 255);  // 蓝色
    material.opacity = 1.0f;
    material.wireframe = true;
    material.lineWidth = 2.0f;
    material.edgeVisibility = true;
    material.edgeColor = QColor(255, 255, 255);  // 白色边缘
    context.setMaterialOverride(material);
    
    // 标准几何变换
    GeometryTransform transform;
    context.setGeometryTransform(transform);
    
    // 中等细节等级
    LevelOfDetail lod;
    lod.tessellationScale = 0.75f;
    context.setLevelOfDetail(lod);
    
    return context;
}

RenderingContext RenderingContext::createXRayContext() {
    RenderingContext context(RenderingMode::XRAY);
    
    // X光透视材质
    MaterialOverride material;
    material.color = QColor(200, 200, 255);  // 淡蓝色
    material.opacity = 0.3f;  // 半透明
    material.metallic = 0.0f;
    material.roughness = 1.0f;
    material.wireframe = false;
    material.edgeVisibility = true;
    material.edgeColor = QColor(100, 100, 150);
    context.setMaterialOverride(material);
    
    // 标准几何变换
    GeometryTransform transform;
    context.setGeometryTransform(transform);
    
    // 标准细节等级
    LevelOfDetail lod;
    lod.tessellationScale = 1.0f;
    context.setLevelOfDetail(lod);
    
    return context;
}

RenderingContext RenderingContext::createSimplifiedContext() {
    RenderingContext context(RenderingMode::SIMPLIFIED);
    
    // 简化材质
    MaterialOverride material;
    material.color = QColor(180, 180, 180);
    material.opacity = 1.0f;
    material.metallic = 0.0f;
    material.roughness = 1.0f;
    material.wireframe = false;
    context.setMaterialOverride(material);
    
    // 可能需要轻微缩小以显示简化效果
    GeometryTransform transform;
    transform.scaleMultiplier = {0.98f, 0.98f, 0.98f};
    context.setGeometryTransform(transform);
    
    // 大幅降低细节等级
    LevelOfDetail lod;
    lod.tessellationScale = 0.3f;  // 30%的细节
    lod.maxPolygons = 1000;  // 限制最大多边形数
    context.setLevelOfDetail(lod);
    
    return context;
}

RenderingContext RenderingContext::createHighlightContext() {
    RenderingContext context(RenderingMode::HIGHLIGHT);
    
    // 高亮材质
    MaterialOverride material;
    material.color = QColor(255, 200, 0);  // 金色
    material.opacity = 1.0f;
    material.metallic = 0.8f;
    material.roughness = 0.2f;
    material.wireframe = false;
    material.edgeVisibility = true;
    material.edgeColor = QColor(255, 255, 0);  // 黄色边缘
    context.setMaterialOverride(material);
    
    // 轻微放大以突出显示
    GeometryTransform transform;
    transform.scaleMultiplier = {1.05f, 1.05f, 1.05f};
    context.setGeometryTransform(transform);
    
    // 高细节等级
    LevelOfDetail lod;
    lod.tessellationScale = 1.5f;  // 150%的细节
    context.setLevelOfDetail(lod);
    
    return context;
}
