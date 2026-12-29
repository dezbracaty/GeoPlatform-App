#include "SliceSessionBuilder.hpp"

#include "ModelSurfaceColorCodec.hpp"
#include "ModelSurfaceColorDB.hpp"
#include "SlicingBackend.hpp"
#include "ModelMeshSnapshot.hpp"
#include "PlateTowerSettings.hpp"

#include <DocumentManager.hpp>
#include <Geometry.hpp>
#include <ModelInstanceDB.hpp>
#include <FiberMaskDB.hpp>
#include <ModelGeometryDB.hpp>
#include "ModelFilamentSlotResolver.hpp"
#include <ModelPartDB.hpp>
#include <ModelObjectDB.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <SlicingConfigDB.hpp>
#include <vtkCell.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>

#include <QtGlobal>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

class SliceSessionBuilder::CapturedRequest final {
public:
    struct SurfaceColors {
        std::string data;
        std::string topologyFingerprint;
        int sourceTriangleCount{0};
        int revision{0};
    };

    struct Volume {
        ModelGeometryDB::ReadHandle geometry;
        std::array<double, 16> localTransform{};
        std::uint64_t meshRevision{0};
        int defaultFilamentSlot{1};
        libslicer::SliceVolumeRole role{
            libslicer::SliceVolumeRole::ModelPart};
        std::optional<SurfaceColors> surfaceColors;
        std::string projectSemantics;
        std::string surfaceAnnotations;
        std::string annotationsFingerprint;
        int annotationsTriangleCount{0};
        bool inheritObjectFilament{false};
    };

    struct Model {
        std::string name;
        std::array<double, 16> transform{};
        std::uint64_t modelId{0};
        std::uint64_t meshRevision{0};
        std::uint64_t geometryRevision{0};
        std::optional<std::vector<std::string>> surfaceAnnotations;
        std::string projectSemantics;
        int defaultFilamentSlot{0};
        std::vector<Volume> volumes;
        std::vector<libslicer::SliceFiberMaskInput> fiberMasks;
        std::vector<std::string> supportEnforcerPaths;
    };

    GeoPlatform::SlicingProfileSnapshot profile;
    std::vector<Model> models;
    std::string plateSemantics;
    int defaultFilamentSlot{1};
    DBInstanceID printBedId;
    std::optional<std::array<double, 3>> sourceBedOffset;
    bool generateGcode3mf{true};
    bool beltSupportDebugOnly{false};
    std::string beltSupportDebugOutputPath;
};

namespace {

std::atomic_uint64_t g_sessionSequence{0};

std::shared_ptr<ModelSurfaceColorDB> surfaceColorsFor(
    DocumentManager& document, const DBInstanceID& partId) {
    const auto part = document.getDB<ModelPartDB>(partId);
    return part ? part->surfaceColors() : nullptr;
}

bool cancelled(const std::function<bool()>& isCancelled) {
    return isCancelled && isCancelled();
}


} // namespace

