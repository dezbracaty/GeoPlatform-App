#pragma once

#include <AppDBTypes.hpp>

#include "ModelInstanceDB.hpp"
#include "PrintBedDB.hpp"
#include <DocumentManager.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

// Model instances retain scene-world transforms. A bed's fixed display
// translation is removed exactly once at the slicing boundary.
namespace PrintBedPlacementUtil {
inline float defaultGap(float width) { return width * 0.2f; }
inline Vector3 sceneOffset(const PrintBedDB& bed) {
    const auto matrix = bed.getTransformMatrix();
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            if (!std::isfinite(matrix(row, column)))
                throw std::invalid_argument("Print bed display transform is not finite");
            if (column == 3 && row < 3) continue;
            if (std::abs(matrix(row, column) - (row == column ? 1.0f : 0.0f)) > 1e-6f)
                throw std::invalid_argument("Print bed display transform must be a translation");
        }
    }
    return {matrix(0, 3), matrix(1, 3), matrix(2, 3)};
}
inline Vector3 plateToScene(const PrintBedDB& bed, const Vector3& point) {
    return point + sceneOffset(bed);
}
inline Vector3 sceneToPlate(const PrintBedDB& bed, const Vector3& point) {
    return point - sceneOffset(bed);
}
inline double leftEdge(const PrintBedDB& bed) {
    return double(sceneOffset(bed).x) + bed.getOrigin().x;
}

// Both the GUI document and the renderer's read view supply registered actors.
template<class Bed, class Entries>
std::vector<std::shared_ptr<Bed>> physicalOrder(const Entries& entries) {
    struct Row {
        std::shared_ptr<Bed> bed;
        double left;
    };
    std::vector<Row> rows;
    for (const auto& entry : entries) {
        auto bed = std::dynamic_pointer_cast<Bed>(entry);
        if (!bed || !bed->getTemplateDB()) continue;
        double left = std::numeric_limits<double>::infinity();
        try {
            const auto value = leftEdge(*bed);
            if (std::isfinite(value)) left = value;
        } catch (const std::invalid_argument&) {
            // Keep malformed beds discoverable so layout edits can reject them.
        }
        rows.push_back({std::move(bed), left});
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.left != b.left) return a.left < b.left;
        return a.bed->getDBInstanceID() < b.bed->getDBInstanceID();
    });
    std::vector<std::shared_ptr<Bed>> result;
    result.reserve(rows.size());
    for (auto& row : rows) result.push_back(std::move(row.bed));
    return result;
}

inline auto physicalOrder(const DocumentManager& document) {
    return physicalOrder<PrintBedDB>(document.getDBInstancesByType(AppDBTypes::PRINT_BED_DB));
}
inline Transform::Matrix4 instancePlateMatrix(const ModelInstanceDB& instance) {
    auto matrix = instance.getTransformMatrix();
    auto* document = DocumentManager::instance();
    const auto bed = document
        ? document->getDB<PrintBedDB>(instance.getParentPrintBedDBId()) : nullptr;
    if (!bed) throw std::invalid_argument("Model instance is not assigned to a print bed");
    const auto offset = sceneOffset(*bed);
    matrix(0, 3) -= offset.x;
    matrix(1, 3) -= offset.y;
    matrix(2, 3) -= offset.z;
    return matrix;
}
} // namespace PrintBedPlacementUtil
