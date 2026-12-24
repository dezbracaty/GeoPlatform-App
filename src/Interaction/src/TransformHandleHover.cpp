#include "TransformHandleHover.hpp"

#include "InteractionRuntime.hpp"
#include "PickService.hpp"
#include "ViewportInputRouter.hpp"
#include <DocumentManager.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <TransactionManager.hpp>
#include <WidgetDB.hpp>
#include <QCursor>
#include <QGuiApplication>
#include <QMouseEvent>
#include <utility>

using GeoPlatform::Rendering::PickDetail;
using GeoPlatform::Rendering::PickFeature;
using GeoPlatform::Rendering::PickStatus;

TransformHandleHover::TransformHandleHover() {
    connect(&interactionPickService(), &PickService::pickCompleted, this,
            &TransformHandleHover::accept, Qt::QueuedConnection);
    connect(ViewportInputRouter::getInstance(), &ViewportInputRouter::pointerExited,
            this, [this](qulonglong view) {
        if (m_view == DBInstanceID(view) && m_cursor != Qt::ClosedHandCursor) clear();
    });
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged,
                this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) clear();
        });
    }
}

TransformHandleHover::~TransformHandleHover() {
    clear();
}

void TransformHandleHover::setTarget(DBInstanceID view, DBInstanceID widget) {
    if (m_view == view && m_widget == widget) return;
    clear();
    m_view = view;
    m_widget = widget;
}

void TransformHandleHover::request(DBInstanceID view, DBInstanceID widget, const QMouseEvent& event) {
    auto& picks = interactionPickService();
    if (event.buttons() != Qt::NoButton ||
        !widget.isValid() || !picks.supportsFeature(view, PickFeature::SubTarget)) {
        clear();
        return;
    }
    setTarget(view, widget);
    const auto request = picks.requestForView(view, event.position().toPoint(), PickChannel::Hover,
                                             PickDetail::Object, PickDelivery::LatestOnly);
    if (request) m_request = request;
    else clear();
}

void TransformHandleHover::beginDrag(DBInstanceID view, DBInstanceID widget, int part) {
    setTarget(view, widget);
    cancelPick();
    if (setHoveredPart(part)) setCursor(Qt::ClosedHandCursor);
}

void TransformHandleHover::clear() {
    cancelPick();
    setHoveredPart(-1);
    setCursor(Qt::ArrowCursor);
    m_view = DBInstanceID{};
    m_widget = DBInstanceID{};
}

void TransformHandleHover::accept(const PickSnapshot& snapshot) {
    if (!m_request || snapshot.requestId != m_request || snapshot.viewId != m_view) return;
    m_request = 0;
    const auto& result = snapshot.result;
    const int part = snapshot.status == PickStatus::Hit &&
                     result.objectId == m_widget && result.subTarget
        ? static_cast<int>(*result.subTarget) : -1;
    const bool found = setHoveredPart(part);
    setCursor(found && part >= 0 ? Qt::OpenHandCursor : Qt::ArrowCursor);
}

bool TransformHandleHover::setHoveredPart(int part) {
    if (!m_widget.isValid()) return false;
    auto* document = DocumentManager::instance();
    const auto widget = document ? document->getDB<WidgetDB>(m_widget) : nullptr;
    if (!widget) return false;
    if (widget->getHoveredPart() != part) {
        TransientUpdateGuard transient;
        ImmediateNotifyGuard immediate;
        widget->setHoveredPart(part);
    }
    return true;
}

void TransformHandleHover::setCursor(Qt::CursorShape shape) {
    if (m_cursor == shape || !qGuiApp) return;
    if (shape == Qt::ArrowCursor) {
        QGuiApplication::restoreOverrideCursor();
    } else if (m_cursor == Qt::ArrowCursor) {
        QGuiApplication::setOverrideCursor(QCursor(shape));
    } else {
        QGuiApplication::changeOverrideCursor(QCursor(shape));
    }
    m_cursor = shape;
}

void TransformHandleHover::cancelPick() {
    if (const auto request = std::exchange(m_request, 0)) {
        interactionPickService().cancel(request);
    }
}
