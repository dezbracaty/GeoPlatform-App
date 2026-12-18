#pragma once

#include <QObject>
#include <QPointer>
#include <QQuickWindow>
#include <QGuiApplication>
#include <QScreen>
#include <QTimer>
#include <QScopedValueRollback>

// The main window is read-only here: only the independent Journal tool moves.
// Coalesce main geometry changes, and debounce a native title-bar drag before
// snapping to an edge. A manually separated tool stays put until the next
// main-window change or replay session.
class ReplayControlPlacement final : public QObject {
public:
    ReplayControlPlacement(QQuickWindow* main, QQuickWindow* tool)
        : QObject(tool), m_main(main), m_tool(tool) {
        m_follow.setSingleShot(true);
        m_snap.setSingleShot(true);
        m_snap.setInterval(150);
        connect(&m_follow, &QTimer::timeout, this, [this] { follow(); });
        connect(&m_snap, &QTimer::timeout, this, [this] { snap(); });
        const auto schedule = [this] { m_snap.stop(); m_follow.start(0); };
        connect(main, &QWindow::xChanged, this, schedule);
        connect(main, &QWindow::yChanged, this, schedule);
        connect(main, &QWindow::widthChanged, this, schedule);
        connect(main, &QWindow::heightChanged, this, schedule);
        connect(main, &QWindow::activeChanged, this, schedule);
        connect(main, &QWindow::visibleChanged, this, [this, schedule] { updateAvailability(); schedule(); });
        connect(main, &QWindow::windowStateChanged, this, [this, schedule] { updateAvailability(); schedule(); });
        connect(main, &QWindow::screenChanged, this, [this, schedule](QScreen* screen) { watchScreen(screen); schedule(); });
        connect(main, &QObject::destroyed, this, [this] { m_tool->setProperty("mainAvailable", false); });
        const auto moved = [this] {
            if (!m_adjusting && m_tool->isVisible() && !m_follow.isActive()) m_snap.start();
        };
        connect(tool, &QWindow::xChanged, this, moved);
        connect(tool, &QWindow::yChanged, this, moved);
        // Actual frame decorations appear after show. Recompute the gap once
        // without calling show/raise or changing the main window.
        connect(tool, &QWindow::visibleChanged, this, schedule);
        watchScreen(main->screen());
        reset();
    }

    void reset() {
        m_side = Side::Right;
        m_verticalOffset = 0;
        m_snap.stop();
        updateAvailability();
        follow();
    }

private:
    enum class Side { Right, Left };
    static constexpr int gap = 8;
    static constexpr int snapDistance = 24;

    void watchScreen(QScreen* screen) {
        disconnect(m_workAreaConnection);
        disconnect(m_geometryConnection);
        if (!screen) return;
        const auto schedule = [this] { m_snap.stop(); m_follow.start(0); };
        m_workAreaConnection = connect(screen, &QScreen::availableGeometryChanged, this, schedule);
        m_geometryConnection = connect(screen, &QScreen::geometryChanged, this, schedule);
    }

    bool available() const {
        return m_main && m_main->isVisible() && !m_main->windowStates().testFlag(Qt::WindowMinimized);
    }
    void updateAvailability() { m_tool->setProperty("mainAvailable", available()); }

    void follow() {
        if (!available() || !m_main->screen()) return;
        const QScopedValueRollback adjusting(m_adjusting, true);
        if (m_tool->screen() != m_main->screen()) m_tool->setScreen(m_main->screen());
        const QRect area = m_main->screen()->availableGeometry();
        const QRect frame = m_main->frameGeometry();
        const QSize size = m_tool->frameGeometry().size().expandedTo(m_tool->size());
        const int maxX = qMax(area.left(), area.x() + area.width() - size.width());
        const int maxY = qMax(area.top(), area.y() + area.height() - size.height());
        const int right = frame.x() + frame.width() + gap;
        const int left = frame.x() - gap - size.width();
        const bool rightFits = right >= area.left() && right <= maxX;
        const bool leftFits = left >= area.left() && left <= maxX;
        Side side = m_side;
        if (side == Side::Right && !rightFits && leftFits) side = Side::Left;
        else if (side == Side::Left && !leftFits && rightFits) side = Side::Right;
        const int x = qBound(area.left(), side == Side::Right ? right : left, maxX);
        const int y = qBound(area.top(), frame.top() + m_verticalOffset, maxY);
        if (m_tool->framePosition() != QPoint(x, y)) m_tool->setFramePosition(QPoint(x, y));
        // If the work area is full, the non-focusable tool may overlap the
        // main window. Keep it above that active main window only, never
        // raise a background instance or cover a focused business dialog.
        if (m_tool->isVisible() && frame.intersects(QRect(QPoint(x, y), size)) &&
            QGuiApplication::applicationState() == Qt::ApplicationActive &&
            QGuiApplication::focusWindow() == m_main.data())
            m_tool->raise();
    }

    void snap() {
        if (!available() || !m_tool->isVisible() || m_adjusting) return;
        const QRect main = m_main->frameGeometry();
        const QRect tool = m_tool->frameGeometry();
        if (tool.bottom() < main.top() - snapDistance || tool.top() > main.bottom() + snapDistance) return;
        const int right = qAbs(tool.left() - (main.x() + main.width() + gap));
        const int left = qAbs(tool.x() + tool.width() - (main.left() - gap));
        if (qMin(right, left) > snapDistance) return;
        m_side = right <= left ? Side::Right : Side::Left;
        m_verticalOffset = tool.top() - main.top();
        follow();
    }

    QPointer<QQuickWindow> m_main;
    QQuickWindow* m_tool;
    QTimer m_follow, m_snap;
    QMetaObject::Connection m_workAreaConnection, m_geometryConnection;
    Side m_side{Side::Right};
    int m_verticalOffset{0};
    bool m_adjusting{false};
};
