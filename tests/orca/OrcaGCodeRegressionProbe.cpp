// Headless SDK adapter for the frozen-input G-code regression runner.
#include <libslicer/Library.hpp>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringList>
#include <cmath>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#if defined(__unix__) || defined(__APPLE__)
#include <dlfcn.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace {
using Values = std::map<std::string, std::string>;
Values values(const libslicer::ConfigSnapshot& snapshot)
{
    Values result;
    for (const auto& entry : snapshot.values())
        if (!result.emplace(entry).second) throw std::runtime_error("duplicate snapshot key: " + entry.first);
    return result;
}
QJsonObject json(const Values& source)
{
    QJsonObject result;
    for (const auto& [key, value] : source)
        result.insert(QString::fromStdString(key), QString::fromStdString(value));
    return result;
}
Values strings(const QJsonValue& input, const char* name)
{
    if (!input.isObject()) throw std::runtime_error(std::string(name) + " must be an object of serialized strings");
    Values result;
    const auto object = input.toObject();
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!it.value().isString()) throw std::runtime_error(std::string(name) + ": value is not a string: " + it.key().toStdString());
        result.emplace(it.key().toStdString(), it.value().toString().toStdString());
    }
    return result;
}
void requireSettings(const libslicer::SettingsResult& result)
{
    if (result) return;
    std::string error = "configuration rejected";
    for (const auto& diagnostic : result.diagnostics)
        error += "; " + diagnostic.key + ": " + diagnostic.message;
    throw std::runtime_error(error);
}
std::string path(const QJsonObject& object, const char* key)
{
    const auto value = object.value(key);
    if (!value.isString() || value.toString().isEmpty()) throw std::runtime_error(std::string("missing path: ") + key);
    return QFileInfo(value.toString()).absoluteFilePath().toStdString();
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QString requestPath, resultPath;
    const auto args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--request" && i + 1 < args.size()) requestPath = args[++i];
        else if (args[i] == "--output" && i + 1 < args.size()) resultPath = args[++i];
        else { std::cerr << "usage: OrcaGCodeRegressionProbe --request request.json --output result.json\n"; return 2; }
    }
    if (requestPath.isEmpty() || resultPath.isEmpty()) return 2;
    QJsonObject result{{"success", false}, {"libraryVersion", libslicer::version()}};
#if defined(__unix__) || defined(__APPLE__)
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&libslicer::version), &info) && info.dli_fname)
        result.insert("loadedLibrary", QFileInfo(QString::fromLocal8Bit(info.dli_fname)).canonicalFilePath());
#elif defined(_WIN32)
    // Report the module actually loaded by the Windows loader, rather than
    // the requested path supplied by the regression runner.
    if (const HMODULE module = GetModuleHandleW(L"libslicer.dll")) {
        wchar_t modulePath[32768];
        const DWORD length = GetModuleFileNameW(module, modulePath, 32768);
        if (length > 0 && length < 32768)
            result.insert("loadedLibrary", QFileInfo(QString::fromWCharArray(modulePath, length)).canonicalFilePath());
    }
