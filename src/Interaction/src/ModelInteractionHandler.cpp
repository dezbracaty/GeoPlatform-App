#include <SlicingPreviewBridge.hpp>
#include <AppDBTypes.hpp>
#include "ModelInteractionHandler.hpp"
#include "InteractionRegistration.hpp"

REGISTER_PERSISTENT_INTERACTION_ACTION(
    ModelInteractionHandler,
    "interaction.model",
    "selection.pick",
    "selection.clear",
    "modelInteraction.suspendSelectionInput",
    "modelInteraction.resumeSelectionInput",
    "modelInteraction.cancelDrag")

#include "AIDescriptorHelper.hpp"
#include "ActionManager.hpp"
#include "InteractionRuntime.hpp"
#include "PanRotateBGHandler.hpp"
#include "PickService.hpp"
#include "SelectionBridge.hpp"

#include <ActorDB.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelPartDB.hpp>
#include <ModelGraphUtil.hpp>
#include <DocumentManager.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <SelectionBoxWidgetDB.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <WindowDB.hpp>

#include "Foundation/Log.h"

#include <QGuiApplication>
#include <QStyleHints>
#include <QVariantList>

#include <algorithm>
#include <cmath>

namespace {

constexpr float kRayEpsilon = 1e-6f;
constexpr float kPositionEpsilon = 1e-5f;
constexpr float kSnapStepMillimeters = 1.0f;
constexpr int kNewSelectionDragThreshold = 5;

bool nearlyEqual(float lhs, float rhs) {
    return std::abs(lhs - rhs) <= kPositionEpsilon;
}

bool directDragModifierAllowed(Qt::KeyboardModifiers modifiers) {
    constexpr auto disallowed = Qt::ControlModifier |
        Qt::AltModifier | Qt::MetaModifier;
    return !(modifiers & disallowed);
}

int dragThreshold() {
    return QGuiApplication::styleHints()
        ? QGuiApplication::styleHints()->startDragDistance()
        : 10;
}

bool containsId(const std::vector<DBInstanceID>& ids, DBInstanceID id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

std::vector<DBInstanceID> parseModelIds(const QVariantMap& params) {
    std::vector<DBInstanceID> ids;
    const auto append = [&ids](int rawId) {
        if (rawId != 0) {
            ids.emplace_back(rawId);
        }
    };
    append(params.value("modelId", params.value("dbId", 0)).toInt());
    const auto appendList = [&append](const QVariantList& values) {
        for (const auto& value : values) {
            append(value.toInt());
        }
    };
    appendList(params.value("modelIds").toList());
    appendList(params.value("dbIds").toList());
    std::sort(ids.begin(), ids.end(), [](DBInstanceID lhs, DBInstanceID rhs) {
        return lhs.getValue() < rhs.getValue();
    });
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

} // namespace

bool ModelInteractionHandler::BlankClickCandidate::hasDragged(const QPointF& position) const {
    return printBedId.isValid()
        ? PanRotateBGHandler::exceedsDragThreshold(pressPosition, position)
        : (position.toPoint() - pressPosition.toPoint()).manhattanLength() >= dragThreshold();
}

ModelInteractionHandler::ModelInteractionHandler(QObject* parent)
    : IActionHandlerBase(parent) {
    connect(SelectionBridge::instance(), &SelectionBridge::activeTargetChanged, this, [this] {
        if (m_drag.armed && !draggedActorIsStillSelected()) finishDrag(false);
        hideSelectionVisuals();
        if (isActive() && !m_selectionInputSuspended) restoreSelectionVisuals();
    });
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive) {
            m_blankClick.reset();
            finishDrag(false);
        }
    });
    connect(qGuiApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow*) {
        m_blankClick.reset();
        finishDrag(false);
    });
}

ModelInteractionHandler::~ModelInteractionHandler() {
    finishDrag(false);
}

bool ModelInteractionHandler::supportsEnvironment(
    const QString& environment) const {
    return environment == QStringLiteral("normal") ||
           environment == QStringLiteral("editing");
}

ActionState ModelInteractionHandler::onEnter(
    std::shared_ptr<ActionContext> context) {
    setActive(true);
    restoreSelectionVisuals();
    handleAction(context);
    return ActionState::FinishedAndKeepActive;
}

