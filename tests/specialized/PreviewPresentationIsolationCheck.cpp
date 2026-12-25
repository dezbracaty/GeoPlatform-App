#include "DBRelationsRegistration.hpp"
#include "TestModelGraphFixture.hpp"
#include <DocumentManager.hpp>
#include <SlicingPreviewBridge.hpp>
#include <ToolpathPreviewDB.hpp>
#include <ToolpathPreviewRelations.hpp>
#include <PrintBedDB.hpp>
#include <TransactionManager.hpp>
#include <ModelPreviewService.h>

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#include <cstdlib>
#include <iostream>

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

} // namespace

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication application(argc, argv);
    GeoPlatform::DBRelations::registerModule();

    auto* document = DocumentManager::instance();
    if (!document) return fail("DocumentManager is unavailable");
    TransactionManager::instance().clear();

    const auto modelGraph = createTestModelGraph();
    auto model = modelGraph.instance;
    auto material = modelGraph.part->getMaterial();
    auto bed = trans::TransDB::create<PrintBedDB>();
    auto preview = trans::TransDB::create<GeoPlatform::ToolpathPreviewDB>();
    if (!model || !bed || !preview || !material) {
        return fail("Failed to create preview test DBs");
    }

    constexpr float authoredOpacity = 0.73f;
    material->setOpacity(authoredOpacity);
    model->setVisible(false);
    if (!document->attachOwnedChild(
            bed->getDBInstanceID(), preview->getDBInstanceID(),
            ToolpathPreviewRelations::PrintBedPreviewsRelation)) {
        return fail("Failed to attach preview ownership relation");
    }

    auto* bridge = SlicingPreviewBridge::instance();
    bridge->clearAllDBReferences();
    const int modelId = static_cast<int>(model->getDBInstanceID().getValue());
    bridge->addToolpathPreview(
        modelId, QStringLiteral("preview-isolation"), preview);

    GeoPlatform::ToolpathPreviewData debugData;
    GeoPlatform::ToolpathPreviewLayer debugLayer;
    debugLayer.id = 4;
    debugData.layers.push_back(debugLayer);
    GeoPlatform::FiberFillDiagnosticPath rejected;
    rejected.layerId = 4;
    rejected.reason = "process_budget_too_short";
    rejected.points = {Vector3(10, 10, 1), Vector3(15, 10, 1)};
    debugData.fiberFillDiagnostics.push_back(rejected);
    GeoPlatform::FiberFillDiagnosticPath original;
    original.kind = GeoPlatform::FiberDiagnosticKind::OriginalContourRegion;
    original.layerId = 4;
    original.boundaries = {{Vector3(0,0,1),Vector3(20,0,1),Vector3(20,20,1),Vector3(0,20,1),Vector3(0,0,1)},
                           {Vector3(5,5,1),Vector3(5,10,1),Vector3(10,10,1),Vector3(10,5,1),Vector3(5,5,1)}};
    debugData.fiberFillDiagnostics.push_back(original);
    auto missing = original;
    missing.kind = GeoPlatform::FiberDiagnosticKind::MissingContourRegion;
    missing.layerId = 5;
    missing.reason = "candidate_coverage_minus_final_contour_coverage; process_budget_too_short";
    debugData.fiberFillDiagnostics.push_back(missing);
    debugLayer.id = 5;
    debugData.layers.push_back(debugLayer);
    preview->setPreviewData(std::move(debugData));
    const auto debugToken = QStringLiteral("%1:%2")
        .arg(preview->getDBInstanceID().getValue()).arg(preview->getPreviewDataGeneration());
    if (preview->getShowFiberDiagnostics()) return fail("Diagnostics must start hidden");
    using DiagnosticKind = GeoPlatform::FiberDiagnosticKind;
    constexpr unsigned int otherDiagnostics =
        (1u << unsigned(DiagnosticKind::RejectedPath)) |
        (1u << unsigned(DiagnosticKind::MissingContourRegion)) |
        (1u << unsigned(DiagnosticKind::ContourCandidate)) |
        (1u << unsigned(DiagnosticKind::RoundedContourCandidate));
    if (!bridge->setPreviewPanelRowVisible(QStringLiteral("lineType"), QStringLiteral("diagnostic.fiberOriginalRegion"), true) ||
        !preview->getShowFiberDiagnostics() || preview->getHiddenFiberDiagnosticKinds() != otherDiagnostics)
        return fail("First category click unexpectedly enabled other diagnostics");
    preview->setShowFiberDiagnostics(false);
    if (bridge->showFiberFillDiagnostics(QStringLiteral("stale"))) return fail("Stale notification was accepted");
    if (!bridge->showFiberFillDiagnostics(debugToken) || !preview->getShowFiberDiagnostics())
        return fail("Diagnostic notification did not enable its display toggle");
    if (!bridge->setPreviewPanelRowVisible(QStringLiteral("lineType"), QStringLiteral("diagnostic.fiberRejected"), false) ||
        !(preview->getHiddenFiberDiagnosticKinds() & 1u) || !preview->getShowFiberDiagnostics())
        return fail("Diagnostic category toggles are not independent");
    const auto& elements = preview->inspectionElements();
    if (elements.size() != 17) return fail("Region boundaries were connected across holes or lost");
    preview->setShowLayerRangeStart(0);
    preview->setShowLayerRangeEnd(0);
    for (size_t i=0;i<elements.size();++i) {
        if (elements[i].sourceLine != 0) return fail("Diagnostic boundary acquired a fake G-code source line");
        if (preview->inspectionElementVisible(i) != (elements[i].index == 1))
            return fail("Diagnostic category/layer filtering disagrees with inspection");
    }
    if (!bridge->setPreviewPanelRowVisible(QStringLiteral("lineType"), QStringLiteral("diagnostic.fiberOriginalRegion"), false) ||
        !bridge->setPreviewPanelRowVisible(QStringLiteral("lineType"), QStringLiteral("diagnostic.fiberMissingRegion"), false) ||
        preview->getShowFiberDiagnostics()) return fail("Cannot hide all diagnostic overlays");
    auto cloned = std::dynamic_pointer_cast<GeoPlatform::ToolpathPreviewDB>(preview->clone());
    if (!cloned || cloned->getFiberFillDiagnostics().size() != 3 ||
        cloned->getFiberFillDiagnostics()[1].boundaries.size() != 2 ||
        cloned->getHiddenFiberDiagnosticKinds() != preview->getHiddenFiberDiagnosticKinds())
        return fail("Preview clone lost diagnostic geometry");
    GeoPlatform::ToolpathPreviewData panelData;
    panelData.layers.push_back(debugLayer);
    GeoPlatform::ToolpathPreviewSegment finish;
    finish.layerId = debugLayer.id;
    finish.startMm = Vector3(10, 10, 1);
    finish.endMm = Vector3(15, 10, 1);
    finish.fiberPhase = GeoPlatform::ToolpathFiberPhase::Finish;
    panelData.segments.push_back(finish);
    auto tail = finish;
    tail.fiberPhase = GeoPlatform::ToolpathFiberPhase::Tail;
    tail.deposition = GeoPlatform::ToolpathDepositionKind::ContinuousFiberPassive;
    panelData.segments.push_back(tail);
    for (const auto kind : {DiagnosticKind::RejectedPath, DiagnosticKind::OriginalContourRegion,
                           DiagnosticKind::ContourCandidate, DiagnosticKind::RoundedContourCandidate,
                           DiagnosticKind::MissingContourRegion}) {
        auto diagnostic = original;
        diagnostic.kind = kind;
        panelData.fiberFillDiagnostics.push_back(std::move(diagnostic));
    }
    preview->setPreviewData(std::move(panelData));
    const auto panelRows = bridge->previewPanelData(QStringLiteral("lineType"))
                               .value(QStringLiteral("featureRows")).toList();
    int diagnosticRows = 0;
    bool hasProcessRow = false;
    bool hasTailRow = false;
    for (const auto& value : panelRows) {
        const auto row = value.toMap();
        for (const auto* key : {"time", "percent", "usagePrimary", "usageSecondary"})
            if (!row.contains(QLatin1String(key)) ||
                row.value(QLatin1String(key)).metaType().id() != QMetaType::QString)
                return fail("Preview panel row is missing a QString field required by QML");
        const auto id = row.value(QStringLiteral("id")).toString();
        if (id == QStringLiteral("move.fiberProcess")) {
            hasProcessRow = true;
            for (const auto* key : {"time", "percent", "usagePrimary", "usageSecondary"})
                if (!row.value(QLatin1String(key)).toString().isEmpty())
                    return fail("Process motion row fabricated a statistic");
        } else if (id == QStringLiteral("move.fiberTail")) {
            hasTailRow = true;
        } else if (id.startsWith(QStringLiteral("diagnostic."))) {
            ++diagnosticRows;
            if (!row.value(QStringLiteral("time")).toString().isEmpty() ||
                !row.value(QStringLiteral("percent")).toString().isEmpty() ||
                row.value(QStringLiteral("usagePrimary")).toString().isEmpty() ||
                !row.value(QStringLiteral("usageSecondary")).toString().isEmpty())
                return fail("Diagnostic description is missing or would acquire a leading separator");
        }
    }
    if (!hasProcessRow || !hasTailRow || diagnosticRows != 5)
        return fail("Panel fixture did not exercise process motion and all diagnostic rows");
    if (!bridge->setPreviewPanelRowVisible(QStringLiteral("lineType"), QStringLiteral("move.fiberProcess"), false) ||
        preview->getShowFiberProcess())
        return fail("Process motion visibility lost its independent toggle");
    if (!bridge->setPreviewPanelRowVisible(QStringLiteral("lineType"), QStringLiteral("diagnostic.fiberCandidate"), true) ||
        !preview->getShowFiberDiagnostics() || preview->getShowFiberProcess())
        return fail("Diagnostic visibility changed the process motion toggle");
    preview->setPreviewData({});
    if (bridge->showFiberFillDiagnostics(debugToken) || !preview->getFiberFillDiagnostics().empty())
        return fail("Replaced preview retained stale diagnostic geometry");

    if (material->getOpacity() != authoredOpacity ||
        model->getVisible()) {
        return fail("Adding a preview mutated the source model presentation DB");
    }

    bridge->removeToolpathPreview(modelId);
    if (material->getOpacity() != authoredOpacity ||
        model->getVisible()) {
        return fail("Removing a preview mutated the source model presentation DB");
    }

    document->unregisterDBInstance(model->getDBInstanceID());
    document->unregisterDBInstance(bed->getDBInstanceID());

    QTemporaryDir fixtureDirectory;
    if (!fixtureDirectory.isValid()) {
        return fail("Failed to create preview fixture directory");
    }
    const QString modelPath = fixtureDirectory.filePath(QStringLiteral("preview.stl"));
    QFile modelFile(modelPath);
    if (!modelFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return fail("Failed to create preview STL fixture");
    }
    modelFile.write(
        "solid preview\n"
        "facet normal 0 0 1\n"
        " outer loop\n"
        "  vertex 0 0 0\n"
        "  vertex 20 0 0\n"
        "  vertex 0 20 0\n"
        " endloop\n"
        "endfacet\n"
        "endsolid preview\n");
    modelFile.close();

    auto* previewService = ModelPreviewService::getInstance();
    previewService->invalidatePreview(modelPath);
    QString readyUrl;
    QString previewError;
    QEventLoop previewLoop;
    QObject::connect(
        previewService, &ModelPreviewService::previewReady, &previewLoop,
        [&](const QString& readyPath, const QString& url) {
            if (readyPath != modelPath) return;
            readyUrl = url;
            previewLoop.quit();
        });
    QObject::connect(
        previewService, &ModelPreviewService::previewFailed, &previewLoop,
        [&](const QString& failedPath, const QString& error) {
            if (failedPath != modelPath) return;
            previewError = error;
            previewLoop.quit();
        });
    QTimer::singleShot(10000, &previewLoop, &QEventLoop::quit);
    if (!previewService->requestPreview(modelPath).isEmpty()) {
        return fail("Uncached preview unexpectedly returned synchronously");
    }
    previewLoop.exec();
    if (!previewError.isEmpty() || readyUrl.isEmpty()) {
        return fail("Preview generation did not complete successfully");
    }
    const QImage previewImage(QUrl(readyUrl).toLocalFile());
    if (previewImage.size() != QSize(512, 512)) {
        return fail("Generated preview does not have the required size");
    }
    if (!previewService->isPreviewCached(modelPath) ||
        previewService->previewUrl(modelPath) != readyUrl ||
        previewService->requestPreview(modelPath) != readyUrl) {
        return fail("Second preview request did not hit the same cache entry");
    }
    previewService->invalidatePreview(modelPath);
    if (previewService->isPreviewCached(modelPath) ||
        !previewService->previewUrl(modelPath).isEmpty()) {
        return fail("Preview invalidation left a cached result behind");
    }
    return EXIT_SUCCESS;
}
