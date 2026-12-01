#include "CadPointControlHandler.hpp"
#include "CadPointEdit.hpp"
#include "CadFaceEdit.hpp"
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
            updateHover(std::nullopt);
        }
    });
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) {
                m_faceClick.reset();
                updateHover(std::nullopt);
            }
        });
        connect(app, &QGuiApplication::focusWindowChanged, this, [this] {
            m_faceClick.reset();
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
    auto edges = CadPointEdit::relatedEdges(*definition, *point, target.version->meshSettings.linearDeflectionMm);
    m_inspection = Inspection{id, QString::number(++m_nextInspection), target.instance->getDBInstanceID(), target.version, toWorld,
        {p[0], p[1], p[2]}, QString::fromStdString(part->getDisplayName()), {}, std::move(edges), {}};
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
    if (m_facePreviewJob) m_facePreviewJob->store(true);
    m_applyAfterPreview = false;
    m_inspection.reset();
    m_draft.reset();
    m_previewValues.reset();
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
    // Publish faces and strokes as one renderer update.
    m_previewActor->setGeometry(std::move(geometry));
    if (!m_previewActor->isVisible()) m_previewActor->setVisible(true);
}

void CadPointControlHandler::setPreview(std::optional<CadPointEdit::Values> values) {
    if (m_facePreviewJob) m_facePreviewJob->store(true);
    m_applyAfterPreview = false;
    m_previewValues = std::move(values);
    m_preview.reset();
    startFacePreview();
    updatePresentation();
    publish();
}

void CadPointControlHandler::startFacePreview() {
    if (m_facePreviewJob || !m_inspection || !m_inspection->edit || !m_previewValues) return;
    const auto capture = m_inspection->edit;
    const auto cancelled = std::make_shared<std::atomic_bool>(false);
    m_facePreviewJob = cancelled;
    auto* watcher = new QFutureWatcher<CadPointEdit::Preview>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, capture, cancelled] {
        watcher->deleteLater();
        m_facePreviewJob.reset();
        if (cancelled->load()) {
            startFacePreview();
            return;
        }
        if (!m_inspection || m_inspection->edit != capture || !CadPointEdit::stillCurrent(*capture)) return;
        m_preview = std::make_unique<CadPointEdit::Preview>(watcher->result());
        updatePresentation();
        publish();
        if (std::exchange(m_applyAfterPreview, false) && m_inspection)
            applyDraft(m_inspection->token);
    });
    watcher->setFuture(QtConcurrent::run([capture, values = *m_previewValues, cancelled] {
        return capture->operation->preparePreview(*capture->definition, values, *cancelled);
    }));
}

void CadPointControlHandler::publish() {
    if (!m_overlay) return;
    const auto* hovered = m_hoverPoint && m_hoverPosition ? hitPoint(*m_hoverPosition) : nullptr;
    m_overlay->publishHover(hovered);
    m_overlay->publish(m_inspection ? &m_inspection->id : nullptr,
        m_hoverPoint ? &*m_hoverPoint : nullptr);
    if (!m_inspection) {
        m_overlay->publishInspection({});
        return;
    }
    const auto& inspection = *m_inspection;
    const auto& position = inspection.position;
    QVariantMap parameters{{"active", true}, {"token", inspection.token}, {"partName", inspection.partName},
        {"sourceVertex", inspection.id.sourceVertex}, {"editable", bool(inspection.edit)},
        {"draftActive", bool(m_draft)}};
    if (inspection.id.sourceVertex)
        parameters.insert("position", QVariant::fromValue(QVector3D(position.x(), position.y(), position.z())));

    QVariantList fields;
    if (inspection.edit) {
        const auto& operation = *inspection.edit->operation;
        parameters.insert("operationId", operation.id());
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
    m_overlay->publishInspection(std::move(parameters), std::move(fields));
}

bool CadPointControlHandler::matchesInspection(const QString& token) const {
    return m_overlay && isCurrentView(m_overlay->viewId()) && m_inspection && m_inspection->token == token;
}

void CadPointControlHandler::setDraftText(const QString& token, const QString& id, const QString& text) {
    if (!matchesInspection(token) || !m_inspection->edit || text.size() > 64) return;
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
    setPreview(std::move(values));
}

void CadPointControlHandler::applyDraft(const QString& token) {
    if (!matchesInspection(token) || !m_inspection->edit ||
        !m_draft || !m_previewValues || !m_draft->error.isEmpty()) return;
    if (!m_preview) {
        m_applyAfterPreview = true;
        return;
    }
    if (!m_preview->valid || !m_preview->prepared) return;

    // Geometry and mesh were both built by the worker that supplied the preview.
    const auto edit = m_inspection->edit;
    const auto result = m_preview->prepared;
    const auto appliedToken = token;
    QString error;
    if (!CadPointEdit::publish(*edit, *result, error)) {
        if (matchesInspection(appliedToken) && m_draft) {
            m_draft->error = error;
            publish();
        }
        return;
    }
    if (matchesInspection(appliedToken)) clearInspection();
    scheduleRefresh();
}

bool CadPointControlHandler::cancelDraft() {
    if (!m_draft) return false;
    m_draft.reset();
    setPreview(std::nullopt);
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
    return bool(m_inspection);
}

bool CadPointControlHandler::onMouseMoveEvent(const MouseInputEvent& input) {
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
    finishFaceClick(input);
    return false; // Preserve the normal model selection/drag release.
}

bool CadPointControlHandler::onKeyPressEvent(const KeyInputEvent& input) {
    return input.event->key() == Qt::Key_Escape && isCurrentView(input.viewId) &&
        cancelDraft();
}

bool CadPointControlHandler::onWheelEvent(const WheelInputEvent&) {
    m_faceClick.reset();
    updateHover(std::nullopt);
    return false;
}