ActionState ModelInteractionHandler::onEnterForAI(
    std::shared_ptr<ActionContext> context) {
    setActive(true);
    restoreSelectionVisuals();
    handleAction(context);
    return ActionState::FinishedAndKeepActive;
}

void ModelInteractionHandler::handleAction(
    const std::shared_ptr<ActionContext>& context) {
    if (!context || context->getActionCode() == "interaction.model") {
        LOG_INFO("ModelInteractionHandler activated");
        return;
    }

    const QString actionCode = context->getActionCode();
    if (actionCode == "modelInteraction.suspendSelectionInput") {
        m_selectionInputSuspended = true;
        m_blankClick.reset();
        finishDrag(false);
        return;
    }
    if (actionCode == "modelInteraction.resumeSelectionInput") {
        m_selectionInputSuspended = false;
        return;
    }
    if (actionCode == "modelInteraction.cancelDrag") {
        finishDrag(false);
        return;
    }
    if (actionCode == "selection.clear") {
        clearSelection();
        context->setResult(QVariantMap{{"cleared", true}});
        return;
    }
    if (actionCode == "selection.pick") {
        executeSelectionAction(context);
    }
}

void ModelInteractionHandler::executeSelectionAction(
    const std::shared_ptr<ActionContext>& context) {
    const auto requestedIds = parseModelIds(context->getParams());
    bool partIdOk = false;
    const auto rawPartId = context->getParam("partId").toULongLong(&partIdOk);
    if (context->getParams().contains("partId") && (!partIdOk || rawPartId == 0)) {
        context->setError(ActionErrorCode::InvalidParams, "partId must identify a modifier part");
        return;
    }
    const DBInstanceID partId(rawPartId);
    if (partId.isValid()) {
        if (requestedIds.size() != 1 ||
            !SelectionBridge::instance()->setSelectedModifier(requestedIds.front(), partId)) {
            context->setError(ActionErrorCode::TargetNotFound, "Modifier does not belong to the model instance");
            return;
        }
        context->setResult(QVariantMap{{"modelId", requestedIds.front().getValue()}, {"partId", partId.getValue()}});
        return;
    }
    if (requestedIds.empty()) {
        context->setError(ActionErrorCode::TargetRequired,
                          "selection.pick requires modelId/dbId/modelIds");
        return;
    }

    auto* document = DocumentManager::instance();
    if (!document) {
        context->setError(ActionErrorCode::SystemUnavailable,
                          "DocumentManager unavailable");
        return;
    }

    std::vector<DBInstanceID> validIds;
    validIds.reserve(requestedIds.size());
    for (const auto id : requestedIds) {
        if (document->getDB<ActorDB>(id) && document->getDBInstanceType(id) != AppDBTypes::PRINT_BED_DB) {
            validIds.push_back(id);
        }
    }
    if (validIds.empty()) {
        context->setError(ActionErrorCode::TargetNotFound,
                          "No valid ActorDB model found for selection");
        return;
    }

    const QVariantMap params = context->getParams();
    const bool additive = params.value("addToSelection", false).toBool();
    const bool keepExisting = params.value("keepExisting", additive).toBool();
    std::vector<DBInstanceID> selection = keepExisting
        ? SelectionBridge::instance()->getSelectedIds()
        : std::vector<DBInstanceID>{};
    for (const auto id : validIds) {
        if (!containsId(selection, id)) {
            selection.push_back(id);
        }
    }
    applySelection(selection);

    QVariantList selectedIds;
    for (const auto id : selection) {
        selectedIds.push_back(id.getValue());
    }
    context->setResult(QVariantMap{
        {"selectedCount", static_cast<int>(selection.size())},
        {"selectedIds", selectedIds}});
}

const QHash<QString, QVariantMap>&
ModelInteractionHandler::aiDescriptorTable() const {
    static const QHash<QString, QVariantMap> table = {
        {"selection.pick", makeDescriptor(
            "selection.pick", "Select Model",
            "Select one or more models by db id. Supports replace and additive modes.",
            "write",
            {{"modelId", "number", false},
             {"dbId", "number", false},
             {"partId", "number", false},
             {"modelIds", "array", false},
             {"dbIds", "array", false},
             {"addToSelection", "bool", false},
             {"keepExisting", "bool", false}},
            {"selection", "scene"}, false)},
        {"selection.clear", makeDescriptor(
            "selection.clear", "Clear Selection",
            "Clear all currently selected models.", "write", {},
            {"selection", "scene"})}};
    return table;
}