SliceSessionBuilder::CaptureResult SliceSessionBuilder::capture(const Request& request) {
    CaptureResult result;
    if (request.modelIds.empty()) {
        result.error = "Slice session has no model";
        return result;
    }

    auto profile = GeoPlatform::SlicingBackend::instance().activeProfileSnapshot();
    if (!profile || !profile->valid()) {
        result.error = "No active slicing profile is available";
        return result;
    }
    const std::size_t filamentCount = profile->selection.filament_preset_ids.size();
    if (filamentCount == 0) {
        result.error = "The active slicing profile has no filament slots";
        return result;
    }
    auto* document = DocumentManager::instance();
    if (!document) {
        result.error = "DocumentManager is not available";
        return result;
    }

    auto captured = std::make_shared<CapturedRequest>();
    captured->profile = std::move(*profile);
    captured->generateGcode3mf = request.generateGcode3mf;
    captured->beltSupportDebugOnly =
        qEnvironmentVariableIntValue("GEOPLATFORM_BELT_SUPPORT_AUDIT") != 0;
    captured->beltSupportDebugOutputPath =
        qEnvironmentVariable("GEOPLATFORM_BELT_SUPPORT_AUDIT_PATH").toStdString();
    captured->models.reserve(request.modelIds.size());

    bool supportTargetFound = request.supportEnforcerPaths.empty();
    for (const auto& modelId : request.modelIds) {
        const auto db = document->getDBInstance(modelId);
        const auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(db);
        if (!instance || !instance->isValid() || !instance->getPrintable()) {
            result.error = "Slice session contains an invalid model";
            return result;
        }
        const auto slicingConfig =
            document->getDB<GeoPlatform::SlicingConfigDB>(
                instance->getSlicingConfigDBId());

        CapturedRequest::Model model;
        model.name = db->getDisplayName();
        model.modelId = modelId.getValue();
        model.geometryRevision = instance->geometryRevision();
        model.surfaceAnnotations.emplace();
        for (const auto& part : instance->parts())
            model.surfaceAnnotations->push_back(part->getSurfaceAnnotations());
        const auto bed = document->getDB<PrintBedDB>(instance->getParentPrintBedDBId());
        if (!bed || (captured->printBedId.isValid() &&
                     captured->printBedId != bed->getDBInstanceID())) {
            result.error = "Slice session requires instances from one assigned print bed";
            return result;
        }
        if (!captured->printBedId.isValid()) {
            captured->printBedId = bed->getDBInstanceID();
            try {
                const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
                captured->sourceBedOffset = std::array<double, 3>{offset.x, offset.y, offset.z};
                const auto beds = PrintBedPlacementUtil::physicalOrder(*document);
                const auto position = std::find(beds.begin(), beds.end(), bed);
                if (position == beds.end()) throw std::runtime_error("Slice print bed template is unavailable");
                auto plate = libslicer::decode_project_plate_semantics(bed->getProjectSemantics());
                const auto tower = PlateTowerSettings::capture(captured->profile.config, plate);
                plate.native_plate_index = int(position - beds.begin());
                captured->profile.config = PlateTowerSettings::project(captured->profile.config,
                    std::vector<PlateTowerSettings::Row>(plate.native_plate_index + 1, tower));
                captured->plateSemantics = libslicer::encode_project_plate_semantics(plate);
            } catch (const std::exception& error) {
                result.error = error.what();
                return result;
            }
        }
        captured->defaultFilamentSlot = slicingConfig ? slicingConfig->getDefaultFilamentSlot() : 1;
        const auto owner = instance->object();
        if (!owner) {
            result.error = "Slice model has no owning object";
            return result;
        }
        model.projectSemantics = owner->getProjectSemantics();
        model.defaultFilamentSlot = owner->getDefaultFilamentSlot();
        if (model.defaultFilamentSlot < 0 ||
            static_cast<std::size_t>(model.defaultFilamentSlot) > filamentCount) {
            result.error = "Object default references a missing filament slot";
            return result;
        }
        Transform::Matrix4 matrix;
        try { matrix = PrintBedPlacementUtil::instancePlateMatrix(*instance); }
        catch (const std::exception& error) { result.error = error.what(); return result; }
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                model.transform[static_cast<std::size_t>(row * 4 + column)] =
                    static_cast<double>(matrix(row, column));
            }
        }

        const auto appendVolume = [&](ModelGeometryDB* geometry,
                                      const Transform& localTransform,
                                      int defaultSlot,
                                      libslicer::SliceVolumeRole role,
                                      std::optional<CapturedRequest::SurfaceColors> colors)
            -> bool {
            auto readHandle = geometry
                ? geometry->read()
                : ModelGeometryDB::ReadHandle{};
            auto* source = readHandle
                ? const_cast<vtkPolyData*>(&readHandle.polyData())
                : nullptr;
            if (!source || !source->GetPoints() ||
                source->GetNumberOfPoints() <= 0 ||
                source->GetNumberOfCells() <= 0 || defaultSlot <= 0 ||
                static_cast<std::size_t>(defaultSlot) > filamentCount) {
                return false;
            }
            CapturedRequest::Volume volume;
            volume.geometry = std::move(readHandle);
            const auto& local = localTransform.getMatrix();
            for (int row = 0; row < 4; ++row) {
                for (int column = 0; column < 4; ++column) {
                    volume.localTransform[static_cast<std::size_t>(
                        row * 4 + column)] = local(row, column);
                }
            }
            volume.meshRevision = volume.geometry.revision();
            volume.defaultFilamentSlot = defaultSlot;
            volume.role = role;
            volume.surfaceColors = std::move(colors);
            model.meshRevision = std::max(
                model.meshRevision, volume.meshRevision);
            model.volumes.push_back(std::move(volume));
            return true;
        };

        const auto instanceParts = instance->parts();
        for (std::size_t partIndex = 0; partIndex < instanceParts.size();
             ++partIndex) {
            const auto& part = instanceParts[partIndex];
            if (!part || !part->hasValidMesh()) continue;
            const auto role = static_cast<ModelPartRole>(part->getRole());
            libslicer::SliceVolumeRole sliceRole;
            switch (role) {
            case ModelPartRole::Model: sliceRole = libslicer::SliceVolumeRole::ModelPart; break;
            case ModelPartRole::SupportEnforcer: sliceRole = libslicer::SliceVolumeRole::SupportEnforcer; break;
            case ModelPartRole::SupportBlocker: sliceRole = libslicer::SliceVolumeRole::SupportBlocker; break;
            case ModelPartRole::NegativeVolume: sliceRole = libslicer::SliceVolumeRole::NegativeVolume; break;
            case ModelPartRole::ParameterModifier: sliceRole = libslicer::SliceVolumeRole::ParameterModifier; break;
            default: result.error = "Unknown model part role"; return result;
            }
            std::optional<CapturedRequest::SurfaceColors> colors;
            if (auto state = surfaceColorsFor(
                    *document, part->getDBInstanceID())) {
                if (!state->getSurfaceColorData().empty()) colors = CapturedRequest::SurfaceColors{
                    state->getSurfaceColorData(),
                    state->getTopologyFingerprint(),
                    state->getSourceTriangleCount(), state->getRevision()};
            }
            const auto filament = GeoPlatform::Slicing::resolveModelFilamentSlot(
                *part, slicingConfig.get(), filamentCount);
            if (!filament.requestedSlotValid) {
                result.error = "Model part references a missing filament slot";
                return result;
            }
            if (!appendVolume(part->geometry().get(), part->getLocalTransform(),
                              filament.effectiveSlot, sliceRole,
                              std::move(colors))) {
                result.error = "Model part has no valid indexed mesh snapshot";
                return result;
            }
            auto& volume = model.volumes.back();
            volume.projectSemantics = part->getProjectSemantics();
            volume.surfaceAnnotations = part->getSurfaceAnnotations();
            volume.annotationsFingerprint = part->getAnnotationsTopologyFingerprint();
            volume.annotationsTriangleCount = part->getAnnotationsSourceTriangleCount();
            volume.inheritObjectFilament = part->getFilamentBindingMode() ==
                static_cast<int>(ModelFilamentBindingMode::InheritObject);
        }
        if (model.volumes.empty()) {
            result.error = "Model instance has no printable part";
            return result;
        }
        std::vector<std::shared_ptr<FiberMaskDB>> masks;
        for (auto id : document->getOwnedChildren(modelId, FiberMaskDB::kOwnerRelation)) {
            auto mask = document->getDB<FiberMaskDB>(id);
            if (!mask) {
                result.error = "Owned fiber mask is unavailable";
                return result;
            }
            masks.push_back(std::move(mask));
        }
        std::sort(masks.begin(), masks.end(), [](const auto& first, const auto& second) {
            return FiberMaskDB::precedes(*first, *second);
        });
        for (const auto& mask : masks) {
            libslicer::SliceFiberMaskInput input;
            input.id = std::to_string(mask->getDBInstanceID().getValue());
            switch (static_cast<FiberMaskDB::Shape>(mask->getShape())) {
            case FiberMaskDB::Shape::Box: input.shape = libslicer::FiberMaskShape::Box; break;
            case FiberMaskDB::Shape::Cylinder: input.shape = libslicer::FiberMaskShape::Cylinder; break;
            case FiberMaskDB::Shape::Sphere: input.shape = libslicer::FiberMaskShape::Sphere; break;
            default:
                result.error = "Fiber mask " + input.id + " has an unknown shape";
                return result;
            }
            const auto dimensions = mask->getDimensions();
            input.dimensions_mm = {double(dimensions.x), double(dimensions.y), double(dimensions.z)};
            const auto pose = mask->getTransformMatrix();
            for (int row = 0; row != 4; ++row)
                for (int column = 0; column != 4; ++column)
                    input.mask_to_object[std::size_t(row * 4 + column)] = double(pose(row, column));
            input.enabled = mask->getEnabled();
            if (input.enabled) {
                auto parameters = libslicer::Config::for_overrides(
                    captured->profile.config, libslicer::ConfigScope::FiberMask);
                const auto loaded = parameters.load_overrides(mask->getParameterOverridesJson());
                if (!loaded) {
                    result.error = "Fiber mask " + input.id + ": " + loaded.diagnostics.front().message;
                    return result;
                }
                input.settings = parameters.overrides();
            }
            model.fiberMasks.push_back(std::move(input));
        }
        if (modelId == request.supportTargetModelId) {
            model.supportEnforcerPaths = request.supportEnforcerPaths;
            supportTargetFound = true;
        }
        captured->models.push_back(std::move(model));
    }

    if (!supportTargetFound) {
        result.error = "Manual support target is not part of the slice session";
        return result;
    }
    result.request = std::move(captured);
    return result;
}

