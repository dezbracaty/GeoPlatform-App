#pragma once

#ifdef JOURNALSYSTEM_ENABLED
#include "JournalSystem.h"
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <atomic>

class JournalTutorialPresenter {
public:
    explicit JournalTutorialPresenter(QQmlEngine& engine) : m_engine(engine) {}
    ~JournalTutorialPresenter() { clear(); }

    void clear() {
        for (const auto& connection : m_connections) QObject::disconnect(connection);
        m_connections.clear();
        delete m_overlay.data();
        m_overlay = nullptr;
        m_window = nullptr;
        m_frames.reset();
        m_token = 0;
    }

    JournalSystem::CueState show(const JournalSystem::ReplayCue& cue) {
        using State = JournalSystem::CueState;
        if (!cue.window || !cue.window->isExposed() || !cue.window->isVisible() ||
            QGuiApplication::applicationState() != Qt::ApplicationActive ||
            !QRectF(QPointF(), cue.window->size()).contains(cue.point))
            return State::Unavailable;
        if (m_window != cue.window || !m_overlay) {
            clear();
            QQmlComponent component(&m_engine,
                QUrl("qrc:/qt/qml/GeoPlatform/qml/components/JournalTutorialOverlay.qml"));
            if (!component.isReady()) {
                qWarning() << "Journal tutorial overlay unavailable:" << component.errorString();
                return State::Unavailable;
            }
            auto* object = component.create();
            m_overlay = qobject_cast<QQuickItem*>(object);
            if (!m_overlay) { delete object; return State::Unavailable; }
            m_window = cue.window;
            m_overlay->setParent(m_window->contentItem());
            m_overlay->setParentItem(m_window->contentItem());
            m_frames = std::make_shared<Frames>();
            auto frames = m_frames;
            m_connections.append(QObject::connect(m_window, &QQuickWindow::beforeSynchronizing, m_window,
                [frames] { frames->sync.store(frames->requested.load()); }, Qt::DirectConnection));
            m_connections.append(QObject::connect(m_window, &QQuickWindow::frameSwapped, m_window,
                [frames] { frames->ack.store(frames->sync.load()); }, Qt::DirectConnection));
            m_connections.append(QObject::connect(m_window, &QQuickWindow::sceneGraphInvalidated, m_window,
                [frames] { frames->ack.store(0); frames->sync.store(0); }, Qt::DirectConnection));
        }
        const bool press = cue.type == QEvent::MouseButtonPress || cue.type == QEvent::MouseButtonDblClick;
        auto* highlightedItem = cue.target ? cue.target : findHighlightable(m_window->contentItem(), cue.point);
        if (!cue.target && highlightedItem && obscured(highlightedItem, cue.point)) highlightedItem = nullptr;
        QRectF rect;
        if (highlightedItem && isHighlightable(highlightedItem) && highlightedItem->isVisible() && highlightedItem->isEnabled() &&
            highlightedItem->contains(highlightedItem->mapFromScene(cue.point))) {
            rect = highlightedItem->mapRectToScene(QRectF(0, 0, highlightedItem->width(), highlightedItem->height()));
            for (auto* parent = highlightedItem->parentItem(); parent; parent = parent->parentItem())
                if (parent->clip()) rect = rect.intersected(parent->mapRectToScene(QRectF(0, 0, parent->width(), parent->height())));
            rect = rect.intersected(QRectF(QPointF(), m_window->size()));
        }
        if (m_token != cue.token || m_point != cue.point || m_rect != rect || m_highlightedItem != highlightedItem) {
            m_token = cue.token;
            m_point = cue.point;
            m_rect = rect;
            m_highlightedItem = highlightedItem;
            m_overlay->setProperty("point", cue.point);
            m_overlay->setProperty("highlight", rect);
            m_overlay->setProperty("pressedCue", press);
            m_overlay->setProperty("shown", true);
            m_confirmed.invalidate();
            m_frames->requested.store(++m_generation);
            m_window->update();
        }
        if (!press) return State::Presented;
        if (m_frames->ack.load() != m_generation) return State::Waiting;
        if (!m_confirmed.isValid()) m_confirmed.start();
        return m_confirmed.elapsed() >= 160 ? State::Presented : State::Waiting;
    }

private:
    struct Frames {
        std::atomic<quint64> requested{0}, sync{0}, ack{0};
    };
    bool isHighlightable(QQuickItem* item) const {
        QVariant result;
        QMetaObject::invokeMethod(m_overlay, "isHighlightable", Q_RETURN_ARG(QVariant, result),
                                 Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(item))));
        return result.toBool();
    }
    QQuickItem* findHighlightable(QQuickItem* item, const QPointF& point) const {
        if (item == m_overlay || !item->isVisible() || !item->isEnabled()) return nullptr;
        const bool inside = item->contains(item->mapFromScene(point));
        if (item->clip() && !inside) return nullptr;
        if (inside && isHighlightable(item)) return item;
        QQuickItem* found = nullptr;
        for (auto* child : item->childItems()) {
            if (auto* candidate = findHighlightable(child, point)) {
                if (found && found != candidate) return nullptr;
                found = candidate;
            }
        }
        return found;
    }

    bool covers(QQuickItem* item, const QPointF& point) const {
        if (item == m_overlay || !item->isVisible() || item->opacity() <= 0) return false;
        const bool inside = item->contains(item->mapFromScene(point));
        if (item->clip() && !inside) return false;
        if (inside && (item->flags().testFlag(QQuickItem::ItemHasContents) ||
                       item->acceptedMouseButtons() != Qt::NoButton)) return true;
        for (auto* child : item->childItems())
            if (covers(child, point)) return true;
        return false;
    }

    bool obscured(QQuickItem* item, const QPointF& point) const {
        for (auto* branch = item; branch && branch->parentItem(); branch = branch->parentItem()) {
            if (branch->z() < 0 || branch->rotation() != 0 || branch->scale() != 1) return true;
            bool after = false;
            for (auto* sibling : branch->parentItem()->childItems()) {
                if (sibling == branch) { after = true; continue; }
                if ((sibling->z() > branch->z() || (after && sibling->z() == branch->z())) &&
                    covers(sibling, point)) return true;
            }
        }
        return false;
    }

    QQmlEngine& m_engine;
    QPointer<QQuickWindow> m_window;
    QPointer<QQuickItem> m_overlay, m_highlightedItem;
    QList<QMetaObject::Connection> m_connections;
    std::shared_ptr<Frames> m_frames;
    QElapsedTimer m_confirmed;
    quint64 m_token{0}, m_generation{0};
    QPointF m_point;
    QRectF m_rect;
};
#endif
