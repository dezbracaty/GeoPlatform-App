#include "CopyPasteHandler.hpp"
#include <AppDBTypes.hpp>
#include "InteractionRegistration.hpp"

REGISTER_INTERACTION_ACTION(CopyPasteHandler, "edit.copy", "edit.paste")
#include "ActionHandlerRegistry.hpp"
#include <DocumentManager.hpp>
#include "SelectionBridge.hpp"
#include "ViewportInputRouter.hpp"
#include "ViewportCoordinateSystem.hpp"
#include "WindowDB.hpp"
#include "ModelCreationUtil.hpp"
#include "ModelPositionUtil.hpp"
#include <PrintBedCollisionDetector.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <ManualSupportDB.hpp>
#include <ManualSupportRelations.hpp>
#include <NotificationManager.h>
#include "Foundation/Log.h"
#include <ActorDB.hpp>
#include <DBCopyService.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelGraphUtil.hpp>
#include <transdb.h>
#include <QGuiApplication>
#include <QPainterPath>
#include <QScopeGuard>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_set>

// 静态剪贴板定义
std::vector<DBInstanceID> CopyPasteHandler::s_copiedObjectIds;

CopyPasteHandler::CopyPasteHandler(QObject* parent)
    : StandardActionHandler(parent) {
}

ActionState CopyPasteHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);

    QString actionCode = context->getActionCode();

    // LOG_DEBUG("CopyPasteHandler::onEnter() - 动作代码: {}", actionCode.toStdString());

    if (actionCode == "edit.copy") {
        // LOG_DEBUG("执行复制操作");
        copySelectedModels();
    } else if (actionCode == "edit.paste") {
        // LOG_DEBUG("执行粘贴操作");
        pasteModels(*context);
    } else {
        LOG_WARN("Unknown copy-paste action: {}", actionCode.toStdString());
    }
    return ActionState::FinishedAndExit;
}

void CopyPasteHandler::copySelectedModels() {
    auto* selectionBridge = SelectionBridge::instance();
    if (!selectionBridge) {
        m_context->setError(ActionErrorCode::SystemUnavailable, "SelectionBridge not available");
        LOG_WARN("SelectionBridge not available");
        return;
    }

    if (!selectionBridge->hasSelection()) {
        m_context->setResult(QVariantMap{{"copiedCount", 0}});
        LOG_DEBUG("No models selected for copying");
        return;
    }

    // 直接保存选中对象的ID - 就这么简单！
    s_copiedObjectIds = selectionBridge->getSelectedIds();
    m_context->setResult(QVariantMap{{"copiedCount", static_cast<int>(s_copiedObjectIds.size())}});

    LOG_INFO("已复制 {} 个对象到剪贴板", s_copiedObjectIds.size());
}

