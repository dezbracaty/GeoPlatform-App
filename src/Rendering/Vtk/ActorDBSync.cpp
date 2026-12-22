#include "ActorDBSync.hpp"
#include <MaterialDB.hpp>
#include <PBRMaterialDB.hpp>
#include "Foundation/Log.h"
#include <vtkProperty.h>
#include <vtkTransform.h>
#include <vtkMatrix4x4.h>
#include <vtkMapper.h>
#include <vtkRenderer.h>
#include <Transform.hpp>
#include <algorithm>
#include <cmath>

void ActorDBSync::initialize(
    const DBInstanceID& id,
    vtkSmartPointer<vtkRenderer> renderer,
    std::shared_ptr<RenderThread> renderThread) {

    m_id = id;
    m_vtkRenderer = renderer;
    m_renderThread = renderThread;

    // 在渲染线程中创建Actor
    if (m_renderThread) {
        LOG_DEBUG("ActorDBSync::initialize - Starting initialization for ID: {}", id.toString());

        auto self = shared_from_this();
        dispatchRenderCommand([self, id](vtkGenericOpenGLRenderWindow*, vtkObject*) {
            LOG_DEBUG("ActorDBSync::initialize - Lambda executing for ID: {}", id.toString());

            LOG_DEBUG("ActorDBSync::initialize - Creating actor for ID: {}", id.toString());

            // 调用纯虚函数让子类创建具体的Actor
            self->createActor();

            // initialize() must hydrate the current DB snapshot as well as
            // allocate native objects. A model instance may already contain complete
            // geometry before the renderer session subscribes, and its
            // OBJECT_CREATED notification is not replayed to a late session.
            self->updateGeometry({});

            // 渲染层级由 RenderThread 和 DBRenderAdapter 管理
            // DBSync 只需通过 getDefaultRenderLayer() 声明层级

            // 添加到渲染器
            if (self->m_actor && self->m_vtkRenderer) {
                self->m_vtkRenderer->AddActor(self->m_actor);
                LOG_DEBUG("✅ Actor added to renderer for ID: {}", id.toString());

                // 应用初始属性 - 只有在actor创建成功时才执行
                auto actorDB = self->documentDB<ActorDB>(id);
                if (actorDB) {
                    // 🔑 只有 shouldApplyMaterial() 返回 true 时才应用 Material
                    if (self->shouldApplyMaterial()) {
                        self->applyMaterialFromDB();
                    }
                    self->applyTransformFromDB();
                    // 直接使用 VisualStyle 设计，无需额外的状态管理
                    self->m_actor->SetVisibility(actorDB->getVisible() ? 1 : 0);
                    self->m_actor->SetPickable(actorDB->isPickable() ? 1 : 0);
                }

            } else {
                LOG_ERROR("🚨 ActorDBSync::initialize - Actor or renderer is null for ID: {}", id.toString());
            }
        });
    }
}

void ActorDBSync::cleanup(const DBInstanceID& id) {
    if (m_renderThread) {
        // 使用 shared_from_this() 确保对象在lambda执行期间保持存活
        // 这避免了当DBRenderAdapter删除DBSync引用后，对象被销毁而lambda还在队列中等待执行的情况
        auto self = shared_from_this();
        dispatchRenderCommand([self, id](vtkGenericOpenGLRenderWindow*, vtkObject*) {
            if (self->m_actor && self->m_vtkRenderer) {
                self->m_vtkRenderer->RemoveActor(self->m_actor);
                LOG_INFO("ActorDBSync::cleanup - Actor removed from renderer for ID: {}", id.toString());
            }
            self->m_actor = nullptr;
            self->m_source = nullptr;
        });
    }
}

