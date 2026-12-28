// Native candidate adapter for the pinned current Orca library.
// Its native Print flow and scheduling match the immutable original adapter;
// every candidate configuration field remains visible and strictly replayed.
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Fill/FillConcentricInternal.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include <nlohmann/json.hpp>
#include <tbb/global_control.h>
#include <tbb/task_arena.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>
#include <cmath>
#include <cstdio>
#include "OrcaNativeScene.hpp"

#ifndef ORCA_CANDIDATE_COMMIT
#error "ORCA_CANDIDATE_COMMIT must identify the exact independently built source"
#endif

namespace {
using Json = nlohmann::json;
namespace regression_fs = std::filesystem;

template<class Print>
auto validatePrint(Print& print, std::vector<Slic3r::StringObjectException>& warnings, int)
    -> decltype(print.validate(&warnings))
{
    return print.validate(&warnings);
}

template<class Print>
Slic3r::StringObjectException validatePrint(Print& print, std::vector<Slic3r::StringObjectException>& warnings, long)
{
    Slic3r::StringObjectException warning;
    auto error = print.validate(&warning);
    if (!warning.string.empty()) warnings.push_back(std::move(warning));
    return error;
}

Json snapshot(const Slic3r::DynamicPrintConfig& config)
{
    Json result = Json::object();
    for (const auto& key : config.keys()) result[key] = config.option(key)->serialize();
    return result;
}

Json polygons(const Slic3r::Polygons& values)
{
    Json result = Json::array();
    for (const auto& polygon : values) {
        Json points = Json::array();
        for (const auto& point : polygon.points) points.push_back({point.x(), point.y()});
        result.push_back(std::move(points));
    }
    return result;
}

Json supportTrimAudit(const Slic3r::PrintObject& object)
{
    const auto& options = object.support_trim_audit_options();
    const auto& audit = object.support_trim_audit();
    Json calls = Json::array();
    Json instanceShifts = Json::array();
    for (const auto& instance : object.instances())
        instanceShifts.push_back({instance.shift.x(), instance.shift.y()});
    const auto optionalIndex = [](std::size_t value) -> Json {
        return value == std::numeric_limits<std::size_t>::max() ? Json(nullptr) : Json(value);
    };
    for (const auto& call : audit.calls) {
        Json layers = Json::array();
        for (const auto& layer : call.layers) {
            Json decisions = Json::array();
            for (const auto& decision : layer.decisions)
                decisions.push_back({{"objectLayerIndex", decision.object_layer_index},
                    {"objectLayerId", decision.object_layer_id},
                    {"objectPolygonIndex", optionalIndex(decision.object_polygon_index)},
                    {"objectRegionIndex", optionalIndex(decision.object_region_index)},
                    {"objectPrintZ", decision.object_print_z}, {"objectBottomZ", decision.object_bottom_z},
                    {"objectHeight", decision.object_height}, {"bridgingHeight", decision.bridging_height},
                    {"bridgingPass", decision.bridging_pass},
                    {"bridgingPerimeterPass", decision.bridging_perimeter_pass}, {"isOverlap", decision.is_overlap},
                    {"sharptailChecked", decision.sharptail_checked}, {"isSharptail", decision.is_sharptail},
                    {"offsetKind", decision.bridging_perimeter_pass ? "perimeter-extra-gap" : "polygon-offset"},
                    {"offsetArgumentScaled", decision.offset_argument_scaled}});
            layers.push_back({{"supportInputIndex", layer.support_input_index},
                {"nonemptyIndex", layer.nonempty_index}, {"layerType", layer.layer_type},
                {"printZ", layer.print_z}, {"bottomZ", layer.bottom_z},
                {"bottomPrintZ", layer.bottom_print_z}, {"height", layer.height}, {"bridging", layer.bridging},
                {"decisionsSeen", layer.decisions_seen}, {"truncated", layer.truncated},
                {"beforeComplete", layer.before_complete}, {"trimmingComplete", layer.trimming_complete},
                {"afterComplete", layer.after_complete}, {"polygonPointsCopied", layer.polygon_points_copied},
                {"supportBefore", polygons(layer.support_before)},
                {"trimmingPolygons", polygons(layer.trimming_polygons)},
                {"supportAfter", polygons(layer.support_after)}, {"decisions", std::move(decisions)}});
        }
        calls.push_back({{"callIndex", call.call_index}, {"inputLayerCount", call.input_layer_count},
            {"nonemptyLayerCount", call.nonempty_layer_count}, {"selectedLayerCount", call.selected_layer_count},
            {"gapExtraAbove", call.gap_extra_above}, {"gapExtraBelow", call.gap_extra_below},
            {"gapXYScaled", call.gap_xy_scaled}, {"noOverlapOffsetScaled", call.no_overlap_offset_scaled},
            {"sharpTailOffsetScaled", call.sharp_tail_offset_scaled}, {"truncated", call.truncated},
            {"layers", std::move(layers)}});
    }
    return {{"schemaVersion", 1}, {"enabled", options.enabled},
        {"selection", {{"maxSupportPrintZ", options.max_support_print_z}, {"maxCalls", options.max_calls},
            {"maxLayers", options.max_layers}, {"maxDecisionsPerLayer", options.max_decisions_per_layer},
            {"maxPolygonPointsPerLayer", options.max_polygon_points_per_layer}}},
        {"polygonCoordinateUnits", "scaled-integer"}, {"polygonCoordinateFrame", "object-local-slice"},
        {"coordinateMmPerUnit", SCALING_FACTOR},
        {"centerOffsetScaled", {object.center_offset().x(), object.center_offset().y()}},
        {"instanceShiftsScaled", std::move(instanceShifts)}, {"zUnits", "mm"},
        {"callsSeen", audit.calls_seen}, {"layersRecorded", audit.layers_recorded},
        {"truncated", audit.truncated}, {"calls", std::move(calls)}};
}

Json expolygon(const Slic3r::ExPolygon& value)
{
    return {{"contour", polygons({value.contour}).front()}, {"holes", polygons(value.holes)}};
}

Json computeSolidFillGeometryMetrics(const Slic3r::SolidFillAuditJob& job)
{
    const auto incomplete = [](const char* reason) -> Json {
        return {{"status", "incomplete"}, {"reason", reason}, {"metrics", nullptr}};
    };
    if (job.truncated || job.unsupported || !job.counts_complete || !job.surface_complete ||
        !job.no_overlap_complete || !job.paths_complete)
        return incomplete("Incomplete or unsupported fill snapshot");
    if (job.symmetric_y)
        return incomplete("Symmetric fill requires additional coordinate interpretation");
    if (!job.surface.is_valid())
        return incomplete("Surface domain fails the core ExPolygon validity check");
    for (const auto& domain : job.no_overlap)
        if (!domain.is_valid())
            return incomplete("No-overlap domain fails the core ExPolygon validity check");
    for (const auto& path : job.paths) {
        if (!path.complete || path.unsupported)
            return incomplete("Incomplete or unsupported path snapshot");
        if (!path.no_extrusion && (path.points.size() < 2 ||
            !std::isfinite(path.width) || path.width <= 0 ||
            !std::isfinite(path.height) || path.height <= 0 ||
            !std::isfinite(path.mm3_per_mm) || path.mm3_per_mm < 0))
            return incomplete("Invalid depositing path geometry or flow");
    }
    const auto areaMm2 = [](const Slic3r::ExPolygons& values) {
        return std::abs(Slic3r::area(values)) * SCALING_FACTOR * SCALING_FACTOR;
    };
    Slic3r::Polygons widthFootprints, spacingFootprints;
    double widthAreaSum = 0., spacingAreaSum = 0., lengthMm = 0., volumeMm3 = 0.;
    Json volumeByRole = Json::object();
    std::size_t skippedNoExtrusion = 0, zeroLengthPaths = 0, depositingPaths = 0, derivedPoints = 0;
    // Bound stored raw offset results; this is not a bound on the intermediate
    // intersection complexity of the following union/difference operations.
    constexpr std::size_t maxRawFootprintPoints = 262144;
    for (const auto& observed : job.paths) {
        if (observed.no_extrusion) {
            ++skippedNoExtrusion;
            continue;
        }
        // Reconstruct a private snapshot, never modify the actual filler output.
        Slic3r::ExtrusionPath path(observed.role, observed.mm3_per_mm,
                                  static_cast<float>(observed.width), static_cast<float>(observed.height));
        path.polyline = Slic3r::Polyline3(observed.points);
        const double length = Slic3r::unscale<double>(path.length());
        if (!std::isfinite(length) || !std::isfinite(length * observed.mm3_per_mm))
            return incomplete("Nonfinite path length or geometric volume");
        if (length == 0.) {
            ++zeroLengthPaths;
            continue;
        }
        ++depositingPaths;
        lengthMm += length;
        volumeMm3 += length * observed.mm3_per_mm;
        const auto role = std::to_string(static_cast<int>(observed.role));
        volumeByRole[role] = volumeByRole.value(role, 0.) + length * observed.mm3_per_mm;
        Slic3r::Polygons width, spacing;
        path.polygons_covered_by_width(width, 0.f);
        path.polygons_covered_by_spacing(spacing, 0.f);
        for (const auto* footprint : {&width, &spacing})
            for (const auto& polygon : *footprint) {
                if (polygon.points.size() > maxRawFootprintPoints-derivedPoints)
                    return incomplete("Raw footprint point budget exceeded (262144 per fill call)");
                derivedPoints += polygon.points.size();
            }
        widthAreaSum += areaMm2(Slic3r::union_ex(width));
        spacingAreaSum += areaMm2(Slic3r::union_ex(spacing));
        Slic3r::polygons_append(widthFootprints, std::move(width));
        Slic3r::polygons_append(spacingFootprints, std::move(spacing));
    }
    if (!std::isfinite(lengthMm) || !std::isfinite(volumeMm3))
        return incomplete("Nonfinite aggregate length or geometric volume");
    const auto widthUnion = Slic3r::union_ex(widthFootprints);
    const auto spacingUnion = Slic3r::union_ex(spacingFootprints);
    const Slic3r::ExPolygons surface{job.surface};
    return {{"status", "complete"}, {"scope", "per-fill-call-raw-domains"},
        {"geometryModel", "library-XY-width-and-spacing-footprints"},
        {"volumeBasis", "stored-path-flow-not-final-Gcode-E"},
        {"crossJobOverlapChecked", false},
        {"multiplicityIncludesNormalAdjacentPathOverlap", true},
        {"metrics", {{"pathLengthMm", lengthMm}, {"geometricVolumeMm3", volumeMm3},
            {"geometricVolumeByRoleMm3", std::move(volumeByRole)}, {"depositingPaths", depositingPaths},
            {"noExtrusionPathsSkipped", skippedNoExtrusion}, {"zeroLengthPathsSkipped", zeroLengthPaths},
            {"rawFootprintPoints", derivedPoints}, {"maxRawFootprintPoints", maxRawFootprintPoints},
            {"widthSumPathUnionAreaMm2", widthAreaSum}, {"spacingSumPathUnionAreaMm2", spacingAreaSum},
            {"widthUnionAreaMm2", areaMm2(widthUnion)}, {"spacingUnionAreaMm2", areaMm2(spacingUnion)},
            {"widthMultiplicityExcessMm2", widthAreaSum-areaMm2(widthUnion)},
            {"spacingMultiplicityExcessMm2", spacingAreaSum-areaMm2(spacingUnion)},
            {"widthOutsideSurfaceMm2", areaMm2(Slic3r::diff_ex(widthUnion, surface))},
            {"spacingOutsideSurfaceMm2", areaMm2(Slic3r::diff_ex(spacingUnion, surface))},
            {"widthOutsideNoOverlapMm2", areaMm2(Slic3r::diff_ex(widthUnion, job.no_overlap))},
            {"spacingOutsideNoOverlapMm2", areaMm2(Slic3r::diff_ex(spacingUnion, job.no_overlap))}}}};
}

Json solidFillGeometryMetrics(const Slic3r::SolidFillAuditJob& job)
{
    try {
        return computeSolidFillGeometryMetrics(job);
    } catch (const std::exception& error) {
        // An analysis error must not rewrite successful slicing as a slicer
        // failure; this diagnostic remains explicitly unusable for acceptance.
        return {{"status", "error"}, {"reason", error.what()}, {"metrics", nullptr}};
    }
}

Json solidFillAudit(const Slic3r::PrintObject& object)
{
    Json layers = Json::array();
    Json instanceShifts = Json::array();
    bool truncated = false, unsupported = false, countsComplete = true;
    std::size_t layersNotProcessed = 0;
    for (const auto& instance : object.instances())
        instanceShifts.push_back({instance.shift.x(), instance.shift.y()});
    for (const auto* layer : object.layers()) {
        const auto& audit = layer->solid_fill_audit;
        truncated = truncated || audit.truncated;
        unsupported = unsupported || audit.unsupported;
        countsComplete = countsComplete && audit.counts_complete;
        if (!audit.enabled) ++layersNotProcessed;
        Json jobs = Json::array();
        for (const auto& job : audit.jobs) {
            Json paths = Json::array(), noOverlap = Json::array();
            for (const auto& domain : job.no_overlap) noOverlap.push_back(expolygon(domain));
            for (const auto& path : job.paths) {
                Json points = Json::array();
                for (const auto& point : path.points) points.push_back({point.x(), point.y(), point.z()});
                paths.push_back({{"entityPath", path.entity_path}, {"entityType", path.entity_type},
                    {"role", static_cast<int>(path.role)}, {"width", path.width}, {"height", path.height},
                    {"mm3PerMm", path.mm3_per_mm}, {"noExtrusion", path.no_extrusion},
                    {"complete", path.complete}, {"unsupported", path.unsupported},
                    {"unsupportedReason", path.unsupported_reason}, {"points", std::move(points)}});
            }
            jobs.push_back({{"jobIndex", job.job_index}, {"regionId", job.region_id}, {"regionIds", job.region_ids},
                {"surfaceType", static_cast<int>(job.surface_type)}, {"pattern", job.pattern},
                {"extrusionRole", static_cast<int>(job.extrusion_role)},
                {"sourceExtruderIdRaw", job.source_extruder_id},
                {"surfaceThickness", job.surface_thickness}, {"surfaceThicknessLayers", job.surface_thickness_layers},
                {"surfaceBridgeAngle", job.surface_bridge_angle},
                {"flow", {{"width", job.flow.width()}, {"height", job.flow.height()},
                    {"spacing", job.flow.spacing()}, {"mm3PerMm", job.flow.mm3_per_mm()},
                    {"nozzleDiameter", job.flow.nozzle_diameter()}, {"bridge", job.flow.bridge()}}},
                {"density", job.density}, {"overlap", job.overlap}, {"noExtrusionOverlap", job.no_extrusion_overlap},
                {"spacingBefore", job.spacing_before}, {"spacingAfter", job.spacing_after},
                {"symmetricY", job.symmetric_y}, {"symmetricYAxisScaled", job.symmetric_y_axis_scaled},
                {"destinationBegin", job.destination_begin}, {"destinationEnd", job.destination_end},
                {"pathsSeen", job.paths_seen}, {"countsComplete", job.counts_complete},
                {"surfaceComplete", job.surface_complete}, {"noOverlapComplete", job.no_overlap_complete},
                {"pathsComplete", job.paths_complete}, {"truncated", job.truncated}, {"unsupported", job.unsupported},
                {"geometryDiagnostics", solidFillGeometryMetrics(job)},
                {"surface", expolygon(job.surface)}, {"noOverlap", std::move(noOverlap)}, {"paths", std::move(paths)}});
        }
        layers.push_back({{"layerId", layer->id()}, {"printZ", layer->print_z}, {"height", layer->height},
            {"enabled", audit.enabled}, {"truncated", audit.truncated}, {"unsupported", audit.unsupported},
            {"countsComplete", audit.counts_complete}, {"jobsSeen", audit.jobs_seen},
            {"entitiesSeen", audit.entities_seen}, {"pathsSeen", audit.paths_seen},
            {"pathsRecorded", audit.paths_recorded}, {"pointsSeen", audit.points_seen},
            {"pointsCopied", audit.points_copied}, {"unsupportedEntitiesSeen", audit.unsupported_entities_seen},
            {"jobs", std::move(jobs)}});
    }
    return {{"schemaVersion", 1}, {"enabled", object.solid_fill_audit_enabled()},
        {"truncated", truncated}, {"unsupported", unsupported}, {"countsComplete", countsComplete},
        {"layersNotProcessed", layersNotProcessed},
        {"stage", "post-fill-pre-simplification"}, {"selection", "stInternalSolid-or-erSolidInfill"},
        {"completenessScope", "snapshot-geometry-and-flow-not-final-toolpath-order"},
        {"orderingSemanticsCaptured", false},
        {"sourceExtruderIdConvention", "config-1-based-positive-0-requires-default-resolution"},
        {"limitsPerLayer", {{"jobs", Slic3r::SolidFillAudit::max_jobs},
            {"paths", Slic3r::SolidFillAudit::max_paths}, {"points", Slic3r::SolidFillAudit::max_points},
            {"entityDepth", Slic3r::SolidFillAudit::max_entity_depth}}},
        {"polygonCoordinateFrame", "object-local-slice"}, {"polygonCoordinateUnits", "scaled-integer"},
        {"pathCoordinateFrame", "raw-Polyline3-object-local"}, {"pathCoordinateUnits", "raw-core-Polyline3"},
        {"coordinateMmPerUnit", SCALING_FACTOR},
        {"centerOffsetScaled", {object.center_offset().x(), object.center_offset().y()}},
        {"instanceShiftsScaled", std::move(instanceShifts)}, {"layers", std::move(layers)}};
}

void applyConfig(Slic3r::DynamicPrintConfig& config, const Json& values)
{
    if (!values.is_object()) throw std::runtime_error("configuration must be an object of serialized strings");
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!it.value().is_string()) throw std::runtime_error("configuration value is not a string: " + it.key());
        if (config.def()->get(it.key()) == nullptr) throw std::runtime_error("unknown configuration key: " + it.key());
        config.set_deserialize_strict(it.key(), it.value().get<std::string>());
    }
}

