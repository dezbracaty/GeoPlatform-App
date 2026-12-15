#include "PrinterSwitchTestSupport.hpp"
#include "ApplicationModuleRegistration.hpp"
#include "SliceSettingsBridge.hpp"
#ifdef GPLATFORM_TEST_RENDER_HOST_COMPONENTS
#include "ScreenshotHandler.hpp"
#include "OrcaViewNavigator.hpp"
#endif
#include "SlicingBackend.hpp"
#include "ModelPropertyBridge.hpp"
#include "SelectionBridge.hpp"
#include "SettingsHelper.h"
#include "AppInfo.h"
#include "SlicingConfigDB.hpp"
#include "DocumentManager.hpp"
#include "TransactionManager.hpp"
#include "TestModelGraphFixture.hpp"
#include "TransDBSerialization.hpp"
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScreen>
#include <QSet>
#include <QQuickItem>
#include <QQuickWindow>
#include <QKeyEvent>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QTest>
#include <QSignalSpy>
#include <QtQml/QQmlExtensionPlugin>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
bool near(qreal actual, qreal expected) {
    return std::abs(actual - expected) <= 0.5;
}
#ifdef GPLATFORM_TEST_RENDER_HOST_COMPONENTS
void verifyCaptureDispatchesDueAlignment() {
    QQuickWindow window;
    window.setFlags(Qt::Window | Qt::WindowDoesNotAcceptFocus);
    window.resize(176, 176);
    window.setColor(Qt::white);
    OrcaViewNavigator cube(window.contentItem());
    cube.setSize(QSizeF(88, 88));
    cube.setViewUp({0, 0, 1});
    cube.setViewDirection({1, 0, 0});
    window.show();
    QTest::qWait(280);
    QCoreApplication::processEvents();
    const auto aligned = [&] {
        return (cube.directionAt({44, 16}) - QVector3D(1, 0, 1).normalized()).length() < .001f;
    };
    require(aligned(), "Capture fixture did not reach stable aligned navigator");
    const QImage expected = ScreenshotHandler::captureApplicationWindow();
    require(!expected.isNull(), "Capture fixture has no rendered pixels");

    cube.setViewDirection({1, 1, 1});
    cube.setViewDirection({1, 0, 0});
    // Deliberately block this fixture's event loop beyond the production 140ms
    // timer. No replay timing or production timer is changed by this check.
    QTest::qSleep(180);
    require(!aligned(), "Capture fixture unexpectedly dispatched the due timer");
    const QImage actual = ScreenshotHandler::captureApplicationWindow();
    require(aligned(), "Screenshot did not dispatch the already-due navigator alignment");
    require(actual == expected, "Screenshot captured pixels before the due alignment repaint");
}
#endif
void waitForMachine(SliceSettingsBridge* settings, const QString& model) {
    require(QTest::qWaitFor([&] {
        return !settings->machinePreparationPending() && settings->selectedMachineModelId() == model &&
            settings->selectedMachineVariantId() == "0.4";
    }, 15000), "Accepted machine selection did not finish");
}
void logGeometry(const char* phase, const QQuickWindow& window, const QQuickItem& bounds,
                 const QQuickItem& panel) {
    const auto rect = [](const QRectF& value) {
        return QJsonObject{{"x", value.x()}, {"y", value.y()},
                           {"width", value.width()}, {"height", value.height()}};
    };
    QJsonObject record{{"phase", phase}, {"window", rect(window.geometry())},
                       {"content", rect(window.contentItem()->boundingRect())},
                       {"bounds", rect(bounds.boundingRect())},
                       {"panel", rect(QRectF(panel.position(), panel.size()))},
                       {"devicePixelRatio", window.devicePixelRatio()}};
    if (const auto* screen = window.screen()) {
        record.insert("screen", rect(screen->geometry()));
        record.insert("availableScreen", rect(screen->availableGeometry()));
        record.insert("logicalDpi", screen->logicalDotsPerInch());
    }
    std::cout << "Popup geometry: "
              << QJsonDocument(record).toJson(QJsonDocument::Compact).constData() << std::endl;
}
QQuickItem* find(QQuickItem* parent, const QString& name) {
    if (parent->objectName() == name) return parent;
    for (auto* child : parent->childItems())
        if (auto* result = find(child, name)) return result;
    return nullptr;
}
void verifySectionHeaders(QQuickItem& panel) {
    for (const QString name : {"details.printer", "filaments.remove", "filaments.add",
                               "filaments.fold", "details.process"}) {
        auto* action = find(&panel, "print.configuration." + name);
        require(action && action->isVisible() && action->isEnabled(),
                qPrintable("Missing section action: " + name));
        auto* group = action->parentItem();
        auto* row = group->parentItem();
        const auto position = action->mapToItem(&panel, QPointF());
        const auto groupRight = panel.width() - group->mapToItem(&panel, QPointF(group->width(), 0)).x();
        const auto actionRight = panel.width() - position.x() - action->width();
        const bool parameter = name.startsWith("details.");
        const bool trailing = parameter || name == "filaments.fold";
        QQmlExpression iconName(qmlContext(action), action, "icon.name");
        const auto glyph = iconName.evaluate().toString();
        QQuickItem* icon = nullptr;
        for (auto* item : action->findChildren<QQuickItem*>()) {
            const auto source = item->property("source").toString();
            if (!glyph.isEmpty() && source == glyph && item->isVisible()) {
                icon = item;
                break;
            }
        }
        require(icon, qPrintable("Missing rendered section action icon: " + name));
        const auto center = icon->mapToItem(&panel, icon->boundingRect().center());
        std::cout << "Section action " << name.toStdString()
                  << " row height=" << row->height() << " row y=" << row->mapToItem(&panel, QPointF()).y()
                  << " action x=" << position.x() << " action y=" << position.y()
                  << " width=" << action->width() << " height=" << action->height()
                  << " right=" << actionRight << " group right=" << groupRight
                  << " icon=" << icon->width() << "x" << icon->height()
                  << " center=(" << center.x() << "," << center.y() << ")" << std::endl;
        require(near(row->height(), 26) && near(action->height(), 26) &&
                    (parameter || near(action->width(), 26)) && near(groupRight, 17) &&
                    near(position.y() + action->height() / 2,
                         row->mapToItem(&panel, row->boundingRect().center()).y()),
                qPrintable("Misaligned section action: " + name));
        require(near(icon->width(), 12) && near(icon->height(), 12) &&
                    near(center.y(), position.y() + action->height() / 2) &&
                    near(center.x(), position.x() + action->width() - 13),
                qPrintable("Misaligned section icon: " + name));
        require(!trailing || near(actionRight, groupRight),
                qPrintable("Incorrect section action right inset: " + name));
    }
}
void verifyLayout(QQuickWindow& window, QQuickItem& bounds, QQuickItem& panel) {
    const auto settle = [&](const QSizeF& size, const char* phase) {
        bounds.setSize(size);
        QCoreApplication::processEvents();
        logGeometry(phase, window, bounds, panel);
    };
    verifySectionHeaders(panel);
    // Check initial placement and resize reactions without repairing them via
    // the component's positioning function in the test.
    logGeometry("nominal-layout", window, bounds, panel);
    require(near(panel.width(), 344) && near(panel.y(), 64)
                && near(panel.y() + panel.height(), bounds.height() - 92),
            "Popup did not extend from the workspace tab row to the command bar inset");
    require(std::abs(panel.x() - (bounds.width()-panel.width()-16)) < 1,
            "Popup is not initially placed on the right with a 16 px margin");
    for (const QSizeF size : {QSizeF(800, 700), QSizeF(580, 700)}) {
        settle(size, "smaller-layout");
        QTest::qWait(50);
        verifySectionHeaders(panel);
        require(panel.width() > 0 && panel.width() <= 344 && panel.height() > 42 && panel.height() < 649,
                "Popup did not adapt to the smaller logical viewport");
        require(panel.x() >= 292 && panel.x()+panel.width() <= bounds.width()-16+1 &&
                near(panel.y(), 64) && near(panel.y()+panel.height(), bounds.height()-92),
                "Popup did not stay to the right of the tabs or above the command bar");
    }
    auto* action = find(&panel, "print.configuration.details.printer");
    auto* row = action->parentItem()->parentItem();
    const QString longLabel(68, QLatin1Char('W'));
    row->setProperty("label", longLabel);
    action->setProperty("text", longLabel);
    QTest::qWait(50);
    require(action->width() <= row->width() / 2 + 1 &&
                action->width() < action->implicitWidth(),
            "Long parameter label did not yield space to the section title");
    verifySectionHeaders(panel);
}
void verifyHorizontalDrag(QQuickWindow& window, QQuickItem& panel, int direction) {
    const auto originalPosition = panel.position();
    auto* handle = find(&panel, "print.configuration.drag");
    require(handle, "Missing title-bar drag handle");
    const auto start = handle->mapToScene(QPointF(80, 20)).toPoint();
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(&window, start + QPoint(direction * 25, 10), 20);
    QTest::mouseMove(&window, start + QPoint(direction * 55, 25), 20);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, start + QPoint(direction * 55, 25));
    require((panel.x() - originalPosition.x()) * direction > 0
                && near(panel.y(), originalPosition.y()),
            "Title-bar mouse drag did not move the popup only horizontally");
}
QList<QQuickItem*> findAll(QQuickItem* parent, const QString& name) {
    QList<QQuickItem*> result;
    if (parent->objectName() == name) result.push_back(parent);
    for (auto* child : parent->childItems()) result.append(findAll(child, name));
    return result;
}
void click(QQuickWindow& window, QQuickItem* root, const QString& name, Qt::MouseButton button = Qt::LeftButton) {
    // Finish pending layout before resolving coordinates. A native window may
    // be occluded on a shared desktop, so frameSwapped is not a layout barrier.
    const auto polish = [](auto&& self, QQuickItem* item) -> void {
        item->ensurePolished();
        for (auto* child : item->childItems()) self(self, child);
        item->ensurePolished();
    };
    QCoreApplication::processEvents();
    polish(polish, window.contentItem());
    auto* target = find(root, name);
    require(target && target->isVisible() && target->isEnabled() && target->width() > 0 && target->height() > 0,
            qPrintable("Unavailable control: " + name));
    QTest::mouseClick(&window, button, Qt::NoModifier,
        target->mapToScene(QPointF(target->width()/2, target->height()/2)).toPoint());
    QCoreApplication::processEvents();
}
void edit(QQuickWindow& window, QQuickItem* root, const QString& name, const char* text) {
    auto* target = find(root, name);
    require(target && target->isVisible() && target->isEnabled(), qPrintable("Unavailable editor: " + name));
    target->forceActiveFocus();
    QTest::keyClick(&window, Qt::Key_A, Qt::ControlModifier);
    QKeyEvent typed(QEvent::KeyPress, 0, Qt::NoModifier, QString::fromLatin1(text));
    QCoreApplication::sendEvent(&window, &typed);
    QTest::keyClick(&window, Qt::Key_Return);
    QCoreApplication::processEvents();
}
QJsonArray array(QObject* object, const QString& code) {
    QQmlExpression expression(qmlContext(object), object, "JSON.stringify(" + code + ")");
    const auto result = expression.evaluate().toString();
    require(!expression.hasError(), qPrintable(expression.error().toString()));
    return QJsonDocument::fromJson(result.toUtf8()).array();
}
void verifyPresetSettingsLayout(SliceSettingsBridge* settings) {
    const auto& layout = libslicer::preset_settings_layout();
    QHash<QString, libslicer::SettingGroup> keys;
    QSet<QString> pages;
    for (const auto& page : layout) {
        const QString pageId = QString::fromStdString(page.id);
        const QString pageKey = QString::number(static_cast<int>(page.group)) + '/' + pageId;
        require(!pages.contains(pageKey) && !page.sections.empty(), qPrintable("Invalid page: " + pageKey));
        pages.insert(pageKey);
        QSet<QString> sections;
        for (const auto& section : page.sections) {
            const QString id = QString::fromStdString(section.id);
            require(!sections.contains(id) && !section.keys.empty(), qPrintable("Invalid section: " + pageKey + '/' + id));
            sections.insert(id);
            for (const auto& name : section.keys) {
                const auto key = QString::fromStdString(name);
                require(!keys.contains(key), qPrintable("Duplicate layout key: " + key));
                keys.insert(key, page.group);
            }
        }
    }
    for (const auto& setting : libslicer::Config::defaults().settings()) {
        const auto key = QString::fromStdString(setting.key);
        require(keys.contains(key) && keys.value(key) == setting.group, qPrintable("Missing settings placement: " + key));
    }

    const auto placed = [settings](const char* key, const char* tab, const char* page, const char* section) {
        const auto row = settings->getSettingSchema(QString::fromLatin1(key));
        require(row.value("tab") == tab && row.value("page") == page && row.value("section") == section,
                qPrintable(QStringLiteral("Unexpected settings placement: %1").arg(QString::fromLatin1(key))));
    };
    placed("layer_height", "process", "quality", "layer-height");
    placed("bridge_flow", "process", "quality", "bridging");
    placed("wall_loops", "process", "strength", "walls");
    placed("sparse_infill_density", "process", "strength", "infill");
    placed("enable_prime_tower", "process", "multimaterial", "prime-tower");
    placed("filament_vendor", "filament", "filament", "basic-information");
    placed("filament_minimal_purge_on_wipe_tower", "filament", "multimaterial", "wipe-tower-parameters");
    placed("printable_height", "printer", "basic-information", "printable-space");
    placed("machine_start_gcode", "printer", "machine-g-code", "machine-start-g-code");

    const auto quality = settings->getPageSchema("process", "quality", true);
    require(quality.size() > 2 && quality.first().toMap().value("id") == "layer-height" &&
                quality[1].toMap().value("id") == "line-width", "Process sections have lost native order");
    const auto heights = quality.first().toMap().value("rows").toList();
    require(heights.size() == 2 && heights[0].toMap().value("key") == "layer_height" &&
                heights[1].toMap().value("key") == "initial_layer_print_height", "Layer heights have lost native order");

    const auto search = settings->getGlobalSearchResults("sparse_infill_density", true);
    require(std::any_of(search.begin(), search.end(), [](const QVariant& result) {
        const auto row = result.toMap();
        return row.value("key") == "sparse_infill_density" && row.value("page") == "strength" &&
            row.value("section") == "infill";
    }), "Search breadcrumb differs from the process page");
}
void verifyCompleteProcessParameters(SliceSettingsBridge* settings, QQuickItem* editor, bool fiber) {
    for (const bool advanced : {false, true}) {
        editor->setProperty("showAdvancedMode", advanced);
        const auto actualPages = array(editor, "compactPages.map(page => page.id)");
        qsizetype pageIndex = 0;
        QSet<QString> actual;
        for (const auto& page : settings->getTabPages("process", advanced)) {
            const auto id = page.toMap().value("id").toString();
            if (!fiber && id == "continuous-fiber") continue;
            require(pageIndex < actualPages.size() && actualPages[pageIndex] == id,
                    qPrintable("Compact process page out of order: " + id));
            ++pageIndex;
            QJsonArray expectedSections;
            for (const auto& value : settings->getPageSchema("process", id, advanced)) {
                const auto section = value.toMap();
                QJsonArray keys;
                for (const auto& row : section.value("rows").toList()) {
                    const auto key = row.toMap().value("key").toString();
                    require(!actual.contains(key), qPrintable("Duplicate process field: " + key));
                    actual.insert(key);
                    keys.append(key);
                }
                expectedSections.append(QJsonArray{section.value("id").toString(), keys});
            }
            editor->setProperty("compactCategory", id);
            const auto actualSections = array(editor, "compactSections.map(section => [section.id, section.rows.map(row => row.key)])");
            require(actualSections == expectedSections, qPrintable("Compact process sections differ: " + id));
        }
        require(pageIndex == actualPages.size(), "Unexpected compact process page");
        std::cout << (fiber ? "Fiber" : "PLA") << (advanced ? " advanced: " : " basic: ")
                  << actual.size() << " process fields, complete and unique\n";
    }
    editor->setProperty("showAdvancedMode", false);
    editor->setProperty("compactCategory", "quality");
    QCoreApplication::processEvents();
}
}
int main(int argc, char** argv) {
    qputenv("GPLATFORM_JOURNAL_SESSION", "1");
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    const bool layoutOnly = app.arguments().contains("--layout");
    const bool presetMarkers = app.arguments().contains("--preset-markers");
    app.setOrganizationName("GPlatformTests");
    app.setApplicationName("FloatingPrintConfigurationCheck");
    SettingsHelper::getInstance()->init(argv);
    registerApplicationModules();
    AppInfo::getInstance()->setLocale("zh_CN");
    AppInfo::getInstance()->initializeTranslations();
    qmlRegisterSingletonType(QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/global/PrintWorkspaceStyle.qml")),
                             "GPlatform", 1, 0, "PrintWorkspaceStyle");
    try {
        if (!layoutOnly && !presetMarkers && !app.arguments().contains("--setting-rejection") &&
            !app.arguments().contains("--settings-layout")) {
            const auto description = GPlatform::describeSlicingProgress({.5f,
                "Generating infill toolpath", 12, 32, "Planning fiber contours"});
            require(description == QStringLiteral("正在规划纤维轮廓\n本模型 12/32 层 · 37%"),
                    qPrintable(description));
            require(GPlatform::describeSlicingProgress({.5f, "Generating infill toolpath"}) ==
                        QStringLiteral("正在生成填充路径"), "Uncounted slicing stage was not translated");
            require(GPlatform::describeSlicingProgress({.5f, "Uncatalogued SDK stage"}) ==
                        QStringLiteral("Uncatalogued SDK stage"), "Missing translation lost its source text");
            std::cout << "Slicing progress Chinese presentation and source fallback passed\n";
#ifdef GPLATFORM_TEST_RENDER_HOST_COMPONENTS
            verifyCaptureDispatchesDueAlignment();
#endif
        }
        auto* settings = SliceSettingsBridge::instance();
        const auto initialLayerHeight = settings->getSetting("layer_height").toDouble();
        require(initialLayerHeight > 0, "No real active configuration");
        if (app.arguments().contains("--settings-layout")) {
            verifyPresetSettingsLayout(settings);
            std::cout << "Preset layout coverage, section order and search breadcrumbs passed\n";
            return 0;
        }
        auto* document = DocumentManager::instance();
        auto configs = document->getDBInstancesByType(TypeID::SLICING_CONFIG_DB);
        require(configs.size() == 1, "Missing active slicing DB");
        const auto config = std::dynamic_pointer_cast<GPlatform::SlicingConfigDB>(configs.front());
        require(config != nullptr, "Invalid slicing DB");
        TestModelGraphFixture model;
        {
            TransactionGuard transaction("Floating config model fixture");
            model = createTestModelGraph(testModelTriangle(), "Popup real model");
            require(static_cast<bool>(model), "Cannot create real model graph");
        }
        QQmlEngine engine;
        auto switchWindow = PrinterSwitchTestSupport::ensureWindow(engine);
        engine.addImportPath(QStringLiteral(POPUP_IMPORTS));
        QQmlComponent component(&engine, QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/FloatingPrintConfiguration.qml")));
        require(component.isReady(), qPrintable(component.errorString()));
        QQuickWindow window;
        window.setGeometry(0, 0, 1382, 894);
        // Layout acceptance uses a fixed logical scene, independent of the
        // window manager's screen-size limits. Interaction uses the real window.
        QQuickItem layoutBounds(window.contentItem());
        layoutBounds.setSize(QSizeF(1382, 894));
        auto* bounds = layoutOnly ? &layoutBounds : window.contentItem();
        // Model the tab row and reserved command-bar space supplied by the print page.
        QQuickItem titleRowAnchor(bounds);
        titleRowAnchor.setY(64);
        std::unique_ptr<QObject> object(component.beginCreate(engine.rootContext()));
        require(object != nullptr, qPrintable(component.errorString()));
        auto* panel = qobject_cast<QQuickItem*>(object.get());
        require(panel != nullptr, "Panel did not create an Item");
        panel->setParentItem(bounds);
        component.setInitialProperties(panel, {
            {"titleRowAnchor", QVariant::fromValue(&titleRowAnchor)},
            {"leftLimit", 292},
            {"rightLimit", bounds->width() - 16},
            {"bottomLimit", bounds->height() - 92},
            {"workspaceReady", true}
        });
        component.completeCreate();
        require(!component.isError(), qPrintable(component.errorString()));
        QObject::connect(bounds, &QQuickItem::widthChanged, panel, [bounds, panel] {
            panel->setProperty("rightLimit", bounds->width() - 16);
        });
        QObject::connect(bounds, &QQuickItem::heightChanged, panel, [bounds, panel] {
            panel->setProperty("bottomLimit", bounds->height() - 92);
        });
        window.show(); window.requestActivate(); QTest::qWait(200);
        logGeometry(layoutOnly ? "layout-initial" : "interaction-initial", window, *bounds, *panel);
        if (layoutOnly) {
            require(settings->setFilamentSlotCount(2), "Cannot create two AD5X slots for layout check");
            QTest::qWait(200);
            verifyLayout(window, *bounds, *panel);
            const auto expandedHeight = panel->height();
            const auto position = panel->position();
            panel->setProperty("temporarilyCollapsed", true);
            require(near(panel->height(), 42) && panel->position() == position
                        && !panel->property("collapsed").toBool(),
                    "Workspace overlay changed the manual fold state or moved the title");
            panel->setProperty("temporarilyCollapsed", false);
            require(near(panel->height(), expandedHeight) && panel->position() == position,
                    "Closing the workspace overlay did not restore the expanded height");
            panel->setProperty("collapsed", true);
            panel->setProperty("temporarilyCollapsed", true);
            panel->setProperty("temporarilyCollapsed", false);
            require(near(panel->height(), 42) && panel->position() == position,
                    "Closing the workspace overlay overrode the manual fold");
            bounds->setSize(QSizeF(800, 700));
            QTest::qWait(50);
            verifyHorizontalDrag(window, *panel, 1);
            panel->setProperty("collapsed", false);
            verifyHorizontalDrag(window, *panel, -1);
            titleRowAnchor.setY(80);
            require(near(panel->y(), 80) && near(panel->y() + panel->height(), bounds->height() - 92),
                    "Moving the tab row did not update the panel anchor and available height");
            std::cout << "Popup nominal and smaller logical viewport layout passed\n";
            return 0;
        }
        if (presetMarkers) {
            const auto marked = [](QQuickItem* rootItem, const QString& name, const char* property, const QString& marker) {
                auto* item = find(rootItem, name);
                require(item, qPrintable("Cannot find preset marker: " + name));
                return item->property(property).toString().startsWith(marker);
            };
            const auto titleMarked = [&](const QString& name) {
                return marked(panel, "print.configuration." + name + "Heading.label", "text", "* ");
            };
            const auto layerMarked = [&] {
                return marked(panel, "print.configuration.editor.layer_height.label", "text", QStringLiteral("\u2022 "));
            };
            const auto saveAvailable = [&](const QString& name) {
                auto* button = find(panel, "print.configuration.save" + name);
                require(button, qPrintable("Cannot find save button: " + name));
                require(button->isVisible() == button->isEnabled(), qPrintable("Incorrect save button state: " + name));
                return button->isVisible();
            };
            require(!titleMarked("process") && !layerMarked() && !saveAvailable("ProcessPreset"),
                    "Untouched process is marked or shows a save button");
            require(!titleMarked("printer") && !saveAvailable("PrinterPreset") && !titleMarked("filament")
                        && !saveAvailable("FilamentPreset.1"), "Untouched machine or material has a preset marker");
            QSignalSpy presetRequests(panel, SIGNAL(presetSaveRequested(QString,int,QString,bool)));
            require(presetRequests.isValid(), "Missing preset request signal");
            click(window, panel, "print.configuration.process", Qt::RightButton);
            require(QTest::qWaitFor([&] {
                auto* action = find(window.contentItem(), "print.configuration.duplicatePreset");
                return action && action->isVisible();
            }, 2000), "Clean preset has no Copy action in its menu");
            click(window, window.contentItem(), "print.configuration.duplicatePreset");
            require(presetRequests.size() == 1 && presetRequests.front().at(3).toBool(),
                    "Copy should launch the duplicate operation");
            edit(window, panel, "print.configuration.editor.layer_height", "0.24");
            require(QTest::qWaitFor([&] { return titleMarked("process") && layerMarked() && saveAvailable("ProcessPreset"); }, 2000),
                    "Process edit did not mark the section and the field");
            require(!titleMarked("printer") && !titleMarked("filament"),
                qPrintable(QString("Process edit marked another preset: printer [%1], filament [%2]")
                    .arg(settings->modifiedPrinterSettingKeys().join(','),
                         settings->filamentSlots().value(0).toMap().value("modifiedSettingKeys").toStringList().join(','))));
            settings->markCurrentAsSliced();
            require(titleMarked("process") && layerMarked(), "Slicing cleared an unsaved preset marker");
            require(settings->savePreset("process", -1, settings->configurationRevisionToken(),
                        true, "Marker Test Process", false).value("valid").toBool(),
                    "Cannot save the edited process preset");
            require(QTest::qWaitFor([&] { return !titleMarked("process") && !layerMarked() && !saveAvailable("ProcessPreset"); }, 2000),
                    "Saving did not clear the process markers");

            const auto gcode = settings->getSetting("machine_start_gcode").toString();
            settings->setSetting("machine_start_gcode", gcode + "\n; preset marker test");
            require(titleMarked("printer") && saveAvailable("PrinterPreset") && settings->modifiedPrinterSettingKeys().contains("machine_start_gcode")
                        && !titleMarked("process") && !titleMarked("filament"), "Printer edit marked the wrong preset");
            QQmlComponent editorComponent(&engine,
                QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/SlicingSettingsContent.qml")));
            require(editorComponent.isReady(), qPrintable(editorComponent.errorString()));
            std::unique_ptr<QObject> editorObject(editorComponent.create());
            auto* editor = qobject_cast<QQuickItem*>(editorObject.get());
            require(editor, qPrintable(editorComponent.errorString()));
            editor->setParentItem(window.contentItem());
            editor->setSize(QSizeF(950, 730));
            editor->setProperty("embedded", true);
            editor->setProperty("scopedWorkspace", true);
            editor->setProperty("showAdvancedMode", true);
            editor->setProperty("workspaceIndex", 2);
            editor->setProperty("searchText", "machine_start_gcode");
            const auto fieldMarked = [&](const QString& key) {
                return marked(editor, "sliceSettingSearchEditor_" + key + ".label", "text", QStringLiteral("\u2022 "));
            };
            require(QTest::qWaitFor([&] { return find(editor, "sliceSettingSearchEditor_machine_start_gcode.label"); }, 2000),
                    "Cannot find the printer field");
            require(fieldMarked("machine_start_gcode") && marked(editor, "scopedPresetHeading", "text", "* "),
                    "Printer setting editor is missing the field or preset marker");
            settings->restoreCurrentPreset("printer");
            require(!titleMarked("printer") && !fieldMarked("machine_start_gcode") && !saveAvailable("PrinterPreset"),
                    "Restoring did not clear printer markers");

            require(settings->setFilamentSlotCount(2), "Cannot open the two-slot fixture");
            const auto session = settings->openFilamentSlotEditor(1);
            const auto revision = session.value("revision").toString();
            const QString filamentKey = QStringLiteral("filament_max_volumetric_speed");
            const auto original = session.value("settings").toMap().value(filamentKey).toMap().value("value").toDouble();
            require(!revision.isEmpty() && original > 0, "Missing editable filament setting");
            const auto issue = settings->saveFilamentSlotSettings(1, revision, {{filamentKey, original + 1}});
            require(issue.isEmpty(), qPrintable(issue));
            const auto slotMarked = [&](int slot) {
                return marked(panel, "print.configuration.filament." + QString::number(slot), "displayText", "* ");
            };
            require(QTest::qWaitFor([&] { return titleMarked("filament") && slotMarked(2) && !slotMarked(1)
                    && saveAvailable("FilamentPreset.2") && !saveAvailable("FilamentPreset.1"); }, 2000),
                    "Filament edit did not mark only its own slot");
            editor->setProperty("workspaceIndex", 1);
            require(QMetaObject::invokeMethod(editor, "beginFilamentEdit", Q_ARG(QVariant, QVariant(1))),
                    "Cannot initialize the material editor");
            editor->setProperty("searchText", filamentKey);
            require(QTest::qWaitFor([&] { return find(editor, "sliceSettingSearchEditor_" + filamentKey + ".label"); }, 2000),
                    "Cannot find the filament field");
            require(fieldMarked(filamentKey) && marked(editor, "scopedPresetHeading", "text", "* "),
                    "Filament setting editor is missing the field or preset marker");
            require(settings->savePreset("filament", 1, settings->configurationRevisionToken(),
                        true, "Marker Test Filament", false).value("valid").toBool(),
                    "Cannot save the edited filament preset");
            require(QTest::qWaitFor([&] { return !titleMarked("filament") && !slotMarked(2) && !saveAvailable("FilamentPreset.2"); }, 2000),
                    "Saving did not clear the filament markers");

            QQmlComponent machineComponent(&engine,
                QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/MachineSelectionBar.qml")));
            require(machineComponent.isReady(), qPrintable(machineComponent.errorString()));
            std::unique_ptr<QObject> machineObject(machineComponent.create());
            auto* selector = qobject_cast<QQuickItem*>(machineObject.get());
            require(selector, qPrintable(machineComponent.errorString()));
            selector->setParentItem(window.contentItem());
            selector->setPosition(QPointF(12, 12));
            selector->setSize(QSizeF(300, 64));
            const auto visibleNozzleCombo = [&] {
                auto* combo = find(window.contentItem(), "machineNozzleCombo");
                return combo && combo->isVisible() ? combo : nullptr;
            };
            click(window, selector, "machineSelectorButton");
            require(QTest::qWaitFor([&] { return visibleNozzleCombo() != nullptr; }, 2000),
                    "Cannot open the quick nozzle selector");
            const auto nozzleCount = visibleNozzleCombo()->property("count").toInt();
            const auto nozzleName = visibleNozzleCombo()->property("currentText").toString();
            require(nozzleCount > 0 && !nozzleName.isEmpty(), "No nozzle is selected before saving a printer copy");
            require(QMetaObject::invokeMethod(selector, "closePopup"), "Cannot close the quick machine selector");
            require(QTest::qWaitFor([&] { return visibleNozzleCombo() == nullptr; }, 2000),
                    "The quick machine selector did not close");

            const QString printerCopy = QStringLiteral("Marker Test Printer Copy");
            require(settings->savePreset("printer", -1, settings->configurationRevisionToken(),
                        true, printerCopy, false).value("valid").toBool(), "Cannot copy the printer preset");
            auto* printerChooser = find(panel, "print.configuration.machine");
            require(printerChooser && printerChooser->property("displayText").toString() == printerCopy,
                    "The copy is not selected in the printer preset chooser");
            click(window, selector, "machineSelectorButton");
            require(QTest::qWaitFor([&] { return visibleNozzleCombo() != nullptr; }, 2000),
                    "Cannot reopen the quick nozzle selector after copying the printer preset");
            require(visibleNozzleCombo()->property("count").toInt() == nozzleCount,
                    "A printer preset copy added a physical nozzle choice");
            require(visibleNozzleCombo()->property("currentText").toString() == nozzleName &&
                        !selector->property("draftMachineChanged").toBool(),
                    "The active printer preset copy changed the selected physical nozzle");
            std::cout << "Preset heading and field markers passed\n";
            return 0;
        }
        PrinterSwitchTestSupport::observeDecisions(&window,
            [settings](const QVariantMap&) { PrinterSwitchTestSupport::resolvePrinterSwitch(QStringLiteral("discard")); });
        const auto verifyRejectedSetting = [&] {
            // Use the production full editor: a genuinely invalid switch edit must
            // restore its checked state without a revision change or a schema reload.
            require(PrinterSwitchTestSupport::selectMachine("CFSYS Alpha500 Printer", "0.4"), "Cannot activate rejection fixture");
            waitForMachine(settings, "CFSYS Alpha500 Printer");
            settings->setSetting("toolchange_z_lift", 10.0);
            settings->markCurrentAsSliced();
            const auto rejectedBefore = GPlatform::SlicingBackend::instance().configSnapshot();
            require(rejectedBefore && rejectedBefore->value("toolchange_z_lift") == "10" &&
                        rejectedBefore->value("manual_filament_change") == "0", "Invalid rejection fixture state");
            panel->setVisible(false);
            QQmlComponent fullEditor(&engine, QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/SlicingSettingsContent.qml")));
            require(fullEditor.isReady(), qPrintable(fullEditor.errorString()));
            std::unique_ptr<QObject> fullObject(fullEditor.create());
            auto* full = qobject_cast<QQuickItem*>(fullObject.get());
            require(full != nullptr, "Full parameter editor did not load");
            full->setParentItem(window.contentItem());
            full->setSize(QSizeF(1000, 700));
            full->setProperty("embedded", true);
            full->setProperty("showAdvancedMode", true);
            full->setProperty("searchText", "manual_filament_change");
            const QString rejectedName = QStringLiteral("sliceSettingSearchEditor_manual_filament_change");
            require(QTest::qWaitFor([&] { return find(full, rejectedName) != nullptr; }, 2000),
                    "Manual-change search did not expose the actual switch");
            auto* rejectedControl = find(full, rejectedName);
            require(!rejectedControl->property("checked").toBool(), "Switch did not reflect the accepted false value");
            QSignalSpy warnings(settings, &SliceSettingsBridge::settingRejected);
            bool notificationReadBack = false;
            const auto observer = QObject::connect(settings, &SliceSettingsBridge::settingRejected,
                full, [&](const QString&, const QString&) {
                    notificationReadBack = !settings->getSetting("manual_filament_change").toBool();
                });
            click(window, full, rejectedName);
            require(QTest::qWaitFor([&] { return warnings.size() == 1; }, 1000), "Rejected edit did not notify the user");
            require(!rejectedControl->property("checked").toBool() && notificationReadBack,
                    "Rejected switch retained the requested value or notified while holding the settings lock");
            require(!warnings.front().at(1).toString().isEmpty(), "Rejection notification omitted the reason");
            require(GPlatform::SlicingBackend::instance().configSnapshot()->values() == rejectedBefore->values() &&
                        !settings->hasPendingReslice() && settings->configurationError().isEmpty(),
                    "Rejected edit changed accepted configuration, invalidated slicing, or disabled valid configuration");
            QObject::disconnect(observer);
            std::cout << "Rejected native switch restored its value and reported a reason without configuration mutation\n";
        };
        if (app.arguments().contains("--setting-rejection")) {
            verifyRejectedSetting();
            return 0;
        }
        const auto expandedHeight = panel->height();
        require(panel->isVisible() && panel->width() > 0 && expandedHeight > 42,
                "Popup is unavailable in the actual interaction viewport");
        auto* editor = find(panel, "print.configuration.editor");
        require(editor, "Missing native process editor");
        // The machine editor is created on first detailed open, then retained.
        // Its controls must have distinct names even after the popup is hidden.
        QQmlComponent machineComponent(&engine, QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/MachineSelectionBar.qml")));
        require(machineComponent.isReady(), qPrintable(machineComponent.errorString()));
        std::unique_ptr<QObject> machineObject(machineComponent.create());
        require(machineObject != nullptr, qPrintable(machineComponent.errorString()));
        auto* machine = qobject_cast<QQuickItem*>(machineObject.get());
        require(machine != nullptr, "Machine selector did not create an Item");
        machine->setParentItem(window.contentItem());
        machine->setVisible(false);
        QCoreApplication::processEvents();
        auto* machinePopup = machineObject->findChild<QObject*>("machineSelectorPopup");
        require(machinePopup, "Missing machine popup");
        auto* machineContent = machinePopup->property("contentItem").value<QQuickItem*>();
        require(machineContent, "Missing machine popup content");
        const auto verifyAutomationNames = [&] {
            const auto retained = findAll(machineContent, "machineSelectorSettingsSearchField");
            const auto floating = object->findChildren<QQuickItem*>("print.configuration.machineSelectorSettingsSearchField");
            require(retained.size() == 1 && floating.size() == 1,
                    "Reused settings editors do not have independent automation names");
            for (auto* item : object->findChildren<QQuickItem*>()) {
                const auto name = item->objectName();
                if (!(name.startsWith("machineSelector") || name.startsWith("sliceSetting")
                      || name.startsWith("fiberTool") || name.startsWith("fiberSwap")
                      || name.startsWith("filament") || name.startsWith("print.configuration"))) continue;
                require(findAll(machineContent, item->objectName()).isEmpty(),
                        qPrintable("Duplicate editor automation name: " + item->objectName()));
            }
        };
        require(findAll(machineContent, "machineSelectorSettingsSearchField").isEmpty(),
                "Hidden machine details were eagerly constructed");
        machine->setVisible(true);
        click(window, machine, "machineSelectorButton");
        require(QTest::qWaitFor([&] {
            return machinePopup->property("opened").toBool() &&
                std::abs(machinePopup->property("width").toDouble() - machinePopup->property("preferredWidth").toDouble()) < 1 &&
                std::abs(machinePopup->property("height").toDouble() - machinePopup->property("preferredHeight").toDouble()) < 1;
        }, 2000), "Machine popup did not finish its opening layout");
        click(window, window.contentItem(), "machineSelectorSlicingParametersButton");
        const bool detailsReady = QTest::qWaitFor([&] {
            return machine->property("detailedSettingsVisible").toBool() &&
                findAll(machineContent, "machineSelectorSettingsSearchField").size() == 1;
        }, 2000);
        require(detailsReady, qPrintable(QString("Detailed machine editor unavailable: requested=%1, searchCount=%2")
            .arg(machine->property("detailedSettingsVisible").toBool())
            .arg(findAll(machineContent, "machineSelectorSettingsSearchField").size())));
        verifyAutomationNames();
        auto* retainedSearch = find(machineContent, "machineSelectorSettingsSearchField");
        require(QMetaObject::invokeMethod(machinePopup, "close"), "Cannot close the machine popup");
        require(QTest::qWaitFor([&] { return !machinePopup->property("visible").toBool(); }, 2000),
                "Machine popup did not finish closing");
        machine->setVisible(false);
        QCoreApplication::processEvents();
        verifyAutomationNames();
        require(find(machineContent, "machineSelectorSettingsSearchField") == retainedSearch,
                "Closing machine settings replaced its retained editor");
        const auto before = trans::serializeState(*config);
        const auto configBefore = GPlatform::SlicingBackend::instance().configSnapshot();
        verifyCompleteProcessParameters(settings, editor, false);
        QTest::qWait(30);
        click(window, panel, "print.configuration.collapse");
        require(panel->height() == 42, "Collapse did not retain only title bar");
        click(window, panel, "print.configuration.collapse");
        require(panel->isVisible() && std::abs(panel->height()-expandedHeight) < 1,
                "Expanding did not restore popup height for the actual viewport");
        require(trans::serializeState(*config) == before,
                "Presentation-only operations changed slicing DB");
        require(configBefore && GPlatform::SlicingBackend::instance().configSnapshot()->values() == configBefore->values(),
                "Presentation-only operations changed actual slicing configuration");
        edit(window, panel, "print.configuration.editor.layer_height", "0.12");
        QTest::qWait(30);
        require(std::abs(settings->getSetting("layer_height").toDouble()-.12)<1e-6,
                "Native parameter editor did not write active library configuration");
        // SlicingConfigDB's historical LayerHeight is not the slicer's source.
        // Exercise the same immutable snapshot captured by the slice session.
        const auto captured = GPlatform::SlicingBackend::instance().configSnapshot();
        require(captured && captured->value("layer_height") == "0.12",
                "Native parameter editor did not update captured slicer configuration");
        require(settings->modifiedSettingKeys().contains("layer_height"),
                "Modified field is not reported by the real preset state");
        require(settings->hasPendingReslice(), "Parameter edit did not invalidate slicing output");
        settings->markCurrentAsSliced();
        require(!settings->hasPendingReslice() && settings->modifiedSettingKeys().contains("layer_height"),
                "Slicing incorrectly cleared unsaved process preset edits");
        const auto edited = trans::serializeState(*config);
        click(window, panel, "print.configuration.collapse");
        click(window, panel, "print.configuration.collapse");
        require(trans::serializeState(*config) == edited, "Collapse/expand reverted configuration");
        require(GPlatform::SlicingBackend::instance().configSnapshot()->values() == captured->values(),
                "Collapse/expand reverted actual slicing configuration");
        click(window, panel, "print.configuration.objectsTab");
        click(window, panel, "print.configuration.model." + QString::number(model.instance->getDBInstanceID().getValue()));
        require(QTest::qWaitFor([&] {
                    return SelectionBridge::instance()->selectedId() == model.instance->getDBInstanceID();
                }, 2000),
                "Object list did not select the real model");
        edit(window, panel, "print.configuration.position.x", "23.5");
        require(std::abs(model.instance->getPosition().x-23.5f)<1e-5f,
                "Position editor did not update selected model DB");
        panel->forceActiveFocus();
        engine.singletonInstance<ModelPropertyBridge*>("GPlatform", "ModelPropertyBridge")->setPosition(QVector3D(42, 15, 0));
        QCoreApplication::processEvents();
        require(find(panel, "print.configuration.position.x")->property("text").toString() == "42.00",
                "Position input did not follow external model DB updates after editing");
        require(settings->setFilamentColor(0, QColor("#33aabb")), "Cannot change actual filament color");
        require(settings->modifiedSettingKeys().contains("layer_height"), "Material change lost the process modification baseline");
        const auto colorBeforeReset = GPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour");
        click(window, panel, "print.configuration.processTab");
        click(window, panel, "print.configuration.reset");
        require(settings->modifiedSettingKeys().isEmpty() &&
                std::abs(settings->getSetting("layer_height").toDouble()-initialLayerHeight)<1e-6,
                qPrintable(QString("Restore did not reactivate the selected preset baseline: initial=%1 actual=%2 modified=%3")
                    .arg(initialLayerHeight).arg(settings->getSetting("layer_height").toDouble())
                    .arg(settings->modifiedSettingKeys().join(','))));
        require(GPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour") == colorBeforeReset,
                "Restoring process edits changed filament color");
        QTest::qWait(30);
        require(find(panel, "print.configuration.editor.layer_height")->property("text").toString() == QString::number(initialLayerHeight, 'f', 2),
                "Restoring process edits left a stale numeric input");
        edit(window, panel, "print.configuration.search", "layer_height");
        QTest::qWait(30);
        auto* searchResult = find(panel, "print.configuration.sliceSettingSearchEditor_layer_height");
        require(searchResult && searchResult->isVisible(), "Exact parameter search did not expose the actual editor");
        edit(window, panel, "print.configuration.search", "fiber_width");
        QTest::qWait(30);
        require(!find(panel, "print.configuration.sliceSettingSearchEditor_fiber_width"),
                "Ordinary-machine search exposed a continuous-fiber editor");
        const auto beforeDrag = GPlatform::SlicingBackend::instance().configSnapshot();
        verifyHorizontalDrag(window, *panel, -1);
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, QPoint(200, 300));
        require(panel->isVisible(), "Clicking outside dismissed the nonmodal popup");
        require(GPlatform::SlicingBackend::instance().configSnapshot()->values() == beforeDrag->values(),
                "Dragging or outside click changed slicing configuration");
        require(PrinterSwitchTestSupport::selectMachine("CFSYS Alpha500 Printer", "0.4"), "Cannot activate actual continuous-fiber machine");
        waitForMachine(settings, "CFSYS Alpha500 Printer");
        require(panel->property("fiberCapable").toBool(), "Fiber machine did not expose its process category");
        const QString addSlot = QStringLiteral("print.configuration.filaments.add");
        const QString removeSlot = QStringLiteral("print.configuration.filaments.remove");
        require(settings->filamentSlots().size() == 2 && !find(panel, removeSlot)->isVisible(),
                "Alpha500 should start with one required slot per physical tool");
        click(window, panel, addSlot);
        click(window, panel, addSlot);
        require(settings->filamentSlots().size() == 4 && find(panel, removeSlot)->isVisible(),
                "Sidebar add did not expose the extra material slots");
        const auto readSlot = [&](int slot, const QString& key) {
            return settings->filamentSlotSettings(slot).value(key).toMap();
        };
        const QString flowKey = QStringLiteral("filament_flow_ratio");
        const auto initialSlotFlow = readSlot(0, flowKey).value("value").toDouble();
        const auto fiberFlow = readSlot(1, flowKey).value("value");
        const auto siblingFlow = readSlot(2, flowKey).value("value");
        const auto revision = settings->configurationRevisionToken();
        require(readSlot(0, flowKey).value("editable").toBool() &&
                    !readSlot(0, "filament_colour").value("editable").toBool() &&
                    readSlot(0, "filament_fiber_feed_correction").isEmpty() &&
                    readSlot(1, "filament_fiber_feed_correction").value("available").toBool(),
                "Slot editor did not distinguish palette fields and process applicability");
        require(!settings->saveFilamentSlotSettings(0, revision,
                    {{flowKey, initialSlotFlow + .01}, {"nozzle_temperature", -1.0}}).isEmpty() &&
                    readSlot(0, flowKey).value("value").toDouble() == initialSlotFlow &&
                    settings->configurationRevisionToken() == revision,
                "Rejected material patch changed the configuration");
        require(settings->saveFilamentSlotSettings(0, revision, {{flowKey, initialSlotFlow + .01}}).isEmpty() &&
                    std::abs(readSlot(0, flowKey).value("value").toDouble() - initialSlotFlow - .01) < 1e-7 &&
                    readSlot(1, flowKey).value("value") == fiberFlow &&
                    readSlot(2, flowKey).value("value") == siblingFlow,
                "Saving one material did not isolate its value from the other slots");
        require(!settings->saveFilamentSlotSettings(2, revision, {{flowKey, initialSlotFlow + .02}}).isEmpty() &&
                    readSlot(2, flowKey).value("value") == siblingFlow,
                "A stale editor save changed another slot");
        require(settings->saveFilamentSlotSettings(0, settings->configurationRevisionToken(),
                    {{flowKey, initialSlotFlow}}).isEmpty(), "Could not restore the slot fixture value");
        require(settings->setFilamentColor(3, QColor("#419063")), "Cannot color retained slot");
        {
            TransactionGuard transaction("Assign retained material");
            model.object->setDefaultFilamentSlot(4);
        }
        require(settings->removeFilamentSlot(2), "Cannot remove the middle base-material slot");
        const auto afterRemoval = settings->filamentSlots();
        require(afterRemoval.size() == 3 && afterRemoval[1].toMap().value("physicalToolIndex").toInt() == 1 &&
                    afterRemoval[2].toMap().value("color").value<QColor>() == QColor("#419063") &&
                    model.object->getDefaultFilamentSlot() == 3,
                "Removing a middle slot changed a retained material, its owner, or its model assignment");
        require(!settings->removeFilamentSlot(1), "Removed the required continuous-fiber slot");
        click(window, panel, removeSlot);
        require(settings->filamentSlots().size() == 2 && !find(panel, removeSlot)->isVisible() &&
                    model.object->getDefaultFilamentSlot() == 1,
                "Sidebar remove did not restore the minimum or rebind the deleted material");
        require(settings->filamentSlotSettings(1).contains("filament_max_volumetric_speed"),
                "The live filament inspector cannot read the selected slot's parameter values");
        const auto fiberBefore = GPlatform::SlicingBackend::instance().configSnapshot();
        verifyCompleteProcessParameters(settings, editor, true);
        require(GPlatform::SlicingBackend::instance().configSnapshot()->values() == fiberBefore->values(),
                "Browsing complete fiber parameter categories changed the slicing configuration");
        require(PrinterSwitchTestSupport::selectMachine("P3", "0.4"), "Cannot activate P3");
        waitForMachine(settings, "P3");
        const auto repeatRevision = GPlatform::SlicingBackend::instance().configurationRevision();
        const auto repeat = ActionManager::getInstance()->invokeActionWithReceipt("printer.switch",
            {{"modelId", "P3"}, {"variantId", "0.4"}});
        require(repeat.value("success").toBool() && !repeat.value("pending").toBool() &&
                    !repeat.value("result").toMap().value("changed").toBool() &&
                    GPlatform::SlicingBackend::instance().configurationRevision() == repeatRevision,
                "Repeated machine selection changed the committed configuration or stayed pending");
        require(panel->property("fiberCapable").toBool(), "Mixed-capability P3 tools hid the fiber settings");
        for (int tool = 0; tool < 6; ++tool) {
            require(settings->selectFilamentPresetForSlot(tool, "CFSYS CCF"),
                    "P3 rejected CCF on an interchangeable tool");
            QCoreApplication::processEvents();
            const auto materialSlots = settings->filamentSlots();
            require(materialSlots.size() == 6, "Selecting CCF changed P3 tool count");
            const auto slot = materialSlots[tool].toMap();
            require(slot.value("processType").toString() == "continuous_fiber" &&
                    slot.value("physicalToolIndex").toInt() == tool,
                    "CCF selection lost its process type or physical tool mapping");
            const auto filaments = config->getFilaments();
            require(filaments.size() == 6 && filaments[tool].presetId == "CFSYS CCF",
                    "P3 CCF selection did not update the real slicing DB");
            QVariant label;
            require(QMetaObject::invokeMethod(editor, "physicalToolLabel", Q_RETURN_ARG(QVariant, label),
                    Q_ARG(QVariant, QVariant(slot))), "Cannot read the actual material label");
            require(label.toString().contains("T" + QString::number(tool)) ||
                    label.toString().contains(QString::number(tool)), "Tool label lost its physical ID");
            require(label.toString().contains("连续纤维") || label.toString().contains("Continuous fiber"),
                    "Mixed-capability tool label did not follow its selected CCF material");
            require(settings->selectFilamentPresetForSlot(tool, "CFSYS PLA"),
                    "P3 could not switch a fiber tool back to plastic");
            require(settings->filamentSlots()[tool].toMap().value("processType").toString() == "thermoplastic" &&
                    config->getFilaments()[tool].presetId == "CFSYS PLA",
                    "Changing back to plastic left a stale fiber role or DB material");
        }
        // Exercise the full material editor rather than the compact process panel.
        QQmlComponent materialComponent(&engine, QUrl::fromLocalFile(QStringLiteral(POPUP_QML_ROOT "/components/SlicingSettingsContent.qml")));
        require(materialComponent.isReady(), qPrintable(materialComponent.errorString()));
        std::unique_ptr<QObject> materialObject(materialComponent.createWithInitialProperties({
            {"embedded", true}, {"workspaceIndex", 1}}));
        auto* materials = qobject_cast<QQuickItem*>(materialObject.get());
        require(materials != nullptr, qPrintable(materialComponent.errorString()));
        panel->setVisible(false);
        materials->setParentItem(window.contentItem());
        materials->setPosition(QPointF(8, 8));
        materials->setHeight(650);
        materials->setProperty("workspaceIndex", 1);
        for (const int width : {780, 580}) {
            materials->setWidth(width);
            QTest::qWait(60);
            QList<QRectF> cards;
            for (int slot = 1; slot <= 6; ++slot) {
                auto* card = find(materials, "filamentSlotCard_" + QString::number(slot));
                require(card && card->isVisible() && card->width() > 0, "Missing visible P3 material card");
                const QRectF rect(card->mapToItem(materials, QPointF()), card->size());
                require(rect.left() >= 0 && rect.right() <= width,
                        "P3 material card extends outside its editor");
                for (const auto& previous : cards) require(!rect.intersects(previous), "P3 material cards overlap");
                cards.push_back(rect);
            }
            std::cout << "Material layout: width=" << width << " groups=" << materials->property("toolGroups").value<QJSValue>().toVariant().toList().size()
                      << " perTool=" << materials->property("perToolMaterials").toBool()
                      << " first=" << cards[0].x() << "," << cards[0].y() << "," << cards[0].width()
                      << " last=" << cards[5].x() << "," << cards[5].y() << std::endl;
            require(cards[5].top() > cards[0].top(), "P3 material groups did not wrap");
        }
        materials->setWidth(780);
        QTest::qWait(60);
        const auto colorBeforeCancel = GPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour");
        click(window, materials, "filamentColorButton_1");
        QTest::qWait(30);
        QTest::keyClick(&window, Qt::Key_Escape);
        QTest::qWait(30);
        require(GPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour") == colorBeforeCancel,
                "Canceling the color picker changed filament colors");
        require(!find(materials, "restoreCurrentPresetButton")->isVisible(),
                "The material page must not offer an ambiguous all-presets reset");
        const auto originalFlow = settings->getSetting("filament_max_volumetric_speed").toString().split(',');
        require(originalFlow.size() == 6, "P3 flow values do not match its six slots");
        auto editedFlow = originalFlow;
        editedFlow[4] = QString::number(originalFlow[4].toDouble() + 3);
        editedFlow[5] = QString::number(originalFlow[5].toDouble() + 4);
        settings->setSetting("filament_max_volumetric_speed", editedFlow.join(','));
        require(settings->getSetting("filament_max_volumetric_speed").toString().split(',')[5] == editedFlow[5],
                "Cannot edit two material presets before rollback");
        click(window, materials, "restoreFilamentPresetButton_5");
        require(!find(materials, "restoreFilamentPresetButton_5")->isEnabled(),
                "Restored material must not offer a no-op rollback");
        const auto nativeAfterRestore = *GPlatform::SlicingBackend::instance().activeConfigView();
        require(settings->filamentSlots()[4].toMap().value("presetModified").toBool() == nativeAfterRestore.filament_slots[4].preset_modified,
                "Material restore state is not projected from the library");
        const auto restoredFlow = settings->getSetting("filament_max_volumetric_speed").toString().split(',');
        require(restoredFlow[4] == originalFlow[4] && restoredFlow[5] == editedFlow[5],
                "The material card reset changed another preset or failed to restore its own");
        materials->setProperty("workspaceIndex", 0);
        const auto originalSpeed = settings->getSetting("outer_wall_speed");
        settings->setSetting("outer_wall_speed", 97.0);
        require(settings->getSetting("outer_wall_speed").toDouble() == 97.0, "Cannot edit process before reset");
        require(settings->modifiedSettingKeys().contains("outer_wall_speed"), "Native process dirty state was not projected");
        click(window, materials, "restoreCurrentPresetButton");
        require(settings->getSetting("outer_wall_speed") == originalSpeed,
                "Full editor restore button did not restore the actual process preset");
        require(!find(materials, "restoreCurrentPresetButton")->isEnabled(),
                "Restored process must not offer a no-op rollback");
        require(GPlatform::SlicingBackend::instance().configSnapshot()->value("filament_colour") == colorBeforeCancel,
                "Full editor process restore changed project colors");
        materials->setVisible(false);
        panel->setVisible(true);
        verifyRejectedSetting();
        std::cout << "Native popup: collapse/hide, actual slicer snapshot, selection and model DB transform passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
