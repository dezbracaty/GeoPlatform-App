#pragma once

#include <ManualSupportDB.hpp>
#include <ManualSupportRelations.hpp>
#include <PrintBedPlacementUtil.hpp>

namespace PrintBedAttachedActors {

inline constexpr double layoutToleranceMm = 0.002;

template<class Visitor>
void stageMove(DBInstanceID bedId, const Vector3& oldOffset, const Vector3& newOffset,
               const std::vector<std::shared_ptr<ModelInstanceDB>>& models,
               Visitor visit, bool verifyFloatLocal = false) {
    const auto translate = [&](const std::shared_ptr<ActorDB>& actor) {
        const auto before = actor->getTransform();
        auto after = before;
        auto& matrix = after.getMatrix();
        const float from[] = {oldOffset.x, oldOffset.y, oldOffset.z};
        const float to[] = {newOffset.x, newOffset.y, newOffset.z};
        for (int axis = 0; axis < 3; ++axis) {
            if (from[axis] == to[axis]) continue;
            const float world = before.getMatrix()(axis, 3);
            const double local = double(world) - from[axis];
            matrix(axis, 3) = float(local + to[axis]);
            if (!std::isfinite(matrix(axis, 3)) ||
                std::abs(double(matrix(axis, 3)) - to[axis] - local) > layoutToleranceMm)
                throw std::runtime_error("An actor cannot retain its plate-local transform");
        }
        if (!matrix.allFinite()) throw std::runtime_error("Invalid print plate actor transform");

        const bool changed = after != before;
        if (verifyFloatLocal) {
            // ActorDB skips equivalent matrices, and slicing reads float
            // plate-local coordinates after subtracting the bed offset.
            for (int axis = 0; axis < 3; ++axis) {
                if (from[axis] == to[axis]) continue;
                const float world = before.getMatrix()(axis, 3);
                const float previous = world - from[axis];
                const float next = (changed ? matrix(axis, 3) : world) - to[axis];
                if (!std::isfinite(previous) || !std::isfinite(next) ||
                    std::abs(double(next) - previous) > layoutToleranceMm)
                    throw std::runtime_error("An actor cannot retain its plate-local transform");
            }
        }
        if (changed) visit(actor, before, after);
    };

    for (const auto& model : models) {
        if (model->getParentPrintBedDBId() != bedId) continue;
        translate(model);
        if (const auto support = ManualSupportRelations::findForModel(model->getDBInstanceID()))
            translate(support);
    }
}

} // namespace PrintBedAttachedActors
