#include "FilamentMaterialLibrary.hpp"

#include <backend/BufferDescriptor.h>
#include <filament/Color.h>
#include <filament/Engine.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>

#include <QImage>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace GeoPlatform::Rendering {
namespace {

alignas(8) constexpr std::uint8_t kPbrRefractionMaterial[] = {
#include "ShowcaseRefractionMaterial.inc"
};

alignas(8) constexpr std::uint8_t kStandardPbrMaterial[] = {
#include "StandardPbrMaterial.inc"
};

alignas(8) constexpr std::uint8_t kStandardUnlitMaterial[] = {
#include "StandardUnlitMaterial.inc"
};

alignas(8) constexpr std::uint8_t kTransparentOverlayMaterial[] = {
#include "TransparentOverlayMaterial.inc"
};

alignas(8) constexpr std::uint8_t kTexturedPbrMaterial[] = {
#include "TexturedPbrMaterial.inc"
};

alignas(8) constexpr std::uint8_t kTexturedUnlitMaterial[] = {
#include "TexturedUnlitMaterial.inc"
};

template <typename T>
void releaseVector(void*, std::size_t, void* user) {
    delete static_cast<std::vector<T>*>(user);
}

} // namespace

FilamentMaterialLibrary::FilamentMaterialLibrary(filament::Engine& engine)
    : m_engine(engine) {
}

FilamentMaterialLibrary::~FilamentMaterialLibrary() {
    shutdown();
}

bool FilamentMaterialLibrary::initialize() {
    if (m_standardPbr) return true;
    m_refraction = filament::Material::Builder()
        .package(kPbrRefractionMaterial, sizeof(kPbrRefractionMaterial))
        .build(m_engine);
    m_standardPbr = filament::Material::Builder()
        .package(kStandardPbrMaterial, sizeof(kStandardPbrMaterial))
        .build(m_engine);
    m_standardUnlit = filament::Material::Builder()
        .package(kStandardUnlitMaterial, sizeof(kStandardUnlitMaterial))
        .build(m_engine);
    m_transparentOverlay = filament::Material::Builder()
        .package(
            kTransparentOverlayMaterial,
            sizeof(kTransparentOverlayMaterial))
        .build(m_engine);
    m_texturedPbr = filament::Material::Builder()
        .package(kTexturedPbrMaterial, sizeof(kTexturedPbrMaterial))
        .build(m_engine);
    m_texturedUnlit = filament::Material::Builder()
        .package(kTexturedUnlitMaterial, sizeof(kTexturedUnlitMaterial))
        .build(m_engine);
    if (m_refraction && m_standardPbr && m_standardUnlit &&
        m_transparentOverlay && m_texturedPbr && m_texturedUnlit) {
        return true;
    }
    shutdown();
    return false;
}

bool FilamentMaterialLibrary::createBinding(
    const FilamentMaterialDescriptor& descriptor,
    Binding& result) {
    result = {};
    if (!initialize()) return false;
    result.kind = programKind(descriptor);
    const bool textured = result.kind == ProgramKind::TexturedPbr ||
        result.kind == ProgramKind::TexturedUnlit;
    if (textured) {
        result.texture = createTexture(descriptor.texturePath);
        if (!result.texture) return false;
    }
    auto* base = program(result.kind);
    result.instance = base ? base->createInstance() : nullptr;
    if (!result.instance) {
        destroyBinding(result);
        return false;
    }
    apply(*result.instance, descriptor, result.texture);
    return true;
}

bool FilamentMaterialLibrary::updateBinding(
    Binding& binding,
    const FilamentMaterialDescriptor& descriptor) {
    if (!binding.instance || binding.kind != programKind(descriptor)) {
        return false;
    }
    apply(*binding.instance, descriptor, binding.texture);
    return true;
}

void FilamentMaterialLibrary::destroyBinding(Binding& binding) noexcept {
    if (binding.instance) m_engine.destroy(binding.instance);
    if (binding.texture) m_engine.destroy(binding.texture);
    binding = {};
}

void FilamentMaterialLibrary::shutdown() noexcept {
    if (m_standardPbr) m_engine.destroy(m_standardPbr);
    if (m_standardUnlit) m_engine.destroy(m_standardUnlit);
    if (m_refraction) m_engine.destroy(m_refraction);
    if (m_transparentOverlay) m_engine.destroy(m_transparentOverlay);
    if (m_texturedPbr) m_engine.destroy(m_texturedPbr);
    if (m_texturedUnlit) m_engine.destroy(m_texturedUnlit);
    m_standardPbr = nullptr;
    m_standardUnlit = nullptr;
    m_refraction = nullptr;
    m_transparentOverlay = nullptr;
    m_texturedPbr = nullptr;
    m_texturedUnlit = nullptr;
}

FilamentMaterialLibrary::ProgramKind FilamentMaterialLibrary::programKind(
    const FilamentMaterialDescriptor& descriptor) noexcept {
    if (!descriptor.texturePath.empty()) {
        return descriptor.unlit
            ? ProgramKind::TexturedUnlit
            : ProgramKind::TexturedPbr;
    }
    if (descriptor.transparentOverlay) {
        return ProgramKind::TransparentOverlay;
    }
    if (descriptor.refractive) return ProgramKind::Refraction;
    return descriptor.unlit
        ? ProgramKind::StandardUnlit
        : ProgramKind::StandardPbr;
}

