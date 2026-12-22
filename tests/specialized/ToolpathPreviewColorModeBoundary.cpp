#include "ToolpathPreviewTypes.hpp"
#include <any>

std::any previewModeFromRendererModule(GeoPlatform::ToolpathPreviewColorMode mode) {
    return mode;
}

bool previewModeMatchesInRendererModule(const std::any& value,
                                     GeoPlatform::ToolpathPreviewColorMode expected) {
    const auto* actual = std::any_cast<GeoPlatform::ToolpathPreviewColorMode>(&value);
    return value.type() == typeid(GeoPlatform::ToolpathPreviewColorMode) &&
           actual && *actual == expected;
}

std::any previewScopeFromRendererModule() {
    return GeoPlatform::ToolpathPreviewSourceScope::SingleModel;
}
