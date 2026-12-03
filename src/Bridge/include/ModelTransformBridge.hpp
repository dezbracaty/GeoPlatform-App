#pragma once

#include "ObservableBridgeBase.hpp"

#include <QVector3D>

class ModelTransformBridge final : public bridge::ObservableBridgeBase {
    Q_OBJECT
    Q_PROPERTY(Mode mode READ mode NOTIFY sessionChanged)
    Q_PROPERTY(int revision READ revision NOTIFY valuesChanged)
    Q_PROPERTY(QVector3D values READ values NOTIFY valuesChanged)
    Q_PROPERTY(QVector3D dimensions READ dimensions NOTIFY valuesChanged)

public:
    enum Mode { None, Move, Rotate, Scale };
    Q_ENUM(Mode)

    static ModelTransformBridge* instance();
    static ModelTransformBridge* create(QQmlEngine*, QJSEngine*);

    Mode mode() const { return m_mode; }
    int revision() const { return m_revision; }
    QVector3D values() const { return m_values; }
    QVector3D dimensions() const { return m_dimensions; }

    void openSession(Mode mode, DBInstanceID actor);
    void closeSession(Mode mode);
    void projectValues(const QVector3D& values, const QVector3D& dimensions = {});

    Q_INVOKABLE bool apply(int revision, int axes, const QVector3D& values,
                           bool dimensions, int lockedAxis);
    Q_INVOKABLE void cancel();

signals:
    void sessionChanged();
    void valuesChanged();
    void refreshRequested(Mode mode);
    void cancelRequested(Mode mode);
    void editRequested(Mode mode, int axes, const QVector3D& values,
                       bool dimensions, int lockedAxis, bool& accepted);

private:
    ModelTransformBridge();
    bool isEditableSelection(DBInstanceID actor) const;
    void handleDatabaseChange(const DocumentManager::ChangeNotification& notification) override;

    Mode m_mode = None;
    DBInstanceID m_actor;
    int m_revision = 0;
    QVector3D m_values;
    QVector3D m_dimensions;
};
