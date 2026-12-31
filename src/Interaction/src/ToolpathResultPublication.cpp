#include <SliceSettingsBridge.hpp>
#include "ToolpathResultPublication.hpp"
#include <AppDBTypes.hpp>
#include <SlicingPreviewBridge.hpp>
#include <DocumentManager.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <ToolpathPreviewRelations.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <stdexcept>

namespace GeoPlatform {
ToolpathPublicationResult publishToolpathResult(std::shared_ptr<SliceOutputRecord> output,
    PreparedToolpathPreview prepared, std::uint64_t epoch,
    const std::function<void(PreviewPublicationStage)>& beforeOperation) {
    ToolpathPublicationResult result;
    auto* bridge = SlicingPreviewBridge::instance();
    if (!output || prepared.cancelled || !bridge->acceptsPublication(epoch)) {
        result.error = QStringLiteral("Task cancelled or superseded"); return result;
    }
    const bool modelSlice = output->isModelSlice();
    if (modelSlice && DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle) {
        result.error = QStringLiteral("A document edit is still in progress");
        return result;
    }
    if (!output->matchesSourceTransforms()) {
        result.error = QStringLiteral("Slice source transforms changed. Slice again.");
        return result;
    }
    if (modelSlice && !ToolpathPreviewRelations::sourceModelsAvailable(output->sourceModelIds, output->printBedId)) {
        result.error = QStringLiteral("Slice source models are missing or no longer belong to the print bed");
        return result;
    }
    if (!output->validate(&result.error)) return result;
    output->previewError = prepared.error;
    output->warnings.append(prepared.warnings);
    if (prepared.geometryAvailable) output->stats = prepared.data.stats;
    auto* document = DocumentManager::instance();
    if (output->printBedId.isValid() && !document->getDB<PrintBedDB>(output->printBedId)) {
        result.error = QStringLiteral("The output print bed is unavailable");
        return result;
    }
    // Pin both sides until rollback notifications are drained or the committed
    // result is installed. Document's pending changes contain raw DB pointers.
    const auto previousOutput = bridge->outputOnPrintBed(output->printBedId);
    for (auto* artifact : {&output->gcode, &output->package})
        if (!artifact->lease) artifact->lease = bridge->findOutputLease(artifact->path);
    if (!prepared.geometryAvailable &&
        (output->requiresPreview || output->sourceScope == ToolpathPreviewSourceScope::ImportedGCode)) {
        result.error = prepared.error.isEmpty() ? QStringLiteral("G-code has no compatible preview") : prepared.error;
        return result;
    }
    if (!bridge->retireInvalidOutputForReplacement(epoch, &result.error)) return result;
    const auto previousPreview = bridge->previewToReplace(*output);
    const auto previousMaterial = previousPreview ? previousPreview->getMaterial() : nullptr;
    const auto before = [&](auto stage) { if (beforeOperation) beforeOperation(stage); };
    enum class Attempt { Accepted, PreviewFailed, Rejected };
    const auto attempt = [&](bool withPreview) {
        std::shared_ptr<ToolpathPreviewDB> candidate;
        std::shared_ptr<MaterialDB> candidateMaterial;
        std::optional<TransactionGuard> transaction;
        std::optional<SlicingPreviewBridge::PreparedOutputPublication> publication;
        bool mayDegrade = withPreview;
        std::shared_ptr<const SliceOutputRecord> precedingOutput, precedingPlateOutput;
        std::shared_ptr<ToolpathPreviewDB> precedingPreview;
        try {
            const bool previousRegistered = previousPreview && document->getDBInstance(previousPreview->getDBInstanceID()) == previousPreview;
            if (withPreview || previousRegistered) {
                auto edit = document->transactionDocument().beginTransaction("Publish toolpath preview");
                if (!edit) {
                    result.error = QStringLiteral("Document is unavailable for toolpath publication");
                    return Attempt::Rejected;
                }
                transaction.emplace(std::move(*edit));
            }
            if (withPreview) {
                before(PreviewPublicationStage::Create);
                candidate = trans::TransDB::create<ToolpathPreviewDB>();
                if (!candidate) throw std::runtime_error("Failed to create toolpath preview");
                candidateMaterial = candidate->getMaterial();
                auto& preview = candidate;
                auto data = std::move(prepared.data);
                const bool beltAudit = data.metadataJson.find("gplatform.belt_support_algorithm_audit.v1") != std::string::npos;
                data.printGCodePath = output->gcode.path.toStdString();
                data.printGCode3mfPath = output->package.path.toStdString();
                data.printGCodeOwnership = data.printGCode3mfOwnership = ToolpathArtifactOwnership::External;
                preview->setSourceModelName(output->name.toStdString());
                preview->setSourceScope(output->sourceScope);
                preview->setSourceModelDBId(output->sourceModelId);
                if (prepared.inspection)
                    preview->setPreviewData(std::move(data), std::move(*prepared.inspection));
                else
                    preview->setPreviewData(std::move(data));
                const auto bed = document->getDB<PrintBedDB>(output->printBedId);
                if (!bed) throw std::runtime_error("The preview print bed is unavailable");
                // Toolpath coordinates stay plate-local, including exported G-code.
                // Ownership does not compose transforms in the renderer.
                Transform displayTransform;
                displayTransform.setPosition(PrintBedPlacementUtil::sceneOffset(*bed));
                preview->setTransform(displayTransform);
                preview->setVisible(true);
                if (beltAudit) {
                    preview->setShowLayerRangeStart(0); preview->setShowLayerRangeEnd(0); preview->setCurrentLayer(0);
                }
                before(PreviewPublicationStage::Register);
                if (!document || !document->registerDBInstance(preview, AppDBTypes::TOOLPATH_PREVIEW_DB).isValid())
                    throw std::runtime_error("Failed to register toolpath preview");
                before(PreviewPublicationStage::Attach);
                if (!output->printBedId.isValid() || !document->attachOwnedChild(output->printBedId,
                        preview->getDBInstanceID(), ToolpathPreviewRelations::PrintBedPreviewsRelation))
                    throw std::runtime_error("Failed to attach toolpath preview to print bed");
                if (output->sourceScope == ToolpathPreviewSourceScope::ImportedGCode ||
                    output->sourceScope == ToolpathPreviewSourceScope::Calibration)
                    output->displayModelId = static_cast<int>(preview->getDBInstanceID().getValue());
            }
            mayDegrade = false;
            if (modelSlice && candidate) {
                ImmediateNotifyGuard immediate;
                candidate->setSourceModelDBIds(output->sourceModelIds);
                if (!ToolpathPreviewRelations::sourceEdgesMatch(candidate->getDBInstanceID(), output->sourceModelIds))
                    throw std::runtime_error("Failed to bind all slice source models");
            }
            publication = bridge->prepareOutputPublication(output, candidate, epoch, &result.error);
            if (!publication) throw std::runtime_error(result.error.toStdString());
            before(PreviewPublicationStage::RemovePrevious);
            if (previousRegistered && previousPreview != candidate &&
                !document->unregisterDBInstance(previousPreview->getDBInstanceID()))
                throw std::runtime_error("Failed to remove previous toolpath preview");
            before(PreviewPublicationStage::AfterRemovePrevious);
            if (transaction) {
                mayDegrade = withPreview; // Only the pre-commit test hook can downgrade here.
                before(PreviewPublicationStage::Commit);
                mayDegrade = false;
            }
            publication = bridge->prepareOutputPublication(output, candidate, epoch, &result.error);
            if (!publication) throw std::runtime_error(result.error.toStdString());
            if (modelSlice && candidate &&
                !ToolpathPreviewRelations::sourceEdgesMatch(candidate->getDBInstanceID(), output->sourceModelIds))
                throw std::runtime_error("Slice source models or dependencies changed before publication");
            if (transaction) {
                precedingOutput = bridge->currentOutput();
                precedingPlateOutput = bridge->outputOnPrintBed(output->printBedId);
                precedingPreview = bridge->currentToolpathPreview();
                transaction->commit();
            }
        } catch (const std::bad_alloc&) {
            if (transaction) transaction->rollback();
            throw;
        }
        catch (const std::exception& error) {
            if (transaction) transaction->rollback();
            result.error = QString::fromUtf8(error.what());
            if (mayDegrade && bridge->acceptsPublication(epoch) && SliceOutputRecord::readable(output->gcode.path)) {
                output->previewError = result.error;
                return Attempt::PreviewFailed;
            }
            return Attempt::Rejected;
        } catch (...) {
            if (transaction) transaction->rollback();
            throw;
        }
        if (transaction) {
            const bool current = bridge->acceptsPublication(epoch) &&
                bridge->currentOutput() == precedingOutput &&
                bridge->outputOnPrintBed(output->printBedId) == precedingPlateOutput &&
                bridge->currentToolpathPreview() == precedingPreview &&
                document->transactionDocument().transactionState() == GeoPlatform::Document::TransactionState::Idle &&
                (!output->localProcessRevision || *output->localProcessRevision ==
                    SliceSettingsBridge::instance()->localProcessRevision()) &&
                (!candidate || (document->getDBInstance(candidate->getDBInstanceID()) == candidate &&
                    document->getOwner(candidate->getDBInstanceID()) == output->printBedId &&
                    (!modelSlice || ToolpathPreviewRelations::sourceEdgesMatch(
                        candidate->getDBInstanceID(), output->sourceModelIds))));
            if (!current || !(publication = bridge->prepareOutputPublication(output, candidate, epoch, &result.error))) {
                if (result.error.isEmpty())
                    result.error = QStringLiteral("Toolpath publication was superseded or its inputs changed");
                bridge->retireUnpublishedPreview(candidate, output);
                return Attempt::Rejected;
            }
        }
        bridge->installCommittedOutput(std::move(*publication));
        result.preview = std::move(candidate);
        result.accepted = true;
        result.error.clear();
        return Attempt::Accepted;
    };
    if (prepared.geometryAvailable) {
        const auto outcome = attempt(true);
        if (outcome != Attempt::PreviewFailed) return result;
    }
    if (output->requiresPreview || output->sourceScope == ToolpathPreviewSourceScope::ImportedGCode) {
        result.error = output->previewError.isEmpty() ? QStringLiteral("G-code has no compatible preview") : output->previewError;
        return result;
    }
    if (output->previewError.isEmpty()) output->previewError = QStringLiteral("No toolpath preview was provided");
    attempt(false);
    return result;
}
}
