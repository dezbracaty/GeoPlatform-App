#pragma once

#include "PrintBedTemplateDB.hpp"
#include <QVariantMap>

class DocumentManager;

namespace PrintBedDefinition {

struct Data {
    std::string modelId;
    std::string variantId;
    std::string vendor;
    std::string printerModel;
    std::string bedModelPath;
    std::string bedTexturePath;
    float width{};
    float height{};
    float thickness{};
    float printHeight{};
    float maxTemperature{};
    bool heated{};
    Vector3 origin;
    Polygon2 printableArea;
    PrintBedToolRegions toolOnlyRegions;

    bool valid() const;
    bool sameGeometry(const Data& other) const;
    bool operator==(const Data& other) const;
    void apply(PrintBedTemplateDB& definition) const;
};

Data fromMachine(const QVariantMap& params,
                 float defaultThickness = PrintBedDefaults::PLATFORM_THICKNESS);
Data read(const PrintBedTemplateDB& definition);
std::shared_ptr<PrintBedTemplateDB> findTemplate(const DocumentManager& document,
    const std::string& modelId, const std::string& variantId);

} // namespace PrintBedDefinition