filament::Material* FilamentMaterialLibrary::program(
    ProgramKind kind) const noexcept {
    switch (kind) {
    case ProgramKind::StandardPbr: return m_standardPbr;
    case ProgramKind::StandardUnlit: return m_standardUnlit;
    case ProgramKind::Refraction: return m_refraction;
    case ProgramKind::TransparentOverlay: return m_transparentOverlay;
    case ProgramKind::TexturedPbr: return m_texturedPbr;
    case ProgramKind::TexturedUnlit: return m_texturedUnlit;
    }
    return nullptr;
}

void FilamentMaterialLibrary::apply(
    filament::MaterialInstance& instance,
    const FilamentMaterialDescriptor& descriptor,
    filament::Texture* texture) {
    const ProgramKind kind = programKind(descriptor);
    const bool textured = kind == ProgramKind::TexturedPbr ||
        kind == ProgramKind::TexturedUnlit;
    if (textured && texture) {
        filament::TextureSampler sampler(
            filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        sampler.setAnisotropy(8.0f);
        instance.setParameter("albedo", texture, sampler);
        instance.setParameter(
            "baseColor", filament::RgbType::sRGB,
            filament::math::float3{
                descriptor.baseColor.x,
                descriptor.baseColor.y,
                descriptor.baseColor.z});
        if (kind == ProgramKind::TexturedPbr) {
            instance.setParameter(
                "roughness", std::clamp(descriptor.roughness, 0.04f, 1.0f));
            instance.setParameter(
                "metallic", std::clamp(descriptor.metallic, 0.0f, 1.0f));
        }
        return;
    }
    if (kind == ProgramKind::TransparentOverlay) {
        instance.setParameter(
            "color", filament::math::float4{
                descriptor.baseColor.x,
                descriptor.baseColor.y,
                descriptor.baseColor.z,
                std::clamp(descriptor.alpha, 0.0f, 1.0f)});
        return;
    }
    instance.setParameter(
        "baseColor", filament::RgbType::sRGB,
        filament::math::float3{
            descriptor.baseColor.x,
            descriptor.baseColor.y,
            descriptor.baseColor.z});
    if (kind == ProgramKind::StandardUnlit) return;
    instance.setParameter(
        "roughness", std::clamp(descriptor.roughness, 0.04f, 1.0f));
    instance.setParameter(
        "metallic", std::clamp(descriptor.metallic, 0.0f, 1.0f));
    instance.setParameter("clearCoat", descriptor.clearCoat);
    instance.setParameter(
        "clearCoatRoughness", descriptor.clearCoatRoughness);
    instance.setParameter("anisotropy", descriptor.anisotropy);
    if (kind != ProgramKind::Refraction) return;
    instance.setParameter("alpha", descriptor.alpha);
    instance.setParameter(
        "sheenColor", filament::RgbType::LINEAR,
        filament::math::float3{0.0f});
    instance.setParameter("sheenRoughness", 0.0f);
    instance.setParameter(
        "absorption",
        filament::Color::absorptionAtDistance(
            filament::Color::toLinear(filament::sRGBColor{
                descriptor.absorptionColor.x,
                descriptor.absorptionColor.y,
                descriptor.absorptionColor.z}),
            descriptor.absorptionDistance));
    instance.setParameter("thickness", descriptor.thickness);
    instance.setParameter("ior", descriptor.indexOfRefraction);
    instance.setParameter("transmission", descriptor.transmission);
    instance.setParameter("dispersion", descriptor.dispersion);
    instance.setParameter("emissive", filament::math::float4{0.0f});
}

filament::Texture* FilamentMaterialLibrary::createTexture(
    const std::string& path) {
    QImage image(QString::fromStdString(path));
    if (image.isNull()) return nullptr;
    image = image.convertToFormat(QImage::Format_RGBA8888);
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return nullptr;
    }
    const std::size_t byteCount =
        static_cast<std::size_t>(image.width()) *
        static_cast<std::size_t>(image.height()) * 4;
    auto* pixels = new std::vector<std::uint8_t>(byteCount);
    for (int row = 0; row < image.height(); ++row) {
        std::copy_n(
            image.constScanLine(row),
            static_cast<std::size_t>(image.width()) * 4,
            pixels->data() + static_cast<std::size_t>(row) *
                static_cast<std::size_t>(image.width()) * 4);
    }
    const auto levels = static_cast<std::uint8_t>(
        std::floor(std::log2(std::max(image.width(), image.height()))) + 1);
    auto* texture = filament::Texture::Builder()
        .width(static_cast<std::uint32_t>(image.width()))
        .height(static_cast<std::uint32_t>(image.height()))
        .levels(levels)
        .sampler(filament::Texture::Sampler::SAMPLER_2D)
        .format(filament::Texture::InternalFormat::SRGB8_A8)
        .usage(static_cast<filament::Texture::Usage>(
            static_cast<std::uint16_t>(filament::Texture::Usage::DEFAULT) |
            static_cast<std::uint16_t>(
                filament::Texture::Usage::GEN_MIPMAPPABLE)))
        .build(m_engine);
    if (!texture) {
        delete pixels;
        return nullptr;
    }
    texture->setImage(
        m_engine, 0,
        filament::Texture::PixelBufferDescriptor(
            pixels->data(), pixels->size(),
            filament::Texture::Format::RGBA,
            filament::Texture::Type::UBYTE,
            releaseVector<std::uint8_t>, pixels));
    texture->generateMipmaps(m_engine);
    return texture;
}

} // namespace GeoPlatform::Rendering
