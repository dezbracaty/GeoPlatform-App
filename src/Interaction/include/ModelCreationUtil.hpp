#pragma once

#include <ModelGraphUtil.hpp>
#include <ModelLoaderUtil.hpp>
#include <QVariantMap>
#include <QStringList>
#include <StepModelReader.hpp>

class GlbAssetData;
class PrintBedDB;
class PrintBedTemplateDB;

// App placement and publication for imported and generated models.
namespace ModelCreationUtil {
struct ImportPlacement {
    bool valid{false};
    bool oversized{false};
    bool canFit{false};
    Vector3 originalSize;
    Vector3 fittedSize;
    Vector3 platformSize;
    QString platform;
    QStringList exceededAxes;
    float factor{1.0f};
    Transform originalTransform;
    Transform fittedTransform;
    DBInstanceID printBedId{};
    std::weak_ptr<PrintBedDB> printBed;
    std::weak_ptr<PrintBedTemplateDB> printBedTemplate;
    QVariantMap targetSnapshot;
    QString error;
};
std::shared_ptr<PrintBedDB> resolvePrintBed(const QVariant& requestedId = {});
DBInstanceID activeSlicingConfigId();
ImportPlacement evaluateImportPlacement(const Vector3& minimum, const Vector3& maximum,
                                       const QVariantMap& params);
bool isImportPlacementCurrent(const ImportPlacement& placement, const Vector3& minimum,
                              const Vector3& maximum, const QVariantMap& params);
ModelGraphUtil::CreateResult createCadModel(
    const StepModelReadResult& model, ModelGraphUtil::ObjectCreateInfo object,
    const QVariantMap& params, const ImportPlacement* confirmedPlacement = nullptr,
    bool fit = false);
ModelGraphUtil::CreateResult createModel(
    const ModelLoaderUtil::LoadResult& mesh,
    ModelGraphUtil::ObjectCreateInfo object,
    const QVariantMap& params,
    std::shared_ptr<const GlbAssetData> sourceAsset = {});
}
