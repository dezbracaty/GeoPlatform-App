#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QtQml/QQmlExtensionPlugin>

#include <iostream>
#include <memory>

Q_IMPORT_QML_PLUGIN(RenderPlugin)

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(R"(
        import QtQuick
        import Render 1.0
        OrcaViewNavigator {
            width: 88
            height: 88
            viewDirection: Qt.vector3d(1, 0, 0)
            viewUp: Qt.vector3d(0, 0, 1)
        }
    )", QUrl());
    QQuickWindow window;
    window.resize(176, 176);
    std::unique_ptr<QObject> object(component.create());
    auto* cube = qobject_cast<QQuickItem*>(object.get());
    if (!cube) {
        std::cerr << component.errorString().toStdString();
        return 1;
    }
    cube->setParentItem(window.contentItem());
    QSignalSpy activations(cube, SIGNAL(directionActivated(QVector3D)));
    if (!activations.isValid()) return 1;
    window.show();

    const auto hit = [&](const QPointF& position, const QVector3D& expected) {
        activations.clear();
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, position.toPoint());
        if (expected.isNull()) return activations.isEmpty();
        return activations.size() == 1 &&
            (activations.front().front().value<QVector3D>().normalized() -
             expected.normalized()).length() < .001f;
    };
    // Dispatch already-due alignment timers after first-window font initialization.
    QTest::qWait(280);
    QCoreApplication::processEvents();
    if (!hit({44, 44}, {1, 0, 0}) || !hit({44, 16}, {1, 0, 1}) ||
        !hit({72, 16}, {1, 1, 1}) || !hit({2, 2}, {})) {
        std::cerr << "Aligned face/edge/corner hit regions are incorrect\n";
        return 2;
    }
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, QPoint(44, 44));
    QTest::mouseMove(&window, QPoint(70, 70));
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, QPoint(70, 70));
    QTest::mouseClick(&window, Qt::RightButton, Qt::NoModifier, QPoint(44, 44));
    if (!activations.isEmpty()) return 3;

    // Changing the public property immediately invalidates the aligned grid.
    if (!cube->setProperty("viewDirection", QVariant::fromValue(QVector3D(1, 1, 1)))) return 4;
    const auto view = QVector3D(1, 1, 1).normalized();
    const auto right = QVector3D::crossProduct(QVector3D(0, 0, 1), view).normalized();
    const auto up = QVector3D::crossProduct(view, right).normalized();
    const auto project = [&](QVector3D point) {
        return QPointF(44 + QVector3D::dotProduct(point, right) * 21.12,
                       44 - QVector3D::dotProduct(point, up) * 21.12);
    };
    if (!hit(project({1, 0, 0}), {1, 0, 0}) ||
        !hit(project({1, 1, 0}), {1, 1, 0}) ||
        !hit(project({1, 1, 1}), {1, 1, 1})) {
        std::cerr << "Oblique face/edge/corner hit regions are incorrect\n";
        return 4;
    }
    cube->setSize(QSizeF(176, 176));
    if (!hit(project({1, 1, 0}) * 2, {1, 1, 0})) return 5;
    if (!cube->setProperty("viewDirection", QVariant::fromValue(QVector3D(0, 0, 1))) ||
        !cube->setProperty("viewUp", QVariant::fromValue(QVector3D(-1, 0, 0)))) return 6;
    QTest::qWait(180);
    QCoreApplication::processEvents();
    return hit({88, 88}, {0, 0, 1}) ? 0 : 6;
}
