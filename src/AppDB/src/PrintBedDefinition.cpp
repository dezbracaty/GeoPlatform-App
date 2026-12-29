#include "PrintBedDefinition.hpp"
#include <AppDBTypes.hpp>
#include <DocumentManager.hpp>
#include <algorithm>
#include <cmath>

namespace PrintBedDefinition {
namespace {
Polygon2 printableAreaFromParams(const QVariantMap& params,
                                 float x, float y, float width, float height) {
    Polygon2 area;
    const QVariantList points = params.value("printableArea").toList();
    area.reserve(static_cast<std::size_t>(points.size()));
    for (const QVariant& pointValue : points) {
        const QVariantMap point = pointValue.toMap();
        if (!point.contains("x") || !point.contains("y")) {
            continue;
        }
        area.emplace_back(point.value("x").toFloat(), point.value("y").toFloat());
    }
    if (area.size() < 3) {
        area = {Vector2(x, y), Vector2(x + width, y),
                Vector2(x + width, y + height), Vector2(x, y + height)};
    }
    return area;
}

bool sameFloat(float left, float right) {
    return std::abs(left - right) <= 0.001f;
}

PrintBedToolRegions toolOnlyRegionsFromParams(const QVariantMap& params) {
    PrintBedToolRegions regions;
    const auto tools = params.value("toolOnlyRegions").toList();
    if (tools.size() != qsizetype(regions.size())) return regions;

    const auto readRing = [](const QVariant& value) {
        Polygon2 ring;
        const auto points = value.toList();
        if (points.size() < 3) return ring;
        ring.reserve(static_cast<std::size_t>(points.size()));
        for (const auto& value : points) {
            const auto point = value.toMap();
            bool xOk = false, yOk = false;
            const auto x = point.value("x").toFloat(&xOk);
            const auto y = point.value("y").toFloat(&yOk);
            if (!xOk || !yOk || !std::isfinite(x) || !std::isfinite(y))
                return Polygon2{};
            ring.emplace_back(x, y);
        }
        return ring;
    };
    for (std::size_t tool = 0; tool < regions.size(); ++tool) {
        for (const auto& value : tools[tool].toList()) {
            const auto fields = value.toMap();
            auto outline = readRing(fields.value("outline"));
            if (outline.empty()) return {};
            auto& region = regions[tool].emplace_back();
            region.push_back(std::move(outline));
            for (const auto& hole : fields.value("holes").toList()) {
                auto ring = readRing(hole);
                if (ring.empty()) return {};
                region.push_back(std::move(ring));
            }
        }
    }
    return regions;
}

} // namespace

std::shared_ptr<PrintBedTemplateDB> findTemplate(
    const DocumentManager& document,
    const std::string& modelId,
    const std::string& variantId) {
    if (modelId.empty() && variantId.empty()) {
        return {};
    }
    for (const auto& object :
         document.getDBInstancesByType(AppDBTypes::PRINT_BED_TEMPLATE_DB)) {
        const auto candidate =
            std::dynamic_pointer_cast<PrintBedTemplateDB>(object);
        if (candidate && candidate->getModelId() == modelId &&
            candidate->getVariantId() == variantId) {
            return candidate;
        }
    }
    return {};
}

Data fromMachine(const QVariantMap& params, float defaultThickness) {
    const auto text = [&](const char* name) { return params.value(name).toString().toStdString(); };
    Data result;
    result.modelId = text("modelId");
    result.variantId = text("variantId");
    result.vendor = text("bedVendor");
    result.printerModel = text("printerModel");
    result.bedModelPath = text("bedModelPath");
    result.bedTexturePath = text("bedTexturePath");
    result.width = params.value("width").toFloat();
    result.height = params.value("height").toFloat();
    result.thickness = params.value("thickness", defaultThickness).toFloat();
    result.printHeight = params.value("printHeight").toFloat();
    result.origin = {params.value("x", 0.0).toFloat(), params.value("y", 0.0).toFloat(),
                     params.value("z", 0.0).toFloat()};
    result.printableArea = printableAreaFromParams(params, result.origin.x, result.origin.y,
                                                  result.width, result.height);
    result.toolOnlyRegions = toolOnlyRegionsFromParams(params);
    result.maxTemperature = params.value("maxTemperature", 100.0).toFloat();
    result.heated = params.value("heated", true).toBool();
    return result;
}

Data read(const PrintBedTemplateDB& definition) {
    return {definition.getModelId(), definition.getVariantId(), definition.getVendor(),
            definition.getPrinterModel(), definition.getBedModelPath(), definition.getBedTexturePath(),
            definition.getWidth(), definition.getHeight(), definition.getThickness(),
            definition.getPrintHeight(), definition.getMaxTemperature(), definition.getHeated(),
            definition.getOrigin(), definition.getPrintableArea(), definition.getToolOnlyRegions()};
}

bool Data::valid() const {
    const auto positive = [](float value) { return std::isfinite(value) && value > 0; };
    return positive(width) && positive(height) && positive(thickness) && positive(printHeight) &&
        std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z) &&
        std::all_of(printableArea.begin(), printableArea.end(), [](const Vector2& point) {
            return std::isfinite(point.x) && std::isfinite(point.y);
        });
}

bool Data::sameGeometry(const Data& other) const {
    return sameFloat(width, other.width) && sameFloat(height, other.height) &&
           sameFloat(thickness, other.thickness) && sameFloat(printHeight, other.printHeight) &&
           origin == other.origin && printableArea == other.printableArea;
}

bool Data::operator==(const Data& other) const {
    return sameGeometry(other) && modelId == other.modelId && variantId == other.variantId &&
        vendor == other.vendor && printerModel == other.printerModel &&
        bedModelPath == other.bedModelPath && bedTexturePath == other.bedTexturePath &&
        toolOnlyRegions == other.toolOnlyRegions && maxTemperature == other.maxTemperature &&
        heated == other.heated;
}

void Data::apply(PrintBedTemplateDB& definition) const {
    definition.setModelId(modelId);
    definition.setVariantId(variantId);
    definition.setVendor(vendor);
    definition.setPrinterModel(printerModel);
    definition.setWidth(width);
    definition.setHeight(height);
    definition.setThickness(thickness);
    definition.setPrintHeight(printHeight);
    definition.setOrigin(origin);
    definition.setPrintableArea(printableArea);
    definition.setToolOnlyRegions(toolOnlyRegions);
    definition.setBedModelPath(bedModelPath);
    definition.setBedTexturePath(bedTexturePath);
    definition.setMaxTemperature(maxTemperature);
    definition.setHeated(heated);
}

} // namespace PrintBedDefinition