void ActorDBSync::applyMaterialFromDB() {
    auto actorDB = documentDB<ActorDB>(m_id);
    if (!m_actor || !actorDB) {
        LOG_WARN("ActorDBSync::applyMaterialFromDB - Actor or ActorDB is null");
        return;
    }

    LOG_DEBUG("ActorDBSync::applyMaterialFromDB - Getting material for ID: {}", actorDB->getDBInstanceID().toString());
    auto material = actorDB->getMaterial();

    if (material) {
        auto property = m_actor->GetProperty();

        // 1. 应用通用参数（所有模式共享）
        applyCommonParameters(property);

        // 2. 根据光照模型应用模式特定参数
        applyLightingModelParameters(property);

        LOG_DEBUG("ActorDBSync::applyMaterialFromDB - Material applied successfully for ID: {}", actorDB->getDBInstanceID().toString());
    } else {
        LOG_ERROR("ActorDBSync::applyMaterialFromDB - Material is NULL for ID: {}", actorDB->getDBInstanceID().toString());
    }
}

void ActorDBSync::applyCommonParameters(vtkProperty* property) {
    auto actorDB = documentDB<ActorDB>(m_id);
    if (!actorDB) return;
    auto material = actorDB->getMaterial();
    if (!material) return;

    // 应用基础颜色属性
    auto color = material->getDiffuseColor();
    LOG_DEBUG("ActorDBSync::applyCommonParameters - Applying color RGB({:.2f},{:.2f},{:.2f})", color.x, color.y, color.z);
    property->SetColor(color.x, color.y, color.z);
    property->SetOpacity(material->getOpacity());
    property->SetLineWidth(material->getLineWidth());
    property->SetEdgeVisibility(material->getEdgeVisibility());

    const auto edgeColor = material->getEdgeColor();
    property->SetEdgeColor(edgeColor.x, edgeColor.y, edgeColor.z);

    // 应用材质表示模式
    int representation = material->getRepresentation();
    switch (representation) {
        case 0: // POINTS
            property->SetRepresentationToPoints();
            break;
        case 1: // WIREFRAME
            property->SetRepresentationToWireframe();
            break;
        case 2: // SURFACE
            property->SetRepresentationToSurface();
            break;
        default:
            property->SetRepresentationToSurface();
            break;
    }
}

void ActorDBSync::applyLightingModelParameters(vtkProperty* property) {
    auto actorDB = documentDB<ActorDB>(m_id);
    if (!actorDB) return;
    auto material = actorDB->getMaterial();
    if (!material) return;

    if (!material->getLighting()) {
        property->SetAmbient(1.0f);
        property->SetDiffuse(0.0f);
        property->SetSpecular(0.0f);
        property->SetSpecularPower(1.0f);
        property->SetShading(0);
        property->SetInterpolationToFlat();
        property->LightingOff();
        return;
    }

    property->LightingOn();

    // 🔑 检查渲染模式设置（0=Phong, 1=PBR）
    int renderingModeValue = material->getRenderingMode();
    bool usePBR = (renderingModeValue == 1);  // MaterialDB::RenderingMode::PBR

    if (usePBR) {
        applyPBRParameters(property);
    } else {
        applyPhongParameters(property);
    }
}

void ActorDBSync::applyPBRParameters(vtkProperty* property) {
    auto actorDB = documentDB<ActorDB>(m_id);
    if (!actorDB) return;
    auto material = actorDB->getMaterial();
    if (!material) return;

    // ✨ 使用 PBR（基于物理的渲染）光照模式
    property->SetInterpolationToPBR();
    property->SetMetallic(material->getMetallic());
    property->SetRoughness(material->getRoughness());

    // PBRMaterialDB expresses backend-independent optical intent. VTK 9.5
    // supports the matching base IOR, clear-coat and anisotropy terms directly.
    // VTK does not provide Filament's screen-space refraction through
    // vtkProperty. Preserve the optical intent as alpha transmission so that
    // the same PBRMaterialDB still produces a visibly transmissive object,
    // while keeping the limitation explicit at the backend boundary.
    if (const auto pbrMaterial =
            std::dynamic_pointer_cast<PBRMaterialDB>(material)) {
        property->SetBaseIOR(pbrMaterial->getIndexOfRefraction());
        property->SetCoatStrength(pbrMaterial->getClearCoat());
        property->SetCoatRoughness(pbrMaterial->getClearCoatRoughness());
        property->SetAnisotropy(std::abs(pbrMaterial->getAnisotropy()));
        const double transmission = std::clamp(
            static_cast<double>(pbrMaterial->getTransmission()), 0.0, 1.0);
        property->SetOpacity(std::max(
            0.38,
            static_cast<double>(material->getOpacity()) -
                transmission * 0.62));
    } else {
        property->SetBaseIOR(1.5);
        property->SetCoatStrength(0.0);
        property->SetCoatRoughness(0.0);
        property->SetAnisotropy(0.0);
    }

    // VTK PBR 仍然使用 Diffuse 参数
    property->SetDiffuse(material->getDiffuse());

    // 清除其他 Phong 参数（避免干扰 PBR 渲染）
    property->SetAmbient(0.0f);
    property->SetSpecular(0.0f);
    property->SetSpecularPower(1.0f);
}

