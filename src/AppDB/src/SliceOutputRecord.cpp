#include "ModelPartDB.hpp"
#include "SliceOutputRecord.hpp"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <PrintBedPlacementUtil.hpp>
#include <algorithm>

namespace GeoPlatform {
TemporaryPrintOutput::TemporaryPrintOutput(QString filePath)
    : path(QFileInfo(filePath).canonicalFilePath().isEmpty() ? QFileInfo(filePath).absoluteFilePath() : QFileInfo(filePath).canonicalFilePath()) {}
TemporaryPrintOutput::~TemporaryPrintOutput() { if (!path.isEmpty()) QFile::remove(path); }

QString SliceOutputRecord::fileIdentity(const QString& path) {
    if (path.isEmpty()) return {};
    QFileInfo info(path);
    auto result = info.canonicalFilePath();
    if (result.isEmpty()) result = QDir::cleanPath(info.absoluteFilePath());
#ifdef Q_OS_WIN
    result = result.toCaseFolded();
#endif
    return result;
}
bool SliceOutputRecord::readable(const QString& path) {
    if (path.isEmpty() || !QFileInfo(path).isFile()) return false;
    QFile file(path);
    return file.open(QIODevice::ReadOnly);
}
std::shared_ptr<TemporaryPrintOutput> SliceOutputRecord::leaseFor(const QString& path) const {
    const auto identity = fileIdentity(path);
    if (identity.isEmpty()) return {};
    for (const auto* artifact : {&gcode, &package})
        if (artifact->lease && fileIdentity(artifact->lease->path) == identity) return artifact->lease;
    return {};
}
void SliceOutputRecord::setArtifacts(const QString& gcodePath, bool temporaryGcode,
    const QString& packagePath, bool temporaryPackage, const std::shared_ptr<const SliceOutputRecord>& previous,
    const std::function<std::shared_ptr<TemporaryPrintOutput>(const QString&)>& findLease) {
    const auto artifact = [&](const QString& path, bool owned) {
        SliceOutputArtifact result;
        result.path = path;
        result.lease = previous ? previous->leaseFor(path) : nullptr;
        if (!result.lease && findLease) result.lease = findLease(path);
        if (!result.lease) result.lease = leaseFor(path);
        if (!result.lease && owned && !path.isEmpty()) result.lease = std::make_shared<TemporaryPrintOutput>(path);
        return result;
    };
    gcode = artifact(gcodePath, temporaryGcode);
    package = artifact(packagePath, temporaryPackage);
}
bool SliceOutputRecord::isModelSlice() const {
    return sourceScope == ToolpathPreviewSourceScope::SingleModel ||
           sourceScope == ToolpathPreviewSourceScope::Plate;
}

bool SliceOutputRecord::hasValidSourceTransforms() const {
    if (!isModelSlice() || !sourceTransforms || sourceModelIds.empty() ||
        sourceTransforms->size() != sourceModelIds.size()) return false;
    if (sourceBedOffset &&
        !std::all_of(sourceBedOffset->begin(), sourceBedOffset->end(), [](double v) { return std::isfinite(v); }))
        return false;
    for (std::size_t index = 0; index < sourceModelIds.size(); ++index) {
        const auto& source = (*sourceTransforms)[index];
        if (!source.modelId.isValid() || source.modelId != sourceModelIds[index] ||
            !std::all_of(source.matrix.begin(), source.matrix.end(), [](double v) { return std::isfinite(v); }))
            return false;
    }
    return true;
}

bool SliceOutputRecord::matchesSourceTransforms() const {
    if (!sourceTransforms) return true;
    if (!hasValidSourceTransforms()) return false;

    auto* document = DocumentManager::instance();
    if (sourceBedOffset) {
        const auto bed = document->getDB<PrintBedDB>(printBedId);
        if (!bed) return false;
        try {
            const auto live = PrintBedPlacementUtil::sceneOffset(*bed);
            if (*sourceBedOffset != std::array<double, 3>{live.x, live.y, live.z}) return false;
        } catch (const std::invalid_argument&) {
            return false;
        }
    }
    for (const auto& source : *sourceTransforms) {
        const auto model = document->getDB<ModelInstanceDB>(source.modelId);
        if (!model || model->getParentPrintBedDBId() != printBedId) return false;
        if (source.geometryRevision && model->geometryRevision() != source.geometryRevision) return false;
        if (source.surfaceAnnotations) {
            const auto parts = model->parts();
            if (parts.size() != source.surfaceAnnotations->size()) return false;
            for (std::size_t index = 0; index < parts.size(); ++index)
                if (!parts[index] || parts[index]->getSurfaceAnnotations() != (*source.surfaceAnnotations)[index])
                    return false;
        }
        try {
            const auto live = PrintBedPlacementUtil::instancePlateMatrix(*model);
            if (!live.allFinite()) return false;
            for (int row = 0; row < 4; ++row)
                for (int col = 0; col < 4; ++col)
                    if (std::abs(live(row, col) - source.matrix[row * 4 + col]) >= 1e-6f)
                        return false;
        } catch (const std::invalid_argument&) {
            return false;
        }
    }
    return true;
}

bool SliceOutputRecord::validate(QString* error) {
    if (!readable(gcode.path)) {
        if (error) *error = QStringLiteral("The generated G-code output is missing or unreadable: %1").arg(gcode.path);
        return false;
    }
    if (!package.path.isEmpty() && !readable(package.path)) {
        warnings << QStringLiteral("The optional G-code 3MF output is unavailable: %1").arg(package.path);
        package.path.clear(); // Keep its lease until this record releases it.
    }
    return true;
}
}