std::optional<QVariantMap> ModelInteractionHandler::getAIDescriptor(
    const QString& actionCode) const {
    const auto descriptor = aiDescriptorTable().find(actionCode);
    return descriptor != aiDescriptorTable().end()
        ? std::make_optional(*descriptor)
        : std::nullopt;
}

void ModelInteractionHandler::onExit() {
    finishDrag(false);
    m_blankClick.reset();
    hideSelectionVisuals();
    m_selectionInputSuspended = false;
    setActive(false);
    LOG_INFO("ModelInteractionHandler deactivated");
}

void ModelInteractionHandler::onSuspend() {
    finishDrag(false);
    m_blankClick.reset();
    hideSelectionVisuals();
    LOG_DEBUG("ModelInteractionHandler suspended by environment");
}

void ModelInteractionHandler::onResume() {
    m_blankClick.reset();
    restoreSelectionVisuals();
    LOG_DEBUG("ModelInteractionHandler resumed by environment");
}

bool ModelInteractionHandler::onMousePressEvent(QMouseEvent* event) {
    m_blankClick.reset();
    if (!isActive() || !event || event->button() != Qt::LeftButton ||
        m_drag.armed || m_selectionInputSuspended) {
        return false;
    }

    const DBInstanceID viewId(inputViewId());
    if (viewId == INVALID_DB_ID) {
        return false;
    }

    const QPoint pressPosition = event->position().toPoint();
    if (m_scopeOwner && m_pointerScope && m_pointerScope->viewId != viewId)
        return false;
    const auto* scope = m_scopeOwner && m_pointerScope && m_pointerScope->viewId == viewId
        ? &*m_pointerScope : nullptr;
    const auto pick = interactionPickService().pickCpuForView(
        viewId, pressPosition, GeoPlatform::Rendering::PickDetail::Object,
        scope ? &scope->candidates : nullptr);
    if (pick.status == GeoPlatform::Rendering::PickStatus::Miss) {
        if (event->buttons() == Qt::LeftButton && event->modifiers() == Qt::NoModifier) {
            const auto bed = !scope && ActionManager::getInstance()->currentEnvironment() == "normal"
                ? interactionPickService().pickPrintBedForView(viewId, pressPosition)
                : INVALID_DB_ID;
            if (bed.isValid() || ((!scope || scope->clearOnBlankClick) &&
                                  SelectionBridge::instance()->hasActiveTarget())) {
                m_blankClick = BlankClickCandidate{viewId, event->position(), bed};
            }
        }
        return false;
    }
    if (pick.status != GeoPlatform::Rendering::PickStatus::Hit ||
        pick.payload.subTarget.has_value() ||
        !pick.payload.objectId.isValid()) {
        return false;
    }

    auto* document = DocumentManager::instance();
    auto actor = document
        ? std::dynamic_pointer_cast<ActorDB>(
              document->getDBInstance(pick.payload.objectId))
        : nullptr;
    if (!actor || !actor->isVisible() || !actor->isPickable()) {
        return false;
    }

    // Tool-owned temporary actors retain their original whole-object gestures.
    if (!scope && pick.payload.partId && directDragModifierAllowed(event->modifiers())) {
        const auto part = document->getDB<ModelPartDB>(*pick.payload.partId);
        if (part && part->getRole() == int(ModelPartRole::ParameterModifier))
            return beginModifierGesture(actor->getDBInstanceID(), *pick.payload.partId,
                                        viewId, pressPosition);
    }
    return beginModelGesture(
        actor, viewId, pressPosition, event->modifiers());
}

