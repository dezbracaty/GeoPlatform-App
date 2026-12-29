#include <libslicer/api/Library.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace {

int fail(const std::string& message)
{
    std::cerr << "ProjectImportCheck: " << message << '\n';
    return 1;
}

std::unordered_map<std::uint32_t, std::size_t> facetLabelCounts(
    const libslicer::ProjectImportFacetLabels& labels)
{
    std::unordered_map<std::uint32_t, std::size_t> counts;
    for (std::size_t rootIndex = 0; rootIndex < labels.roots.size(); ++rootIndex) {
        std::size_t bitIndex = labels.roots[rootIndex].bitstream_start_index;
        const std::size_t bitEnd = rootIndex + 1 < labels.roots.size()
            ? labels.roots[rootIndex + 1].bitstream_start_index
            : labels.bitstream.size();
        const auto readNibble = [&labels, &bitIndex, bitEnd]() {
            std::uint32_t value = 0;
            for (std::uint32_t bit = 0; bit < 4 && bitIndex < bitEnd; ++bit) {
                value |= (labels.bitstream[bitIndex++] != 0 ? 1u : 0u) << bit;
            }
            return value;
        };
        std::function<void()> visit = [&]() {
            const std::uint32_t code = readNibble();
            const std::uint32_t splitSides = code & 0x3u;
            if (splitSides == 0) {
                const std::uint32_t label = (code & 0xCu) == 0xCu
                    ? readNibble() + 3u : code >> 2u;
                ++counts[label];
                return;
            }
            for (std::uint32_t child = 0; child <= splitSides; ++child) visit();
        };
        visit();
    }
    return counts;
}

bool sameComponent(float lhs, std::uint8_t rhs)
{
    return std::abs(lhs - static_cast<float>(rhs) / 255.0f) <=
        (1.0f / 255.0f + 1.0e-5f);
}

bool isFiniteTransform(const std::array<double, 16>& transform)
{
    return std::all_of(transform.begin(), transform.end(),
                       [](double value) { return std::isfinite(value); });
}

bool isNonIdentityTransform(const std::array<double, 16>& transform)
{
    constexpr std::array<double, 16> identity{
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0};
    for (std::size_t index = 0; index < identity.size(); ++index) {
        if (std::abs(transform[index] - identity[index]) > 1.0e-6) return true;
    }
    return false;
}

libslicer::SliceVertex transformVertex(
    const libslicer::ProjectImportVertex& vertex,
    const std::array<double, 16>& transform)
{
    const double x = transform[0] * vertex.x + transform[1] * vertex.y +
        transform[2] * vertex.z + transform[3];
    const double y = transform[4] * vertex.x + transform[5] * vertex.y +
        transform[6] * vertex.z + transform[7];
    const double z = transform[8] * vertex.x + transform[9] * vertex.y +
        transform[10] * vertex.z + transform[11];
    const double w = transform[12] * vertex.x + transform[13] * vertex.y +
        transform[14] * vertex.z + transform[15];
    const double divisor = std::abs(w) > 1.0e-12 ? w : 1.0;
    return {static_cast<float>(x / divisor),
            static_cast<float>(y / divisor),
            static_cast<float>(z / divisor)};
}

} // namespace

