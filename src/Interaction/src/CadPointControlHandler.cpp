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
#include <MaterialDB.hpp>
#include <ModelPartDB.hpp>
#include <TransientPolyDataActorDB.hpp>
#include <TransactionManager.hpp>

#include <QGuiApplication>
#include <QLocale>
#include <QFutureWatcher>
#include <QTimer>
#include <QStyleHints>
#include <QVector3D>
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
    // Sample fast pointer input at display cadence. Release flushes the exact last target.
    m_previewTimer.setSingleShot(true);
    m_previewTimer.setTimerType(Qt::PreciseTimer);
    m_previewTimer.setInterval(16);
    connect(&m_previewTimer, &QTimer::timeout, this, &CadPointControlHandler::publishDragPreview);
    connect(ViewportInputRouter::getInstance(), &ViewportInputRouter::pointerExited,
            this, [this](qulonglong viewId) {
        if (isCurrentView(viewId)) updateHover(std::nullopt);
    });
    connect(SelectionBridge::instance(), &SelectionBridge::activeTargetChanged,
            this, &CadPointControlHandler::selectionChanged);
    connect(ActionManager::getInstance(), &ActionManager::exclusiveHandlerChanged,
            this, &CadPointControlHandler::syncView);
    connect(ViewportInputRouter::getInstance(), &ViewportInputRouter::pointerCanceled,
            this, [this](qulonglong viewId) {
        if (isCurrentView(viewId)) {
            updateHover(std::nullopt);
            cancelDrag();
            if (!m_pendingFromPanel) cancelPendingEdit();
        }
    });
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) {
                updateHover(std::nullopt);
                cancelDrag();
                if (!m_pendingFromPanel) cancelPendingEdit();
            }
        });
        connect(app, &QGuiApplication::focusWindowChanged, this, [this] {
            updateHover(std::nullopt);
            cancelDrag();
            if (!m_pendingFromPanel) cancelPendingEdit();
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
    clearInspection();
    if (m_pendingEdit) m_pendingEdit->store(true);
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
        clearInspection();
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
    clearInspection();
    cancelPendingEdit();
    m_drag.reset();
    if (m_overlay) m_overlay->clear();
    m_overlay = overlay;
    scheduleRefresh();
}

void CadPointControlHandler::selectionChanged() {
    clearInspection();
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
        clearInspection();
        cancelPendingEdit();
        m_drag.reset();
        m_overlay->clear();
        return std::nullopt;
    }
    const auto previousProjection = m_overlay->m_projection;
    m_overlay->project(*target->instance, *target->object, *target->version);
    if (m_drag) {
        const bool sourceStillVisible = std::any_of(
            m_overlay->m_points.begin(), m_overlay->m_points.end(), [this](const auto& point) {
                return point.id == m_drag->pointId && point.world == m_drag->anchor;
            });
        if (!sourceStillVisible || !(m_overlay->m_projection == m_drag->projection) ||
            target->version != m_drag->version ||
            target->instance != m_drag->instance.lock() ||
            (m_drag->edit && !CadPointEdit::stillCurrent(*m_drag->edit))) cancelDrag();
    }
    if (m_inspection) {
        if (m_inspection->instanceId != target->instance->getDBInstanceID()) {
            clearInspection();
        } else {
            const auto binding = std::find_if(target->version->bindings.begin(), target->version->bindings.end(),
                [this](const auto& leaf) { return leaf.valid && leaf.occurrenceId == m_inspection->id.occurrenceId
                    && leaf.solidIndex == m_inspection->id.solidIndex; });
            const auto part = binding == target->version->bindings.end() ? nullptr
                : DocumentManager::instance()->getDB<ModelPartDB>(binding->partId);
            if (!part) {
                clearInspection();
            } else if (target->version != m_inspection->version ||
                       !(target->instance->getTransformMatrix().cast<double>() *
                         part->getLocalTransform().getMatrix().cast<double>() *
                         binding->definitionToPart).isApprox(m_inspection->toWorld, 1e-12) ||
                       (m_inspection->edit && !CadPointEdit::stillCurrent(*m_inspection->edit))) {
                const auto id = m_inspection->id;
                cancelPendingEdit();
                inspect(*target, id);
            }
        }
    }
    if (!(previousProjection == m_overlay->m_projection)) updatePresentation();
    if (m_hoverPosition) {
        const auto* point = hitPoint(*m_hoverPosition);
        m_hoverPoint = point ? std::optional(point->id) : std::nullopt;
    }
    publish();
    return target;
}

