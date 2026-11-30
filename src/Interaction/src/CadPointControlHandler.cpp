#include "CadPointControlHandler.hpp"
#include "CadPointEdit.hpp"
#include "InteractionRegistration.hpp"
#include "ViewportInputRouter.hpp"

#include <ActionManager.hpp>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <NotificationManager.h>
#include <SelectionBridge.hpp>

#include <QGuiApplication>
#include <QFutureWatcher>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <vtkPolyData.h>

#include <algorithm>
#include <cmath>

REGISTER_PERSISTENT_INTERACTION_ACTION(CadPointControlHandler, "interaction.cadPoints")

namespace {
void reportEditFailure(const QString& error) {
    LOG_WARN("CAD control point edit rejected: {}", error.toStdString());
    NotificationManager::instance()->showError(QObject::tr("CAD control point"), error);
}
}

CadPointControlHandler::CadPointControlHandler(QObject* parent) : IActionHandlerBase(parent) {
    connect(SelectionBridge::instance(), &SelectionBridge::activeTargetChanged,
            this, &CadPointControlHandler::selectionChanged);
    connect(ActionManager::getInstance(), &ActionManager::exclusiveHandlerChanged,
            this, &CadPointControlHandler::syncView);
    connect(ViewportInputRouter::getInstance(), &ViewportInputRouter::pointerCanceled,
            this, [this](qulonglong viewId) {
        if (isCurrentView(viewId)) {
            cancelDrag();
            cancelPendingEdit();
        }
    });
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) {
                cancelDrag();
                cancelPendingEdit();
            }
        });
        connect(app, &QGuiApplication::focusWindowChanged, this, [this] {
            cancelDrag();
            cancelPendingEdit();
        });
    }

    const QPointer<CadPointControlHandler> self(this);
    auto* document = DocumentManager::instance();
    m_changeListener = document->addChangeListener([self](const auto& change) {
        switch (change.dbType) {
        case TypeID::CAMERA_DB:
        case TypeID::WINDOW_DB:
        case TypeID::MODEL_INSTANCE_DB:
        case TypeID::MODEL_OBJECT_DB:
        case TypeID::MODEL_PART_DB:
        case TypeID::MODEL_GEOMETRY_DB:
        case TypeID::CAD_ASSEMBLY_DB:
            if (self) QMetaObject::invokeMethod(self.data(), &CadPointControlHandler::scheduleRefresh);
            break;
        default:
            break;
        }
    });
    m_windowListener = document->addActiveWindowListener([self](DBInstanceID, DBInstanceID) {
        if (self) QMetaObject::invokeMethod(self.data(), &CadPointControlHandler::syncView);
    });
}

CadPointControlHandler::~CadPointControlHandler() {
    cancelPendingEdit();
    auto* document = DocumentManager::instance();
    document->removeChangeListener(m_changeListener);
    document->removeActiveWindowListener(m_windowListener);
}

bool CadPointControlHandler::supportsEnvironment(const QString& environment) const {
    return environment == QStringLiteral("normal");
}

void CadPointControlHandler::onEnter(std::shared_ptr<ActionContext>) {
    setActive(true);
    syncView();
}

void CadPointControlHandler::onExit() {
    setActive(false);
    syncView();
}

void CadPointControlHandler::onSuspend() { syncView(); }
void CadPointControlHandler::onResume() { syncView(); }

void CadPointControlHandler::attachOverlay(CadPointOverlay& overlay) {
    m_overlays.insert_or_assign(overlay.m_viewId, &overlay);
    syncView();
}

void CadPointControlHandler::detachOverlay(CadPointOverlay& overlay) {
    const auto it = m_overlays.find(overlay.m_viewId);
    if (it != m_overlays.end() && it->second == &overlay) m_overlays.erase(it);
    if (m_overlay == &overlay) {
        cancelPendingEdit();
        m_drag.reset();
        m_overlay = nullptr;
        syncView();
    }
}

void CadPointControlHandler::syncView() {
    const auto* actions = ActionManager::getInstance();
    CadPointOverlay* overlay = nullptr;
    if (isActive() && actions->isAcceptingActions() && !actions->hasExclusiveHandler() &&
        supportsEnvironment(actions->currentEnvironment())) {
        const auto it = m_overlays.find(DocumentManager::instance()->getActiveWindowId());
        if (it != m_overlays.end()) overlay = it->second;
    }
    if (m_overlay == overlay) return;
    cancelPendingEdit();
    m_drag.reset();
    if (m_overlay) m_overlay->clear();
    m_overlay = overlay;
    scheduleRefresh();
}

