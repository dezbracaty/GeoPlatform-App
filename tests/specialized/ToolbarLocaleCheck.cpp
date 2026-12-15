#include <AppInfo.h>
#include "IsolatedSettingsFixture.hpp"
#include <MenuData.hpp>
#include <ModelFileController.hpp>
#include <SelectionBridge.hpp>
#include <Tr.hpp>
#include <QGuiApplication>
#include <QQuickStyle>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSet>
#include <QtQml/QQmlExtensionPlugin>
#include <iostream>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {
void require(bool ok, const QString& message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
QList<QObject*> objects(QObject* root) {
    QList<QObject*> pending{root}, result;
    QSet<QObject*> visited;
    while (!pending.isEmpty()) {
        auto* object = pending.takeLast();
        if (!object || visited.contains(object)) continue;
        visited.insert(object);
        result.append(object);
        pending.append(object->children());
        if (auto* item = qobject_cast<QQuickItem*>(object))
            for (auto* child : item->childItems()) pending.append(child);
        // A Popup's content has a separate ownership/visual tree.
        if (auto* content = object->property("contentItem").value<QObject*>())
            pending.append(content);
    }
    return result;
}
void realizePopups(QObject* root, QQuickWindow& window) {
    qobject_cast<QQuickItem*>(root)->setParentItem(window.contentItem());
    int count = 0;
    for (auto* object : objects(root)) {
        if (object->metaObject()->indexOfProperty("opened") < 0
            || object->metaObject()->indexOfProperty("delay") >= 0) continue;
        require(QMetaObject::invokeMethod(object, "open"), "Cannot open toolbar popup");
        QCoreApplication::processEvents();
        require(QMetaObject::invokeMethod(object, "close"), "Cannot close toolbar popup");
        ++count;
    }
    require(count == 5, "Expected five toolbar popups, got " + QString::number(count));
}
QStringList labels(QObject* root) {
    QStringList result;
    for (auto* object : objects(root)) {
        if (object->metaObject()->indexOfProperty("expandItems") < 0) continue;
        result << object->property("tooltip").toString();
        QQmlExpression expression(qmlContext(object), object,
            "JSON.stringify(expandItems.map(function(item) { return [item.text, item.tooltip]; }))");
        const auto json = expression.evaluate().toString();
        require(!expression.hasError(), expression.error().toString());
        const auto rows = QJsonDocument::fromJson(json.toUtf8()).array();
        for (const auto& row : rows) {
            const auto pair = row.toArray();
            result << pair[0].toString() << pair[1].toString();
        }
    }
    // Check the actual button labels too, not just the model feeding the popup.
    int delegates = 0;
    for (auto* object : objects(root)) {
        if (object->metaObject()->indexOfProperty("itemData") < 0) continue;
        QQmlExpression expression(qmlContext(object), object,
            "contentItem.children[1].text === itemData.text");
        require(expression.evaluate().toBool() && !expression.hasError(),
                "Popup delegate retained a stale label");
        ++delegates;
    }
    require(delegates == 32, "Expected all 32 popup buttons to be instantiated, got " + QString::number(delegates));
    return result;
}
QString actionState(QObject* root) {
    QString result;
    for (auto* object : objects(root)) {
        if (object->metaObject()->indexOfProperty("expandItems") < 0) continue;
        QQmlExpression expression(qmlContext(object), object,
            "JSON.stringify(expandItems.map(function(item) { return [item.enabled, item.shortcut, item.targetName, typeof item.action]; }))");
        result += expression.evaluate().toString();
        require(!expression.hasError(), expression.error().toString());
    }
    return result;
}
}