bool ModelInteractionHandler::beginModifierGesture(
    DBInstanceID instanceId, DBInstanceID partId, DBInstanceID viewId,
    const QPoint& pressPosition) {
    auto* document = DocumentManager::instance();
    const auto instance = document->getDB<ModelInstanceDB>(instanceId);
    const auto part = document->getDB<ModelPartDB>(partId);
    if (!instance || !part) return false;
    auto* selection = SelectionBridge::instance();
    const bool alreadySelected = selection->activeInstanceId() == instanceId &&
        selection->activePartId() == partId;
    if (!selection->setSelectedModifier(instanceId, partId)) return false;
    const auto linear = instance->getTransform().getMatrix().block<3, 3>(0, 0).eval();
    if (!instance->isDragable() || !linear.allFinite() || std::abs(linear.determinant()) <= 1e-12f)
        return true;
    m_drag.armed = true;
    m_drag.viewId = viewId;
    m_drag.actorId = instanceId;
    m_drag.partId = partId;
    m_drag.originalPartId = partId;
    m_drag.initialTransform = instance->getTransform();
    m_drag.initialPartTransform = part->getLocalTransform();
    m_drag.pressPosition = pressPosition;
    m_drag.latestPosition = pressPosition;
    m_drag.requiresThreshold = !alreadySelected;
    const auto bounds = instance->partWorldBounds(partId);
    m_drag.anchorWorldPosition = bounds.getCenter();
    const auto anchor = intersectDragPlane(pressPosition);
    if (!anchor) { m_drag = DragState{}; return true; }
    m_drag.anchorWorldPosition = *anchor;
    return true;
}

bool ModelInteractionHandler::beginModelGesture(
    const std::shared_ptr<ActorDB>& actor,
    DBInstanceID viewId,
    const QPoint& pressPosition,
    Qt::KeyboardModifiers modifiers) {
    if (!actor || !actor->isVisible() || !actor->isPickable()) {
        return false;
    }
    const auto scope = m_scopeOwner && m_pointerScope && m_pointerScope->viewId == viewId
        ? m_pointerScope : std::nullopt;
    if (scope && scope->beforeSelect && !scope->beforeSelect(actor->getDBInstanceID()))
        return true;
    if (modifiers.testFlag(Qt::ControlModifier)) {
        selectObject(actor->getDBInstanceID(), true);
        return true;
    }
    if (!directDragModifierAllowed(modifiers)) {
        return false;
    }

    const bool alreadySelected = containsId(
        SelectionBridge::instance()->getSelectedIds(),
        actor->getDBInstanceID());
    selectObject(actor->getDBInstanceID(), false);
    if (!actor->isDragable()) {
        return true;
    }

    m_drag.armed = true;
    m_drag.viewId = viewId;
    m_drag.actorId = actor->getDBInstanceID();
    m_drag.pressPosition = pressPosition;
    m_drag.latestPosition = pressPosition;
    m_drag.latestModifiers = modifiers;
    m_drag.initialActorPosition = actor->getPosition();
    m_drag.initialTransform = actor->getTransform();
    m_drag.requiresThreshold = !alreadySelected;
    const auto worldBounds = actor->worldBounds();
    m_drag.anchorWorldPosition = worldBounds.valid
        ? worldBounds.getCenter()
        : m_drag.initialActorPosition;
    const auto anchor = intersectDragPlane(pressPosition);
    if (!anchor) {
        m_drag = DragState{};
        return true;
    }
    m_drag.anchorWorldPosition = *anchor;
    if (scope && scope->started) scope->started(m_drag.actorId);

    LOG_DEBUG("ModelInteractionHandler armed actor={} View={} threshold={}",
              m_drag.actorId.getValue(), m_drag.viewId.getValue(),
              m_drag.requiresThreshold ? kNewSelectionDragThreshold : 0);
    return true;
}

bool ModelInteractionHandler::onMouseMoveEvent(QMouseEvent* event) {
    if (!event) {
        return false;
    }

    if (m_blankClick) {
        const bool sameView = DBInstanceID(inputViewId()) == m_blankClick->viewId;
        if (!sameView || event->buttons() != Qt::LeftButton ||
            event->modifiers() != Qt::NoModifier ||
            m_blankClick->hasDragged(event->position())) {
            m_blankClick.reset();
        }
    }

    if (!m_drag.armed) {
        return false;
    }
    if (DBInstanceID(inputViewId()) != m_drag.viewId ||
        !(event->buttons() & Qt::LeftButton)) {
        finishDrag(false);
        return true;
    }

    m_drag.latestPosition = event->position().toPoint();
    m_drag.latestModifiers = event->modifiers();
    updateDrag(m_drag.latestPosition, m_drag.latestModifiers);
    return true;
}

