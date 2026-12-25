#pragma once

#include <RenderView.hpp>

#include <QObject>
#include <QPointer>

#include <map>
#include <memory>

class WindowDB;

class RenderViewBindingService final : public QObject {
    Q_OBJECT

public:
    static RenderViewBindingService* getInstance();

    Q_INVOKABLE void activate(GeoPlatform::Rendering::RenderView* view);
    Q_INVOKABLE bool copyCameraState(GeoPlatform::Rendering::RenderView* target,
                                      GeoPlatform::Rendering::RenderView* source);

    // Called after QML has released its windows and before the engine is destroyed.
    bool finishClosingViews();

    qulonglong renderViewIdForWindow(DBInstanceID windowId) const;

signals:
    void viewsClosed();

private:
    explicit RenderViewBindingService(QObject* parent);

    struct Binding {
        QPointer<GeoPlatform::Rendering::RenderView> view;
        std::shared_ptr<WindowDB> window;
        DBInstanceID cameraId{INVALID_DB_ID};
        bool ownsCamera{false};
        GeoPlatform::Rendering::RenderViewState state;
    };

    void attach(GeoPlatform::Rendering::RenderView* view);
    void viewChanged(GeoPlatform::Rendering::RenderView* view);
    void updateGeometry(const Binding& binding) const;
    void unregister(Binding binding);
    Binding* bindingFor(GeoPlatform::Rendering::RenderView* view);

    std::map<qulonglong, Binding> m_views;
};
