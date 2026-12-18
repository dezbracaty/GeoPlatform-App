#pragma once
#include <ActionManager.hpp>
#include <ActionHandlerRegistry.hpp>
#include <IActionHandlerBase.hpp>
#include <SliceSettingsBridge.hpp>
#include <QCoreApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QInputMethodEvent>
#include <QTimer>
#include <QtTest>
#include <memory>
#include <stdexcept>

namespace PrinterSwitchTestSupport {
inline QObject* presentation() {
    auto handler = ActionHandlerRegistry::instance().getOrCreateHandler("printer.switch");
    for (auto* child : handler->findChildren<QObject*>())
        if (child->metaObject()->indexOfProperty("view") >= 0) return child;
    return nullptr;
}
inline QObject* popup(const char* name) {
    auto* root = presentation();
    return root ? root->findChild<QObject*>(name) : nullptr;
}
inline void click(const char* name) {
    auto* root = presentation();
    auto* item = root ? root->findChild<QQuickItem*>(name) : nullptr;
    if (!item || !item->isVisible() || !item->window()) throw std::runtime_error(name);
    QTest::mouseClick(item->window(), Qt::LeftButton, Qt::NoModifier,
        item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint());
}
inline std::unique_ptr<QObject> ensureWindow(QQmlEngine& engine) {
    QQmlComponent component(&engine);
    component.setData("import QtQuick; import QtQuick.Controls; ApplicationWindow { visible: true; width: 1382; height: 954 }", QUrl());
    std::unique_ptr<QObject> window(component.create());
    if (!window) throw std::runtime_error(component.errorString().toStdString());
    QTest::qWait(50);
    return window;
}
template<class Callback>
QMetaObject::Connection observeDecisions(QObject* owner, Callback callback) {
    auto* timer = new QTimer(owner);
    timer->setInterval(10);
    auto identity = std::make_shared<QPair<QObject*, int>>(nullptr, -1);
    auto connection = QObject::connect(timer, &QTimer::timeout, owner, [callback, identity] {
        auto* root = presentation();
        auto* dialog = popup("printerSwitch.dialog");
        if (!root || !dialog || !dialog->property("opened").toBool()) return;
        const auto view = root->property("view").toMap();
        const int confirmation = view.value("confirmation").toInt();
        if (identity->first == root && identity->second == confirmation) return;
        *identity = {root, confirmation};
        callback(view.value("preset").toMap());
    });
    timer->start();
    return connection;
}
inline bool selectMachine(const QString& model, const QString& variant, const QString& bed = {}, const QString& preset = {}) {
    const auto receipt = ActionManager::getInstance()->invokeActionWithReceipt("printer.switch",
        {{"modelId", model}, {"variantId", variant}, {"bedType", bed}, {"printerPresetId", preset}});
    if (!receipt.value("accepted").toBool() || !receipt.value("success").toBool()) return false;
    if (!QTest::qWaitFor([] { return !SliceSettingsBridge::instance()->machinePreparationPending(); }, 15000))
        return false;
    QTest::qWait(300);
    return true;
}
inline void editName(const QString& name) {
    auto* dialog = popup("printerSwitch.nameDialog");
    if (!dialog || !dialog->property("visible").toBool()) click("printerSwitch.save");
    if (!QTest::qWaitFor([] { auto* p=popup("printerSwitch.nameDialog"); return p && p->property("opened").toBool(); },2000))
        throw std::runtime_error("Name dialog did not open");
    click("printerSwitch.presetName");
    auto* item = presentation()->findChild<QQuickItem*>("printerSwitch.presetName");
    QTest::keyClick(item->window(), Qt::Key_A, Qt::ControlModifier);
    QInputMethodEvent event;
    event.setCommitString(name);
    QCoreApplication::sendEvent(item->window()->focusObject(), &event);
    QCoreApplication::processEvents();
}
inline QVariantMap resolvePrinterSwitch(const QString& action, const QString& name = {}) {
    auto* root = presentation();
    if (!root) throw std::runtime_error("Missing printer confirmation");
    const int before = root->property("view").toMap().value("confirmation").toInt();
    if (action == "cancel") click("printerSwitch.close");
    else if (action == "save" && !name.isEmpty()) {
        editName(name);
        click("printerSwitch.confirmSave");
    } else {
        const auto button = ("printerSwitch."+action).toUtf8();
        click(button.constData());
    }
    const bool settled = QTest::qWaitFor([before] {
        auto* root = presentation();
        return !root || root->property("view").toMap().value("confirmation").toInt()!=before;
    },5000);
    if (!settled) throw std::runtime_error("Printer confirmation did not close or advance");
    QTest::qWait(300);
    return {{"accepted",true}};
}
inline QVariantMap printerSwitchPresetNameStatus(const QString& name) {
    editName(name);
    return presentation()->property("view").toMap().value("nameStatus").toMap();
}
}