void CadPointControlHandler::inspect(const Target& target, const CadPointOverlay::PointId& id) {
    const auto key = CadAssemblyDB::Binding::keyFor(id.occurrenceId, id.solidIndex);
    const auto binding = std::find_if(target.version->bindings.begin(), target.version->bindings.end(),
        [&key](const auto& leaf) { return leaf.valid && leaf.key() == key; });
    if (binding == target.version->bindings.end()) {
        clearInspection();
        return;
    }
    const auto* definition = target.version->definitionFor(*binding);
    const auto part = DocumentManager::instance()->getDB<ModelPartDB>(binding->partId);
    if (!definition || !part) {
        clearInspection();
        return;
    }
    const auto point = std::find_if(definition->points.begin(), definition->points.end(),
        [&id](const auto& item) { return item.sourceVertex == id.sourceVertex; });
    if (point == definition->points.end()) {
        clearInspection();
        return;
    }
    const auto& p = point->localMm;
    const CadAssemblyDB::Matrix toWorld = target.instance->getTransformMatrix().cast<double>() *
        part->getLocalTransform().getMatrix().cast<double>() * binding->definitionToPart;
    if (!toWorld.allFinite()) {
        clearInspection();
        return;
    }
    const auto edit = CadPointEdit::capture(target.instance, target.version, key, id.sourceVertex);
    auto edges = CadPointEdit::relatedEdges(*definition, *point, target.version->meshSettings.linearDeflectionMm);
    m_inspection = Inspection{id, QString::number(++m_nextInspection), target.instance->getDBInstanceID(), target.version, toWorld,
        {p[0], p[1], p[2]}, QString::fromStdString(part->getDisplayName()), edit, std::move(edges)};
    m_draft.reset();
    m_previewValues.reset();
    m_preview.reset();
    updatePresentation();
}

void CadPointControlHandler::clearInspection() {
    m_inspection.reset();
    m_draft.reset();
    m_previewValues.reset();
    m_preview.reset();
    m_previewTimer.stop();
    m_hoverPosition.reset();
    m_hoverPoint.reset();
    TransientUpdateGuard guard;
    m_previewActor.reset();
    m_previewScope.clear();
}

void CadPointControlHandler::updatePresentation() {
    if (!m_overlay || !m_inspection) return;
    const auto& inspection = *m_inspection;
    CadPointEdit::Preview selection;
    selection.valid = true;
    if (!m_preview) selection.outline = inspection.relatedEdges;
    const auto& preview = m_preview ? *m_preview : selection;
    auto geometry = CadPointEdit::previewGeometry(preview, inspection.toWorld,
        m_overlay->m_projection, preview.marker,
        m_overlay->markerDiameter() * 1.45 / 2);

    TransientUpdateGuard guard;
    if (!geometry) {
        if (m_previewActor && m_previewActor->isVisible()) m_previewActor->setVisible(false);
        return;
    }
    if (!m_previewActor) {
        m_previewActor = m_previewScope.create<TransientPolyDataActorDB>(m_overlay->m_viewId);
        m_previewActor->setDisplayName("CAD control region preview");
        m_previewActor->setPickable(false);
        m_previewActor->setDragable(false);
        m_previewActor->setUseCellColors(true);
        if (const auto material = m_previewActor->getMaterial()) {
            material->setOpacity(1.0f);
            material->setLighting(false);
        }
    }
    // Publish the changed faces, their strokes, and the moving marker as one mesh.
    m_previewActor->setGeometry(std::move(geometry));
    if (!m_previewActor->isVisible()) m_previewActor->setVisible(true);
}

void CadPointControlHandler::setPreview(std::optional<CadPointEdit::Values> values) {
    m_previewValues = std::move(values);
    m_preview.reset();
    if (m_inspection && m_inspection->edit && m_previewValues) {
        m_preview = std::make_unique<CadPointEdit::Preview>(
            m_inspection->edit->operation->preview(*m_previewValues));
    }
    updatePresentation();
    publish();
}