Slic3r::Vec2d bedCenter(const Slic3r::DynamicPrintConfig& config)
{
    const auto* area = config.opt<Slic3r::ConfigOptionPoints>("printable_area");
    if (!area || area->values.empty()) throw std::runtime_error("printable_area must be explicit");
    Slic3r::Vec2d minimum = area->values.front(), maximum = minimum;
    for (const auto& point : area->values) { minimum = minimum.cwiseMin(point); maximum = maximum.cwiseMax(point); }
    return (minimum + maximum) * 0.5;
}

std::string requiredPath(const Json& object, const char* key)
{
    if (!object.contains(key) || !object.at(key).is_string() || object.at(key).get<std::string>().empty())
        throw std::runtime_error(std::string("missing path: ") + key);
    return regression_fs::absolute(object.at(key).get<std::string>()).lexically_normal().string();
}
}


int runMicroFillCoverageChecks()
{
    using namespace Slic3r;
    constexpr size_t expected_cases = 24;
    size_t cases = 0, failures = 0;
    const auto make = [](bool oriented = false, ExtrusionRole role = erSolidInfill) -> ExtrusionPath * {
        auto *path = oriented ? static_cast<ExtrusionPath *>(new ExtrusionPathOriented(role, 0.07, 0.4f, 0.2f)) :
                                new ExtrusionPath(role, 0.07, 0.4f, 0.2f);
        path->polyline.points = {Point3(-30000, 0, 0), Point3(30000, 0, 0)};
        return path;
    };
    const auto expect = [&](const char *name, bool passed) {
        ++cases;
        if (!passed) {
            ++failures;
            std::fprintf(stderr, "FAIL micro-fill %s\n", name);
            std::fflush(stderr);
        }
    };
    const char *names[] = {"complete-coverage", "partial-new-coverage", "no-neighbor", "different-tool", "unknown-neighbor-tool",
        "unknown-candidate-tool", "neighbor-height-insufficient", "candidate-height-different", "oriented-candidate",
        "z-contoured-candidate", "no-extrusion-candidate", "non-solid-candidate", "long-path", "arc-candidate",
        "oriented-neighbor", "no-extrusion-neighbor", "z-contoured-neighbor", "arc-neighbor", "zero-flow-candidate", "zero-flow-neighbor"};
    for (size_t variant = 0; variant < sizeof(names) / sizeof(names[0]); ++variant) {
        ExtrusionEntityCollection output, owned_neighbors;
        auto *candidate = make(variant == 8, variant == 11 ? erInternalInfill : erSolidInfill);
        auto *neighbor = make(variant == 14);
        neighbor->polyline.points = {Point3(-1000000, 0, 0), Point3(1000000, 0, 0)};
        output.entities.push_back(candidate); owned_neighbors.entities.push_back(neighbor);
        unsigned int tool = variant == 5 ? 0 : 1;
        unsigned int neighbor_tool = variant == 3 ? 2 : variant == 4 ? 0 : 1;
        if (variant == 1) neighbor->polyline.points.back().x() = 0;
        if (variant == 6) neighbor->height = 0.1f;
        if (variant == 7) candidate->height = 0.3f;
        if (variant == 9) candidate->z_contoured = true;
        if (variant == 10) candidate->set_force_no_extrusion(true);
        if (variant == 12) candidate->polyline.points = {Point3(-300000, 0, 0), Point3(300000, 0, 0)};
        if (variant == 13) candidate->polyline.fitting_result.resize(1);
        if (variant == 15) neighbor->set_force_no_extrusion(true);
        if (variant == 16) neighbor->z_contoured = true;
        if (variant == 17) neighbor->polyline.fitting_result.resize(1);
        if (variant == 18) candidate->mm3_per_mm = 0.;
        if (variant == 19) neighbor->mm3_per_mm = 0.;
        std::vector<std::pair<const ExtrusionPath *, unsigned int>> neighbors;
        if (variant != 2) neighbors.emplace_back(neighbor, neighbor_tool);
        const size_t removed = MicroFillDetail::filter_redundant_paths(output.entities, 0, neighbors, tool, 0.2f, 200000.);
        const bool should_remove = variant == 0;
        expect(names[variant], removed == size_t(should_remove) && output.entities.size() == size_t(!should_remove));
    }
    {
        ExtrusionEntityCollection output;
        output.entities = {make(), make()};
        const size_t removed = MicroFillDetail::filter_redundant_paths(output.entities, 0, {}, 1, 0.2f, 200000.);
        expect("sequential-identical-candidates-do-not-both-disappear", removed == 1 && output.entities.size() == 1);
    }
    {
        ExtrusionEntityCollection output, owned_neighbors;
        auto *group = new ExtrusionEntityCollection(); group->entities.push_back(make()); output.entities.push_back(group);
        auto *neighbor = make(); neighbor->polyline.points = {Point3(-1000000, 0, 0), Point3(1000000, 0, 0)};
        owned_neighbors.entities.push_back(neighbor);
        const size_t removed = MicroFillDetail::filter_redundant_paths(output.entities, 0, {{neighbor, 1}}, 1, 0.2f, 200000.);
        expect("empty-nested-collection-is-cleaned", removed == 1 && output.entities.empty());
    }
    {
        ExtrusionEntityCollection output;
        auto *prior = make(); prior->polyline.points = {Point3(-1000000, 0, 0), Point3(1000000, 0, 0)};
        output.entities = {prior, make()};
        const size_t removed = MicroFillDetail::filter_redundant_paths(output.entities, 1, {{prior, 1}}, 1, 0.2f, 200000.);
        expect("destination-prefix-is-protected", removed == 1 && output.entities.size() == 1 && output.entities.front() == prior);
    }
    {
        ExtrusionEntityCollection output, owned_neighbors;
        auto *loop = new ExtrusionLoop();
        auto *piece = make(); loop->paths.push_back(*piece); delete piece;
        output.entities.push_back(loop);
        auto *neighbor = make(); neighbor->polyline.points = {Point3(-1000000, 0, 0), Point3(1000000, 0, 0)};
        owned_neighbors.entities.push_back(neighbor);
        const size_t removed = MicroFillDetail::filter_redundant_paths(output.entities, 0, {{neighbor, 1}}, 1, 0.2f, 200000.);
        expect("structured-loop-is-not-dismantled", removed == 0 && output.entities.size() == 1);
    }
    if (cases != expected_cases) { ++failures; std::fprintf(stderr, "FAIL unexpected micro-fill self-check count\n"); }
    const int written = std::printf("OrcaMicroFillCoverageCheck: %zu cases, %zu failures\n", cases, failures);
    const int flushed = std::fflush(stdout);
    if (written < 0 || flushed != 0 || std::ferror(stdout)) return 1;
    return failures == 0 ? 0 : 1;
}

