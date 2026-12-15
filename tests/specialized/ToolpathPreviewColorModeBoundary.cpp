#include "ToolpathPreviewTypes.hpp"
#include <any>

std::any previewModeFromRendererModule(GPlatform::ToolpathPreviewColorMode mode) {
    return mode;
}

bool previewModeMatchesInRendererModule(const std::any& value,
                                     GPlatform::ToolpathPreviewColorMode expected) {
    const auto* actual = std::any_cast<GPlatform::ToolpathPreviewColorMode>(&value);
    return value.type() == typeid(GPlatform::ToolpathPreviewColorMode) &&
           actual && *actual == expected;
}

std::any previewScopeFromRendererModule() {
    return GPlatform::ToolpathPreviewSourceScope::SingleModel;
}