void ActorDBSync::applyPhongParameters(vtkProperty* property) {
    auto actorDB = documentDB<ActorDB>(m_id);
    if (!actorDB) return;
    auto material = actorDB->getMaterial();
    if (!material) return;

    // OrcaSlicer model shader is Gouraud with two directional lights.
    property->SetAmbient(material->getAmbient());
    property->SetDiffuse(material->getDiffuse());
    property->SetSpecular(material->getSpecular());
    property->SetSpecularPower(material->getSpecularPower());

    property->SetShading(1);
    property->SetInterpolationToGouraud();

    // 清除 PBR 参数（避免干扰）
    property->SetMetallic(0.0f);
    property->SetRoughness(1.0f);
    property->SetBaseIOR(1.5);
    property->SetCoatStrength(0.0);
    property->SetCoatRoughness(0.0);
    property->SetAnisotropy(0.0);
}

void ActorDBSync::applyTransformFromDB() {
    auto actorDB = documentDB<ActorDB>(m_id);
    if (!m_actor || !actorDB)
        return;

    // 直接获取并应用 Transform 属性
    auto transform = actorDB->getTransform();
    const auto& matrix = transform.getMatrix();

    // 将 Transform 转换为 VTK 矩阵
    auto vtkTransformObj = vtkSmartPointer<vtkTransform>::New();
    auto vtkMatrix = vtkSmartPointer<vtkMatrix4x4>::New();

    // 复制矩阵数据
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            vtkMatrix->SetElement(row, col, matrix(row, col));
        }
    }

    vtkTransformObj->SetMatrix(vtkMatrix);
    m_actor->SetUserTransform(vtkTransformObj);

}

void ActorDBSync::applyMaterialContext() {
    if (!m_actor)
        return;

    auto property = m_actor->GetProperty();
    const auto& context = getRenderingContext();

    // 根据渲染模式调整表示方式
    switch (context.getMode()) {
        case RenderingMode::WIREFRAME:
            property->SetRepresentationToWireframe();
            break;
        case RenderingMode::STANDARD:
            property->SetRepresentationToSurface();
            break;
        case RenderingMode::SIMPLIFIED:
            property->SetRepresentationToWireframe();
            property->SetLineWidth(1.0);
            break;
        default:
            property->SetRepresentationToSurface();
            break;
    }

    // 应用材质覆盖 - 只有在明确设置了覆盖时才应用
    const auto& materialOverride = context.getMaterialOverride();

    // 颜色应用逻辑 - Standard模式保持原始颜色，其他模式使用上下文颜色
    if (context.getMode() != RenderingMode::STANDARD) {
        // 非Standard模式：应用上下文颜色覆盖
        if (materialOverride.color.isValid() && materialOverride.color != QColor()) {
            auto color = materialOverride.color;
            property->SetColor(color.red() / 255.0, color.green() / 255.0, color.blue() / 255.0);
        }
    }

    // 检查是否有有效的透明度覆盖（-1表示不覆盖）
    if (materialOverride.opacity >= 0.0f && materialOverride.opacity <= 1.0f) {
        property->SetOpacity(materialOverride.opacity);
        LOG_DEBUG("ActorDBSync::applyMaterialContext - Applied context opacity override: {}",
                  materialOverride.opacity);
    } else {
        LOG_DEBUG("ActorDBSync::applyMaterialContext - No opacity override (value: {}), preserving original",
                  materialOverride.opacity);
    }

    // 🔑 保持当前的光照模式（PBR 或 Phong）
    // 检查当前是否使用 PBR 光照
    int interpolation = property->GetInterpolation();
    bool isPBR = (interpolation == VTK_PBR);

    if (isPBR) {
        // ✨ 保持 PBR 模式，不重置光照属性
        LOG_DEBUG("ActorDBSync::applyMaterialContext - Preserving PBR lighting mode (Metallic: {:.2f}, Roughness: {:.2f})",
                  property->GetMetallic(), property->GetRoughness());
        // PBR 模式下不需要设置 Ambient/Diffuse/Specular
    } else {
        property->SetShading(1);
        property->SetInterpolationToGouraud();
    }
}

