#include "InteractionRegistration.hpp"
#include "InteractionRuntime.hpp"
#include "PanRotateBGHandler.hpp"
#include "PickService.hpp"
#include "../../PrintWorkspace/PrintBedToolbar.hpp"

#include <ViewportCoordinateSystem.hpp>
#include <Foundation/Log.h>
#include <chrono>
#include <QVariantMap>
#include <cmath>
#include <limits>

class PrintBedToolbarInput : public QObject {
    Q_OBJECT

public:
    static QObject* create(QQmlEngine*, QJSEngine*) { return new PrintBedToolbarInput; }

    Q_INVOKABLE QVariantMap buttonAt(qulonglong view, const QPointF& position) const {
        static const bool timing = qEnvironmentVariableIsSet("GPLATFORM_AUTO_ORIENT_TIMING");
        const auto started = timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const auto target = targetAt(DBInstanceID(view), position);
        if (!target) return {{"hit", false}};

        QString actionCode;
        if (target->button == PrintBedToolbar::Button::Add) actionCode = QStringLiteral("plate.add");
        if (target->button == PrintBedToolbar::Button::Delete) actionCode = QStringLiteral("plate.delete");
        if (target->button == PrintBedToolbar::Button::Lock) actionCode = QStringLiteral("plate.toggle_lock");
        if (target->button == PrintBedToolbar::Button::EditName) actionCode = QStringLiteral("plate.rename");
        if (target->button == PrintBedToolbar::Button::MoveFront) actionCode = QStringLiteral("plate.move_to_front");
        if (target->button == PrintBedToolbar::Button::Orient) {
            actionCode = QStringLiteral("model.autoOrient");
            if (timing)
                LOG_INFO("[ORIENT TIMING] hit ns={} bed={} x={} y={}",
                    std::chrono::duration_cast<std::chrono::nanoseconds>(started.time_since_epoch()).count(),
                    target->bed.getValue(), position.x(), position.y());
        }
        return {{"hit", true}, {"printBedId", target->bed.toQString()}, {"actionCode", actionCode}};
    }

    Q_INVOKABLE bool exceedsDragThreshold(const QPointF& start, const QPointF& current) const {
        return PanRotateBGHandler::exceedsDragThreshold(start, current);
    }

    Q_INVOKABLE bool updateHover(qulonglong view, const QPointF& position) const {
        const DBInstanceID viewId(view);
        const auto target = targetAt(viewId, position);
        PrintBedToolbar::setHover(viewId, target);
        return target.has_value();
    }

    Q_INVOKABLE void clearHover(qulonglong view) const {
        PrintBedToolbar::setHover(DBInstanceID(view), {});
    }

private:
    std::optional<PrintBedToolbar::Target> targetAt(
        DBInstanceID viewId, const QPointF& position) const {
        using namespace GPlatform::Rendering;
        const auto& pickService = interactionPickService();
        if (!supportsRendererRole(RendererRoleSets::PrepareAndPreview,
                                  pickService.roleForView(viewId))) return {};

        ViewportProjectionSnapshot projection;
        const auto ray = pickService.cpuRayForView(viewId, position, &projection);
        if (!ray) return {};
        const auto size = projection.logicalSize();
        if (!(position.x() >= 0 && position.y() >= 0 &&
              position.x() < size.x && position.y() < size.y)) return {};
        if (std::abs(ray->direction.z) <= 1e-6f) return {};

        std::optional<PrintBedToolbar::Target> hit;
        float nearest = std::numeric_limits<float>::infinity();
        auto* document = DocumentManager::instance();
        for (const auto& entry : document->getDBInstancesByType(TypeID::PRINT_BED_DB)) {
            const auto bed = std::dynamic_pointer_cast<PrintBedDB>(entry);
            if (!bed || !bed->getVisible()) continue;
            const auto quads = PrintBedToolbar::geometry(*bed);
            if (!quads) continue;

            const float distance = ((*quads)[0][0].z - ray->origin.z) / ray->direction.z;
            if (!std::isfinite(distance) || distance < 0.0f || distance > nearest) continue;
            const auto point = ray->origin + ray->direction * distance;
            const auto clip = projection.clipFromWorld(point);
            if (clip.w <= 0.0f || clip.z > clip.w) continue;

            for (std::size_t i = 0; i < quads->size(); ++i) {
                const auto& quad = (*quads)[i];
                const auto u = (point.x - quad[0].x) / (quad[2].x - quad[0].x);
                const auto v = (point.y - quad[0].y) / (quad[2].y - quad[0].y);
                const PrintBedToolbar::Target candidate{bed->getDBInstanceID(),
                                                        PrintBedToolbar::buttonSlots[i].button};
                if (distance == nearest && hit && !PrintBedToolbar::tiePrecedes(candidate, *hit))
                    continue;
                if (PrintBedToolbar::covers(candidate.button, u, v,
                        candidate.button == PrintBedToolbar::Button::Lock && bed->getLocked())) {
                    nearest = distance;
                    hit = candidate;
                }
            }
        }
        return hit;
    }
};

REGISTER_INTERACTION_QML_SINGLETON_CUSTOM(PrintBedToolbarInput, "PrintBedToolbarInput",
                                          &PrintBedToolbarInput::create)

#include "PrintBedToolbarInput.moc"
