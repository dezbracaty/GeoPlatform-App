#include "FilamentActorPresentation.hpp"

#include <PBRMaterialDB.hpp>

#include <algorithm>
#include <cmath>
#include <memory>

namespace GeoPlatform::Rendering {
namespace {

Vector3 presentationColor(
    Vector3 base,
    const MaterialDB& material) {
    const bool legacyPhong = material.getRenderingMode() ==
        static_cast<int>(MaterialDB::RenderingMode::PHONG);
    if (legacyPhong && material.getLighting()) {
        const float scale = std::clamp(material.getDiffuse(), 0.35f, 1.0f);
        base = Vector3(base.x * scale, base.y * scale, base.z * scale);
    }
    return base;
}

} // namespace

FilamentMaterialDescriptor filamentMaterialDescriptor(
    const MaterialDB& material,
    float actorOpacity,
    const Vector3& authoredColor) {
    FilamentMaterialDescriptor result;
    const auto* pbr = dynamic_cast<const PBRMaterialDB*>(&material);
    result.baseColor = presentationColor(authoredColor, material);
    result.roughness = material.getRoughness();
    result.metallic = material.getMetallic();
    result.unlit = !material.getLighting();
    if (material.getRenderingMode() ==
        static_cast<int>(MaterialDB::RenderingMode::PHONG)) {
        result.metallic = 0.0f;
        if (!result.unlit) {
            const float phongRoughness = std::sqrt(
                2.0f /
                (std::max(1.0f, material.getSpecularPower()) + 2.0f));
            const float specular =
                std::clamp(material.getSpecular(), 0.0f, 1.0f);
            result.roughness = std::clamp(
                phongRoughness + (1.0f - specular) * 0.25f,
                0.28f, 0.85f);
        }
    }
    result.roughness = std::clamp(result.roughness, 0.04f, 1.0f);
    result.metallic = std::clamp(result.metallic, 0.0f, 1.0f);
    result.alpha = material.getOpacity() * actorOpacity;
    if (pbr) {
        result.clearCoat = pbr->getClearCoat();
        result.clearCoatRoughness = pbr->getClearCoatRoughness();
        result.anisotropy = pbr->getAnisotropy();
        result.refractive =
            pbr->getRefractionModeEnum() ==
                PBRMaterialDB::RefractionMode::SCREEN_SPACE &&
            pbr->getTransmission() > 0.0f;
        result.absorptionColor = pbr->getAbsorptionColor();
        result.absorptionDistance = pbr->getAbsorptionDistance();
        result.thickness = pbr->getThickness();
        result.indexOfRefraction = pbr->getIndexOfRefraction();
        result.transmission = pbr->getTransmission();
        result.dispersion = pbr->getDispersion();
    }
    return result;
}

FilamentMaterialDescriptor filamentMaterialDescriptor(
    const ActorDB& actor,
    const Vector3& authoredColor) {
    const auto material = actor.getMaterial();
    return material
        ? filamentMaterialDescriptor(
              *material, actor.getOpacity(), authoredColor)
        : FilamentMaterialDescriptor{};
}

std::vector<FilamentMaterialDescriptor> filamentMaterialDescriptors(
    const ActorDB& actor,
    const FilamentGeometry& geometry) {
    std::vector<FilamentMaterialDescriptor> result;
    result.reserve(geometry.primitives.size());
    for (const auto& primitive : geometry.primitives) {
        result.push_back(
            filamentMaterialDescriptor(actor, primitive.authoredColor));
    }
    return result;
}

} // namespace GeoPlatform::Rendering