void ActorDBSync::applyGeometryContext() {
    // 子类可以重写此方法来应用几何相关的上下文
    // 例如根据细节等级调整几何复杂度
}

// === 简化的视觉样式应用 ===

void ActorDBSync::applyVisualStyle(const VisualStyle& style) {
    if (!m_actor)
        return;

    auto property = m_actor->GetProperty();
    if (!property)
        return;

    // 应用颜色
    if (style.color.has_value()) {
        const auto& color = style.color.value();
        property->SetColor(color.x, color.y, color.z);
    }

    // 应用透明度
    if (style.opacity.has_value()) {
        property->SetOpacity(style.opacity.value());
    }

    // 应用线条宽度
    if (style.lineWidth.has_value()) {
        property->SetLineWidth(style.lineWidth.value());
    }

    // 应用边缘显示
    if (style.showEdges.has_value()) {
        property->SetEdgeVisibility(style.showEdges.value());

        // 如果显示边缘且有边缘颜色，则设置边缘颜色
        if (style.showEdges.value() && style.edgeColor.has_value()) {
            const auto& edgeColor = style.edgeColor.value();
            property->SetEdgeColor(edgeColor.x, edgeColor.y, edgeColor.z);
        }
    }

    // 应用光照参数
    if (style.ambient.has_value()) {
        property->SetAmbient(style.ambient.value());
    }
    if (style.diffuse.has_value()) {
        property->SetDiffuse(style.diffuse.value());
    }
    if (style.specular.has_value()) {
        property->SetSpecular(style.specular.value());
    }

    // 应用表示模式
    if (style.representation.has_value()) {
        property->SetRepresentation(style.representation.value());
    }

    // 应用缩放变换
    if (style.scaleFactor.has_value()) {
        auto userTransform = m_actor->GetUserTransform();
        vtkSmartPointer<vtkTransform> transform;

        if (userTransform) {
            transform = vtkTransform::SafeDownCast(userTransform);
            if (!transform) {
                transform = vtkSmartPointer<vtkTransform>::New();
                transform->SetMatrix(userTransform->GetMatrix());
            }
        } else {
            transform = vtkSmartPointer<vtkTransform>::New();
        }

        double factor = style.scaleFactor.value();
        transform->Scale(factor, factor, factor);
        m_actor->SetUserTransform(transform);
    }

    LOG_DEBUG("ActorDBSync::applyVisualStyle - Applied visual style");
}

VisualStyle ActorDBSync::getCurrentVisualStyle() const {
    VisualStyle currentStyle;

    if (!m_actor) {
        return currentStyle;
    }

    auto property = m_actor->GetProperty();
    if (!property) {
        return currentStyle;
    }

    // 读取当前的材质属性
    const double* color = property->GetColor();
    currentStyle.color = Vector3(color[0], color[1], color[2]);
    currentStyle.opacity = property->GetOpacity();
    currentStyle.lineWidth = property->GetLineWidth();
    currentStyle.representation = property->GetRepresentation();

    // 读取光照属性
    currentStyle.ambient = property->GetAmbient();
    currentStyle.diffuse = property->GetDiffuse();
    currentStyle.specular = property->GetSpecular();

    // 读取边缘显示状态
    currentStyle.showEdges = property->GetEdgeVisibility();
    if (currentStyle.showEdges.value()) {
        const double* edgeColor = property->GetEdgeColor();
        currentStyle.edgeColor = Vector3(edgeColor[0], edgeColor[1], edgeColor[2]);
    }

    LOG_DEBUG("ActorDBSync::getCurrentVisualStyle - Retrieved current visual style");
    return currentStyle;
}