void CadPointControlHandler::publish() {
    if (!m_overlay) return;
    const auto* hovered = m_hoverPoint && m_hoverPosition ? hitPoint(*m_hoverPosition) : nullptr;
    m_overlay->publishHover(hovered);
    m_overlay->publish(m_inspection ? &m_inspection->id : nullptr,
        m_hoverPoint ? &*m_hoverPoint : nullptr, m_preview && m_preview->marker);
    if (!m_inspection) {
        m_overlay->publishInspection({});
        return;
    }
    const auto& inspection = *m_inspection;
    const auto toQml = [](const Eigen::Vector3d& point) {
        return QVector3D(point.x(), point.y(), point.z());
    };
    const auto current = m_preview && m_preview->marker ? *m_preview->marker : inspection.position;
    QVariantMap parameters{{"active", true}, {"token", inspection.token}, {"partName", inspection.partName},
        {"sourceVertex", inspection.id.sourceVertex}, {"editable", bool(inspection.edit)},
        {"position", QVariant::fromValue(toQml(inspection.position))}, {"previewing", bool(m_preview)},
        {"busy", bool(m_pendingEdit)}, {"draftActive", bool(m_draft)}};
    if (m_preview)
        parameters.insert("delta", QVariant::fromValue(toQml(current - inspection.position)));

    QVariantList fields;
    if (inspection.edit) {
        const auto& operation = *inspection.edit->operation;
        parameters.insert("operation", operation.label());
        parameters.insert("constraint", operation.constraintDescription());
        QVariantMap texts;
        QLocale locale;
        locale.setNumberOptions(locale.numberOptions() | QLocale::OmitGroupSeparator);
        for (const auto& field : operation.fields()) {
            fields.append(QVariantMap{{"id", field.id}, {"label", field.label}, {"unit", field.unit}});
            const auto value = m_previewValues ? m_previewValues->value(field.id, field.value) : field.value;
            const auto raw = m_draft ? m_draft->texts.value(field.id) : QVariant{};
            texts.insert(field.id, raw.isValid() ? raw :
                locale.toString(value, 'g', QLocale::FloatingPointShortest));
        }
        parameters.insert("texts", texts);
    }
    const auto error = m_draft && !m_draft->error.isEmpty() ? m_draft->error
        : m_preview ? m_preview->error : QString{};
    parameters.insert("error", error);
    parameters.insert("canApply", m_draft && m_draft->values && m_preview && m_preview->valid &&
        error.isEmpty() && !m_pendingEdit && !m_drag);
    m_overlay->publishInspection(std::move(parameters), std::move(fields));
}

bool CadPointControlHandler::matchesInspection(const QString& token) const {
    return m_overlay && isCurrentView(m_overlay->viewId()) && m_inspection && m_inspection->token == token;
}

void CadPointControlHandler::setDraftText(const QString& token, const QString& id, const QString& text) {
    if (!matchesInspection(token) || !m_inspection->edit || m_drag || m_pendingEdit || text.size() > 64) return;
    const auto& edit = *m_inspection->edit;
    if (!CadPointEdit::stillCurrent(edit)) {
        refresh();
        return;
    }
    const auto& fields = edit.operation->fields();
    if (std::none_of(fields.begin(), fields.end(), [&id](const auto& field) { return field.id == id; })) return;
    if (!m_draft) m_draft.emplace();
    auto& draft = *m_draft;
    draft.texts.insert(id, text);
    draft.values.reset();
    draft.error.clear();

    QLocale locale;
    locale.setNumberOptions(locale.numberOptions() | QLocale::RejectGroupSeparator);
    auto values = CadPointEdit::initialValues(*edit.operation);
    for (const auto& field : fields) {
        const auto raw = draft.texts.constFind(field.id);
        if (raw == draft.texts.cend()) continue;
        bool parsed = false;
        const auto value = locale.toDouble(raw->toString().trimmed(), &parsed);
        if (!parsed || !std::isfinite(value)) {
            draft.error = tr("Enter a valid number for %1.").arg(field.label);
            setPreview(std::nullopt);
            return;
        }
        values.insert(field.id, value);
    }
    if (edit.operation->isUnchanged(values)) {
        setPreview(std::nullopt);
        return;
    }
    draft.values = values;
    setPreview(std::move(values));
}

