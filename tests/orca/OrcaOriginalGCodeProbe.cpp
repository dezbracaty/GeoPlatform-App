// Native adapter for the exact Orca library first imported by GPlatform.
// This file is compiled in an isolated build against that checkout, never the
// current SDK. It does not replace or modify any slicing implementation.
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Utils.hpp"
#include <nlohmann/json.hpp>
#include <tbb/global_control.h>
#include <tbb/task_arena.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include "OrcaNativeScene.hpp"

#ifndef ORCA_ORIGINAL_COMMIT
#error "ORCA_ORIGINAL_COMMIT must identify the exact independently built source"
#endif

namespace {
using Json = nlohmann::json;
namespace regression_fs = std::filesystem;

Json snapshot(const Slic3r::DynamicPrintConfig& config)
{
    Json result = Json::object();
    for (const auto& key : config.keys()) result[key] = config.option(key)->serialize();
    return result;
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

int runProbe(int argc, char** argv)
{
    std::string requestPath, resultPath;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--request" && i + 1 < argc) requestPath = argv[++i];
        else if (arg == "--output" && i + 1 < argc) resultPath = argv[++i];
        else { std::cerr << "usage: OrcaOriginalGCodeProbe --request request.json --output result.json\n"; return 2; }
    }
    if (requestPath.empty() || resultPath.empty()) return 2;
    Json result{{"success", false}, {"libraryVersion", ORCA_ORIGINAL_COMMIT},
                {"loadedLibrary", regression_fs::canonical(argv[0]).string()}, {"diagnostics", Json::array()},
                {"executionContract", {{"tbbMaxAllowedParallelism", 1}}}};
    try {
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
        Slic3r::StringObjectException warning;
        const auto error = print.validate(&warning);
        if (!warning.string.empty()) result["diagnostics"].push_back({{"code", "validation"}, {"message", warning.string}, {"warning", true}});
        if (!error.string.empty()) throw std::runtime_error("print validation failed: " + error.string);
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