// === 新的 update 方法实现（无 db 参数）===

void ActorDBSync::update(
    const DBInstanceID& id,
    ChangeType changeType,
    const std::string& propertyName) {

    // 定义更新算法的骨架
    // 注意：现在所有属性变化都使用 ChangeType::PROPERTY_CHANGED
    // 具体的更新类型通过 PropertyCategory 判断（在 DBRenderAdapter 中处理）
    switch(changeType) {
        case ChangeType::OBJECT_CREATED:
            // 对象创建时，需要更新所有内容
            updateGeometry(propertyName);
            updateMaterialInternal(propertyName);
            updateTransformInternal(propertyName);
            updateVisibilityInternal(propertyName);
            break;
        case ChangeType::OBJECT_DELETED:
            // 对象删除，不需要更新
            break;
        case ChangeType::PROPERTY_CHANGED:
            {
                // 属性变化，根据属性名判断更新类型
                auto actorDB = documentDB<ActorDB>(m_id);
                if (actorDB) {
                    // 🎯 统一判断方式：使用 PROP_##name() 语法
                    // ActorDB 会自动处理 DiffuseColor -> Material.DiffuseColor 的转换
                    if (propertyName == "Transform") {
                        // 变换属性
                        updateTransformInternal(propertyName);
                    } else if (propertyName == "Visible") {
                        // 可见性属性
                        updateVisibilityInternal(propertyName);
                    } else if (isRenderIgnoredProperty(propertyName)) {
                        return;
                    } else if (isGeometryProperty(propertyName) ||
                               propertyName == "geometry" || propertyName == "triangles" ||
                               propertyName == "points" || propertyName == "Length" ||
                               propertyName == "Radius" || propertyName == "Height" ||
                               propertyName == "Width" || propertyName == "Resolution" ||
                               propertyName == "Center" || propertyName == "Origin" ||
                               propertyName == "Thickness" || propertyName == "PrintHeight" ||
                               propertyName == "ShowBounds" || propertyName == "ShowGrid" ||
                               propertyName == "GridSpacing" || propertyName == "MajorGridSpacing" ||
                               propertyName == "Selected" || propertyName == "GridColor" ||
                               propertyName == "SelectedGridColor" || propertyName == "BoundColor" ||
                               propertyName == "LogoTexturePath" || propertyName == "BedModelPath" ||
                               propertyName == "BedTexturePath" || propertyName == "BedVendor" ||
                               propertyName == "BedPrinterModel" ||
                               propertyName == "CollisionMask") {
                        // 几何属性
                        updateGeometry(propertyName);
                    } else if (propertyName == "HoveredPart") {
                        applyHoveredPart();
                    } else if (propertyName.empty()) {
                        // 空属性名（批量更新）
                        updateGeometry(propertyName);
                        updateMaterialInternal(propertyName);
                        updateTransformInternal(propertyName);
                        updateVisibilityInternal(propertyName);
                    } else {
                        // 其他属性（可能是材质属性或其他）
                        updateMaterialInternal(propertyName);
                    }
                }
            }
            break;
        default:
            // 其他类型交给子类钩子处理
            onOtherChangeType(changeType, propertyName);
    }
}