int main(int argc, char** argv) {
    IsolatedSettingsFixture settingsFixture;
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    settingsFixture.initialize("ToolbarLocale");
    int result = 0;
    try {
        auto* settings = settingsFixture.reopen();
        const QString initialLocale = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral("en_US");
        settings->saveLocale(initialLocale);
        auto* info = AppInfo::getInstance();
        qmlRegisterSingletonType<AppInfo>("GPlatform", 1, 0, "AppInfo", &AppInfo::create);
        MenuData::getInstance()->loadMenusFromFile(QStringLiteral(TOOLBAR_MENU_CONFIG));
        qmlRegisterSingletonType<ModelFileController>("GPlatform", 1, 0, "ModelFileController",
                                                       &ModelFileController::create);
        qmlRegisterSingletonType<SelectionBridge>("GPlatform", 1, 0, "SelectionBridge", &SelectionBridge::create);
        qmlRegisterSingletonType(QUrl::fromLocalFile(TOOLBAR_QML_ROOT "/global/PrintWorkspaceStyle.qml"),
                                 "GPlatform", 1, 0, "PrintWorkspaceStyle");
        qmlRegisterModule("Render", 1, 0);
        QQmlApplicationEngine engine;
        engine.addImportPath(TOOLBAR_IMPORTS);
        info->init(&engine);
        bool warnings = false;
        QObject::connect(&engine, &QQmlEngine::warnings, [&](const QList<QQmlError>& errors) {
            warnings = true;
            for (const auto& error : errors) std::cerr << error.toString().toStdString() << '\n';
        });
        QQuickWindow window;
        window.resize(800, 800);
        window.show();
        require(info->locale() == initialLocale, "Saved startup language was not loaded");
        QQmlComponent component(&engine, QUrl("qrc:/tests/ToolbarLocaleFixture/qml/workspaces/normal/components/LeftPrintToolbar.qml"));
        std::unique_ptr<QObject> toolbar(component.create());
        require(bool(toolbar), component.errorString());
        realizePopups(toolbar.get(), window);
        const auto startup = labels(toolbar.get());
        const auto actions = actionState(toolbar.get());
        QQmlComponent probe(&engine);
        probe.setData("import QtQuick\nimport GPlatform 1.0\nQtObject { property string label: qsTr(\"Paint Model\"); property string locale: AppInfo.locale }", QUrl());
        std::unique_ptr<QObject> binding(probe.create());
        require(bool(binding), probe.errorString());
        info->setLocale("zh_CN");
        require(tr::Translator::instance().hasCatalog(), "Test catalog resource missing");
        require(binding->property("label").toString() == QStringLiteral("模型涂色"),
                "English -> Chinese did not refresh qsTr: " + binding->property("label").toString());
        info->setLocale("en_US");
        require(binding->property("label").toString() == "Paint Model", "Chinese -> English left stale Chinese text");

        const auto english = labels(toolbar.get());
        require(english.size() == 69, "Unexpected toolbar label count: " + QString::number(english.size()));
        require(english.contains("Paint Model") && english.contains("Slice Selected") && english.contains("Slice All"),
                "English locale retained translated menu labels");
        require(english.contains("Export STL") && english.contains("Save Project") && english.contains("Open 3MF"),
                "Model file actions are missing from the localized toolbar");
        for (const auto& label : english)
            for (const auto ch : label)
                require(ch.unicode() < 0x4e00 || ch.unicode() > 0x9fff, "Chinese text in English toolbar: " + label);
        if (initialLocale == "en_US") require(startup == english, "English cold start differs from live switching");
        for (int cycle = 0; cycle < 3; ++cycle) {
            info->setLocale("zh_CN");
            const auto chinese = labels(toolbar.get());
            require(chinese.size() == english.size(), "Menu entries disappeared");
            require(actionState(toolbar.get()) == actions, "Translation changed action availability or shortcuts");
            if (initialLocale == "zh_CN") require(startup == chinese, "Chinese cold start differs from live switching");
            for (int i = 0; i < english.size(); ++i) {
                std::string expected;
                require(tr::Translator::instance().find(english[i].toStdString(), expected), "Missing catalog entry: " + english[i]);
                require(chinese[i] == QString::fromStdString(expected), "Stale Chinese binding: " + english[i]);
            }
            // Components created after switching must agree with already-open components.
            std::unique_ptr<QObject> fresh(component.create());
            require(bool(fresh), component.errorString());
            realizePopups(fresh.get(), window);
            require(labels(fresh.get()) == chinese, "New toolbar differs from live toolbar");
            info->setLocale("en_US");
            require(labels(toolbar.get()) == english && labels(fresh.get()) == english, "Stale Chinese after returning to English");
        }
        toolbar->setProperty("gridVisible", false);
        toolbar->setProperty("showBedBounds", false);
        require(labels(toolbar.get()).contains("Show Grid") && labels(toolbar.get()).contains("Show Bounds"), "Conditional English labels failed");
        info->setLocale("zh_CN");
        require(labels(toolbar.get()).contains(QString::fromStdString(tr::Translator::instance().translate("Show Grid"))), "Conditional Chinese grid label failed");
        require(labels(toolbar.get()).contains(QString::fromStdString(tr::Translator::instance().translate("Show Bounds"))), "Conditional Chinese bounds label failed");
        info->setLocale("en_US");
        require(labels(toolbar.get()).contains("Show Grid") && labels(toolbar.get()).contains("Show Bounds"), "Conditional label stayed Chinese");
        require(!warnings, "QML emitted warnings");
        std::cout << "69 toolbar labels/tooltips, three locale round trips, newly created components and conditional labels passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    return result;
}