bool ModelInteractionHandler::onMouseReleaseEvent(QMouseEvent* event) {
    if (!event || event->button() != Qt::LeftButton) {
        return false;
    }

    if (m_drag.armed) {
        const bool sameView = DBInstanceID(inputViewId()) == m_drag.viewId;
        if (sameView) {
            m_drag.latestPosition = event->position().toPoint();
            m_drag.latestModifiers = event->modifiers();
            updateDrag(m_drag.latestPosition, m_drag.latestModifiers);
        }
        finishDrag(sameView);
        return true;
    }

    if (m_blankClick) {
        const auto click = *m_blankClick;
        m_blankClick.reset();
        const QPoint position = event->position().toPoint();
        if (DBInstanceID(inputViewId()) != click.viewId || event->buttons() != Qt::NoButton ||
            event->modifiers() != Qt::NoModifier || click.hasDragged(event->position())) {
            return false;
        }
        if (click.printBedId.isValid()) {
            auto& picks = interactionPickService();
            auto* actions = ActionManager::getInstance();
            if (!m_scopeOwner && actions->currentEnvironment() == "normal" &&
                picks.pickPrintBedForView(click.viewId, position) == click.printBedId &&
                (position == click.pressPosition.toPoint() ||
                 picks.pickCpuForView(click.viewId, position).status == GeoPlatform::Rendering::PickStatus::Miss)) {
                // The middleware action changes ActionManager's handler list.
                // Dispatch after the release has also reached the camera handler.
                QMetaObject::invokeMethod(this, [this, click] {
                    auto* manager = ActionManager::getInstance();
                    if (isActive() && !m_selectionInputSuspended && manager->currentEnvironment() == "normal") {
                        manager->triggerAction("plate.activate", {{"printBedId", click.printBedId.getValue()}});
                    }
                }, Qt::QueuedConnection);
            }
        } else {
            clearSelection();
        }
    }

    return false;
}

bool ModelInteractionHandler::onWheelEvent(QWheelEvent*) {
    m_blankClick.reset();
    return false;
}

bool ModelInteractionHandler::onKeyPressEvent(QKeyEvent* event) {
    if (!isActive() || !event || event->key() != Qt::Key_Escape) {
        return false;
    }
    if (m_drag.armed) {
        finishDrag(false);
    } else {
        clearSelection();
    }
    return true;
}

void ModelInteractionHandler::selectObject(DBInstanceID id, bool additive) {
    std::vector<DBInstanceID> selected =
        SelectionBridge::instance()->getSelectedIds();
    const auto existing = std::find(selected.begin(), selected.end(), id);
    if (additive) {
        if (existing == selected.end()) {
            selected.push_back(id);
        } else {
            selected.erase(existing);
        }
    } else if (selected.size() != 1 || existing == selected.end()) {
        selected = {id};
    }
    applySelection(selected);
}

void ModelInteractionHandler::applySelection(
    const std::vector<DBInstanceID>& selectedIds) {
    SelectionBridge::instance()->setSelectedObjects(selectedIds);
}

void ModelInteractionHandler::clearSelection() {
    auto* bridge = SelectionBridge::instance();
    bridge->clearSelection();
}

void ModelInteractionHandler::hideSelectionVisuals() {
    std::vector<DBInstanceID> keys;
    for (const auto& entry : m_selectionBoxes) keys.push_back(entry.first);
    for (const auto id : keys) destroySelectionBox(id);
}

void ModelInteractionHandler::restoreSelectionVisuals() {
    auto* selection = SelectionBridge::instance();
    if (const auto& target = selection->modifierTarget()) {
        createSelectionBox(target->instanceId, target->partId);
        return;
    }
    for (const auto id : selection->getSelectedIds()) applySelectionVisual(id);
}

void ModelInteractionHandler::applySelectionVisual(DBInstanceID id) {
    createSelectionBox(id);
}