void ActorDBSync::update(
    const DBInstanceID& id,
    ChangeType changeType,
    const trans::Prop& prop) {
    // Prop 参数版本：使用 PROP_##name() 语法进行属性比较
    auto actorDB = documentDB<ActorDB>(m_id);
    if (!actorDB) {
        return;
    }

    // 🎯 使用 PROP_##name() 语法进行属性比较
    if (prop == ActorDB::PROP_Transform()) {
        // 变换属性
        updateTransformInternal(prop.name());
    } else if (prop == ActorDB::PROP_Visible()) {
        // 可见性属性
        updateVisibilityInternal(prop.name());
    } else if (isRenderIgnoredProperty(prop.name())) {
        return;
    } else if (isGeometryProperty(prop.name()) ||
               std::string_view(prop.name()) == "geometry" ||
               std::string_view(prop.name()) == "triangles" ||
               std::string_view(prop.name()) == "points" ||
               std::string_view(prop.name()) == "Length" ||
               std::string_view(prop.name()) == "Radius" ||
               std::string_view(prop.name()) == "Height" ||
               std::string_view(prop.name()) == "Width" ||
               std::string_view(prop.name()) == "Resolution" ||
               std::string_view(prop.name()) == "Center" ||
               std::string_view(prop.name()) == "Origin" ||
               std::string_view(prop.name()) == "Thickness" ||
               std::string_view(prop.name()) == "PrintHeight" ||
               std::string_view(prop.name()) == "ShowBounds" ||
               std::string_view(prop.name()) == "ShowGrid" ||
               std::string_view(prop.name()) == "GridSpacing" ||
               std::string_view(prop.name()) == "MajorGridSpacing" ||
               std::string_view(prop.name()) == "Selected" ||
               std::string_view(prop.name()) == "GridColor" ||
               std::string_view(prop.name()) == "SelectedGridColor" ||
               std::string_view(prop.name()) == "BoundColor" ||
               std::string_view(prop.name()) == "LogoTexturePath" ||
               std::string_view(prop.name()) == "BedModelPath" ||
               std::string_view(prop.name()) == "BedTexturePath" ||
               std::string_view(prop.name()) == "BedVendor" ||
               std::string_view(prop.name()) == "BedPrinterModel" ||
               std::string_view(prop.name()) == "CollisionMask") {
        // 几何属性（没有对应的 PROP 常量）
        updateGeometry(prop.name());
    } else if (std::string_view(prop.name()) == "HoveredPart") {
        applyHoveredPart();
    } else if (prop.name()[0] == '\0') {
        // 空属性名（批量更新）
        updateGeometry(prop.name());
        updateMaterialInternal(prop.name());
        updateTransformInternal(prop.name());
        updateVisibilityInternal(prop.name());
    } else {
        // 其他属性（可能是材质属性或其他）
        updateMaterialInternal(prop.name());
    }
}

// === 内部方法实现 ===

void ActorDBSync::updateMaterialInternal(const std::string& prop) {
    // 基类处理标准材质更新逻辑
    auto actorDB = documentDB<ActorDB>(m_id);
    if (actorDB) {
        if (m_renderThread) {
            dispatchRenderCommand([this, prop](auto*, auto*) {
                // 🔑 只有 shouldApplyMaterial() 返回 true 时才应用 Material
                if (shouldApplyMaterial()) {
                    // 应用材质更新（包括 Opacity）
                    applyMaterialFromDB();
                    applyMaterialContext();
                }
            });
        }
        // 调用子类钩子
        onMaterialChanged(prop);
    }
}

void ActorDBSync::applyHoveredPart() {
    const auto actorDB = documentDB<ActorDB>(m_id);
    if (!actorDB) {
        return;
    }

    const int target = actorDB->getHoveredPart();
    if (target == m_highlightedPart) {
        return;
    }

    if (m_renderThread) {
        const int previous = m_highlightedPart;
        auto self = shared_from_this();
        dispatchRenderCommand([self, previous, target](auto*, auto*) {
            if (previous >= 0) {
                self->clearPartHighlight(previous);
            }
            if (target >= 0) {
                self->highlightPart(target, VisualStyle::createHover());
            }
        });
    }
    m_highlightedPart = target;
}

void ActorDBSync::updateTransformInternal(const std::string& prop) {
    // 基类处理标准变换更新逻辑
    auto actorDB = documentDB<ActorDB>(m_id);
    if (actorDB) {
        if (m_renderThread) {
            dispatchRenderCommand([this, prop](auto*, auto*) {
                applyTransformFromDB();
                // 调用子类钩子
                onTransformChanged(prop);
            });
        }
    }
}

void ActorDBSync::updateVisibilityInternal(const std::string& prop) {
    // 基类处理标准可见性更新逻辑
    auto actorDB = documentDB<ActorDB>(m_id);
    if (actorDB && m_actor) {
        if (m_renderThread) {
            dispatchRenderCommand([this, actorDB](auto*, auto*) {
                m_actor->SetVisibility(actorDB->getVisible() ? 1 : 0);
                // 调用钩子
                onVisibilityChanged(actorDB->getVisible());
            });
        }
    }
}