int runProbe(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--check-micro-fill-coverage") return runMicroFillCoverageChecks();
    std::string requestPath, resultPath;
    bool describe = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--describe") describe = true;
        else if (arg == "--request" && i + 1 < argc) requestPath = argv[++i];
        else if (arg == "--output" && i + 1 < argc) resultPath = argv[++i];
        else { std::cerr << "usage: OrcaCandidateGCodeProbe --request request.json --output result.json\n"; return 2; }
    }
    if ((!describe && requestPath.empty()) || resultPath.empty() || (describe && !requestPath.empty())) return 2;
    Json result{{"success", false}, {"libraryVersion", ORCA_CANDIDATE_COMMIT},
                {"loadedLibrary", regression_fs::canonical(argv[0]).string()}, {"diagnostics", Json::array()},
                {"executionContract", {{"tbbMaxAllowedParallelism", 1}}}};
    try {
        if (describe) {
            Slic3r::DynamicPrintConfig defaults;
            defaults.apply(Slic3r::FullPrintConfig::defaults());
            result["effectiveConfig"] = snapshot(defaults);
            result["success"] = true;
            std::ofstream output(resultPath);
            if (!output) throw std::runtime_error("cannot write defaults result");
            output << result.dump(2) << '\n';
            return 0;
        }
        std::ifstream input(requestPath);
        if (!input) throw std::runtime_error("cannot read request");
        const Json request = Json::parse(input);
        std::cerr << "stage: configuration\n";
        Slic3r::DynamicPrintConfig config;
        config.apply(Slic3r::FullPrintConfig::defaults());
        if (request.contains("effectiveConfig")) {
            const auto& frozen = request.at("effectiveConfig");
            if (frozen.empty()) throw std::runtime_error("empty frozen configuration");
            applyConfig(config, frozen);
            if (snapshot(config) != frozen) throw std::runtime_error("configuration replay did not reproduce complete frozen snapshot");
        } else applyConfig(config, request.value("overrides", Json::object()));
        result["effectiveConfig"] = snapshot(config);

        const auto resource = requiredPath(request, "resourceDirectory");
        if (!regression_fs::is_directory(resource)) throw std::runtime_error("resource directory does not exist");
        Slic3r::set_resources_dir(resource);
        const auto output = requiredPath(request, "outputGcode");
        regression_fs::create_directories(regression_fs::path(output).parent_path());
        Slic3r::set_data_dir(regression_fs::path(output).parent_path().string());
        std::cerr << "stage: model\n";
        Slic3r::Model model;
        if (!request.contains("objects") || !request.at("objects").is_array() || request.at("objects").empty())
            throw std::runtime_error("objects must be a nonempty array");
        const bool extendedScene = std::any_of(request.at("objects").begin(), request.at("objects").end(), OrcaNativeScene::hasExtensions);
        std::vector<std::size_t> inputIndices;
        std::size_t inputIndex = 0;
        for (const auto& object : request.at("objects")) {
            if (object.contains("transform")) {
                const auto& matrix = object.at("transform");
                if (!matrix.is_array() || matrix.size() != 16) throw std::runtime_error("transform must have 16 row-major values");
                for (int i = 0; i != 16; ++i)
                    if (!matrix[i].is_number() || matrix[i].get<double>() != (i % 5 == 0 ? 1. : 0.))
                        throw std::runtime_error("file-based SDK/native comparison supports identity transforms only");
            }
            const auto path = requiredPath(object, "model");
            if (!regression_fs::is_regular_file(path)) throw std::runtime_error("model does not exist: " + path);
            const auto source = Slic3r::Model::read_from_file(path);
            if (OrcaNativeScene::hasExtensions(object) && source.objects.size() != 1)
                throw std::runtime_error("advanced object input requires exactly one loaded native object");
            for (const auto* item : source.objects) {
                auto* added = model.add_object(*item);
                if (extendedScene) inputIndices.push_back(inputIndex);
                if (OrcaNativeScene::hasExtensions(object))
                    OrcaNativeScene::applyObjectInput(*added, object, request.value("centerOnBuildPlate", true));
            }
            ++inputIndex;
        }
        if (model.objects.empty()) throw std::runtime_error("loaded models contain no printable objects");
        if (request.value("centerOnBuildPlate", true)) model.center_instances_around_point(bedCenter(config));
        std::cerr << "stage: print\n";
        Slic3r::Print print;
        // Match the current SDK's explicit, single-plate request origin.
        print.set_plate_origin(Slic3r::Vec3d::Zero());
        const auto* printer = config.opt<Slic3r::ConfigOptionString>("printer_model");
        print.is_BBL_printer() = printer && printer->value.rfind("Bambu Lab", 0) == 0;
        std::cerr << "stage: apply\n";
        print.apply(model, config);
        bool hasLayerProfile = false;
        if (extendedScene) for (std::size_t i = 0; i < model.objects.size(); ++i) {
            const auto& input = request.at("objects").at(inputIndices.at(i));
            if (input.contains("layerHeight")) {
                OrcaNativeScene::applyLayerHeight(*model.objects[i], input.at("layerHeight"), config, print);
                hasLayerProfile = true;
            }
        }
        if (hasLayerProfile) print.apply(model, config);
        std::vector<Slic3r::StringObjectException> warnings;
        const auto error = validatePrint(print, warnings, 0);
        for (const auto& warning : warnings)
            if (!warning.string.empty()) result["diagnostics"].push_back({{"code", "validation"}, {"message", warning.string}, {"warning", true}});
        if (!error.string.empty()) throw std::runtime_error("print validation failed: " + error.string);
        // Internal diagnostics are disabled in the library by default. The
        // candidate adapter records the first support layers at their actual
        // clipping point; explicit budgets/completeness prevent partial traces
        // from being mistaken for a full geometry audit.
        Slic3r::SupportTrimAuditOptions trimAuditOptions;
        trimAuditOptions.enabled = true;
        // Keep the selection cutoff away from the nominal 0.8 mm layer plane.
        trimAuditOptions.max_support_print_z = 0.81;
        for (auto* object : print.objects()) {
            object->set_support_trim_audit_options(trimAuditOptions);
            object->set_solid_fill_audit_enabled(true);
        }
        std::cerr << "stage: process\n";
        print.process();
        std::cerr << "stage: export\n";
        Slic3r::GCodeProcessorResult processed;
        const auto exported = print.export_gcode(output, &processed);
        if (exported.empty() || !regression_fs::is_regular_file(exported)) throw std::runtime_error("G-code export did not create output");
        std::size_t layers = 0;
        for (const auto* object : print.objects()) layers = std::max(layers, object->layers().size());
        result["summary"] = {{"layerCount", layers}, {"filamentUsedMm", print.print_statistics().total_used_filament}};
        result["sceneAudit"] = OrcaNativeScene::audit(model, print, request.at("objects"), inputIndices);
        std::cerr << "stage: audits\n";
        // Diagnostic metadata only, collected after export. Keep full floating
        // precision for support/object layer-boundary investigations.
        result["supportLayerAudit"] = Json::array();
        result["supportTrimAudit"] = Json::array();
        result["solidFillAudit"] = Json::array();
        std::size_t objectIndex = 0;
        for (const auto* object : print.objects()) {
            Json supportLayers = Json::array();
            for (const auto* layer : object->support_layers())
                supportLayers.push_back({{"id", layer->id()}, {"printZ", layer->print_z},
                    {"bottomZ", layer->bottom_z()}, {"height", layer->height}});
            result["supportLayerAudit"].push_back({{"printObjectIndex", objectIndex},
                {"layers", std::move(supportLayers)}});
            result["supportTrimAudit"].push_back({{"printObjectIndex", objectIndex},
                {"audit", supportTrimAudit(*object)}});
            result["solidFillAudit"].push_back({{"printObjectIndex", objectIndex++},
                {"audit", solidFillAudit(*object)}});
        }
        result["outputGcode"] = exported;
        result["success"] = true;
    } catch (const std::exception& error) { result["error"] = error.what(); }
    std::ofstream output(resultPath);
    if (!output) { std::cerr << "cannot write result\n"; return 2; }
    output << result.dump(2) << '\n';
    return result.at("success").get<bool>() ? 0 : 1;
}

int main(int argc, char** argv)
{
    // Both are needed: the original thread-pool initializer queries the arena
    // concurrency before constructing an all-worker barrier. A global limit
    // alone would leave that query at the hardware count and deadlock.
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, 1);
    tbb::task_arena arena(1);
    return arena.execute([&] { return runProbe(argc, argv); });
}