#endif
    try {
        QFile file(requestPath);
        if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error("cannot read request");
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(file.readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) throw std::runtime_error("invalid request JSON");
        const auto request = document.object();
        result.insert("failureStage", "library-open");
        libslicer::LibraryOptions options;
        if (request.contains("resourceDirectory")) options.resource_directory = path(request, "resourceDirectory");
        std::vector<libslicer::ConfigDiagnostic> openDiagnostics;
        auto library = libslicer::Library::open(options, &openDiagnostics);
        if (!library) {
            std::string message = "cannot open slicing library";
            for (const auto& entry : openDiagnostics) message += "; " + entry.key + ": " + entry.message;
            throw std::runtime_error(message);
        }
        result.insert("failureStage", "configuration");
        auto config = libslicer::Config::defaults();
        if (request.contains("selection")) {
            if (!request.value("selection").isObject()) throw std::runtime_error("selection must be an object");
            const auto source = request.value("selection").toObject();
            libslicer::ConfigSelection selection;
            selection.machine_model_id = source.value("machine_model_id").toString().toStdString();
            selection.machine_variant_id = source.value("machine_variant_id").toString().toStdString();
            selection.process_preset_id = source.value("process_preset_id").toString().toStdString();
            for (const auto& value : source.value("filament_preset_ids").toArray()) {
                if (!value.isString()) throw std::runtime_error("filament_preset_ids must contain strings");
                selection.filament_preset_ids.push_back(value.toString().toStdString());
            }
            for (const auto& value : source.value("filament_physical_tools").toArray()) {
                const double tool = value.toDouble(-1);
                if (!value.isDouble() || tool < 0 || tool > 255 || std::floor(tool) != tool)
                    throw std::runtime_error("filament_physical_tools must contain nonnegative integer tool IDs");
                selection.filament_physical_tools.push_back(static_cast<unsigned>(tool));
            }
            auto selected = library->create_config(selection);
            if (!selected.success || !selected.config) {
                std::string message = "preset selection rejected";
                for (const auto& diagnostic : selected.diagnostics)
                    message += "; " + diagnostic.key + ": " + diagnostic.message;
                throw std::runtime_error(message);
            }
            config = std::move(*selected.config);
        }
        std::set<std::string> editable;
        for (const auto& item : config.settings()) if (!item.read_only) editable.insert(item.key);
        const auto defaults = values(config.snapshot());
        const auto frozenValue = request.value("effectiveConfig");
        if (!frozenValue.isUndefined()) {
            const auto frozen = strings(frozenValue, "effectiveConfig");
            if (frozen.empty()) throw std::runtime_error("empty frozen configuration");
            std::vector<std::pair<std::string, std::string>> patch;
            for (const auto& [key, value] : frozen) {
                const auto initial = defaults.find(key);
                if (initial == defaults.end()) throw std::runtime_error("frozen configuration key unavailable: " + key);
                if (editable.count(key)) patch.emplace_back(key, value);
                else if (initial->second != value) throw std::runtime_error("noneditable configuration differs from frozen value: " + key);
            }
            requireSettings(config.apply_patch(patch));
            const auto actual = values(config.snapshot());
            if (actual != frozen) {
                result.insert("effectiveConfig", json(actual));
                QJsonArray extra, missing;
                QJsonObject changed;
                for (const auto& [key, value] : actual) {
                    const auto expected = frozen.find(key);
                    if (expected == frozen.end()) extra.append(QString::fromStdString(key));
                    else if (expected->second != value)
                        changed.insert(QString::fromStdString(key), QJsonObject{{"expected", QString::fromStdString(expected->second)}, {"actual", QString::fromStdString(value)}});
                }
                for (const auto& [key, value] : frozen)
                    if (!actual.count(key)) missing.append(QString::fromStdString(key));
                result.insert("configurationDifference", QJsonObject{{"extraKeys", extra}, {"missingKeys", missing}, {"changedValues", changed}});
                throw std::runtime_error("complete frozen configuration differs: " + std::to_string(extra.size()) + " extra keys, " + std::to_string(missing.size()) + " missing keys, " + std::to_string(changed.size()) + " changed values");
            }
        } else {
            const auto overrides = strings(request.value("overrides").isUndefined() ? QJsonObject{} : request.value("overrides"), "overrides");
            requireSettings(config.apply_patch({overrides.begin(), overrides.end()}));
        }
        const auto snapshot = config.snapshot();
        result.insert("effectiveConfig", json(values(snapshot)));
        libslicer::SliceRequest slice;
        slice.config = snapshot;
        slice.generate_preview = false;
        slice.center_on_build_plate = request.value("centerOnBuildPlate").toBool(true);
        slice.output_gcode_path = path(request, "outputGcode");
        if (request.contains("outputGcode3mf"))
            slice.output_gcode_3mf_path = path(request, "outputGcode3mf");
        const auto objects = request.value("objects");
        if (!objects.isArray() || objects.toArray().isEmpty()) throw std::runtime_error("objects must be a nonempty array");
        for (const auto& value : objects.toArray()) {
            if (!value.isObject()) throw std::runtime_error("invalid object");
            const auto source = value.toObject();
            libslicer::SliceObjectInput object;
            if (source.contains("volumes")) {
                if (source.contains("model") || !source.value("volumes").isArray() || source.value("volumes").toArray().isEmpty())
                    throw std::runtime_error("provide either model or nonempty volumes");
                for (const auto& input : source.value("volumes").toArray()) {
                    if (!input.isObject()) throw std::runtime_error("invalid volume");
                    const auto mesh = input.toObject();
                    libslicer::SliceVolumeInput volume;
                    const double slot = mesh.value("defaultFilamentSlot").toDouble(-1);
                    if (slot < 1 || slot > 255 || std::floor(slot) != slot)
                        throw std::runtime_error("invalid defaultFilamentSlot");
                    volume.default_filament_slot = static_cast<int>(slot);
                    for (const auto& point : mesh.value("vertices").toArray()) {
                        const auto coordinates = point.toArray();
                        if (coordinates.size() != 3) throw std::runtime_error("vertex requires three coordinates");
                        for (const auto& coordinate : coordinates)
                            if (!coordinate.isDouble() || !std::isfinite(coordinate.toDouble()))
                                throw std::runtime_error("invalid vertex coordinate");
                        volume.vertices.push_back({static_cast<float>(coordinates[0].toDouble()),
                            static_cast<float>(coordinates[1].toDouble()), static_cast<float>(coordinates[2].toDouble())});
                    }
                    for (const auto& face : mesh.value("triangles").toArray()) {
                        const auto indices = face.toArray();
                        if (indices.size() != 3) throw std::runtime_error("triangle requires three indices");
                        for (const auto& index : indices) {
                            const double value = index.toDouble(-1);
                            if (!index.isDouble() || value < 0 || value >= volume.vertices.size() || std::floor(value) != value)
                                throw std::runtime_error("invalid triangle index");
                        }
                        volume.triangles.push_back({static_cast<std::uint32_t>(indices[0].toInt()),
                            static_cast<std::uint32_t>(indices[1].toInt()), static_cast<std::uint32_t>(indices[2].toInt())});
                    }
                    if (volume.vertices.empty() || volume.triangles.empty()) throw std::runtime_error("empty volume mesh");
                    if (mesh.contains("facetLabels")) {
                        if (!mesh.value("facetLabels").isObject()) throw std::runtime_error("invalid facetLabels");
                        const auto labels = mesh.value("facetLabels").toObject();
                        if (!labels.value("bitstream").isArray() || !labels.value("roots").isArray())
                            throw std::runtime_error("facetLabels requires roots and bitstream arrays");
                        for (const auto& bit : labels.value("bitstream").toArray()) {
                            if (!bit.isDouble() || (bit.toDouble() != 0 && bit.toDouble() != 1))
                                throw std::runtime_error("facet label bit must be 0 or 1");
                            volume.facet_labels.bitstream.push_back(static_cast<std::uint8_t>(bit.toInt()));
                        }
                        for (const auto& rootValue : labels.value("roots").toArray()) {
                            const auto root = rootValue.toArray();
                            if (root.size() != 2) throw std::runtime_error("facet label root requires triangle and bitstream indices");
                            const double triangle = root[0].toDouble(-1), bit = root[1].toDouble(-1);
                            if (!root[0].isDouble() || !root[1].isDouble() || triangle < 0 || bit < 0 ||
                                triangle >= volume.triangles.size() || bit >= volume.facet_labels.bitstream.size() ||
                                std::floor(triangle) != triangle || std::floor(bit) != bit)
                                throw std::runtime_error("invalid facet label root index");
                            volume.facet_labels.roots.push_back({static_cast<std::uint32_t>(triangle), static_cast<std::uint32_t>(bit)});
                        }
                    }
                    object.volumes.push_back(std::move(volume));
                }
            } else {
                object.model_path = path(source, "model");
                if (!QFileInfo(QString::fromStdString(object.model_path)).isFile()) throw std::runtime_error("model does not exist: " + object.model_path);
            }
            object.name = source.value("name").toString(QFileInfo(QString::fromStdString(object.model_path)).completeBaseName()).toStdString();
            if (source.contains("transform")) {
                const auto transform = source.value("transform").toArray();
                if (transform.size() != 16) throw std::runtime_error("transform must have 16 row-major values");
                for (int i = 0; i < 16; ++i) {
                    if (!transform[i].isDouble() || !std::isfinite(transform[i].toDouble())) throw std::runtime_error("invalid transform value");
                    object.transform[i] = transform[i].toDouble();
                    // File-path slicing in the SDK does not apply this field.
                    // Reject it rather than silently accepting an ineffective test input.
                    const double identity = (i % 5 == 0) ? 1.0 : 0.0;
                    if (!object.model_path.empty() && object.transform[i] != identity) throw std::runtime_error("file-input transforms are unsupported; use a fixed pretransformed model");
                }
            }
            slice.objects.push_back(std::move(object));
        }
        result.insert("failureStage", "slice");
        const auto sliced = library->slice(slice);
        QJsonArray diagnostics;
        for (const auto& entry : sliced.diagnostics)
            diagnostics.append(QJsonObject{{"code", QString::fromStdString(entry.code)}, {"message", QString::fromStdString(entry.message)}, {"warning", entry.warning}});
        result.insert("diagnostics", diagnostics);
        result.insert("outputGcode", QString::fromStdString(sliced.output.path));
        result.insert("summary", QJsonObject{{"layerCount", static_cast<double>(sliced.summary.layer_count)}, {"filamentUsedMm", sliced.summary.filament_used_mm}, {"estimatedTimeSeconds", sliced.summary.estimated_time_seconds}});
        if (!sliced.success || sliced.cancelled) throw std::runtime_error("slicing failed or cancelled");
        if (!QFileInfo(QString::fromStdString(slice.output_gcode_path)).isFile()) throw std::runtime_error("slice succeeded without requested output");
        result.insert("success", true);
        result.remove("failureStage");
    } catch (const std::exception& error) {
        result.insert("error", QString::fromUtf8(error.what()));
    }
    QSaveFile output(resultPath);
    if (!output.open(QIODevice::WriteOnly) || output.write(QJsonDocument(result).toJson(QJsonDocument::Indented)) < 0 || !output.commit()) {
        std::cerr << "cannot save probe result\n";
        return 2;
    }
    return result.value("success").toBool() ? 0 : 1;
}