int main(int argc, char* argv[])
{
    const std::string path = argc > 1 ? argv[1] : PROJECT_IMPORT_TEST_3MF;
    bool runSlice = false;
    std::string sliceOutput = "/tmp/geoplatform-project-import-check.gcode";
    std::string requestedMachine;
    std::string requestedVariant;
    for (int index = 2; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--slice") {
            runSlice = true;
        } else if (argument == "--machine" && index + 1 < argc) {
            requestedMachine = argv[++index];
        } else if (argument == "--variant" && index + 1 < argc) {
            requestedVariant = argv[++index];
        } else if (runSlice && sliceOutput == "/tmp/geoplatform-project-import-check.gcode") {
            sliceOutput = argument;
        } else {
            return fail("unknown or incomplete argument: " + argument);
        }
    }

    std::vector<libslicer::ConfigDiagnostic> libraryDiagnostics;
    auto library = libslicer::Library::open({}, &libraryDiagnostics);
    if (!library) {
        return fail("libslicer could not open its installed preset catalog");
    }
    for (const auto& diagnostic : libraryDiagnostics) {
        std::cerr << "catalog " << diagnostic.key << ": "
                  << diagnostic.message << '\n';
    }

    float latestProgress = 0.0f;
    libslicer::SliceCallbacks callbacks;
    callbacks.progress = [&latestProgress](float progress, std::string_view) {
        latestProgress = std::max(latestProgress, progress);
    };
    callbacks.is_cancelled = []() { return false; };
    libslicer::ProjectImportRequest request;
    request.path = path;
    const auto result = library->import_project(request, callbacks);

    for (const auto& diagnostic : result.diagnostics) {
        std::cerr << (diagnostic.warning ? "warning " : "error ")
                  << diagnostic.code << ": " << diagnostic.message << '\n';
    }
    if (!result) {
        return fail("libslicer failed to import the reference 3MF project");
    }
    if (result.objects.empty()) {
        return fail("the imported project has no object data");
    }
    if (result.filaments.empty()) {
        return fail("the imported project has no filament data");
    }
    if (latestProgress < 0.99f) {
        return fail("the import did not report completion progress");
    }

    std::unordered_set<std::string> objectIds;
    std::unordered_set<std::string> partIds;
    std::size_t partCount = 0;
    std::size_t instanceCount = 0;
    std::size_t vertexCount = 0;
    std::size_t triangleCount = 0;
    bool hasNonIdentityTransform = false;
    for (const auto& object : result.objects) {
        if (object.id.empty() || object.parts.empty() || object.instances.empty()) {
            return fail("an imported object is incomplete");
        }
        if (!objectIds.insert(object.id).second) {
            return fail("imported object identifiers are not unique");
        }
        instanceCount += object.instances.size();
        for (const auto& instance : object.instances) {
            if (!isFiniteTransform(instance.transform)) {
                return fail("an imported instance transform contains a non-finite value");
            }
            hasNonIdentityTransform = hasNonIdentityTransform ||
                isNonIdentityTransform(instance.transform);
        }
        partCount += object.parts.size();
        for (const auto& part : object.parts) {
            if (part.id.empty() || part.vertices.empty() || part.triangles.empty()) {
                return fail("an imported part is incomplete");
            }
            if (!partIds.insert(part.id).second) {
                return fail("imported part identifiers are not unique");
            }
            if (!isFiniteTransform(part.local_transform)) {
                return fail("an imported part transform contains a non-finite value");
            }
            hasNonIdentityTransform = hasNonIdentityTransform ||
                isNonIdentityTransform(part.local_transform);
            vertexCount += part.vertices.size();
            triangleCount += part.triangles.size();
            for (const auto& triangle : part.triangles) {
                if (triangle.vertex_a >= part.vertices.size() ||
                    triangle.vertex_b >= part.vertices.size() ||
                    triangle.vertex_c >= part.vertices.size()) {
                    return fail("an imported triangle references an invalid vertex");
                }
            }
            for (const auto& [label, count] : facetLabelCounts(part.facet_labels)) {
                if (count != 0 && label > result.filaments.size()) {
                    return fail("an imported facet color references a missing filament slot");
                }
            }
        }
    }
    if (!hasNonIdentityTransform) {
        return fail("the reference project's non-identity transform was not preserved");
    }

    const auto active = library->active_config();
    std::optional<libslicer::ConfigSnapshot> activeSnapshot;
    std::string importedPrinterIdentity = "unavailable";
    std::string importedProcessIdentity = "unavailable";
    std::string switchedMachineIdentity = "not-tested";
    std::optional<libslicer::ConfigSnapshot> switchedConfigSnapshot;
    if (!active) {
        const bool unavailablePrinter = std::any_of(
            result.diagnostics.begin(), result.diagnostics.end(), [](const auto& item) {
                return item.warning && item.code == "config" &&
                    item.message.find("unavailable printer model") != std::string::npos;
            });
        if (!unavailablePrinter) {
            return fail("a supported project did not become libslicer's active configuration");
        }
    } else {
        activeSnapshot = library->active_config_snapshot();
        if (!activeSnapshot ||
            !activeSnapshot->value("printer_settings_id") ||
            activeSnapshot->value("printer_settings_id")->empty() ||
            !activeSnapshot->value("print_settings_id") ||
            activeSnapshot->value("print_settings_id")->empty()) {
            return fail("the active configuration lost the project's preset identities");
        }
        importedPrinterIdentity = *activeSnapshot->value("printer_settings_id");
        importedProcessIdentity = *activeSnapshot->value("print_settings_id");
        if (active->selection.machine_model_id.empty() ||
            active->selection.machine_variant_id.empty() ||
            active->selection.printer_preset_id.empty() ||
            active->selection.process_preset_id.empty()) {
            return fail("the imported project has an incomplete active preset selection");
        }
        if (active->filament_slots.size() != result.filaments.size()) {
            return fail("the active configuration lost imported filament slots");
        }
        for (std::size_t index = 0; index < result.filaments.size(); ++index) {
            const auto& expected = result.filaments[index].color;
            const auto& actual = active->filament_slots[index].color;
            if (!sameComponent(expected.red, actual.red) ||
                !sameComponent(expected.green, actual.green) ||
                !sameComponent(expected.blue, actual.blue) ||
                !sameComponent(expected.alpha, actual.alpha)) {
                std::cerr << "  expected rgba=(" << expected.red << ','
                          << expected.green << ',' << expected.blue << ','
                          << expected.alpha << ") actual rgba=("
                          << static_cast<int>(actual.red) << ','
                          << static_cast<int>(actual.green) << ','
                          << static_cast<int>(actual.blue) << ','
                          << static_cast<int>(actual.alpha) << ") active filament_colour='"
                          << activeSnapshot->value("filament_colour").value_or("")
                          << "'\n";
                return fail("the active configuration lost imported filament color at slot " +
                            std::to_string(index));
            }
        }

        const std::array<std::string, 4> customKeys{
            "machine_start_gcode", "layer_change_gcode",
            "layer_height", "filament_start_gcode"};
        std::array<std::string, 4> importedValues;
        for (std::size_t index = 0; index < customKeys.size(); ++index) {
            importedValues[index] =
                activeSnapshot->value(customKeys[index]).value_or("");
        }
        if (active->selection.filament_preset_ids.empty()) {
            return fail("the active project configuration has no filament preset");
        }
        const auto reactivated = library->set_active_filament_preset(
            0, active->selection.filament_preset_ids.front());
        if (!reactivated) {
            return fail("the imported project configuration could not be reactivated");
        }
        activeSnapshot = library->active_config_snapshot();
        if (!activeSnapshot) {
            return fail("reactivating the imported project lost its configuration");
        }
        for (std::size_t index = 0; index < customKeys.size(); ++index) {
            if (activeSnapshot->value(customKeys[index]).value_or("") !=
                importedValues[index]) {
                return fail("changing a filament discarded imported custom setting: " +
                            customKeys[index]);
            }
        }

        const auto originalColor = reactivated.view.filament_slots.front().color;
        libslicer::Rgba8 changedColor = originalColor;
        changedColor.red = static_cast<std::uint8_t>(originalColor.red ^ 0x7fu);
        const auto changed = library->set_active_filament_color(0, changedColor);
        const auto changedView = library->active_config();
        if (!changed || !changedView || changedView->filament_slots.empty() ||
            changedView->filament_slots.front().color.red != changedColor.red ||
            changedView->filament_slots.front().color.green != changedColor.green ||
            changedView->filament_slots.front().color.blue != changedColor.blue) {
            return fail("changing the imported project's filament color failed");
        }
        if (!library->set_active_filament_color(0, originalColor)) {
            return fail("restoring the imported project's filament color failed");
        }

        bool machineSwitched = false;
        for (const auto& machine : library->machine_models()) {
            if (!requestedMachine.empty() && machine.id != requestedMachine) continue;
            if (machine.id == active->selection.machine_model_id) continue;
            for (const auto& variant : machine.variants) {
                if (!requestedVariant.empty() && variant.id != requestedVariant) continue;
                libslicer::ConfigSelection alternate;
                alternate.machine_model_id = machine.id;
                alternate.machine_variant_id = variant.id;
                const auto switched = library->activate_config(alternate);
                if (!switched) continue;
                if (switched.view.selection.machine_model_id != machine.id ||
                    switched.view.selection.machine_variant_id != variant.id) {
                    return fail("machine switching returned the wrong active selection");
                }
                switchedMachineIdentity = machine.id + " / " + variant.id;
                switchedConfigSnapshot = library->active_config_snapshot();
                machineSwitched = true;
                break;
            }
            if (machineSwitched) break;
        }
        if (!machineSwitched || !switchedConfigSnapshot) {
            const std::string requested = requestedMachine.empty()
                ? "an alternate machine configuration"
                : requestedMachine + (requestedVariant.empty()
                    ? "" : " / " + requestedVariant);
            return fail(requested + " could not be activated");
        }

        const auto restoredProject = library->import_project(request, callbacks);
        const auto restoredSnapshot = library->active_config_snapshot();
        if (!restoredProject || !restoredSnapshot ||
            restoredSnapshot->value("printer_settings_id").value_or("") !=
                importedPrinterIdentity ||
            restoredSnapshot->value("print_settings_id").value_or("") !=
                importedProcessIdentity) {
            return fail("reimporting after a machine switch did not restore the project configuration");
        }
    }

    std::cout << "ProjectImportCheck: objects=" << result.objects.size()
              << " parts=" << partCount
              << " instances=" << instanceCount
              << " vertices=" << vertexCount
              << " triangles=" << triangleCount
              << " filaments=" << result.filaments.size()
              << " machine=" << (active ? active->selection.machine_model_id : "unavailable")
              << " variant=" << (active ? active->selection.machine_variant_id : "unavailable")
              << " printer=" << (active ? active->selection.printer_preset_id : "unavailable")
              << " process=" << (active ? active->selection.process_preset_id : "unavailable")
              << " project-printer=" << importedPrinterIdentity
              << " project-process=" << importedProcessIdentity
              << " switched-machine=" << switchedMachineIdentity
              << " translation=(" << result.objects.front().instances.front().transform[3]
              << ',' << result.objects.front().instances.front().transform[7]
              << ',' << result.objects.front().instances.front().transform[11] << ")\n";
    for (const auto& object : result.objects) {
        for (const auto& part : object.parts) {
            const auto labelCounts = facetLabelCounts(part.facet_labels);
            std::cout << "  facet-colors part=" << part.id
                      << " roots=" << part.facet_labels.roots.size();
            for (const auto& [label, count] : labelCounts) {
                std::cout << " label-" << label << '=' << count;
            }
            std::cout << '\n';
        }
    }

    if (!runSlice) return 0;

    const auto snapshot = switchedConfigSnapshot
        ? switchedConfigSnapshot
        : library->active_config_snapshot();
    if (!snapshot) {
        return fail("the imported project has no active slicing snapshot");
    }
    libslicer::SliceRequest sliceRequest;
    sliceRequest.config = *snapshot;
    sliceRequest.center_on_build_plate = false;
    sliceRequest.output_gcode_path = sliceOutput;

    std::unordered_map<std::string, std::size_t> filamentSlots;
    for (std::size_t index = 0; index < result.filaments.size(); ++index) {
        filamentSlots.emplace(result.filaments[index].id, index + 1);
    }
    for (const auto& sourceObject : result.objects) {
        for (const auto& instance : sourceObject.instances) {
            if (!instance.printable) continue;
            libslicer::SliceObjectInput object;
            object.name = instance.name;
            object.transform = instance.transform;
            for (const auto& part : sourceObject.parts) {
                libslicer::SliceVolumeInput volume;
                const auto defaultSlot = filamentSlots.find(part.filament_id);
                volume.default_filament_slot = defaultSlot == filamentSlots.end()
                    ? 1 : static_cast<int>(defaultSlot->second);
                volume.role = part.role == libslicer::ProjectImportPartRole::SupportEnforcer
                    ? libslicer::SliceVolumeRole::SupportEnforcer
                    : part.role == libslicer::ProjectImportPartRole::SupportBlocker
                        ? libslicer::SliceVolumeRole::SupportBlocker
                        : libslicer::SliceVolumeRole::ModelPart;
                for (const auto& vertex : part.vertices) {
                    volume.vertices.push_back(
                        transformVertex(vertex, part.local_transform));
                }
                for (const auto& triangle : part.triangles) {
                    volume.triangles.push_back({
                        triangle.vertex_a, triangle.vertex_b, triangle.vertex_c});
                }
                for (const auto& root : part.facet_labels.roots) {
                    volume.facet_labels.roots.push_back({
                        root.triangle_index, root.bitstream_start_index});
                }
                volume.facet_labels.bitstream = part.facet_labels.bitstream;
                object.volumes.push_back(std::move(volume));
            }
            if (object.volumes.empty()) {
                return fail("slice object has no imported parts");
            }
            sliceRequest.objects.push_back(std::move(object));
        }
    }

    const auto sliced = library->slice(sliceRequest);
    if (!sliced) {
        for (const auto& diagnostic : sliced.diagnostics) {
            std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        }
        return fail("the imported project could not be sliced with its active configuration");
    }
    std::cout << "  sliced output=" << sliced.output.path
              << " layers=" << sliced.summary.layer_count << '\n';
    return 0;
}
