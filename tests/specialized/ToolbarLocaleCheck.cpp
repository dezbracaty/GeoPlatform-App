#include <AppInfo.h>
#include <BaseUIRegistration.hpp>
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
#include <QHash>
#include <QMap>
#include <QSet>
#include <QtQml/QQmlExtensionPlugin>
#include <algorithm>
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
    for (auto* object : objects(root)) {
        if (!object->objectName().endsWith(".popup")) continue;
        require(QMetaObject::invokeMethod(object, "open"), "Cannot open toolbar popup");
        QCoreApplication::processEvents();
        require(QMetaObject::invokeMethod(object, "close"), "Cannot close toolbar popup");
    }
}

QVariant evaluate(QObject* object, const QString& source) {
    QQmlExpression expression(qmlContext(object), object, source);
    const auto value = expression.evaluate();
    require(!expression.hasError(), expression.error().toString());
    return value;
}

struct MenuEntry {
    QString text, tooltip, shortcut, action;
    bool enabled{};
    bool operator==(const MenuEntry& other) const {
        return text == other.text && tooltip == other.tooltip && sameAction(other);
    }
    bool sameAction(const MenuEntry& other) const {
        return shortcut == other.shortcut && action == other.action && enabled == other.enabled;
    }
};
using Menu = QMap<QString, MenuEntry>;

const QStringList groups{"file", "view", "transform", "edit", "slice"};

Menu readMenu(QObject* root) {
    Menu result;
    for (const auto& name : groups) {
        const auto groupId = "print.toolbar." + name;
        auto* group = root->findChild<QObject*>(groupId);
        require(group, "Missing toolbar group " + groupId);
        result.insert(groupId, {{}, group->property("tooltip").toString(), {}, {}, false});
        auto* popup = group->findChild<QObject*>(groupId + ".popup");
        require(popup, "Missing toolbar popup " + groupId);
        const auto rows = QJsonDocument::fromJson(evaluate(group,
            "JSON.stringify(expandItems.map(function(item) {"
            "  return [item.targetName, item.icon, item.text, item.tooltip, item.shortcut,"
            "          typeof item.action, String(item.action), item.enabled];"
            "}))").toString().toUtf8()).array();
        require(!rows.isEmpty(), "No menu actions in " + groupId);
        if (name == "file") {
            const QStringList expected{"print.toolbar.file.import", "print.toolbar.file.saveProject",
                                       "print.toolbar.file.saveProjectAs"};
            QStringList actual;
            for (const auto& value : rows) actual.append(value.toArray()[0].toString());
            require(actual == expected, "Unexpected File toolbar items or order");
        }
        QHash<QString, int> iconOccurrences;
        for (const auto& value : rows) {
            const auto row = value.toArray();
            const auto target = row[0].toString();
            const auto shortcut = row[4].toString();
            const auto icon = row[1].toVariant().toString();
            auto id = target;
            if (id.isEmpty()) {
                // Unnamed split commands share an icon. Use its occurrence
                // within the group for rows with neither a name nor a shortcut.
                id = groupId + "/" + (shortcut.isEmpty()
                    ? icon + "/" + QString::number(++iconOccurrences[icon]) : shortcut);
            }
            require(!result.contains(id), "Duplicate toolbar entry " + id);
            require(row[5].toString() == "function", "Missing menu action for " + id);
            result.insert(id, {row[2].toString(), row[3].toString(), shortcut, row[6].toString(), row[7].toBool()});
        }
        QSet<int> delegates;
        for (auto* object : objects(popup)) {
            if (object->metaObject()->indexOfProperty("itemData") < 0) continue;
            const int index = evaluate(object, "index").toInt();
            require(index >= 0 && index < rows.size() && !delegates.contains(index),
                    "Unexpected popup delegate in " + groupId);
            delegates.insert(index);
            const auto row = rows[index].toArray();
            require(object->objectName() == row[0].toString() &&
                    evaluate(object, "itemData.action === modelData.action && typeof itemData.action === 'function'").toBool() &&
                    evaluate(object, "contentItem.children[1].text").toString() == row[2].toString() &&
                    evaluate(object, "contentItem.children[2].text").toString() == row[4].toString(),
                    "Popup delegate retained stale label, action or shortcut for " + groupId + "/" + row[2].toString());
        }
        require(delegates.size() == rows.size(), "Some toolbar actions have no delegate in " + groupId);
    }
    return result;
}

