#include "InteractionRegistration.hpp"
#include <AppDBTypes.hpp>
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

    Q_INVOKABLE QString plateAt(qulonglong view, const QPointF& position) const {
        const auto bed = interactionPickService().pickPrintBedForView(DBInstanceID(view), position.toPoint());
        return bed.isValid() ? bed.toQString() : QString{};
    }

    Q_INVOKABLE QVariantMap buttonAt(qulonglong view, const QPointF& position) const {
        static const bool timing = qEnvironmentVariableIsSet("GEOPLATFORM_AUTO_ORIENT_TIMING");
        const auto started = timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const auto target = targetAt(DBInstanceID(view), position);
        if (!target) return {{"hit", false}};

        if (timing && target->target.button == PrintBedToolbar::Button::Orient) {
            LOG_INFO("[ORIENT TIMING] hit ns={} bed={} x={} y={}",
                std::chrono::duration_cast<std::chrono::nanoseconds>(started.time_since_epoch()).count(),
                target->target.bed.getValue(), position.x(), position.y());
        }
        return {{"hit", true}, {"printBedId", target->target.bed.toQString()},
                {"actionCode", actionCode(target->target.button)}};
    }

    Q_INVOKABLE bool exceedsDragThreshold(const QPointF& start, const QPointF& current) const {
        return PanRotateBGHandler::exceedsDragThreshold(start, current);
    }

    Q_INVOKABLE QVariantMap updateHover(qulonglong view, const QPointF& position) const {
        const DBInstanceID viewId(view);
        const auto target = targetAt(viewId, position);
        PrintBedToolbar::setHover(viewId, target ? std::optional(target->target) : std::nullopt);
        if (!target) return {{"hit", false}};
        return {{"hit", true}, {"printBedId", target->target.bed.toQString()},
                {"actionCode", actionCode(target->target.button)}, {"locked", target->locked}};
    }

    Q_INVOKABLE void clearHover(qulonglong view) const {
        PrintBedToolbar::setHover(DBInstanceID(view), {});
    }

private:
    struct Hit {
        PrintBedToolbar::Target target;
        bool locked;
    };

    static QString actionCode(PrintBedToolbar::Button button) {
        using Button = PrintBedToolbar::Button;
        switch (button) {
        case Button::Add: return QStringLiteral("plate.add");
        case Button::Delete: return QStringLiteral("plate.delete");
        case Button::Orient: return QStringLiteral("model.autoOrient");
        case Button::Lock: return QStringLiteral("plate.toggle_lock");
        case Button::EditName: return QStringLiteral("plate.rename");
        case Button::MoveFront: return QStringLiteral("plate.move_to_front");
        }
        return {};
    }

    std::optional<Hit> targetAt(
        DBInstanceID viewId, const QPointF& position) const {
        const auto& pickService = interactionPickService();
        if (!PrintBedToolbar::enabledForRole(pickService.roleForView(viewId))) return {};

        ViewportProjectionSnapshot projection;
        const auto ray = pickService.cpuRayForView(viewId, position, &projection);
        if (!ray) return {};
        const auto size = projection.logicalSize();
        if (!(position.x() >= 0 && position.y() >= 0 &&
              position.x() < size.x && position.y() < size.y)) return {};
        if (std::abs(ray->direction.z) <= 1e-6f) return {};

        std::optional<Hit> hit;
        float nearest = std::numeric_limits<float>::infinity();
        auto* document = DocumentManager::instance();
        for (const auto& entry : document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB)) {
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
                if (distance == nearest && hit && !PrintBedToolbar::tiePrecedes(candidate, hit->target))
                    continue;
                const bool locked = candidate.button == PrintBedToolbar::Button::Lock && bed->getLocked();
                if (PrintBedToolbar::covers(candidate.button, u, v, locked)) {
                    nearest = distance;
                    hit = Hit{candidate, locked};
                }
            }
        }
        return hit;
    }
};

REGISTER_INTERACTION_QML_SINGLETON_CUSTOM(PrintBedToolbarInput, "PrintBedToolbarInput",
                                          &PrintBedToolbarInput::create)

#include "PrintBedToolbarInput.moc"
