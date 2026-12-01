#include "CadPointControlHandler.hpp"
#include "CadPointEdit.hpp"
#include "CadFaceEdit.hpp"
#include "CadEditGeometry.hpp"
#include "InteractionRegistration.hpp"
#include "ViewportInputRouter.hpp"

#include <ActionManager.hpp>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelObjectDB.hpp>
#include <SelectionBridge.hpp>
#include <MaterialDB.hpp>
#include <ModelPartDB.hpp>
#include <TransientPolyDataActorDB.hpp>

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

CadPointControlHandler::CadPointControlHandler(QObject* parent) : IActionHandlerBase(parent) {
    connect(ViewportInputRouter::getInstance(), &ViewportInputRouter::pointerExited,
            this, [this](qulonglong viewId) {
        if (isCurrentView(viewId)) {
            m_faceClick.reset();
            cancelDrag();
            updateHover(std::nullopt);
        }
    });
    connect(SelectionBridge::instance(), &SelectionBridge::activeTargetChanged,
            this, &CadPointControlHandler::selectionChanged);
    connect(ActionManager::getInstance(), &ActionManager::exclusiveHandlerChanged,
            this, &CadPointControlHandler::syncView);
    connect(ViewportInputRouter::getInstance(), &ViewportInputRouter::pointerCanceled,
            this, [this](qulonglong viewId) {
        if (isCurrentView(viewId)) {
            m_faceClick.reset();
            cancelDrag();
            updateHover(std::nullopt);
        }
    });
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) {
                m_faceClick.reset();
                cancelDrag();
                updateHover(std::nullopt);
            }
        });
        connect(app, &QGuiApplication::focusWindowChanged, this, [this] {
            m_faceClick.reset();
            cancelDrag();
            updateHover(std::nullopt);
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
        m_faceClick.reset();
        clearInspection();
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
    m_faceClick.reset();
    clearInspection();
    if (m_overlay) m_overlay->clear();
    m_overlay = overlay;
    scheduleRefresh();
}

void CadPointControlHandler::selectionChanged() {
    m_faceClick.reset();
    clearInspection();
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
        m_overlay->clear();
        return std::nullopt;
    }
    const auto previousProjection = m_overlay->m_projection;
    m_overlay->project(*target->instance, *target->object, *target->version);
    if (m_drag && !(m_drag->projection == m_overlay->m_projection)) cancelDrag();
    if (m_inspection) {
        if (m_inspection->instanceId != target->instance->getDBInstanceID()) {
            clearInspection();
        } else {
            const auto binding = std::find_if(target->version->bindings.begin(), target->version->bindings.end(),
                [this](const auto& leaf) { return leaf.valid && leaf.occurrenceId == m_inspection->id.occurrenceId
                    && leaf.solidIndex == m_inspection->id.solidIndex; });
            const auto part = binding == target->version->bindings.end() ? nullptr
                : DocumentManager::instance()->getDB<ModelPartDB>(binding->partId);
            if (!part || (m_inspection->id.sourceVertex == 0 &&
                          target->version != m_inspection->version)) {
                clearInspection();
            } else if (target->version != m_inspection->version ||
                       !(target->instance->getTransformMatrix().cast<double>() *
                         part->getLocalTransform().getMatrix().cast<double>() *
                         binding->definitionToPart).isApprox(m_inspection->toWorld, 1e-12) ||
                       (m_inspection->edit && !CadPointEdit::stillCurrent(*m_inspection->edit))) {
                const auto id = m_inspection->id;
                cancelDrag();
                if (id.sourceVertex) inspect(*target, id);
                else clearInspection();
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
    auto edit = CadPointEdit::captureVertex(target.instance, target.version, key, id.sourceVertex);
    auto edges = CadPointEdit::relatedEdges(*definition, *point, target.version->meshSettings.linearDeflectionMm);
    m_inspection = Inspection{id, QString::number(++m_nextInspection), target.instance->getDBInstanceID(), target.version, toWorld,
        {p[0], p[1], p[2]}, QString::fromStdString(part->getDisplayName()), std::move(edit), std::move(edges), {}};
    m_draft.reset();
    setPreview(std::nullopt);
}

bool CadPointControlHandler::inspectFace(const Target& target, const QPointF& position) {
    if (!m_overlay->m_projection.isValid()) return false;
    const auto ray = m_overlay->m_projection.rayFromScreen(position);
    const auto hit = target.instance->intersectWorldRay(ray.origin, ray.direction);
    if (!hit) return false;
    auto* document = DocumentManager::instance();
    for (const auto& entry : document->getDBInstancesByType(TypeID::MODEL_INSTANCE_DB)) {
        const auto model = std::dynamic_pointer_cast<ModelInstanceDB>(entry);
        if (model && model != target.instance && model->isVisible() &&
            model->intersectWorldRay(ray.origin, ray.direction, hit->worldDistance)) return false;
    }

    const auto leaf = std::find_if(target.version->bindings.begin(), target.version->bindings.end(),
        [&hit](const auto& binding) { return binding.valid && binding.partId == hit->partId; });
    if (leaf == target.version->bindings.end()) return false;
    const auto part = document->getDB<ModelPartDB>(leaf->partId);
    const auto* definition = target.version->definitionFor(*leaf);
    if (!part || !definition) return false;
    const CadAssemblyDB::Matrix toWorld = target.instance->getTransformMatrix().cast<double>() *
        part->getLocalTransform().getMatrix().cast<double>() * leaf->definitionToPart;
    if (!toWorld.allFinite() || !toWorld.fullPivLu().isInvertible()) return false;
    const CadAssemblyDB::Matrix fromWorld = toWorld.inverse();
    const Eigen::Vector4d origin = fromWorld * Eigen::Vector4d(ray.origin.x, ray.origin.y, ray.origin.z, 1.);
    const Eigen::Vector4d direction = fromWorld * Eigen::Vector4d(ray.direction.x, ray.direction.y, ray.direction.z, 0.);
    const auto faceIndex = CadFaceEdit::pickFace(*definition, origin.head<3>(), direction.head<3>());
    auto edit = CadPointEdit::captureFace(target.instance, target.version, leaf->key(), faceIndex);
    if (!edit) return false;
    if (m_inspection && m_inspection->edit && m_inspection->version == target.version &&
        m_inspection->edit->bindingKey == leaf->key() && m_inspection->edit->faceIndex == faceIndex)
        return true;
    auto selected = std::make_unique<CadPointEdit::Preview>(edit->operation->selectionRegion());
    if (!selected->valid) return false;
    m_inspection = Inspection{{leaf->occurrenceId, leaf->solidIndex, 0}, QString::number(++m_nextInspection),
        target.instance->getDBInstanceID(), target.version, toWorld, Eigen::Vector3d::Zero(),
        QString::fromStdString(part->getDisplayName()), std::move(edit), {}, std::move(selected)};
    m_draft.reset();
    setPreview(std::nullopt);
    return true;
}

void CadPointControlHandler::finishFaceClick(const MouseInputEvent& input) {
    if (input.event->button() != Qt::LeftButton) return;
    const auto click = std::exchange(m_faceClick, std::nullopt);
    if (!click || !isCurrentView(input.viewId) || input.event->modifiers() != Qt::NoModifier) return;
    const auto position = input.event->position();
    if ((position - click->pressPosition).manhattanLength() >= QGuiApplication::styleHints()->startDragDistance())
        return;
    const auto target = refresh();
    if (!target || target->instance->getDBInstanceID() != click->instanceId) return;
    if (inspectFace(*target, position)) {
        emit m_overlay->coordinateFocusRequested(m_inspection->token);
    } else {
        clearInspection();
        publish();
    }
}

void CadPointControlHandler::clearInspection() {
    m_drag.reset();
    if (m_previewJob) m_previewJob->store(true);
    m_pendingCommit.reset();
    m_inspection.reset();
    m_draft.reset();
    m_previewValues.reset();
    m_completedValues.reset();
    m_preview.reset();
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
    selection.outline = inspection.relatedEdges;
    const auto& preview = m_preview && (m_preview->valid || !inspection.region) ? *m_preview
        : inspection.region ? *inspection.region : selection;
    auto geometry = CadPointEdit::previewGeometry(preview, inspection.toWorld,
        m_overlay->m_projection);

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
    // Use the existing gizmo pass for a moving vertex and its reconstructed
    // neighborhood, since the committed shell can occlude an inward preview.
    m_previewActor->setDrawOnTop(preview.valid && preview.marker.has_value());
    m_previewActor->setGeometry(std::move(geometry));
    if (!m_previewActor->isVisible()) m_previewActor->setVisible(true);
}

void CadPointControlHandler::setPreview(std::optional<CadPointEdit::Values> values) {
    m_pendingCommit.reset();
    m_previewValues = std::move(values);
    if (!m_drag || !m_previewValues) {
        if (m_previewJob) m_previewJob->store(true);
        m_completedValues.reset();
        m_preview.reset();
    }
    startPreview();
    updatePresentation();
    publish();
}

void CadPointControlHandler::startPreview() {
    if (m_previewJob || !m_inspection || !m_inspection->edit || !m_previewValues) return;
    const auto capture = m_inspection->edit;
    const auto cancelled = std::make_shared<std::atomic_bool>(false);
    m_previewJob = cancelled;
    auto* watcher = new QFutureWatcher<CadPointEdit::Preview>(this);
    const auto values = *m_previewValues;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, capture, cancelled, values] {
        watcher->deleteLater();
        m_previewJob.reset();
        if (cancelled->load()) {
            startPreview();
            return;
        }
        if (!m_inspection || m_inspection->edit != capture || !CadPointEdit::stillCurrent(*capture)) return;
        const bool latest = m_previewValues && *m_previewValues == values;
        auto result = watcher->result();
        // A drag coalesces inputs. Show the latest completed geometry while
        // the worker takes the newest request, then commit only the release value.
        if (latest || (m_drag && result.valid)) {
            m_completedValues = values;
            m_preview = std::make_unique<CadPointEdit::Preview>(std::move(result));
            updatePresentation();
            publish();
        }
        if (!latest) {
            startPreview();
        } else if (const auto pending = std::exchange(m_pendingCommit, std::nullopt); pending && m_inspection) {
            applyEdit(m_inspection->token, *pending);
        }
    });
    watcher->setFuture(QtConcurrent::run([capture, values, cancelled] {
        return capture->operation->preparePreview(*capture->definition, values, *cancelled);
    }));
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
    const auto& position = inspection.position;
    QVariantMap parameters{{"active", true}, {"token", inspection.token}, {"partName", inspection.partName},
        {"sourceVertex", inspection.id.sourceVertex}, {"editable", bool(inspection.edit)}};
    if (inspection.id.sourceVertex)
        parameters.insert("position", QVariant::fromValue(QVector3D(position.x(), position.y(), position.z())));

    QVariantList fields;
    if (inspection.edit) {
        const auto& operation = *inspection.edit->operation;
        parameters.insert("operationId", operation.id());
        QVariantMap texts;
        QLocale locale;
        locale.setNumberOptions(locale.numberOptions() | QLocale::OmitGroupSeparator);
        const bool showDragPrecision = m_draft ? m_draft->fromDrag : m_previewValues.has_value();
        for (const auto& field : operation.fields()) {
            fields.append(QVariantMap{{"id", field.id}, {"label", field.label}, {"unit", field.unit}});
            const auto value = m_draft ? m_draft->base.value(field.id, field.value)
                : m_previewValues ? m_previewValues->value(field.id, field.value) : field.value;
            const auto raw = m_draft ? m_draft->texts.value(field.id) : QVariant{};
            const auto text = showDragPrecision
                ? locale.toString(value, 'f', 3) : locale.toString(value, 'g', QLocale::FloatingPointShortest);
            texts.insert(field.id, raw.isValid() ? raw : QVariant(text));
        }
        parameters.insert("texts", texts);
    }
    const auto error = m_draft && !m_draft->error.isEmpty() ? m_draft->error
        : m_preview ? m_preview->error : QString{};
    parameters.insert("error", error);
    m_overlay->publishInspection(std::move(parameters), std::move(fields));
}

bool CadPointControlHandler::matchesInspection(const QString& token) const {
    return m_overlay && isCurrentView(m_overlay->viewId()) && m_inspection && m_inspection->token == token;
}

void CadPointControlHandler::setDraftText(const QString& token, const QString& id, const QString& text) {
    if (!matchesInspection(token) || !m_inspection->edit || m_drag || text.size() > 64) return;
    const auto& edit = *m_inspection->edit;
    if (!CadPointEdit::stillCurrent(edit)) {
        refresh();
        return;
    }
    const auto& fields = edit.operation->fields();
    if (std::none_of(fields.begin(), fields.end(), [&id](const auto& field) { return field.id == id; })) return;
    if (!m_draft) {
        m_draft = Draft{m_previewValues.value_or(CadPointEdit::initialValues(*edit.operation)),
            {}, {}, m_previewValues.has_value()};
    }
    auto& draft = *m_draft;
    draft.texts.insert(id, text);
    draft.error.clear();

    QLocale locale;
    locale.setNumberOptions(locale.numberOptions() | QLocale::RejectGroupSeparator);
    auto values = draft.base;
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
    setPreview(std::move(values));
}

void CadPointControlHandler::applyDraft(const QString& token) {
    applyEdit(token, CommitTrigger::Editor);
}

void CadPointControlHandler::applyEdit(const QString& token, CommitTrigger trigger) {
    if (!matchesInspection(token) || !m_inspection->edit || m_drag ||
        !m_previewValues || (m_draft && !m_draft->error.isEmpty())) return;
    if (!m_preview || m_completedValues != m_previewValues) {
        m_pendingCommit = trigger;
        return;
    }
    if (!m_preview->valid || !m_preview->prepared) return;

    // Geometry and mesh were both built by the worker that supplied the preview.
    const auto edit = m_inspection->edit;
    const auto result = m_preview->prepared;
    const auto appliedToken = token;
    QString error;
    if (!CadPointEdit::publish(*edit, *result, error)) {
        if (matchesInspection(appliedToken)) {
            if (!m_draft) m_draft = Draft{*m_previewValues, {}, {}, true};
            m_draft->error = error;
            publish();
        }
        return;
    }
    if (matchesInspection(appliedToken)) clearInspection();
    scheduleRefresh();
}

bool CadPointControlHandler::cancelDraft() {
    if (!m_draft && !m_previewValues) return false;
    m_draft.reset();
    setPreview(std::nullopt);
    return true;
}

bool CadPointControlHandler::cancelDrag() {
    if (!m_drag && m_pendingCommit != CommitTrigger::Drag) return false;
    m_drag.reset();
    m_draft.reset();
    setPreview(std::nullopt);
    return true;
}

void CadPointControlHandler::updateDrag(const QPointF& position) {
    if (m_refreshScheduled) refresh();
    if (!m_drag || !m_inspection || !m_inspection->edit) return;
    auto& drag = *m_drag;
    drag.moved |= (position - drag.press).manhattanLength() >= QGuiApplication::styleHints()->startDragDistance();
    if (!drag.moved) return;

    const auto delta = drag.projection.worldDeltaFromScreenDrag(drag.press, position, drag.anchor);
    const Eigen::Vector4d worldDelta(delta.x, delta.y, delta.z, 0.);
    Eigen::Vector3d localDelta = (m_inspection->toWorld.inverse() * worldDelta).head<3>();
    if (!localDelta.allFinite()) {
        setPreview(std::nullopt);
        return;
    }
    for (auto& coordinate : localDelta)
        if (std::abs(coordinate) <= CadEditGeometry::tolerance) coordinate = 0.;
    const auto& operation = *m_inspection->edit->operation;
    auto values = operation.fromLocalPosition(m_inspection->position + localDelta);
    auto request = operation.isUnchanged(values) ? std::nullopt : std::optional(std::move(values));
    if (request != m_previewValues) setPreview(std::move(request));
}

void CadPointControlHandler::updateHover(std::optional<QPointF> position) {
    m_hoverPosition = position;
    const auto* point = m_overlay && position ? hitPoint(*position) : nullptr;
    const auto next = point ? std::optional(point->id) : std::nullopt;
    if (m_hoverPoint == next) return;
    m_hoverPoint = next;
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
    m_faceClick.reset();
    cancelDrag();
    if (!isCurrentView(input.viewId)) return false;
    updateHover(std::nullopt);
    if (input.event->button() != Qt::LeftButton ||
        input.event->buttons() != Qt::LeftButton || input.event->modifiers() != Qt::NoModifier)
        return false;

    const auto position = input.event->position();
    const auto* displayed = hitPoint(position);
    if (!displayed) {
        if (const auto target = selectedCad())
            m_faceClick = FaceClick{position, target->instance->getDBInstanceID()};
        return false;
    }
    const auto displayedId = displayed->id;
    // Confirm that the marker hit in the published view still resolves to a
    // visible point of the live instance, even if a DB refresh was queued.
    const auto target = refresh();
    if (!target || !isCurrentView(input.viewId)) return false;
    const auto* current = hitPoint(position);
    if (!current || !(current->id == displayedId)) return false;

    inspect(*target, current->id);
    if (m_inspection && m_inspection->edit && m_overlay->m_projection.isValid()) {
        const Eigen::Vector3d anchor = (m_inspection->toWorld * m_inspection->position.homogeneous()).head<3>();
        m_drag = Drag{position, m_overlay->m_projection,
            Vector3(float(anchor.x()), float(anchor.y()), float(anchor.z()))};
    }
    return bool(m_inspection);
}

bool CadPointControlHandler::onMouseMoveEvent(const MouseInputEvent& input) {
    if (m_drag) {
        if (!isCurrentView(input.viewId) || !input.event->buttons().testFlag(Qt::LeftButton)) {
            cancelDrag();
            return false;
        }
        updateDrag(input.event->position());
        return true;
    }
    if (m_faceClick && (!isCurrentView(input.viewId) ||
        (input.event->position() - m_faceClick->pressPosition).manhattanLength() >=
            QGuiApplication::styleHints()->startDragDistance())) m_faceClick.reset();
    if (isCurrentView(input.viewId)) {
        if (m_refreshScheduled) refresh();
        updateHover(input.event->buttons() == Qt::NoButton
            ? std::optional(input.event->position()) : std::nullopt);
    }
    return false;
}

bool CadPointControlHandler::onMouseReleaseEvent(const MouseInputEvent& input) {
    if (!m_drag) {
        finishFaceClick(input);
        return false; // Preserve the normal model selection/drag release.
    }
    if (input.event->button() != Qt::LeftButton) return false;
    if (!isCurrentView(input.viewId)) {
        cancelDrag();
        return false;
    }
    updateDrag(input.event->position());
    const auto drag = std::exchange(m_drag, std::nullopt);
    if (!drag || !m_inspection) return true;
    if (drag->moved) applyEdit(m_inspection->token, CommitTrigger::Drag);
    else emit m_overlay->coordinateFocusRequested(m_inspection->token);
    return true;
}

bool CadPointControlHandler::onKeyPressEvent(const KeyInputEvent& input) {
    return input.event->key() == Qt::Key_Escape && isCurrentView(input.viewId) &&
        (cancelDrag() || cancelDraft());
}

bool CadPointControlHandler::onWheelEvent(const WheelInputEvent&) {
    m_faceClick.reset();
    cancelDrag();
    updateHover(std::nullopt);
    return false;
}
