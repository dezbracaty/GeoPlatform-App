#include "SlicingPreviewViewDescriptors.hpp"
#include "ToolpathPreviewUtils.hpp"
#include "ToolpathPreviewDB.hpp"

#include <array>
#include <any>
#include <iostream>
#include <optional>
#include <sstream>
#include <spdlog/sinks/ostream_sink.h>
#include <utility>

std::any previewModeFromRendererModule(GeoPlatform::ToolpathPreviewColorMode mode);
std::any previewScopeFromRendererModule();
bool previewModeMatchesInRendererModule(const std::any& value,
                                     GeoPlatform::ToolpathPreviewColorMode expected);

int main()
{
    using GeoPlatform::ToolpathPreviewColorMode;

    // App code and renderer code must agree on std::any's type identity.
    for (const auto mode : {ToolpathPreviewColorMode::PreviewColor,
                           ToolpathPreviewColorMode::FeatureType,
                           ToolpathPreviewColorMode::Speed}) {
        const auto fromRenderer = previewModeFromRendererModule(mode);
        const auto* actual = std::any_cast<ToolpathPreviewColorMode>(&fromRenderer);
        if (fromRenderer.type() != typeid(ToolpathPreviewColorMode) ||
            !actual || *actual != mode ||
            !previewModeMatchesInRendererModule(std::any(mode), mode)) {
            std::cerr << "preview color mode lost its type identity across renderer boundary\n";
            return 23;
        }
    }

    // A second, unannotated domain enum protects the policy beyond ColorMode.
    const auto scopeValue = previewScopeFromRendererModule();
    const auto* scope = std::any_cast<GeoPlatform::ToolpathPreviewSourceScope>(&scopeValue);
    if (scopeValue.type() != typeid(GeoPlatform::ToolpathPreviewSourceScope) ||
        !scope || *scope != GeoPlatform::ToolpathPreviewSourceScope::SingleModel) {
        std::cerr << "preview source scope lost its type identity across renderer boundary\n";
        return 25;
    }

    // Property diagnostics must use the configured logger, including its file sinks.
    std::ostringstream diagnosticOutput;
    auto diagnosticSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(diagnosticOutput);
    auto diagnosticLogger = std::make_shared<spdlog::logger>("property-diagnostic-check", diagnosticSink);
    const auto previousLogger = spdlog::default_logger();
    spdlog::set_default_logger(diagnosticLogger);
    struct DiagnosticDB : trans::TransDB {};
    DiagnosticDB diagnosticDB;
    const trans::Prop diagnosticProp(typeid(trans::TransDB), "ColorMode");
    diagnosticDB.setProperty(diagnosticProp, 1);
    (void)diagnosticDB.getProperty<ToolpathPreviewColorMode>(diagnosticProp);
    diagnosticLogger->flush();
    spdlog::set_default_logger(previousLogger);
    const auto diagnostic = diagnosticOutput.str();
    if (diagnostic.find("type mismatch for property 'ColorMode'") == std::string::npos ||
        diagnostic.find(typeid(ToolpathPreviewColorMode).name()) == std::string::npos ||
        diagnostic.find("actual='") == std::string::npos) {
        std::cerr << "property type mismatch bypassed the application logger\n";
        return 24;
    }

    const std::array expectedViewModes{
        std::pair{"summary", ToolpathPreviewColorMode::PreviewColor},
        std::pair{"lineType", ToolpathPreviewColorMode::FeatureType},
        std::pair{"filament", ToolpathPreviewColorMode::PreviewColor},
        std::pair{"speed", ToolpathPreviewColorMode::Speed},
        std::pair{"actualSpeed", ToolpathPreviewColorMode::ActualSpeed},
        std::pair{"acceleration", ToolpathPreviewColorMode::Acceleration},
        std::pair{"jerk", ToolpathPreviewColorMode::Jerk},
        std::pair{"layerHeight", ToolpathPreviewColorMode::LayerHeight},
        std::pair{"lineWidth", ToolpathPreviewColorMode::LineWidth},
        std::pair{"volumetricFlow", ToolpathPreviewColorMode::VolumetricFlow},
        std::pair{"actualVolumetricFlow", ToolpathPreviewColorMode::ActualVolumetricFlow},
        std::pair{"layerTime", ToolpathPreviewColorMode::LayerTime},
        std::pair{"layerTimeLog", ToolpathPreviewColorMode::LayerTimeLogarithmic},
        std::pair{"fanSpeed", ToolpathPreviewColorMode::FanSpeed},
        std::pair{"temperature", ToolpathPreviewColorMode::Temperature},
        std::pair{"pressureAdvance", ToolpathPreviewColorMode::PressureAdvance},
    };
    for (const auto& [viewId, expectedMode] : expectedViewModes) {
        const auto actualMode = GeoPlatform::slicingPreviewColorModeForViewType(
            QString::fromLatin1(viewId));
        if (!actualMode || *actualMode != expectedMode) {
            std::cerr << "incorrect renderer mapping for " << viewId << '\n';
            return 1;
        }
    }
    if (GeoPlatform::slicingPreviewColorModeForViewType(
            QStringLiteral("unsupported"))) {
        std::cerr << "unsupported view unexpectedly has a renderer mapping\n";
        return 2;
    }

    GeoPlatform::ToolpathPreviewSegment low;
    low.feedrateMmS = 10.0f;
    low.actualFeedrateMmS = 10.0f;
    low.accelerationMmS2 = 100.0f;
    low.jerkMmS = 1.0f;
    low.heightMm = 0.1f;
    low.widthMm = 0.2f;
    low.mm3PerMm = 0.1f;
    low.layerDurationS = 1.0f;
    low.fanSpeedPercent = 1.0f;
    low.temperatureC = 180.0f;
    low.pressureAdvance = 0.01f;
    low.motion = GeoPlatform::ToolpathMotionKind::Extrusion;
    low.deposition = GeoPlatform::ToolpathDepositionKind::Thermoplastic;
    low.extrusionRole = 1;
    low.cpColorId = 0;

    {
        using namespace GeoPlatform;
        ToolpathPreviewData data;
        auto landing = low;
        landing.motion = ToolpathMotionKind::Travel;
        landing.deposition = ToolpathDepositionKind::ContinuousFiberPassive;
        landing.fiberPhase = ToolpathFiberPhase::Landing;
        auto tail = landing;
        tail.fiberPhase = ToolpathFiberPhase::Tail;
        auto approach = landing;
        approach.deposition = ToolpathDepositionKind::None;
        approach.fiberPhase = ToolpathFiberPhase::Approach;
        auto finish = approach;
        finish.fiberPhase = ToolpathFiberPhase::Finish;
        data.segments = {landing, tail, approach, finish};
        ToolpathPreviewDB preview;
        preview.setPreviewData(std::move(data));
        preview.setShowTravel(false);
        preview.setShowFiberProcess(false);
        const auto alpha = ToolpathPreviewUtils::collectFilterPassAlpha(preview);
        if (alpha != std::vector<unsigned char>{255, 255, 0, 0}) {
            std::cerr << "passive fiber must remain visible with travel hidden\n";
            return 20;
        }
        preview.setShowFiberProcess(true);
        if (ToolpathPreviewUtils::collectFilterPassAlpha(preview) != std::vector<unsigned char>{255, 255, 0, 255})
            return 21;
        if (ToolpathPreviewUtils::isTravelSegment(landing) || ToolpathPreviewUtils::isTravelSegment(tail))
            return 22;
    }

    GeoPlatform::ToolpathPreviewSegment high = low;
    high.feedrateMmS = 100.0f;
    high.actualFeedrateMmS = 100.0f;
    high.accelerationMmS2 = 1000.0f;
    high.jerkMmS = 10.0f;
    high.heightMm = 0.3f;
    high.widthMm = 0.8f;
    high.mm3PerMm = 0.1f;
    high.layerDurationS = 100.0f;
    high.fanSpeedPercent = 100.0f;
    high.temperatureC = 260.0f;
    high.pressureAdvance = 0.1f;
    high.extrusionRole = 4;
    high.cpColorId = 1;

    GeoPlatform::ToolpathPreviewStats stats;
    stats.minSpeedMmS = 10.0f;
    stats.maxSpeedMmS = 100.0f;
    stats.minActualSpeedMmS = 10.0f;
    stats.maxActualSpeedMmS = 100.0f;
    stats.minAccelerationMmS2 = 100.0f;
    stats.maxAccelerationMmS2 = 1000.0f;
    stats.minJerkMmS = 1.0f;
    stats.maxJerkMmS = 10.0f;
    stats.minLayerHeightMm = 0.1f;
    stats.maxLayerHeightMm = 0.3f;
    stats.minWidthMm = 0.2f;
    stats.maxWidthMm = 0.8f;
    stats.minVolumetricFlow = 1.0f;
    stats.maxVolumetricFlow = 10.0f;
    stats.minActualVolumetricFlow = 1.0f;
    stats.maxActualVolumetricFlow = 10.0f;
    stats.minLayerTimeS = 1.0f;
    stats.maxLayerTimeS = 100.0f;
    stats.minFanSpeedPercent = 1.0f;
    stats.maxFanSpeedPercent = 100.0f;
    stats.minTemperatureC = 180.0f;
    stats.maxTemperatureC = 260.0f;
    stats.minPressureAdvance = 0.01f;
    stats.maxPressureAdvance = 0.1f;

    constexpr std::array scalarModes{
        ToolpathPreviewColorMode::Speed,
        ToolpathPreviewColorMode::ActualSpeed,
        ToolpathPreviewColorMode::Acceleration,
        ToolpathPreviewColorMode::Jerk,
        ToolpathPreviewColorMode::LayerHeight,
        ToolpathPreviewColorMode::LineWidth,
        ToolpathPreviewColorMode::VolumetricFlow,
        ToolpathPreviewColorMode::ActualVolumetricFlow,
        ToolpathPreviewColorMode::LayerTime,
        ToolpathPreviewColorMode::LayerTimeLogarithmic,
        ToolpathPreviewColorMode::FanSpeed,
        ToolpathPreviewColorMode::Temperature,
        ToolpathPreviewColorMode::PressureAdvance,
    };

    GeoPlatform::ToolpathPreviewUtils::PreviewColorMap colors{
        {0, Vector4(1.0f, 0.0f, 0.0f, 1.0f)},
        {1, Vector4(0.0f, 0.0f, 1.0f, 1.0f)},
    };
    for (const auto mode : scalarModes) {
        const auto lowColor = GeoPlatform::ToolpathPreviewUtils::resolveSegmentColor(
            low, mode, colors, stats);
        const auto highColor = GeoPlatform::ToolpathPreviewUtils::resolveSegmentColor(
            high, mode, colors, stats);
        if (!lowColor || !highColor) {
            std::cerr << "missing scalar color for "
                      << GeoPlatform::ToolpathPreviewUtils::colorModeName(mode) << '\n';
            return 3;
        }
        if (*lowColor == *highColor) {
            std::cerr << "heterogeneous scalar values produced identical colors for "
                      << GeoPlatform::ToolpathPreviewUtils::colorModeName(mode) << '\n';
            return 4;
        }
    }

    for (const auto mode : {ToolpathPreviewColorMode::PreviewColor,
                            ToolpathPreviewColorMode::FeatureType}) {
        const auto lowColor = GeoPlatform::ToolpathPreviewUtils::resolveSegmentColor(
            low, mode, colors, stats);
        const auto highColor = GeoPlatform::ToolpathPreviewUtils::resolveSegmentColor(
            high, mode, colors, stats);
        if (!lowColor || !highColor || *lowColor == *highColor) {
            std::cerr << "categorical mode did not distinguish heterogeneous segments\n";
            return 5;
        }
    }

    auto middle = low;
    middle.layerDurationS = 10.0f;
    const auto linear = GeoPlatform::ToolpathPreviewUtils::resolveSegmentColor(
        middle, ToolpathPreviewColorMode::LayerTime, colors, stats);
    const auto logarithmic = GeoPlatform::ToolpathPreviewUtils::resolveSegmentColor(
        middle, ToolpathPreviewColorMode::LayerTimeLogarithmic, colors, stats);
    if (!linear || !logarithmic || *linear == *logarithmic) {
        std::cerr << "logarithmic Layer Time did not use logarithmic normalization\n";
        return 6;
    }

    return 0;
}