void CadPointControlHandler::applyDraft(const QString& token) {
    if (!matchesInspection(token) || !m_inspection->edit || m_drag || m_pendingEdit ||
        !m_draft || !m_draft->values || !m_draft->error.isEmpty() || !m_preview || !m_preview->valid) return;
    executeEdit(m_inspection->edit, *m_draft->values, true);
}

bool CadPointControlHandler::cancelDraft() {
    if (!m_draft) return false;
    m_draft.reset();
    if (!m_pendingFromPanel || !cancelPendingEdit()) setPreview(std::nullopt);
    return true;
}

void CadPointControlHandler::updateHover(std::optional<QPointF> position) {
    m_hoverPosition = position;
    const auto* point = m_overlay && position ? hitPoint(*position) : nullptr;
    const auto next = point ? std::optional(point->id) : std::nullopt;
    if (m_hoverPoint == next) return;
    m_hoverPoint = next;
    publish();
}

bool CadPointControlHandler::cancelDrag() {
    if (!m_drag) return false;
    m_previewTimer.stop();
    const bool preservesDraft = m_drag->preservesDraft;
    m_drag.reset();
    if (!preservesDraft) setPreview(std::nullopt);
    return true;
}

bool CadPointControlHandler::cancelPendingEdit() {
    if (!m_pendingEdit) return false;
    m_pendingEdit->store(true);
    m_pendingEdit.reset();
    m_pendingFromPanel = false;
    setPreview(std::nullopt);
    return true;
}

void CadPointControlHandler::executeEdit(std::shared_ptr<const CadPointEdit::Capture> capture,
    const CadPointEdit::Values& values, bool fromPanel) {
    if (capture->operation->isUnchanged(values)) {
        setPreview(std::nullopt);
        return;
    }
    if (!CadPointEdit::stillCurrent(*capture)) {
        m_draft.reset();
        setPreview(std::nullopt);
        scheduleRefresh();
        reportEditFailure(tr("The CAD model changed during the edit."));
        return;
    }
    if (m_preview && !m_preview->valid) {
        const auto error = m_preview->error;
        if (fromPanel && m_draft) {
            m_draft->error = error;
            publish();
        } else {
            setPreview(std::nullopt);
            reportEditFailure(error);
        }
        return;
    }

    const auto cancelled = std::make_shared<std::atomic_bool>(false);
    m_pendingEdit = cancelled;
    m_pendingFromPanel = fromPanel;
    auto* watcher = new QFutureWatcher<CadPointEdit::Result>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
        [this, watcher, cancelled, capture, fromPanel] {
            watcher->deleteLater();
            if (m_pendingEdit != cancelled) return;
            m_pendingEdit.reset();
            m_pendingFromPanel = false;
            const auto result = watcher->result();
            QString error = result.error;
            const bool committed = result.definition && result.mesh && CadPointEdit::publish(*capture, result, error);
            if (!committed) {
                if (error.isEmpty()) error = tr("The CAD shape could not be rebuilt.");
                if (fromPanel && m_draft) {
                    m_draft->error = error;
                    publish();
                } else {
                    setPreview(std::nullopt);
                    reportEditFailure(error);
                }
                return;
            }
            m_draft.reset();
            m_previewValues.reset();
            m_preview.reset();
            scheduleRefresh();
        });
    watcher->setFuture(QtConcurrent::run([capture = std::move(capture), values, cancelled] {
        return capture->operation->rebuild(*capture->definition, values, *cancelled,
                                            capture->version->meshSettings);
    }));
    publish();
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
    if (!isCurrentView(input.viewId)) return false;
    updateHover(std::nullopt);
    if (input.event->button() != Qt::LeftButton ||
        input.event->buttons() != Qt::LeftButton || input.event->modifiers() != Qt::NoModifier)
        return false;

    const auto position = input.event->position();
    const auto* displayed = hitPoint(position);
    if (!displayed) {
        clearInspection();
        cancelPendingEdit();
        publish();
        return false;
    }
    const auto displayedId = displayed->id;
    // Confirm that the marker hit in the published view still resolves to a
    // visible point of the live instance, even if a DB refresh was queued.
    const auto target = refresh();
    if (!target || !isCurrentView(input.viewId)) return false;
    const auto* current = hitPoint(position);
    if (!current || !(current->id == displayedId)) return false;

    // Keep an in-progress draft across a click on its marker. A draft
    // equivalent to the original coordinates can give way to a new drag.
    const bool preservesDraft = m_inspection && m_inspection->id == current->id && m_draft &&
        (m_draft->values || !m_draft->error.isEmpty());
    if (!preservesDraft) {
        cancelPendingEdit();
        inspect(*target, current->id);
        if (!m_inspection) return false;
        publish();
    }
    m_drag = Drag{target->instance, target->version, current->id,
                  current->world, std::nullopt, position, m_overlay->m_projection,
                  m_inspection->edit, preservesDraft};
    return true;
}