void ModelInteractionHandler::createSelectionBox(DBInstanceID actorId, DBInstanceID partId) {
    const auto key = partId.isValid() ? partId : actorId;
    if (!actorId.isValid() || actorId.isTemp() || m_selectionBoxes.count(key) != 0) {
        return;
    }
    // Derived widgets must not leave raw notification pointers in a long-lived
    // model transaction after the widget itself has been destroyed.
    ImmediateNotifyGuard immediate;
    TransientUpdateGuard transient;
    const auto widget = trans::TransDB::create<SelectionBoxWidgetDB>(actorId);
    if (widget) {
        widget->setLinkedPartID(partId);
        widget->updateFromLinkedActor();
        m_selectionBoxes[key] = widget->getDBInstanceID();
    }
}

void ModelInteractionHandler::destroySelectionBox(DBInstanceID actorId) {
    const auto box = m_selectionBoxes.find(actorId);
    if (box == m_selectionBoxes.end()) {
        return;
    }
    if (auto* document = DocumentManager::instance();
        document && document->getDBInstance(box->second)) {
        ImmediateNotifyGuard immediate;
        TransientUpdateGuard transient;
        document->unregisterDBInstance(box->second);
    }
    m_selectionBoxes.erase(box);
}

void ModelInteractionHandler::updateDrag(
    const QPoint& screenPosition,
    Qt::KeyboardModifiers modifiers) {
    if (!m_drag.armed) {
        return;
    }
    const int distance =
        (screenPosition - m_drag.pressPosition).manhattanLength();
    if (m_drag.requiresThreshold) {
        if (distance < kNewSelectionDragThreshold) return;
        m_drag.requiresThreshold = false;
    }

    auto actor = resolveDraggedActor();
    if (!actor || !draggedActorIsStillSelected()) {
        finishDrag(false);
        return;
    }

    const auto intersection = intersectDragPlane(screenPosition);
    if (!intersection) {
        return;
    }
    Vector3 delta = *intersection - m_drag.anchorWorldPosition;
    delta.z = 0.0f;
    if (modifiers.testFlag(Qt::ShiftModifier)) {
        delta.x = kSnapStepMillimeters *
            std::round(delta.x / kSnapStepMillimeters);
        delta.y = kSnapStepMillimeters *
            std::round(delta.y / kSnapStepMillimeters);
    }

    if (m_drag.partId.isValid()) {
        if (actor->getTransform() != m_drag.initialTransform) {
            finishDrag(false);
            return;
        }
        const auto linear = m_drag.initialTransform.getMatrix().block<3, 3>(0, 0).eval();
        const Eigen::Vector3f localDelta = linear.inverse() * Eigen::Vector3f(delta.x, delta.y, delta.z);
        Transform next = m_drag.initialPartTransform;
        next.translate({localDelta.x(), localDelta.y(), localDelta.z()});
        const auto part = DocumentManager::instance()->getDB<ModelPartDB>(m_drag.partId);
        if (!part || next == part->getLocalTransform()) return;
        if (!m_drag.transaction) {
            auto edit = DocumentManager::instance()->transactionDocument().beginTransaction("Direct Modifier Translation");
            if (!edit) { finishDrag(false); return; }
            m_drag.transaction = std::make_unique<TransactionGuard>(std::move(*edit));
        }
        if (!m_drag.transaction->isActive()) { finishDrag(false); return; }
        std::string error;
        // Isolate/map before immediate geometry notifications are published.
        ImmediateNotifyGuard immediate;
        const auto targetId = ModelGraphUtil::setInstancePartLocalTransform(
            m_drag.actorId, m_drag.partId, next, &error);
        if (!targetId.isValid()) {
            LOG_WARN("Modifier drag failed: {}", error);
            finishDrag(false);
            return;
        }
        m_drag.partId = targetId;
        m_drag.moved = true;
        SelectionBridge::instance()->setSelectedModifier(m_drag.actorId, targetId);
        return;
    }

    const Vector3 newPosition(
        m_drag.initialActorPosition.x + delta.x,
        m_drag.initialActorPosition.y + delta.y,
        m_drag.initialActorPosition.z);
    const Vector3 current = actor->getPosition();
    if (nearlyEqual(current.x, newPosition.x) &&
        nearlyEqual(current.y, newPosition.y) &&
        nearlyEqual(current.z, newPosition.z)) {
        return;
    }

    if (!actor->isTempDB() && !m_drag.transaction) {
        auto edit = DocumentManager::instance()->transactionDocument().beginTransaction("Direct Model Translation");
        if (!edit) {
            finishDrag(false);
            return;
        }
        m_drag.transaction = std::make_unique<TransactionGuard>(std::move(*edit));
    }
    if (m_drag.transaction && !m_drag.transaction->isActive()) { finishDrag(false); return; }
    m_drag.moved = true;
    ImmediateNotifyGuard notifyImmediately;
    if (actor->isTempDB()) {
        TransientUpdateGuard transient;
        actor->setPosition(newPosition);
    } else {
        actor->setPosition(newPosition);
    }

}

