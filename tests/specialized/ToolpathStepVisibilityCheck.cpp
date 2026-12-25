#include "ToolpathPreviewDB.hpp"
#include "ToolpathPreviewUtils.hpp"

#include <iostream>

int main()
{
    GeoPlatform::ToolpathPreviewDB preview;
    GeoPlatform::ToolpathPreviewData data;
    GeoPlatform::ToolpathPreviewLayer firstLayer;
    firstLayer.id = 0;
    firstLayer.segmentBegin = 0;
    firstLayer.segmentCount = 3;
    GeoPlatform::ToolpathPreviewLayer secondLayer;
    secondLayer.id = 1;
    secondLayer.segmentBegin = 3;
    secondLayer.segmentCount = 5;
    data.layers = {firstLayer, secondLayer};
    preview.setPreviewData(std::move(data));
    preview.setShowLayerRangeStart(0);
    preview.setShowLayerRangeEnd(1);
    preview.setCurrentLayer(1);
    preview.setCurrentStep(0);

    if (preview.getTotalSteps() != 5) {
        std::cerr << "range total should be the largest visible-layer Step count\n";
        return 1;
    }

    const auto firstStepSpans =
        GeoPlatform::ToolpathPreviewUtils::computeVisibleSegmentSpans(preview);
    if (firstStepSpans.size() != 2 ||
        firstStepSpans[0].begin != 0 || firstStepSpans[0].end != 1 ||
        firstStepSpans[1].begin != 3 || firstStepSpans[1].end != 4) {
        std::cerr << "Step 1 was not applied independently to every visible layer\n";
        return 2;
    }

    GeoPlatform::ToolpathPreviewOption reachedSeam;
    reachedSeam.layerId = 1;
    reachedSeam.afterSegment = 4;
    if (!GeoPlatform::ToolpathPreviewUtils::isEventVisibleAtSharedStep(preview, reachedSeam)) {
        std::cerr << "seam at the shared Step boundary should be visible\n";
        return 3;
    }

    GeoPlatform::ToolpathPreviewOption futureSeam = reachedSeam;
    futureSeam.afterSegment = 5;
    if (GeoPlatform::ToolpathPreviewUtils::isEventVisibleAtSharedStep(preview, futureSeam)) {
        std::cerr << "future seam became visible before its layer reached that Step\n";
        return 4;
    }

    GeoPlatform::ToolpathPreviewOption hiddenLayerSeam = reachedSeam;
    hiddenLayerSeam.layerId = 2;
    if (GeoPlatform::ToolpathPreviewUtils::isEventVisibleAtSharedStep(preview, hiddenLayerSeam)) {
        std::cerr << "seam from a hidden layer should not be visible\n";
        return 5;
    }

    preview.setCurrentStep(2);
    const auto thirdStepSpans =
        GeoPlatform::ToolpathPreviewUtils::computeVisibleSegmentSpans(preview);
    if (thirdStepSpans.size() != 2 ||
        thirdStepSpans[0].begin != 0 || thirdStepSpans[0].end != 3 ||
        thirdStepSpans[1].begin != 3 || thirdStepSpans[1].end != 6) {
        std::cerr << "shared Step did not cap each visible layer independently\n";
        return 6;
    }

    preview.setCurrentStep(-1);
    const auto fullSpans =
        GeoPlatform::ToolpathPreviewUtils::computeVisibleSegmentSpans(preview);
    if (fullSpans.size() != 2 || fullSpans[0].end != 3 || fullSpans[1].end != 8) {
        std::cerr << "uncapped state did not restore every visible layer\n";
        return 7;
    }

    preview.setShowLayerRangeStart(1);
    preview.setShowLayerRangeEnd(1);
    preview.setCurrentStep(0);
    const auto selectedLayerSpan =
        GeoPlatform::ToolpathPreviewUtils::computeVisibleSegmentSpans(preview);
    if (selectedLayerSpan.size() != 1 ||
        selectedLayerSpan[0].begin != 3 || selectedLayerSpan[0].end != 4) {
        std::cerr << "single selected layer did not retain shared-Step semantics\n";
        return 8;
    }

    return 0;
}