QString translated(const QString& english) {
    if (english.isEmpty()) return {};
    std::string expected;
    require(tr::Translator::instance().find(english.toStdString(), expected), "Missing catalog entry: " + english);
    return QString::fromStdString(expected);
}

void compareLocales(const Menu& english, const Menu& chinese) {
    require(english.keys() == chinese.keys(), "Toolbar entry identities changed with locale");
    for (auto it = english.cbegin(); it != english.cend(); ++it) {
        const auto& actual = chinese[it.key()];
        require(it->sameAction(actual), "Translation changed action, availability or shortcut for " + it.key());
        require(actual.text == translated(it->text) && actual.tooltip == translated(it->tooltip),
                "Stale Chinese label or tooltip for " + it.key() + " (" + it->text + ")");
    }
}

void checkStartupMenu(const Menu& menu, bool chinese) {
    struct ExpectedEntry {
        const char* id;
        QString text;
        QString tooltip;
        const char* shortcut = "";
    };
    const ExpectedEntry entries[] = {
        {"print.toolbar.edit.paint", "Paint Model", "Paint colors on model surfaces"},
        {"print.toolbar.slice.all", "Slice All", "All printable models on all plates"},
        {"print.toolbar.slice/Ctrl+Shift+L", "Slice Selected", "Slice selected models", "Ctrl+Shift+L"},
        {"print.toolbar.file.import", QStringLiteral("Import\u2026"), "Import model or GCode file"},
        {"print.toolbar.file.saveProject", "Save Project", "Save current project"},
        {"print.toolbar.file.saveProjectAs", QStringLiteral("Save Project As\u2026"), QStringLiteral("Save Project As\u2026")},
    };
    for (const auto& entry : entries) {
        const auto actual = menu.constFind(entry.id);
        require(actual != menu.cend(), QString("Missing toolbar action ") + entry.id);
        const auto text = chinese ? translated(entry.text) : entry.text;
        const auto tooltip = chinese ? translated(entry.tooltip) : entry.tooltip;
        require(actual->text == text && actual->tooltip == tooltip && actual->shortcut == entry.shortcut,
                QString("Unexpected startup label, tooltip or shortcut for ") + entry.id);
    }
    const auto& saveAs = menu["print.toolbar.file.saveProjectAs"];
    if (chinese)
        require(saveAs.text == QStringLiteral("\u9879\u76ee\u53e6\u5b58\u4e3a\u2026"), "Incorrect Chinese Save Project As label");
    require(menu["print.toolbar.file.import"].enabled && !menu["print.toolbar.file.saveProject"].enabled &&
            !saveAs.enabled, "Only Import should be enabled in an empty project");
    if (!chinese)
        for (const auto& entry : menu)
            for (const auto& field : {entry.text, entry.tooltip})
                for (const auto ch : field)
                    require(ch.unicode() < 0x4e00 || ch.unicode() > 0x9fff, "Chinese text in English toolbar: " + field);
}

