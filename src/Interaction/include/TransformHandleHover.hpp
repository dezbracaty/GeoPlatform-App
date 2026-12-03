#pragma once

#include <BaseID.hpp>
#include <QObject>

class QMouseEvent;
struct PickSnapshot;

// Feedback shared by the three exclusive transform tools. The handlers still
// own the widget and the drag transaction.
class TransformHandleHover final : public QObject {
public:
    TransformHandleHover();
    ~TransformHandleHover() override;

    void request(DBInstanceID view, DBInstanceID widget, const QMouseEvent& event);
    void beginDrag(DBInstanceID view, DBInstanceID widget, int part);
    void clear();

private:
    void setTarget(DBInstanceID view, DBInstanceID widget);
    void accept(const PickSnapshot& snapshot);
    bool setHoveredPart(int part);
    void setCursor(Qt::CursorShape shape);
    void cancelPick();

    DBInstanceID m_view;
    DBInstanceID m_widget;
    std::uint64_t m_request = 0;
    Qt::CursorShape m_cursor = Qt::ArrowCursor;
};