void CadPointControlHandler::selectionChanged() {
    cancelPendingEdit();
    m_drag.reset();
    if (m_overlay) m_overlay->clear();
    scheduleRefresh();
}

void CadPointControlHandler::scheduleRefresh() {
    if (m_refreshScheduled || !m_overlay) return;
    m_refreshScheduled = true;
    // Camera and viewport geometry changes finish updating the projection
    // before the coalesced refresh reads it.
    QTimer::singleShot(0, this, [this] {
        if (m_refreshScheduled) refresh();
    });
}

std::optional<CadPointControlHandler::Target> CadPointControlHandler::selectedCad() const {
    const auto* selection = SelectionBridge::instance();
    const auto& ids = selection->getSelectedIds();
    if (ids.size() != 1 || selection->modifierTarget()) return std::nullopt;
    auto instance = DocumentManager::instance()->getDB<ModelInstanceDB>(ids.front());
    if (!instance || !instance->isVisible() || !instance->isValid()) return std::nullopt;
    auto object = instance->object();
    const auto cad = object ? CadAssemblyDB::forObject(object->getDBInstanceID()) : nullptr;
    auto version = cad ? cad->read() : nullptr;
    if (!version || !version->occurrences || !version->definitions) return std::nullopt;
    return Target{std::move(instance), std::move(object), std::move(version)};
}

std::optional<CadPointControlHandler::Target> CadPointControlHandler::refresh() {
    m_refreshScheduled = false;
    if (!m_overlay) return std::nullopt;
    auto target = selectedCad();
    if (!target) {
        m_drag.reset();
        m_overlay->clear();
        return std::nullopt;
    }
    m_overlay->project(*target->instance, *target->object, *target->version);
    if (m_drag) {
        const bool sourceStillVisible = std::any_of(
            m_overlay->m_points.begin(), m_overlay->m_points.end(), [this](const auto& point) {
                return point.id == m_drag->pointId && point.world == m_drag->anchor;
            });
        if (!sourceStillVisible || !(m_overlay->m_projection == m_drag->projection) ||
            target->version != m_drag->version ||
            target->instance != m_drag->instance.lock() ||
            (m_drag->edit && !CadPointEdit::stillCurrent(*m_drag->edit))) m_drag.reset();
    }
    publish();
    return target;
}

void CadPointControlHandler::publish() {
    if (!m_overlay) return;
    if (m_drag) m_overlay->publish(&m_drag->pointId, m_drag->preview);
    else m_overlay->publish();
}

bool CadPointControlHandler::cancelDrag() {
    if (!m_drag) return false;
    m_drag.reset();
    publish();
    return true;
}

bool CadPointControlHandler::cancelPendingEdit() {
    if (!m_pendingEdit) return false;
    m_pendingEdit->store(true);
    m_pendingEdit.reset();
    return true;
}

void CadPointControlHandler::executeEdit(Drag drag) {
    if (!drag.edit) {
        reportEditFailure(tr("This point cannot be edited. Drag an outer corner of a straight extrusion with a convex outline and circular through-holes."));
        return;
    }
    const auto& edit = *drag.edit;
    const auto target = CadPointEdit::constrainedTarget(edit, drag.preview);
    if ((target - edit.plan.anchor).norm() <= 1e-4) return;
    if (!CadPointEdit::stillCurrent(edit)) {
        reportEditFailure(tr("The CAD model changed during the drag."));
        return;
    }

    const auto cancelled = std::make_shared<std::atomic_bool>(false);
    m_pendingEdit = cancelled;
    auto* watcher = new QFutureWatcher<CadPrismEdit::Result>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
        [this, watcher, cancelled, capture = drag.edit] {
            watcher->deleteLater();
            if (m_pendingEdit != cancelled) return;
            m_pendingEdit.reset();
            const auto result = watcher->result();
            if (!result.definition || !result.mesh) {
                reportEditFailure(result.error.isEmpty() ? tr("The CAD shape could not be rebuilt.") : result.error);
                return;
            }
            QString error;
            if (!CadPointEdit::publish(*capture, result, error)) {
                reportEditFailure(error);
                return;
            }
            scheduleRefresh();
        });
    watcher->setFuture(QtConcurrent::run([capture = std::move(drag.edit), target, cancelled] {
        return CadPrismEdit::rebuild(*capture->definition, capture->plan, target, *cancelled);
    }));
}