void checkConditionalLabels(QObject* toolbar, bool chinese) {
    toolbar->setProperty("gridVisible", false);
    toolbar->setProperty("showBedBounds", false);
    const auto menu = readMenu(toolbar);
    for (const QString label : {"Show Grid", "Show Bounds"}) {
        const auto expected = chinese ? translated(label) : label;
        require(std::any_of(menu.cbegin(), menu.cend(), [&](const MenuEntry& entry) {
            return entry.text == expected;
        }), "Conditional toolbar label is stale: " + expected);
    }
    toolbar->setProperty("gridVisible", true);
    toolbar->setProperty("showBedBounds", true);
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
        const bool chineseStartup = initialLocale == "zh_CN";
        settings->saveLocale(initialLocale);
        settings->savePrintToolbarCompact(chineseStartup);
        auto* info = AppInfo::getInstance();
        qmlRegisterSingletonType<AppInfo>("GeoPlatform", 1, 0, "AppInfo", &AppInfo::create);
        qmlRegisterSingletonType<SettingsHelper>("GeoPlatform", 1, 0, "SettingsHelper", &SettingsHelper::create);
        MenuData::getInstance()->loadMenusFromFile(QStringLiteral(TOOLBAR_MENU_CONFIG));
        qmlRegisterSingletonType<ModelFileController>("GeoPlatform", 1, 0, "ModelFileController",
                                                       &ModelFileController::create);
        qmlRegisterSingletonType<SelectionBridge>("GeoPlatform", 1, 0, "SelectionBridge", &SelectionBridge::create);
        GeoPlatform::BaseUI::registerModule();
        qmlRegisterSingletonType(QUrl::fromLocalFile(TOOLBAR_QML_ROOT "/global/PrintWorkspaceStyle.qml"),
                                 "GeoPlatform", 1, 0, "PrintWorkspaceStyle");
        qmlRegisterModule("Render", 1, 0);
        int localeChanges = 0;
        bool warnings = false;
        QQmlApplicationEngine engine;
        engine.addImportPath(TOOLBAR_IMPORTS);
        info->init(&engine);
        QObject::connect(info, &AppInfo::localeChanged, &engine, [&localeChanges] { ++localeChanges; });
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
        require(toolbar->property("compact").toBool() == chineseStartup, "Saved toolbar density was not loaded");
        realizePopups(toolbar.get(), window);
        const auto startup = readMenu(toolbar.get());
        if (chineseStartup)
            require(tr::Translator::instance().hasCatalog(), "Test catalog missing at Chinese startup");
        checkStartupMenu(startup, chineseStartup);
        checkConditionalLabels(toolbar.get(), chineseStartup);
        QQmlComponent probe(&engine);
        probe.setData("import QtQuick\nimport GeoPlatform 1.0\nQtObject { property string label: qsTr(\"Paint Model\"); property string locale: AppInfo.locale }", QUrl());
        std::unique_ptr<QObject> binding(probe.create());
        require(bool(binding), probe.errorString());
        const auto checkBinding = [&](const QString& locale) {
            const auto expected = locale == "zh_CN" ? QStringLiteral("模型涂色") : QStringLiteral("Paint Model");
            require(binding->property("locale").toString() == locale &&
                    binding->property("label").toString() == expected, "Stale qsTr binding for " + locale);
        };
        checkBinding(initialLocale);
        if (!chineseStartup) {
            info->setLocale("zh_CN");
            checkBinding("zh_CN");
            require(tr::Translator::instance().hasCatalog(), "Test catalog resource missing");
            const auto switched = readMenu(toolbar.get());
            checkConditionalLabels(toolbar.get(), true);
            std::unique_ptr<QObject> fresh(component.create());
            require(bool(fresh), component.errorString());
            realizePopups(fresh.get(), window);
            require(readMenu(fresh.get()) == switched, "New toolbar differs from live toolbar");
            compareLocales(startup, switched);

            info->setLocale("en_US");
            checkBinding("en_US");
            require(readMenu(toolbar.get()) == startup && readMenu(fresh.get()) == startup,
                    "Toolbar did not return to English");
            checkConditionalLabels(toolbar.get(), false);
        }
        require(localeChanges == (chineseStartup ? 0 : 2), "Unexpected number of live locale changes");
        require(!warnings, "QML emitted warnings");
        std::cout << (chineseStartup ? "zh_CN cold start with zero live locale changes"
                                    : "en_US cold start and one en_US -> zh_CN -> en_US round trip")
                  << ", menu labels, tooltips, actions, shortcuts, delegates and conditional labels passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    return result;
}
