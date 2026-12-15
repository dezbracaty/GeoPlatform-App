#pragma once
// Optional regression-scene inputs. No slicing algorithm is implemented here.
#include "libslic3r/Layer.hpp"
#include "libslic3r/Slicing.hpp"
#include <cmath>
#include <set>

namespace OrcaNativeScene {
using Json = nlohmann::json;
constexpr double DegreesPerRadian = 57.2957795130823208768;

inline bool hasExtensions(const Json& input)
{
    if (!input.is_object()) return true;
    for (auto it = input.begin(); it != input.end(); ++it)
        if (it.key() != "model" && it.key() != "name" && it.key() != "transform") return true;
    return false;
}

inline void knownFields(const Json& object, const std::set<std::string>& allowed, const char* context)
{
    if (!object.is_object()) throw std::runtime_error(std::string(context) + " must be an object");
    for (auto it = object.begin(); it != object.end(); ++it)
        if (!allowed.count(it.key())) throw std::runtime_error(std::string(context) + ": unknown field " + it.key());
}

inline double finiteNumber(const Json& value, const char* context)
{
    if (!value.is_number() || !std::isfinite(value.get<double>())) throw std::runtime_error(std::string(context) + " must be finite numeric");
    return value.get<double>();
}

inline Slic3r::Vec3d vector3(const Json& input, const char* name, const Slic3r::Vec3d& defaults)
{
    if (!input.contains(name)) return defaults;
    const auto& values = input.at(name);
    if (!values.is_array() || values.size() != 3) throw std::runtime_error(std::string(name) + " must have three values");
    return {finiteNumber(values[0], name), finiteNumber(values[1], name), finiteNumber(values[2], name)};
}

inline Json vectorJson(const Slic3r::Vec3d& value) { return {value.x(), value.y(), value.z()}; }

inline Json serialized(const Slic3r::ConfigBase& config)
{
    Json result = Json::object();
    for (const auto& key : config.keys()) result[key] = config.option(key)->serialize();
    return result;
}

inline void applyObjectInput(Slic3r::ModelObject& object, const Json& input, bool centered)
{
    knownFields(input, {"model", "name", "transform", "objectConfig", "instances", "layerHeight"}, "object input");
    if (input.contains("objectConfig")) {
        const auto& requested = input.at("objectConfig");
        if (!requested.is_object() || requested.empty()) throw std::runtime_error("objectConfig must be a nonempty serialized string map");
        Slic3r::DynamicPrintConfig patch;
        for (auto it = requested.begin(); it != requested.end(); ++it) {
            if (it.key().empty() || !it.value().is_string()) throw std::runtime_error("objectConfig requires named serialized strings");
            if (!Slic3r::PrintObjectConfig::defaults().has(it.key()) && !Slic3r::PrintRegionConfig::defaults().has(it.key()))
                throw std::runtime_error("configuration key is not object/region scoped: " + it.key());
            patch.set_deserialize_strict(it.key(), it.value().get<std::string>());
            if (patch.option(it.key())->serialize() != it.value().get<std::string>())
                throw std::runtime_error("objectConfig serialized value did not round-trip: " + it.key());
        }
        object.config.apply(patch);
    }
    if (input.contains("instances")) {
        if (centered) throw std::runtime_error("explicit instances require centerOnBuildPlate=false");
        const auto& instances = input.at("instances");
        if (!instances.is_array() || instances.empty()) throw std::runtime_error("instances must be a nonempty array");
        // Validate everything before replacing the loader's default instances.
        for (const auto& spec : instances) {
            knownFields(spec, {"offset", "rotationDegrees", "scale"}, "instance");
            vector3(spec, "offset", Slic3r::Vec3d::Zero());
            vector3(spec, "rotationDegrees", Slic3r::Vec3d::Zero());
            if ((vector3(spec, "scale", Slic3r::Vec3d::Ones()).array() <= 0).any())
                throw std::runtime_error("instance scale must be strictly positive");
        }
        object.clear_instances();
        for (const auto& spec : instances) {
            auto* instance = object.add_instance();
            instance->set_offset(vector3(spec, "offset", Slic3r::Vec3d::Zero()));
            instance->set_rotation(vector3(spec, "rotationDegrees", Slic3r::Vec3d::Zero()) / DegreesPerRadian);
            instance->set_scaling_factor(vector3(spec, "scale", Slic3r::Vec3d::Ones()));
        }
        object.invalidate_bounding_box();
    }
}

inline void applyLayerHeight(Slic3r::ModelObject& object, const Json& spec,
                             const Slic3r::DynamicPrintConfig& config, const Slic3r::Print& print)
{
    if (!spec.is_object() || !spec.contains("mode") || !spec.at("mode").is_string()) throw std::runtime_error("layerHeight requires a mode");
    const auto mode = spec.at("mode").get<std::string>();
    if (mode == "explicit") knownFields(spec, {"mode", "profile"}, "layerHeight");
    else if (mode == "adaptive") knownFields(spec, {"mode", "quality"}, "layerHeight");
    else throw std::runtime_error("unknown layerHeight mode: " + mode);
    if (object.instances.empty()) throw std::runtime_error("layerHeight requires an instance");
    const auto* first = object.instances.front();
    for (const auto* instance : object.instances) {
        if (!instance->get_rotation().isApprox(first->get_rotation(), 1e-10) ||
            !instance->get_scaling_factor().isApprox(first->get_scaling_factor(), 1e-10) ||
            std::abs(instance->get_offset().z()) > 1e-9)
            throw std::runtime_error("one object layerHeight requires identical instance rotation/scale and zero Z offsets");
    }
    if (std::abs(object.min_z()) > 1e-5) throw std::runtime_error("layerHeight model must rest on Z=0 after instance transforms");
    const auto parameters = Slic3r::PrintObject::slicing_parameters(config, object, static_cast<float>(object.max_z()), print.shrinkage_compensation());
    const auto top = parameters.object_print_z_uncompensated_height();
    std::vector<double> profile;
    if (mode == "adaptive") {
        if (!spec.contains("quality")) throw std::runtime_error("adaptive layerHeight requires quality");
        const double quality = finiteNumber(spec.at("quality"), "adaptive quality");
        if (quality < 0 || quality > 1) throw std::runtime_error("adaptive quality must be in [0,1]");
        profile = Slic3r::layer_height_profile_adaptive(parameters, object, static_cast<float>(quality));
    } else {
        if (!spec.contains("profile") || !spec.at("profile").is_array() || spec.at("profile").size() < 2)
            throw std::runtime_error("explicit layerHeight requires at least two [z,height] points");
        double previous = -1;
        for (const auto& point : spec.at("profile")) {
            if (!point.is_array() || point.size() != 2) throw std::runtime_error("profile point must be [z,height]");
            const double z = finiteNumber(point[0], "profile Z"), height = finiteNumber(point[1], "profile height");
            if (z < 0 || z <= previous || height <= 0) throw std::runtime_error("profile requires increasing nonnegative Z and positive heights");
            if (previous >= 0 && (height < parameters.min_layer_height - 1e-9 || height > parameters.max_layer_height + 1e-9))
                throw std::runtime_error("profile height exceeds configured nozzle layer-height limits");
            profile.push_back(z); profile.push_back(height); previous = z;
        }
        if (profile[0] != 0 || std::abs(profile[1] - parameters.first_object_layer_height) > 1e-9 || std::abs(profile[profile.size()-2] - top) > 1e-5)
            throw std::runtime_error("profile must start [0,initial layer height] and end at the transformed object height");
        profile[1] = parameters.first_object_layer_height;
        profile[profile.size()-2] = top;
    }
    if (profile.size() < 4 || profile.size() % 2) throw std::runtime_error("native layer-height generator returned an invalid profile");
    object.layer_height_profile.set(profile);
    std::vector<double> checked;
    Slic3r::PrintObject::update_layer_height_profile(object, parameters, checked);
    if (checked != profile) throw std::runtime_error("native PrintObject would discard or replace the requested profile");
}

inline Json profileJson(const std::vector<double>& profile)
{
    Json result = Json::array();
    for (std::size_t i = 0; i + 1 < profile.size(); i += 2) result.push_back({profile[i], profile[i+1]});
    return result;
}

inline Json audit(const Slic3r::Model& model, const Slic3r::Print& print, const Json& inputs,
                  const std::vector<std::size_t>& inputIndices)
{
    Json result{{"loadedObjects", model.objects.size()}, {"appliedObjects", 0},
                {"printObjects", print.objects().size()}, {"instanceCount", 0},
                {"objects", Json::array()}, {"layers", Json::array()}, {"printObjectDetails", Json::array()}};
    std::size_t instanceCount = 0, appliedCount = 0;
    for (std::size_t index = 0; index < model.objects.size(); ++index) {
        const auto* object = model.objects[index];
        const std::size_t inputIndex = inputIndices.empty() ? index : inputIndices.at(index);
        if (inputIndex < inputs.size() && hasExtensions(inputs[inputIndex])) ++appliedCount;
        Json item{{"modelObjectIndex", index}, {"inputIndex", inputIndex}, {"name", object->name},
                  {"objectConfig", Json::object()}, {"modelConfig", serialized(object->config.get())}, {"instances", Json::array()}};
        if (inputIndex < inputs.size() && inputs[inputIndex].contains("objectConfig"))
            for (auto it = inputs[inputIndex].at("objectConfig").begin(); it != inputs[inputIndex].at("objectConfig").end(); ++it)
                item["objectConfig"][it.key()] = object->config.option(it.key())->serialize();
        for (std::size_t i = 0; i < object->instances.size(); ++i) {
            const auto* instance = object->instances[i];
            const auto bounds = object->instance_bounding_box(i);
            Json matrix = Json::array(); const auto transform = instance->get_matrix();
            for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col) matrix.push_back(transform(row,col));
            item["instances"].push_back({{"offset", vectorJson(instance->get_offset())},
                {"rotationDegrees", vectorJson(instance->get_rotation() * DegreesPerRadian)}, {"scale", vectorJson(instance->get_scaling_factor())},
                {"worldBounds", {{"min", vectorJson(bounds.min)}, {"max", vectorJson(bounds.max)}}}, {"transform", matrix}});
        }
        instanceCount += object->instances.size();
        if (inputIndex < inputs.size() && inputs[inputIndex].contains("layerHeight")) {
            const auto mode = inputs[inputIndex].at("layerHeight").at("mode").get<std::string>();
            item["layerHeight"] = {{"mode", mode}, {"profile", profileJson(object->layer_height_profile.get())},
                                  {"generator", mode == "adaptive" ? "Slic3r::layer_height_profile_adaptive" : "explicit"}};
            if (mode == "adaptive") {
                const double quality = inputs[inputIndex].at("layerHeight").at("quality").get<double>();
                item["layerHeight"]["quality"] = quality;
                item["layerHeight"]["qualityFloat32"] = static_cast<double>(static_cast<float>(quality));
            }
        }
        result["objects"].push_back(std::move(item));
    }
    result["instanceCount"] = instanceCount;
    result["appliedObjects"] = appliedCount;
    std::size_t printIndex = 0, printInstances = 0;
    for (const auto* object : print.objects()) {
        std::size_t index = 0;
        for (; index < model.objects.size(); ++index) if (model.objects[index]->id() == object->model_object()->id()) break;
        if (index == model.objects.size()) throw std::runtime_error("cannot map actual PrintObject to loaded model");
        const std::size_t inputIndex = inputIndices.empty() ? index : inputIndices.at(index);
        Json regions = Json::array();
        for (std::size_t i = 0; i < object->num_printing_regions(); ++i)
            regions.push_back({{"effectiveConfig", serialized(object->printing_region(i).config())}});
        Json layers = Json::array();
        for (const auto* layer : object->layers()) {
            Json item{{"inputIndex", inputIndex}, {"modelObjectIndex", index}, {"printObjectIndex", printIndex}, {"z", layer->print_z}, {"height", layer->height}};
            result["layers"].push_back(item);
            layers.push_back({{"z", layer->print_z}, {"height", layer->height}});
        }
        printInstances += object->instances().size();
        result["printObjectDetails"].push_back({{"modelObjectIndex", index}, {"inputIndex", inputIndex},
            {"instanceCount", object->instances().size()}, {"effectiveObjectConfig", serialized(object->config())},
            {"regions", regions}, {"layers", layers}});
        ++printIndex;
    }
    result["printInstanceCount"] = printInstances;
    return result;
}
} // namespace OrcaNativeScene