bool CadPointControlHandler::isCurrentView(std::uint64_t viewId) const {
    return m_overlay && viewId == m_overlay->viewId() &&
           DBInstanceID(viewId) == DocumentManager::instance()->getActiveWindowId();
}

const CadPointOverlay::Point* CadPointControlHandler::hitPoint(const QPointF& position) const {
    const auto radius = m_overlay->markerDiameter() / 2;
    auto nearestSquared = radius * radius;
    const CadPointOverlay::Point* nearest = nullptr;
    const auto& points = m_overlay->m_points;
    // Draw order breaks a tie between coincident projected points.
    for (auto it = points.rbegin(); it != points.rend(); ++it) {
        const auto delta = it->position - position;
        const auto squared = QPointF::dotProduct(delta, delta);
        if (squared <= nearestSquared && (!nearest || squared < nearestSquared)) {
            nearest = &*it;
            nearestSquared = squared;
        }
    }
    return nearest;
}

bool CadPointControlHandler::onMousePressEvent(const MouseInputEvent& input) {
    cancelDrag();
    if (!isCurrentView(input.viewId) || input.event->button() != Qt::LeftButton ||
        input.event->buttons() != Qt::LeftButton || input.event->modifiers() != Qt::NoModifier)
        return false;

    const auto position = input.event->position();
    const auto* displayed = hitPoint(position);
    if (!displayed) return false;
    const auto displayedId = displayed->id;
    // Confirm that the marker hit in the published view still resolves to a
    // visible point of the live instance, even if a DB refresh was queued.
    const auto target = refresh();
    if (!target || !isCurrentView(input.viewId)) return false;
    const auto* current = hitPoint(position);
    if (!current || !(current->id == displayedId)) return false;

    cancelPendingEdit();
    auto edit = CadPointEdit::capture(target->instance, target->version,
                                     current->id.occurrenceId, current->id.sourceVertex);
    m_drag = Drag{target->instance, target->version, current->id,
                  current->world, current->world, position, m_overlay->m_projection,
                  std::move(edit)};
    return true;
}

bool CadPointControlHandler::onMouseMoveEvent(const MouseInputEvent& input) {
    if (!m_drag) return false;
    if (!isCurrentView(input.viewId) || !input.event->buttons().testFlag(Qt::LeftButton)) {
        cancelDrag();
        return false;
    }
    updateDragPreview(input.event->position());
    return true;
}

void CadPointControlHandler::updateDragPreview(const QPointF& position) {
    if (m_refreshScheduled) refresh();
    if (!m_drag) return;
    const auto screenDelta = position - m_drag->pressPosition;
    m_drag->moved = QPointF::dotProduct(screenDelta, screenDelta) >= 1;
    if (!m_drag->edit) return;
    const auto offset = m_drag->projection.worldDeltaFromScreenDrag(
        m_drag->pressPosition, position, m_drag->anchor);
    const auto target = CadPointEdit::constrainedTarget(*m_drag->edit, m_drag->anchor + offset);
    const auto preview = CadPointEdit::previewWorld(*m_drag->edit, target);
    if (std::isfinite(preview.x) && std::isfinite(preview.y) && std::isfinite(preview.z)) {
        m_drag->preview = preview;
        publish();
    }
}

bool CadPointControlHandler::onMouseReleaseEvent(const MouseInputEvent& input) {
    if (!m_drag || input.event->button() != Qt::LeftButton) return false;
    const bool sameView = isCurrentView(input.viewId);
    if (sameView) updateDragPreview(input.event->position());
    auto drag = std::exchange(m_drag, std::nullopt);
    publish();
    if (sameView && drag && drag->moved) executeEdit(std::move(*drag));
    return sameView;
}

bool CadPointControlHandler::onKeyPressEvent(const KeyInputEvent& input) {
    return input.event->key() == Qt::Key_Escape && isCurrentView(input.viewId) &&
        (cancelDrag() || cancelPendingEdit());
}

bool CadPointControlHandler::onWheelEvent(const WheelInputEvent&) {
    cancelDrag();
    return false;
}