bool CadPointControlHandler::onMouseMoveEvent(const MouseInputEvent& input) {
    if (!m_drag) {
        if (isCurrentView(input.viewId)) {
            if (m_refreshScheduled) refresh();
            updateHover(input.event->buttons() == Qt::NoButton && !m_pendingEdit
                ? std::optional(input.event->position()) : std::nullopt);
        }
        return false;
    }
    if (!isCurrentView(input.viewId) || !input.event->buttons().testFlag(Qt::LeftButton)) {
        cancelDrag();
        return false;
    }
    updateDragTarget(input.event->position());
    if (m_drag && m_drag->values && !m_previewTimer.isActive()) m_previewTimer.start();
    return true;
}

void CadPointControlHandler::updateDragTarget(const QPointF& position) {
    if (m_refreshScheduled) refresh();
    if (!m_drag) return;
    const auto screenDelta = position - m_drag->pressPosition;
    const auto threshold = QGuiApplication::styleHints()->startDragDistance();
    m_drag->moved |= QPointF::dotProduct(screenDelta, screenDelta) >= threshold * threshold;
    if (!m_drag->moved || !m_drag->edit || m_drag->preservesDraft) return;
    const auto offset = m_drag->projection.worldDeltaFromScreenDrag(
        m_drag->pressPosition, position, m_drag->anchor);
    auto values = CadPointEdit::valuesFromWorld(*m_drag->edit, m_drag->anchor + offset);
    m_drag->values = values.isEmpty() ? std::nullopt : std::optional(std::move(values));
}

void CadPointControlHandler::publishDragPreview() {
    if (m_refreshScheduled) refresh();
    if (!m_drag || !m_drag->values || m_previewValues == m_drag->values) return;
    setPreview(m_drag->values);
}

bool CadPointControlHandler::onMouseReleaseEvent(const MouseInputEvent& input) {
    if (!m_drag || input.event->button() != Qt::LeftButton) return false;
    const bool sameView = isCurrentView(input.viewId);
    if (sameView) updateDragTarget(input.event->position());
    m_previewTimer.stop();
    if (!sameView) {
        cancelDrag();
        return false;
    }
    if (m_drag && m_drag->moved && m_drag->edit && !m_drag->values) {
        cancelDrag();
        return true;
    }
    publishDragPreview();
    auto drag = std::exchange(m_drag, std::nullopt);
    if (drag && drag->moved && drag->values)
        executeEdit(std::move(drag->edit), *drag->values, false);
    else if (drag && !drag->moved && drag->edit && m_inspection && isCurrentView(input.viewId))
        emit m_overlay->coordinateFocusRequested(m_inspection->token);
    return sameView;
}

bool CadPointControlHandler::onKeyPressEvent(const KeyInputEvent& input) {
    return input.event->key() == Qt::Key_Escape && isCurrentView(input.viewId) &&
        (cancelDrag() || cancelDraft() || cancelPendingEdit());
}

bool CadPointControlHandler::onWheelEvent(const WheelInputEvent&) {
    updateHover(std::nullopt);
    cancelDrag();
    return false;
}
