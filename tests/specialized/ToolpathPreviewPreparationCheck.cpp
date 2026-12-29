#include <ToolpathPreviewPreparation.hpp>
#include <LibSlicerToolpathAdapter.hpp>
#include <libslicer/api/Library.hpp>
#include <QFile>
#include <iostream>
#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace GeoPlatform;
namespace {
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void write(const QString& path, const QByteArray& code) {
    QFile file(path); require(file.open(QIODevice::WriteOnly), "open fixture");
    require(file.write(code) == code.size(), "write fixture");
}
double length(const ToolpathPreviewData& data, const std::vector<ToolpathSegmentRange>& ranges) {
    double result = 0;
    for (auto range : ranges) for (auto i = range.begin; i < range.end; ++i)
        result += std::hypot(double(data.segments[i].endMm.x)-data.segments[i].startMm.x, double(data.segments[i].endMm.y)-data.segments[i].startMm.y, double(data.segments[i].endMm.z)-data.segments[i].startMm.z);
    return result;
}
std::vector<const ToolpathPreviewOption*> cuts(const ToolpathPreviewData& data) {
    std::vector<const ToolpathPreviewOption*> result;
    for (const auto& event : data.options) if (event.kind == ToolpathEventKind::FiberCut) result.push_back(&event);
    return result;
}
PreparedToolpathPreview parse(libslicer::Library& library, const QString& path) {
    auto captured = captureToolpathSource(path);
    require(captured.source && captured.source->error.isEmpty(), "capture source");
    const auto loaded = library.load_gcode_preview({captured.source->file->fileName().toStdString()});
    require(loaded.success && bool(loaded.preview), "load snapshot");
    auto prepared = prepareToolpathPreview(*loaded.preview, std::move(captured));
    if (!prepared.error.isEmpty()) throw std::runtime_error(prepared.error.toStdString());
    // Preparation must not alter any physical motion or SDK statistics.
    auto base = adaptLibSlicerToolpath(*loaded.preview);
    require(base.segments.size() == prepared.data.segments.size(), "preparation changed segment count");
    require(base.stats.totalTimeS == prepared.data.stats.totalTimeS, "preparation changed time");
    for (std::size_t i = 0; i < base.segments.size(); ++i) {
        const auto& a = base.segments[i]; const auto& b = prepared.data.segments[i];
        require(a.id == b.id && a.runId == b.runId && a.sourceCommandId == b.sourceCommandId &&
            a.startMm == b.startMm && a.endMm == b.endMm && a.fiberPhase == b.fiberPhase &&
            a.deposition == b.deposition && a.feedrateMmS == b.feedrateMmS &&
            a.durationS == b.durationS && a.extrusionDeltaMm == b.extrusionDeltaMm, "preparation changed physical segment");
    }
    return prepared;
}
void checks(libslicer::Library& library, const QString& path) {
    const QByteArray prefix = "G90\nM83\nG1 Z0.2 F3000\n";
    const QByteArray begin = ";FIBER_BEGIN\tv=3\toccurrence=1\tpurpose=infill\twidth=1\theight=0.2\te_units_per_mm=1\n;FIBER_START\n";
    const QByteArray body = "G1 X10 Y0 E10 F600\n;FIBER_CUT\nG1 X11 Y0\n;FIBER_TAIL_BEGIN\nG1 X21 Y0\nG1 X21 Y13\n;FIBER_DEPLETED\n;FIBER_FINISH_BEGIN\nG1 X21 Y15\n;FIBER_FINISH\n;FIBER_END\n";
    write(path, prefix + begin + body + begin + body);
    auto result = parse(library, path);
    auto points = cuts(result.data);
    require(points.size() == 2, "duplicate occurrence merged distinct blocks");
    require(points[0]->fiberRoute != points[1]->fiberRoute, "duplicate occurrence shared route");
    require(std::abs(points[0]->positionMm.x - 10) < 1e-5, "cut anchor includes later macro motion");
    require(points[0]->fiberDisplayRole == std::uint8_t(libslicer::ToolpathExtrusionRole::ContinuousFiberInfill), "tab-separated purpose was lost");
    require(std::abs(length(result.data, points[0]->fiberRoute->tailRanges) - 23) < 1e-4, "tail includes cut macro or misses subdivisions");
    require(std::abs(length(result.data, points[0]->fiberRoute->finishRanges) - 2) < 1e-4, "finish length is not actual motion");
    for (const auto& event : result.data.options) if (event.kind == ToolpathEventKind::FiberDepleted)
        require(event.fiberRoute == points[event.sourceCommandId > points[1]->sourceCommandId ? 1 : 0]->fiberRoute, "cut/depleted route not shared");

    // No position interpreter: SDK owns relative coordinates, G92, arcs and phase parsing.
    const QByteArray relative = "G1 X10 Y0 E10 F600\nG92 X0 Y0\nG91\n;FIBER_CUT\n;FIBER_TAIL_BEGIN\nG2 X10 Y0 I5 J0\n;FIBER_DEPLETED\n;FIBER_FINISH_BEGIN\nG1 X2\n;FIBER_FINISH\n;FIBER_END\n";
    write(path, prefix + begin + relative);
    result = parse(library, path); points = cuts(result.data);
    require(points.size() == 1 && length(result.data, points[0]->fiberRoute->tailRanges) > 15, "arc/relative route was lost");
    require(std::abs(length(result.data, points[0]->fiberRoute->finishRanges) - 2) < 1e-4, "relative finish wrong");

    write(path, prefix + begin + "G1 X10 E10 F600\n;FIBER_CUT\n;FIBER_TAIL_BEGIN\n;FIBER_DEPLETED\n;FIBER_FINISH_BEGIN\n;FIBER_FINISH\n;FIBER_END\n");
    result = parse(library, path); points = cuts(result.data);
    require(points.size() == 1 && points[0]->fiberRoute->tailRanges.empty() && points[0]->fiberRoute->finishRanges.empty(), "zero routes fabricated");
    std::size_t eventCount = 0; for (const auto& event : result.data.options)
        if (event.fiberRoute) { ++eventCount; require(event.positionMm == points[0]->positionMm, "zero tail anchors differ"); }
    require(eventCount == 2, "coincident source events merged");

    // Artificial vector order/IDs prove the association uses source order and original indices.
    auto captured = captureToolpathSource(path);
    auto loaded = library.load_gcode_preview({captured.source->file->fileName().toStdString()});
    auto raw = *loaded.preview;
    require(!raw.segments.empty(), "missing synthetic base");
    for (std::size_t i = 0; i < raw.segments.size(); ++i) raw.segments[i].id = 9000 + 7*i;
    auto shuffled = prepareToolpathPreview(raw, captured);
    require(shuffled.error.isEmpty() && cuts(shuffled.data).size() == 1, "non-index IDs broke association");
    auto cancelled = prepareToolpathPreview(raw, captured, [] { return true; });
    require(cancelled.cancelled && cancelled.data.segments.empty(), "cancel published data");
    const auto snapshotName = captured.source->file->fileName();
    write(path, "changed\n"); QFile snapshot(snapshotName);
    require(snapshot.open(QIODevice::ReadOnly) && snapshot.readAll().startsWith(prefix), "snapshot followed mutable file");
    auto noSource = prepareToolpathPreview(raw, captureToolpathSource(path + ".missing"));
    require(noSource.geometryAvailable && noSource.error.isEmpty() && !noSource.sourceError.isEmpty() &&
        noSource.data.segments.size() == raw.segments.size(), "missing capture discarded base geometry");

    // Cross-layer ranges and TYPE changes use original vector indices and SDK coordinates.
    const QByteArray mixed = prefix + begin + QByteArray(body).replace("G1 X21 Y13", ";TYPE:Continuous fiber contour\nG1 X21 Y13");
    write(path, mixed);
    captured = captureToolpathSource(path);
    raw.segments.clear();
    const std::uint32_t sourceLines[] = {6,10,12,15};
    for (int i = 0; i < 4; ++i) {
        libslicer::ToolpathSegment segment;
        segment.id = 1000 + i*17; segment.run_id = 50 + i;
        segment.source_command_id = sourceLines[i]; segment.layer_index = i < 2 ? 1 : 2;
        segment.start_mm = {float(i), 0, .2f}; segment.end_mm = {float(i+1), 0, .2f};
        segment.fiber_phase = i == 0 ? libslicer::ToolpathFiberPhase::Powered :
            i < 3 ? libslicer::ToolpathFiberPhase::Tail : libslicer::ToolpathFiberPhase::Finish;
        segment.deposition = i == 0 ? libslicer::ToolpathDepositionKind::ContinuousFiberPowered :
            i < 3 ? libslicer::ToolpathDepositionKind::ContinuousFiberPassive : libslicer::ToolpathDepositionKind::None;
        raw.segments.push_back(segment);
    }
    std::swap(raw.segments[0], raw.segments[2]); // Render order deliberately differs from source order.
    auto crossLayer = prepareToolpathPreview(raw, captured);
    require(crossLayer.error.isEmpty(), "cross-layer preparation failed");
    points = cuts(crossLayer.data);
    require(points.size() == 1 && points[0]->fiberRoute->tailRanges.size() == 2, "cross-layer ranges merged");
    require(points[0]->layerId == 1 && points[0]->afterSegment == 3, "anchor used BEGIN layer or segment ID");
    require(crossLayer.data.segments[1].fiberDisplayRole != crossLayer.data.segments[0].fiberDisplayRole, "TYPE role changes lost");
    // Remove every same-block pre-cut motion: do not borrow the earlier global position.
    raw.segments.erase(raw.segments.begin()+2);
    auto noAnchor = prepareToolpathPreview(raw, captured);
    require(noAnchor.error.isEmpty() && !noAnchor.warnings.empty() && cuts(noAnchor.data).empty(), "missing anchor guessed position");
    for (const auto& segment : noAnchor.data.segments) require(segment.fiberDisplayRole == 0, "skipped block leaked display role");
    auto incomplete = captured;
    incomplete.markers.erase(std::remove_if(incomplete.markers.begin(), incomplete.markers.end(), [](const auto& marker) {
        return marker.kind == FiberSourceMarkerKind::End;
    }), incomplete.markers.end());
    auto unfinished = prepareToolpathPreview(raw, incomplete);
    require(!unfinished.warnings.empty() && cuts(unfinished.data).empty(), "unterminated block annotated");

    // A02: one malformed App annotation block cannot erase two valid neighbours.
    write(path, prefix + begin + body + begin + body + begin + body);
    auto three = captureToolpathSource(path);
    auto threeLoaded = library.load_gcode_preview({three.source->file->fileName().toStdString()});
    require(threeLoaded.success, "three SDK blocks failed");
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < three.markers.size(); ++i)
        if (three.markers[i].kind == FiberSourceMarkerKind::Begin) starts.push_back(i);
    require(starts.size() == 3, "three marker blocks missing");
    for (int failure = 0; failure < 5; ++failure) {
        auto malformed = three;
        const auto middle = starts[1], next = starts[2];
        if (failure == 0) malformed.markers[middle].supportedVersion = false;
        if (failure == 1) {
            for (auto i = middle + 1; i < next; ++i)
                if (malformed.markers[i].kind == FiberSourceMarkerKind::Cut) malformed.markers[i].line = 0;
        }
        if (failure == 2) {
            for (auto i = middle + 1; i < next; ++i) {
                auto& kind = malformed.markers[i].kind;
                if (kind == FiberSourceMarkerKind::Cut) kind = FiberSourceMarkerKind::TailBegin;
                else if (kind == FiberSourceMarkerKind::TailBegin) kind = FiberSourceMarkerKind::Cut;
            }
        }
        if (failure == 3) {
            auto nested = malformed.markers[middle]; nested.line = malformed.markers[middle+1].line;
            malformed.markers.insert(malformed.markers.begin()+middle+1, nested);
        }
        if (failure == 4) malformed.markers.erase(malformed.markers.begin()+next-1);
        auto partial = prepareToolpathPreview(*threeLoaded.preview, std::move(malformed));
        require(partial.geometryAvailable && partial.error.isEmpty() && !partial.warnings.empty(), "bad block failed base preview");
        require(cuts(partial.data).size() == 2 && partial.annotationStatus == ToolpathAnnotationStatus::Partial, "bad block erased valid neighbours");
        require(partial.data.segments.size() == threeLoaded.preview->segments.size(), "annotation recovery changed geometry");
        require(partial.data.stats.totalTimeS == adaptLibSlicerToolpath(*threeLoaded.preview).stats.totalTimeS, "annotation recovery changed statistics");
    }

    // Marker split at the 1 MiB copy boundary; CRLF, blank lines and final unterminated line.
    QByteArray large(1024*1024-8, ' '); large += "\r\n\r\n;FIBER_BEGIN v=3 purpose=contour\r\n;FIBER_CUT_suffix\r\n;FIBER_END";
    write(path, large); captured = captureToolpathSource(path);
    require(captured.source->error.isEmpty() && captured.source->lineStarts.size() == 5, "chunk/newline indexing wrong");
    require(captured.markers.size() == 2 && captured.markers[0].line == 3 && captured.markers[1].line == 5, "marker chunk/exact-name parsing wrong");
    auto cancelledSource = captureToolpathSource(path, [] { return true; });
    require(!cancelledSource.source->error.isEmpty() && cancelledSource.markers.empty(), "cancel capture retained markers");
    std::cout << "App preparation fixtures passed\n";
}
}
void checkToolpathPreviewPreparation(const QString& path) {
    libslicer::LibraryOptions options;
    options.resource_directory = PREPARATION_RESOURCE_ROOT;
    options.vendors = {"Flashforge"};
    auto library = libslicer::Library::open(options);
    require(bool(library), "open library");
    checks(*library, path);
}