std::optional<Vector3> ModelInteractionHandler::intersectDragPlane(
    const QPoint& screenPosition) const {
    auto* document = DocumentManager::instance();
    auto window = document
        ? std::dynamic_pointer_cast<WindowDB>(
              document->getDBInstance(m_drag.viewId))
        : nullptr;
    auto coordinates = window ? window->getCoordinateSystem() : nullptr;
    if (!coordinates) {
        return std::nullopt;
    }
    const WorldRay ray = coordinates->rayFromScreen(QPointF(screenPosition));
    if (std::abs(ray.direction.z) <= kRayEpsilon) {
        return std::nullopt;
    }
    const float distance =
        (m_drag.anchorWorldPosition.z - ray.origin.z) / ray.direction.z;
    if (distance < 0.0f) {
        return std::nullopt;
    }
    return ray.origin + ray.direction * distance;
}

std::shared_ptr<ActorDB> ModelInteractionHandler::resolveDraggedActor() const {
    auto* document = DocumentManager::instance();
    return document
        ? std::dynamic_pointer_cast<ActorDB>(
              document->getDBInstance(m_drag.actorId))
        : nullptr;
}

bool ModelInteractionHandler::draggedActorIsStillSelected() const {
    const auto* selection = SelectionBridge::instance();
    if (m_drag.partId.isValid())
        return selection->activeInstanceId() == m_drag.actorId && selection->activePartId() == m_drag.partId;
    const auto& selected = selection->getSelectedIds();
    return selected.size() == 1 && selected.front() == m_drag.actorId;
}

void ModelInteractionHandler::finishDrag(bool commit) {
    if (!m_drag.armed) {
        return;
    }
    // End pointer ownership before notifying the tool: selection/lifecycle callbacks
    // may synchronously cancel a gesture again.
    auto completed = std::move(m_drag);
    m_drag = DragState{};
    const auto scope = m_scopeOwner && m_pointerScope && m_pointerScope->viewId == completed.viewId
        ? m_pointerScope : std::nullopt;
    auto* selection = SelectionBridge::instance();
    const bool restoreModifier = !commit && completed.originalPartId.isValid() &&
        selection->activeInstanceId() == completed.actorId && selection->activePartId() == completed.partId;
    if (completed.transaction) {
        commit = commit && completed.transaction->isActive() &&
            DocumentManager::instance()->getDBInstance(completed.actorId);
        if (commit) completed.transaction->commit();
        else completed.transaction->rollback();
        completed.transaction.reset();
    }
    if (m_drag.armed) return;
    if (restoreModifier && selection->activeInstanceId() == completed.actorId &&
        selection->activePartId() == completed.partId)
        selection->setSelectedModifier(completed.actorId, completed.originalPartId);
    const auto actor = DocumentManager::instance()->getDB<ActorDB>(completed.actorId);
    if (!commit && actor && actor->isTempDB()) {
        TransientUpdateGuard transient;
        ImmediateNotifyGuard immediate;
        actor->setTransform(completed.initialTransform);
    }
    if (scope && scope->finished)
        scope->finished(completed.actorId, commit && completed.moved, completed.initialTransform);
}

void ModelInteractionHandler::setPointerScope(QObject* owner, PointerScope scope) {
    if (m_scopeOwner != owner) finishDrag(false);
    m_scopeOwner = owner;
    m_pointerScope = std::move(scope);
}
void ModelInteractionHandler::clearPointerScope(QObject* owner) {
    if (m_scopeOwner != owner) return;
    finishDrag(false);
    m_scopeOwner.clear();
    m_pointerScope.reset();
}