SliceSessionBuilder::Result SliceSessionBuilder::build(
    const CapturedRequest& captured,
    const std::function<bool()>& isCancelled) {
    Result result;
    if (!captured.profile.valid() || captured.models.empty()) {
        result.error = "Captured slice request is incomplete";
        return result;
    }
    const std::size_t filamentCount =
        captured.profile.selection.filament_preset_ids.size();
    if (filamentCount == 0) {
        result.error = "The active slicing profile has no filament slots";
        return result;
    }

    auto session = std::make_shared<GeoPlatform::SliceSession>();
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    session->id = "slice-" + std::to_string(milliseconds) + "-" +
        std::to_string(++g_sessionSequence);
    session->profileRevision = captured.profile.revision;
    session->sourceBedOffset = captured.sourceBedOffset;
    session->request.config = captured.profile.config;
    session->request.project_semantics = captured.plateSemantics;
    session->request.default_filament_slot = captured.defaultFilamentSlot;
    session->request.generate_gcode_3mf = captured.generateGcode3mf;
    session->request.belt_support_debug_only = captured.beltSupportDebugOnly;
    session->request.belt_support_debug_output_path =
        captured.beltSupportDebugOutputPath;
    if (session->request.belt_support_debug_only)
        session->request.generate_gcode_3mf = false;
    session->request.center_on_build_plate = false;
    session->request.objects.reserve(captured.models.size());
    session->sources.reserve(captured.models.size());

    for (const auto& model : captured.models) {
        if (cancelled(isCancelled)) {
            result.error = "Slice session preparation was cancelled";
            return result;
        }
        libslicer::SliceObjectInput object;
        object.name = model.name;
        object.project_semantics = model.projectSemantics;
        object.default_filament_slot = model.defaultFilamentSlot;
        object.transform = model.transform;
        object.support_enforcer_paths = model.supportEnforcerPaths;
        object.fiber_masks = model.fiberMasks;

        int surfaceRevision = 0;
        for (const auto& capturedVolume : model.volumes) {
            if (capturedVolume.surfaceColors) {
                const auto& colors = *capturedVolume.surfaceColors;
                const auto localFingerprint = ModelMeshSnapshot::topologyFingerprint(
                    capturedVolume.geometry, &result.error);
                if (!localFingerprint ||
                    colors.sourceTriangleCount != static_cast<int>(
                        const_cast<vtkPolyData&>(
                            capturedVolume.geometry.polyData())
                            .GetNumberOfCells()) ||
                    colors.topologyFingerprint != *localFingerprint) {
                    if (result.error.empty()) {
                        result.error =
                            "Surface colors do not match the model topology";
                    }
                    return result;
                }
            }
            if (!capturedVolume.surfaceAnnotations.empty()) {
                const auto fingerprint = ModelMeshSnapshot::topologyFingerprint(capturedVolume.geometry, &result.error);
                if (!fingerprint || *fingerprint != capturedVolume.annotationsFingerprint ||
                    capturedVolume.annotationsTriangleCount != static_cast<int>(
                        const_cast<vtkPolyData&>(capturedVolume.geometry.polyData()).GetNumberOfCells())) {
                    result.error = "Surface annotations do not match the model topology";
                    return result;
                }
            }
            libslicer::SliceVolumeInput volume;
            volume.project_semantics = capturedVolume.projectSemantics;
            volume.surface_annotations = capturedVolume.surfaceAnnotations;
            volume.inherit_object_filament = capturedVolume.inheritObjectFilament;
            volume.default_filament_slot = capturedVolume.defaultFilamentSlot;
            volume.role = capturedVolume.role;
            volume.local_transform = capturedVolume.localTransform;
            if (!ModelMeshSnapshot::appendGeometry(capturedVolume.geometry, &volume, isCancelled,
                                &result.error)) {
                return result;
            }
            if (capturedVolume.surfaceColors) {
                const auto& colors = *capturedVolume.surfaceColors;
                ManualSupportOrcaScaffold::TriangleSplittingData state;
                if (!ModelSurfaceColorCodec::decode(colors.data, &state)) {
                    result.error = "Unable to decode model surface colors";
                    return result;
                }
                for (std::size_t label = filamentCount + 1;
                     label < state.usedStates.size(); ++label) {
                    if (state.usedStates[label]) {
                        result.error = "Surface color label references a missing filament slot";
                        return result;
                    }
                }
                volume.facet_labels.roots.reserve(
                    state.trianglesToSplit.size());
                for (const auto& root : state.trianglesToSplit) {
                    if (root.triangleIdx < 0 || root.bitstreamStartIdx < 0 ||
                        static_cast<std::size_t>(root.triangleIdx) >=
                            volume.triangles.size() ||
                        static_cast<std::size_t>(root.bitstreamStartIdx) >=
                            state.bitstream.size()) {
                        result.error = "Surface color state references invalid topology";
                        return result;
                    }
                    volume.facet_labels.roots.push_back({
                        static_cast<std::uint32_t>(root.triangleIdx),
                        static_cast<std::uint32_t>(root.bitstreamStartIdx)});
                }
                volume.facet_labels.bitstream.reserve(state.bitstream.size());
                for (const bool bit : state.bitstream) {
                    volume.facet_labels.bitstream.push_back(bit ? 1u : 0u);
                }
                surfaceRevision = colors.revision;
            }
            object.volumes.push_back(std::move(volume));
        }
        session->request.objects.push_back(std::move(object));
        session->sources.push_back({
            model.modelId,
            model.meshRevision,
            surfaceRevision,
            model.geometryRevision,
            model.surfaceAnnotations});
    }

    if (!session->valid()) {
        result.error = "Constructed slice session is incomplete";
        return result;
    }
    result.session = std::move(session);
    return result;
}

SliceSessionBuilder::Result SliceSessionBuilder::build(const Request& request) {
    auto captured = capture(request);
    if (!captured) {
        return {nullptr, std::move(captured.error)};
    }
    return build(*captured.request);
}
