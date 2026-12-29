#include "FilamentEnvironmentController.hpp"

#include "Foundation/Log.h"
#include <StudioBackgroundResource.hpp>

#include <filament/Engine.h>
#include <filament/IndirectLight.h>
#include <filament/Scene.h>
#include <filament/Skybox.h>
#include <filament/Texture.h>
#include <image/Ktx1Bundle.h>
#include <ktxreader/Ktx1Reader.h>

#include "filamentshowcase.h"

#include <algorithm>
#include <array>

namespace GeoPlatform::Rendering {
namespace {

constexpr auto kPillarsEnvironmentUri =
    "builtin://geoplatform/showcase/pillars-2k";
bool sameBackground(const FilamentEnvironmentSettings& lhs,
                    const FilamentEnvironmentSettings& rhs) {
    if (lhs.backgroundPath != rhs.backgroundPath) return false;
    const auto path = resolveStudioBackgroundResource(lhs.backgroundPath, false);
    if (path == kStudioLightBackgroundResource ||
        path == kStudioDarkBackgroundResource || path == kPillarsEnvironmentUri) {
        return true;
    }
    return lhs.fallbackColor.x == rhs.fallbackColor.x &&
        lhs.fallbackColor.y == rhs.fallbackColor.y &&
        lhs.fallbackColor.z == rhs.fallbackColor.z;
}

} // namespace

FilamentEnvironmentController::FilamentEnvironmentController(
    filament::Engine& engine,
    filament::Scene& scene)
    : m_engine(engine), m_scene(scene) {
}

FilamentEnvironmentController::~FilamentEnvironmentController() {
    shutdown();
}

FilamentEnvironmentSettings
FilamentEnvironmentController::defaultSettings() {
    FilamentEnvironmentSettings settings;
    settings.lightingPath = kPillarsEnvironmentUri;
    settings.backgroundPath = kStudioLightBackgroundResource;
    return settings;
}

void FilamentEnvironmentController::applyDefault() {
    apply(defaultSettings());
}

void FilamentEnvironmentController::apply(
    const FilamentEnvironmentSettings& settings) {
    const auto setIndirectLight = [this](filament::IndirectLight* light) {
        if (m_scene.getIndirectLight() != light) m_scene.setIndirectLight(light);
    };
    const auto setSkybox = [this](filament::Skybox* skybox) {
        if (m_scene.getSkybox() != skybox) m_scene.setSkybox(skybox);
    };
    const std::string lightingPath = settings.lightingPath.empty()
        ? kPillarsEnvironmentUri
        : settings.lightingPath;
    if (!settings.imageBasedLighting) {
        setIndirectLight(nullptr);
    } else if (m_indirectLight && lightingPath == m_appliedLightingPath) {
        const float intensity = std::max(0.0f, settings.lightingIntensity);
        if (m_indirectLight->getIntensity() != intensity) {
            m_indirectLight->setIntensity(intensity);
        }
        setIndirectLight(m_indirectLight);
    } else if (lightingPath != kPillarsEnvironmentUri) {
        if (m_failedLightingPaths.insert(lightingPath).second) {
            LOG_WARN(
                "FilamentEnvironmentController: unsupported IBL '{}'; disabled",
                lightingPath);
        }
        setIndirectLight(nullptr);
    } else if (!m_failedLightingPaths.contains(lightingPath)) {
        auto* iblBundle = new image::Ktx1Bundle(
            FILAMENTSHOWCASE_PILLARS_IBL_DATA,
            FILAMENTSHOWCASE_PILLARS_IBL_SIZE);
        std::array<filament::math::float3, 9> harmonics{};
        const bool hasHarmonics =
            iblBundle->getSphericalHarmonics(harmonics.data());
        auto* texture = ktxreader::Ktx1Reader::createTexture(
            &m_engine, iblBundle, false);
        filament::IndirectLight* light = nullptr;
        if (texture) {
            filament::IndirectLight::Builder builder;
            builder.reflections(texture)
                .intensity(std::max(0.0f, settings.lightingIntensity));
            if (hasHarmonics) builder.irradiance(3, harmonics.data());
            light = builder.build(m_engine);
        }
        if (light) {
            setIndirectLight(light);
            if (m_indirectLight) m_engine.destroy(m_indirectLight);
            if (m_iblTexture) m_engine.destroy(m_iblTexture);
            m_indirectLight = light;
            m_iblTexture = texture;
            m_appliedLightingPath = lightingPath;
        } else {
            if (texture) m_engine.destroy(texture);
            m_failedLightingPaths.insert(lightingPath);
            LOG_WARN("FilamentEnvironmentController: failed to create IBL '{}'",
                     lightingPath);
        }
    }

    if (!settings.backgroundVisible) {
        setSkybox(nullptr);
        return;
    }
    if (m_appliedBackground && sameBackground(*m_appliedBackground, settings)) {
        setSkybox(m_skybox);
        return;
    }
    if (m_failedBackgroundPaths.contains(settings.backgroundPath)) {
        setSkybox(m_skybox);
        return;
    }

    // Legacy callers without a Document retain the default Light appearance.
    const auto backgroundPath = resolveStudioBackgroundResource(
        settings.backgroundPath, false);
    filament::Texture* texture = nullptr;
    bool texturedBackground = true;
    if (backgroundPath == kStudioLightBackgroundResource) {
        auto* bundle = new image::Ktx1Bundle(
            FILAMENTSHOWCASE_STUDIO_LIGHT_SKYBOX_DATA,
            FILAMENTSHOWCASE_STUDIO_LIGHT_SKYBOX_SIZE);
        texture = ktxreader::Ktx1Reader::createTexture(&m_engine, bundle, false);
    } else if (backgroundPath == kStudioDarkBackgroundResource) {
        auto* bundle = new image::Ktx1Bundle(
            FILAMENTSHOWCASE_STUDIO_DARK_SKYBOX_DATA,
            FILAMENTSHOWCASE_STUDIO_DARK_SKYBOX_SIZE);
        texture = ktxreader::Ktx1Reader::createTexture(&m_engine, bundle, false);
    } else if (backgroundPath == kPillarsEnvironmentUri) {
        auto* bundle = new image::Ktx1Bundle(
            FILAMENTSHOWCASE_PILLARS_SKYBOX_DATA,
            FILAMENTSHOWCASE_PILLARS_SKYBOX_SIZE);
        texture = ktxreader::Ktx1Reader::createTexture(&m_engine, bundle, false);
    } else {
        texturedBackground = false;
    }
    filament::Skybox* skybox = nullptr;
    if (texture) {
        skybox = filament::Skybox::Builder()
            .environment(texture).showSun(false).build(m_engine);
    } else if (!texturedBackground) {
        if (!settings.backgroundPath.empty()) {
            LOG_WARN(
                "FilamentEnvironmentController: unsupported background '{}'; using fallback",
                settings.backgroundPath);
        }
        skybox = filament::Skybox::Builder()
            .color({settings.fallbackColor.x, settings.fallbackColor.y,
                    settings.fallbackColor.z, 1.0f})
            .build(m_engine);
    }
    if (!skybox) {
        if (texture) m_engine.destroy(texture);
        m_failedBackgroundPaths.insert(settings.backgroundPath);
        LOG_WARN("FilamentEnvironmentController: failed to create background '{}'",
                 settings.backgroundPath);
        setSkybox(m_skybox);
        return;
    }

    // Publish only a complete replacement. Theme changes never tear down IBL.
    setSkybox(skybox);
    if (m_skybox) m_engine.destroy(m_skybox);
    if (m_skyboxTexture) m_engine.destroy(m_skyboxTexture);
    m_skybox = skybox;
    m_skyboxTexture = texture;
    m_appliedBackground = settings;
}

void FilamentEnvironmentController::shutdown() noexcept {
    m_scene.setSkybox(nullptr);
    m_scene.setIndirectLight(nullptr);
    if (m_skybox) m_engine.destroy(m_skybox);
    if (m_indirectLight) m_engine.destroy(m_indirectLight);
    if (m_skyboxTexture) m_engine.destroy(m_skyboxTexture);
    if (m_iblTexture) m_engine.destroy(m_iblTexture);
    m_skybox = nullptr;
    m_indirectLight = nullptr;
    m_skyboxTexture = nullptr;
    m_iblTexture = nullptr;
    m_appliedLightingPath.clear();
    m_failedLightingPaths.clear();
    m_appliedBackground.reset();
    m_failedBackgroundPaths.clear();
}

} // namespace GeoPlatform::Rendering