namespace {
using Bounds = ActorDB::BoundingBox;
using Occupied = std::vector<ModelPositionUtil::ExistingObject>;

struct PasteItem {
    DBInstanceID id;
    Transform transform;
    Bounds bounds;
};

struct PasteGroup {
    DBInstanceID sourceBed;
    Vector3 sourceOffset;
    Bounds bounds;
    std::vector<PasteItem> items;
};

bool finite(const Vector3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

void extendBounds(Bounds& bounds, const Bounds& next) {
    if (!bounds.valid) {
        bounds = next;
        return;
    }
    bounds.min = {std::min(bounds.min.x, next.min.x), std::min(bounds.min.y, next.min.y),
                  std::min(bounds.min.z, next.min.z)};
    bounds.max = {std::max(bounds.max.x, next.max.x), std::max(bounds.max.y, next.max.y),
                  std::max(bounds.max.z, next.max.z)};
}

std::optional<Vector3> pointerOnBed(DocumentManager& document, float surfaceZ) {
    auto* input = ViewportInputRouter::getInstance();
    const DBInstanceID viewId(input->lastInputViewId());
    const auto pointer = input->pointerPosition(viewId.getValue());
    if (!pointer || !std::isfinite(pointer->x()) || !std::isfinite(pointer->y()))
        return std::nullopt;

    const auto view = document.getDB<WindowDB>(viewId);
    const auto coordinates = view ? view->getCoordinateSystem() : nullptr;
    if (!coordinates) return std::nullopt;
    const auto viewport = coordinates->getLogicalViewportSize();
    if (pointer->x() < 0 || pointer->y() < 0 ||
        pointer->x() >= viewport.x || pointer->y() >= viewport.y)
        return std::nullopt;

    const auto ray = coordinates->rayFromScreen(*pointer);
    if (!finite(ray.origin) || !finite(ray.direction) || std::abs(ray.direction.z) < 1e-6f)
        return std::nullopt;
    const float distance = (surfaceZ - ray.origin.z) / ray.direction.z;
    const auto point = ray.origin + ray.direction * distance;
    if (distance < 0 || !finite(point)) return std::nullopt;
    return point;
}

ModelPositionUtil::ExistingObject footprint(const Bounds& bounds) {
    const auto center = bounds.getCenter();
    const auto size = bounds.getSize();
    return {{center.x, center.y, 0}, {size.x, size.y, 0}};
}

bool fits(const Bounds& bounds, const PrintBedCollisionDetector::BuildVolume& volume,
          const QPainterPath& printableArea, const Occupied& occupied) {
    if (PrintBedCollisionDetector::detect(bounds, volume) != PrintBedDB::CollisionNone)
        return false;
    if (!printableArea.isEmpty()) {
        QPainterPath rectangle;
        rectangle.addRect(QRectF(QPointF(bounds.min.x, bounds.min.y),
                                 QPointF(bounds.max.x, bounds.max.y)));
        if (!rectangle.subtracted(printableArea).isEmpty()) return false;
    }
    const auto object = footprint(bounds);
    return std::none_of(occupied.begin(), occupied.end(), [&](const auto& other) {
        return ModelPositionUtil::checkBoundingBoxOverlap(object.position, object.size,
                                                         other.position, other.size);
    });
}

std::optional<std::vector<PasteItem>> placeGroups(
    const std::vector<PasteGroup>& groups, const PrintBedDB& bed,
    const PrintBedCollisionDetector::BuildVolume& volume, const QPainterPath& printableArea,
    Occupied occupied, std::optional<Vector3> pointer) {
    std::vector<PasteItem> placement;
    const ModelPositionUtil::PlacementArea area{bed.getWidth(), bed.getHeight(),
        PrintBedPlacementUtil::plateToScene(bed, bed.getCenter())};
    for (const auto& group : groups) {
        const auto localCenter = group.bounds.getCenter();
        const auto size = group.bounds.getSize();
        const auto offsetAt = [&](const Vector3& point) {
            return Vector3(point.x - localCenter.x, point.y - localCenter.y,
                           volume.minZ - group.bounds.min.z);
        };
        const auto fitsAt = [&](const Vector3& offset) {
            return std::all_of(group.items.begin(), group.items.end(), [&](const PasteItem& item) {
                return fits({item.bounds.min + offset, item.bounds.max + offset, true},
                            volume, printableArea, occupied);
            });
        };

        auto offset = pointer ? offsetAt(*pointer) : Vector3{};
        if (!pointer || !fitsAt(offset)) {
            // Locked plates permit an explicit drop, but do not auto-arrange.
            if (bed.getLocked() || size.x > area.width || size.y > area.height)
                return std::nullopt;
            const auto candidate = ModelPositionUtil::findAvailablePosition(size, occupied, area);
            offset = offsetAt(candidate);
            // The legacy search returns its starting point even when it finds no space.
            if (!fitsAt(offset)) return std::nullopt;
        }
        pointer.reset();
        for (auto item : group.items) {
            item.transform.setPosition(item.transform.getPosition() + offset);
            item.bounds.min = item.bounds.min + offset;
            item.bounds.max = item.bounds.max + offset;
            occupied.push_back(footprint(item.bounds));
            placement.push_back(std::move(item));
        }
    }
    return placement;
}
}

void CopyPasteHandler::pasteModels(ActionContext& context) {
    if (s_copiedObjectIds.empty()) return;
    auto* document = DocumentManager::instance();
    const auto bed = ModelCreationUtil::resolvePrintBed();
    const auto reject = [&](const QString& message) {
        LOG_WARN("Paste rejected: {}", message.toStdString());
        context.setError(ActionErrorCode::ContractValidation, message);
        if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
            NotificationManager::instance()->showWarning(tr("Paste"), message);
    };
    if (!document || !bed) {
        reject(tr("No active print plate is available."));
        return;
    }
    const auto targetId = bed->getDBInstanceID();

    std::vector<DBInstanceID> graphRoots;
    std::unordered_set<DBInstanceID> selectedInstances;
    std::optional<std::vector<PasteItem>> placement;
    try {
        std::vector<PasteGroup> groups;
        for (const auto& id : s_copiedObjectIds) {
            const auto actor = document->getDB<ActorDB>(id);
            if (!actor) continue;
            const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(actor);
            const auto object = model ? model->object() : nullptr;
            if (model && !object) throw std::runtime_error("Model instance has no owning object");
            const auto root = object ? object->getDBInstanceID() : id;
            if (std::find(graphRoots.begin(), graphRoots.end(), root) == graphRoots.end())
                graphRoots.push_back(root);
            if (model) selectedInstances.insert(id);

            const auto sourceId = model ? model->getParentPrintBedDBId() : DBInstanceID{};
            auto group = std::find_if(groups.begin(), groups.end(), [sourceId](const PasteGroup& entry) {
                return entry.sourceBed == sourceId;
            });
            if (group == groups.end()) {
                const auto sourceBed = document->getDB<PrintBedDB>(sourceId);
                const auto sourceOffset = sourceBed ? PrintBedPlacementUtil::sceneOffset(*sourceBed) : Vector3{};
                groups.push_back({sourceId, sourceOffset, {}, {}});
                group = std::prev(groups.end());
            }
            auto bounds = actor->worldBounds();
            if (!bounds.valid || !finite(bounds.min) || !finite(bounds.max))
                throw std::runtime_error("Copied actor has no valid world bounds");
            bounds.min = bounds.min - group->sourceOffset;
            bounds.max = bounds.max - group->sourceOffset;
            auto transform = actor->getTransform();
            transform.setPosition(transform.getPosition() - group->sourceOffset);
            extendBounds(group->bounds, bounds);
            group->items.push_back({id, transform, bounds});
        }
        if (groups.empty()) return;

        Occupied occupied;
        for (const auto& entry : document->getDBInstancesByType(AppDBTypes::MODEL_INSTANCE_DB)) {
            const auto instance = std::dynamic_pointer_cast<ModelInstanceDB>(entry);
            if (!instance || instance->getParentPrintBedDBId() != targetId) continue;
            const auto bounds = instance->worldBounds();
            if (bounds.valid && finite(bounds.min) && finite(bounds.max))
                occupied.push_back(footprint(bounds));
        }

        const auto volume = PrintBedCollisionDetector::buildVolume(*bed);
        QPainterPath printableArea;
        const auto polygon = bed->getPrintableArea();
        if (polygon.size() >= 3) {
            const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
            printableArea.moveTo(polygon.front().x + offset.x, polygon.front().y + offset.y);
            for (const auto& point : polygon)
                printableArea.lineTo(point.x + offset.x, point.y + offset.y);
            printableArea.closeSubpath();
        }
        auto pointer = pointerOnBed(*document, volume.minZ);
        if (pointer && (pointer->x < volume.minX || pointer->x > volume.maxX ||
                        pointer->y < volume.minY || pointer->y > volume.maxY ||
                        (!printableArea.isEmpty() && !printableArea.contains(QPointF(pointer->x, pointer->y)))))
            pointer.reset();
        placement = placeGroups(groups, *bed, volume, printableArea, occupied, pointer);
        if (!placement && pointer && groups.size() > 1)
            placement = placeGroups(groups, *bed, volume, printableArea, std::move(occupied), std::nullopt);
        if (!placement) {
            reject(bed->getLocked() ? tr("The active print plate is locked. Choose a free spot on the plate.")
                                    : tr("There is not enough free space on the active print plate."));
            return;
        }
    } catch (const std::exception& error) {
        reject(QString::fromUtf8(error.what()));
        return;
    }

    // Document notifications retain raw pointers until the transaction drains.
    std::vector<std::shared_ptr<AutoRegisterDB>> retained;
    const auto retention = document->addChangeListener([&](const auto& change) {
        if (change.changeType == ChangeType::OBJECT_CREATED)
            if (auto object = document->getDBInstance(change.id)) retained.push_back(std::move(object));
    });
    const auto stopRetention = qScopeGuard([&] { document->removeChangeListener(retention); });
    auto& history = TransactionManager::instance();
    const auto previousCommit = history.getUndoTransactionSummary().id;
    TransactionGuard guard("Paste Objects");
    try {
        // Copy the owning graph once, including shared parts, then retain only
        // the selected instances from each copied object.
        DBCopyService copyService(*document);
        const DBCopyResult copyResult = copyService.copy(graphRoots);
        if (!copyResult.success) throw std::runtime_error(copyResult.error);
        for (const auto& graphRoot : graphRoots) {
            const auto object = document->getDB<ModelObjectDB>(graphRoot);
            if (!object) continue;
            for (const auto& instance : object->instances()) {
                const auto id = instance->getDBInstanceID();
                if (selectedInstances.count(id)) continue;
                std::string error;
                if (!ModelGraphUtil::removeInstance(copyResult.idMap.at(id), &error))
                    throw std::runtime_error("Cannot exclude an unselected copied instance: " + error);
            }
        }
        for (const auto& item : *placement) {
            const auto cloned = document->getDB<ActorDB>(copyResult.idMap.at(item.id));
            if (!cloned) throw std::runtime_error("Copied object is not an actor");
            if (const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(cloned)) {
                if (const auto support = ManualSupportRelations::findForModel(model->getDBInstanceID()))
                    support->setPosition(support->getPosition() +
                                         (item.transform.getPosition() - model->getPosition()));
                model->setParentPrintBedDBId(targetId);
            }
            cloned->setTransform(item.transform);
        }
        guard.commit();
        LOG_INFO("Pasted {} actors on print plate {}", placement->size(), targetId.getValue());
    } catch (...) {
        if (history.getUndoTransactionSummary().id != previousCommit) {
            guard.commit();
            document->flushPendingChanges();
            LOG_WARN("Paste completed, but a document observer failed");
            return;
        }
        guard.rollback();
        document->rebuildRelationsFromReferenceFields();
        document->flushPendingChanges();
        try { throw; }
        catch (const std::exception& error) { reject(QString::fromUtf8(error.what())); }
        catch (...) { reject(tr("Could not paste the selected objects.")); }
    }
}
