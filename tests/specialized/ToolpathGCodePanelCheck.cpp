#include <NotificationManager.h>
#include <GettextBridge.h>
#include <GCodeLineModel.hpp>
#include <SlicingPreviewBridge.hpp>
#include <ToolpathInspectHandler.hpp>
#include <LibSlicerToolpathAdapter.hpp>
#include <ToolpathPreviewPreparation.hpp>
#include <GCodeImportHandler.hpp>
#include <SlicingBackend.hpp>
#include <DBRelationsRegistration.hpp>
#include <PrintBedDB.hpp>
#include "IsolatedSettingsFixture.hpp"
#include <libslicer/api/Library.hpp>
#include <QImage>
#include <QGuiApplication>
#include <QQuickStyle>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <QTest>
#include <QSignalSpy>
#include <QElapsedTimer>
#include <QtQml/QQmlExtensionPlugin>
#include <iostream>
#include <cmath>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

namespace {
QQuickItem* visualItem(QQuickItem* root, const QString& name) {
    if (root->objectName() == name) return root;
    for (auto* child : root->childItems())
        if (auto* item = visualItem(child, name)) return item;
    return nullptr;
}
}

int main(int argc, char** argv) {
    IsolatedSettingsFixture settingsFixture;
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    settingsFixture.initialize("ToolpathGCodePanel");
    settingsFixture.reopen();
    gettext_bridge::install();
    if (!gettext_bridge::loadCatalogFromResource(QStringLiteral(":/i18n/zh_CN/geoplatform.mo"))) {
        std::cerr << "Could not load the Chinese toolpath catalog\n";
        return 84;
    }
    NotificationManager::initialize(app);
    GeoPlatform::DBRelations::registerModule();
    qmlRegisterSingletonType<SettingsHelper>("GeoPlatform", 1, 0, "SettingsHelper", &SettingsHelper::create);
    qmlRegisterSingletonInstance("GeoPlatform", 1, 0, "SlicingPreviewBridge", SlicingPreviewBridge::instance());
    qmlRegisterSingletonType(QUrl::fromLocalFile(QStringLiteral(PANEL_QML_ROOT "/global/PrintWorkspaceStyle.qml")), "GeoPlatform", 1, 0, "PrintWorkspaceStyle");
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral(PANEL_IMPORTS));
    bool warning = false;
    QObject::connect(&engine, &QQmlEngine::warnings, [&](const QList<QQmlError>& errors) {
        warning = true;
        for (const auto& error : errors)
            std::cerr << error.toString().toStdString() << '\n';
    });
    QQmlComponent component(&engine, QUrl::fromLocalFile(QStringLiteral(PANEL_QML_ROOT "/components/ToolpathPreviewLegendPanel.qml")));
    std::unique_ptr<QObject> panel(component.create());
    if (!panel) {
        for (const auto& error : component.errors())
            std::cerr << error.toString().toStdString() << '\n';
        return 1;
    }
    QQuickWindow window;
    window.resize(800, 700);
    qobject_cast<QQuickItem*>(panel.get())->setParentItem(window.contentItem());
    window.show();
    QTemporaryDir dir;
    QFile file(dir.filePath("panel.gcode"));
    if (!file.open(QIODevice::WriteOnly))
        return 2;
    file.write("G90\nG1 X1\nG1 X2\n");
    file.close();
    auto preview = trans::TransDB::create<GeoPlatform::ToolpathPreviewDB>();
    GeoPlatform::ToolpathPreviewData data;
    data.printGCodePath = file.fileName().toStdString();
    data.gcodeSource = GeoPlatform::captureToolpathSource(file.fileName()).source;
    GeoPlatform::ToolpathPreviewLayer firstLayer;
    firstLayer.id = 0;
    firstLayer.segmentCount = 3;
    data.layers.push_back(firstLayer);
    GeoPlatform::ToolpathPreviewLayer secondLayer;
    secondLayer.id = 1;
    secondLayer.segmentBegin = 3;
    secondLayer.segmentCount = 2;
    data.layers.push_back(secondLayer);
    for (int i = 0; i < 5; ++i) {
        GeoPlatform::ToolpathPreviewSegment segment;
        segment.layerId = i < 3 ? 0 : 1;
        segment.sourceCommandId = i < 3 ? i + 1 : 3;
        data.segments.push_back(segment);
    }
    preview->setPreviewData(std::move(data));
    preview->setVisible(true);
    auto* bridge = SlicingPreviewBridge::instance();
    bridge->addToolpathPreview(99, "panel", preview);
    bridge->setPreviewPanelVisible(true);
    auto* model = bridge->gcodeLines();
    const auto click = [&](const char* name) {
        auto* control = panel->findChild<QObject*>(QString::fromLatin1(name));
        return control && QMetaObject::invokeMethod(control, "clicked");
    };
    if (!click("slicing.preview.gcodeTab"))
        return 5;
    auto* types = panel->findChild<QQuickItem*>("slicing.preview.typesContent");
    auto* code = panel->findChild<QQuickItem*>("slicing.preview.gcodeContent");
    auto* step = panel->findChild<QQuickItem*>("slicing.preview.stepSlider");
    if (!types || !code || !step || types->isVisible() || !code->isVisible() || !step->isVisible()) {
        std::cerr << "tab=" << bridge->previewInspectorTab().toStdString() << " root=" << panel->property("visible").toBool()
                  << " types=" << (types ? types->isVisible() : -1) << " code=" << (code ? code->isVisible() : -1)
                  << " open=" << bridge->previewInspectorOpen() << " preview=" << bridge->previewPanelVisible() << " step=" << (step ? step->isVisible() : -1) << " model=" << bridge->currentModelId() << "\n";
        return 6;
    }
    bridge->setLayerRange(0, 0);
    bridge->setCurrentStep(0);
    window.requestActivate();
    if (!QTest::qWaitForWindowActive(&window, 1000)) return 34;
    QTest::qWait(50);
    // Flush the deferred Qt Quick layout before calculating mouse coordinates.
    // Offscreen windows may otherwise polish only when the first input arrives.
    if (window.grabWindow().isNull()) return 63;
    auto* visibleSteps = panel->findChild<QQuickItem*>("slicing.preview.visibleSteps");
    if (!visibleSteps) return 64;
    const auto stepBottom = step->mapToItem(qobject_cast<QQuickItem*>(panel.get()), QPointF(0, step->height())).y();
    const auto countTop = visibleSteps->mapToItem(qobject_cast<QQuickItem*>(panel.get()), QPointF()).y();
    if (countTop < stepBottom || visibleSteps->width() <= 82
            || visibleSteps->property("elide").toInt() != Qt::ElideRight) {
        std::cerr << "Visible-step counter overlaps the slider or still uses the narrow legacy column\n";
        return 65;
    }
    auto* handle = step->property("handle").value<QQuickItem*>();
    if (!handle) return 62;
    const auto sliderStart = handle->mapToScene(QPointF(handle->width()/2, handle->height()/2)).toPoint();
    const auto sliderEnd = step->mapToScene(QPointF(step->width() / 2, step->height() / 2)).toPoint();
    QTest::mouseMove(&window, sliderStart);
    QTest::qWait(20);
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, sliderStart);
    QTest::qWait(20);
    QTest::mouseMove(&window, sliderEnd, 20);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, sliderEnd, 20);
    QTest::qWait(10);
    int navigationFailures = 0;
    int navigationScenarios = 0;
    if (!step->hasActiveFocus()) {
        std::cerr << "Slider focus missing: slider=" << step->objectName().toStdString()
                  << " pressed=" << step->property("pressed").toBool()
                  << " geometry=" << step->width() << "x" << step->height()
                  << " focus=" << (window.activeFocusItem() ? window.activeFocusItem()->objectName().toStdString() : "none")
                  << "\n";
        ++navigationFailures;
    }
    const auto checkNavigation = [&](QQuickItem* target) {
        const auto scenario = [&](Qt::Key key, Qt::KeyboardModifiers modifiers,
                                  int initialLayer, int initialStep, int expectedLayer,
                                  int expectedStep, bool available) {
            ++navigationScenarios;
            preview->setVisible(available);
            bridge->setLayerRange(initialLayer, initialLayer);
            bridge->setCurrentStep(initialStep);
            target->forceActiveFocus();
            const auto sliderValue = step->property("value");
            const auto verify = [&](const char* phase) {
                const bool unchanged = expectedLayer == initialLayer && expectedStep == initialStep;
                if (target->isVisible() && target->isEnabled() && target->hasActiveFocus() &&
                    bridge->layerRangeStart() == expectedLayer && bridge->layerRangeEnd() == expectedLayer &&
                    bridge->currentStep() == expectedStep &&
                    (!unchanged || step->property("value") == sliderValue)) return;
                ++navigationFailures;
                std::cerr << "Navigation failure: component=" << target->objectName().toStdString()
                          << " phase=" << phase << " key=" << int(key) << " modifiers=" << int(modifiers)
                          << " available=" << available
                          << " expectedRange=" << expectedLayer << "," << expectedLayer
                          << " actualRange=" << bridge->layerRangeStart() << "," << bridge->layerRangeEnd()
                          << " expectedStep=" << expectedStep << " actualStep=" << bridge->currentStep()
                          << " sliderBefore=" << sliderValue.toDouble()
                          << " sliderAfter=" << step->property("value").toDouble()
                          << " focus=" << target->hasActiveFocus() << "\n";
            };
            QTest::keyPress(&window, key, modifiers);
            verify("press");
            QTest::keyRelease(&window, key, modifiers);
            verify("release");
            preview->setVisible(true);
        };
        for (const auto keypad : {Qt::NoModifier, Qt::KeypadModifier}) {
            scenario(Qt::Key_Up, keypad, 0, 0, 1, -1, true);
            scenario(Qt::Key_Down, keypad, 1, 0, 0, -1, true);
            scenario(Qt::Key_Left, keypad, 0, 1, 0, 0, true);
            scenario(Qt::Key_Right, keypad, 0, 0, 0, 1, true);
            for (const auto key : {Qt::Key_Up, Qt::Key_Down, Qt::Key_Left, Qt::Key_Right}) {
                // Keep each arrow away from its boundary so accidental navigation is observable.
                const int layer = key == Qt::Key_Down ? 1 : 0;
                const int stepIndex = key == Qt::Key_Right ? 0 : 1;
                scenario(key, keypad, layer, stepIndex, layer, stepIndex, false);
                for (const auto modifier : {Qt::ShiftModifier, Qt::ControlModifier, Qt::AltModifier, Qt::MetaModifier})
                    scenario(key, keypad | modifier, layer, stepIndex, layer, stepIndex, true);
            }
        }
    };
    checkNavigation(step);
    bridge->setLayerRange(0, 0);
    QQmlComponent layerComponent(&engine, QUrl::fromLocalFile(QStringLiteral(PANEL_QML_ROOT "/components/ToolpathPreviewLayerSlider.qml")));
    std::unique_ptr<QObject> layerPanel(layerComponent.create());
    auto* layerItem = qobject_cast<QQuickItem*>(layerPanel.get());
    if (!layerItem) return 29;
    layerItem->setParentItem(window.contentItem());
    layerItem->setX(700);
    layerItem->setY(80);
    layerItem->setHeight(500);
    QTest::qWait(20);
    auto* upperHandle = layerPanel->findChild<QQuickItem*>("slicing.preview.layerPanel.slider.secondHandle");
    if (!upperHandle || !layerItem->isVisible()) return 30;
    const auto handlePosition = upperHandle->mapToScene(QPointF(upperHandle->width() / 2, upperHandle->height() / 2)).toPoint();
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, handlePosition);
    QTest::mouseMove(&window, handlePosition + QPoint(0, -40));
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, handlePosition + QPoint(0, -40));
    if (!layerItem->hasActiveFocus()) {
        std::cerr << "Layer slider focus missing after dragging\n";
        ++navigationFailures;
    }
    checkNavigation(layerItem);
    bridge->setLayerRange(0, 0);
    bridge->setCurrentStep(-1);
    std::cerr << "Navigation scenarios=" << navigationScenarios << " failures=" << navigationFailures << "\n";
    model->inspect(2, "Test segment");
    QTest::qWait(50);
    auto* list = panel->findChild<QQuickItem*>("gcodeList");
    if (!list || list->property("count").toInt() != 3 || warning)
        return 3;
    const auto expandedHeight = panel->property("height").toReal();
    if (!click("slicing.preview.foldInspector"))
        return 7;
    QTest::qWait(10);
    auto* panelItem = qobject_cast<QQuickItem*>(panel.get());
    const auto foldedHeight = panel->property("height").toReal();
    const auto headerControlFits = [&](const char* name) {
        auto* control = panel->findChild<QQuickItem*>(QString::fromLatin1(name));
        if (!control || !control->isVisible()) return false;
        const auto bounds = control->mapRectToItem(panelItem, control->boundingRect());
        return bounds.top() >= 0 && bounds.bottom() <= foldedHeight;
    };
    if (!bridge->previewPanelFolded() || foldedHeight <= 0 || foldedHeight >= expandedHeight ||
        !headerControlFits("slicing.preview.foldInspector")) {
        std::cerr << "Folded inspector state=" << bridge->previewPanelFolded()
                  << " height=" << foldedHeight << " expanded=" << expandedHeight << '\n';
        return 4;
    }
    if (code->isVisible() || step->isVisible())
        return 8;
    if (!click("slicing.preview.typesTab"))
        return 9;
    QTest::qWait(10);
    if (!types->isVisible() || code->isVisible() || !step->isVisible() || bridge->previewPanelFolded())
        return 10;
    // Inspector visibility is owned by the workspace toolbar; the embedded
    // legend now owns only its fold button. Exercise the public visibility
    // state without requiring a removed child control in this component.
    bridge->togglePreviewInspector();
    if (panel->property("visible").toBool() || !bridge->previewPanelVisible())
        return 12;
    bridge->togglePreviewInspector();
    if (!panel->property("visible").toBool() || bridge->previewInspectorTab() != "types")
        return 13;
    // Exercise the actual toolbar component with the key focused outside the
    // viewport. Its checkbox must remain operable while the modifier is held.
    bridge->setPreviewPanelVisible(false);
    bridge->setPreviewPanelVisible(true);
    QQmlComponent hintComponent(&engine, QUrl::fromLocalFile(QStringLiteral(PANEL_QML_ROOT "/components/PreviewInspectionHint.qml")));
    std::unique_ptr<QObject> hintRoot(hintComponent.create());
    if (!hintRoot) {
        for (const auto& error : hintComponent.errors()) std::cerr << error.toString().toStdString() << '\n';
        return 15;
    }
    auto* hintItem = qobject_cast<QQuickItem*>(hintRoot.get());
    hintItem->setParentItem(window.contentItem());
    hintItem->setWidth(320);
    hintItem->setY(650);
    hintItem->setZ(100);
    auto* instruction = hintRoot->findChild<QQuickItem*>("preview.inspection.hint");
    auto* checkbox = hintRoot->findChild<QQuickItem*>("preview.inspection.cursorSnap");
    window.requestActivate();
    QTest::qWait(30);
    ToolpathInspectHandler inspection;
    inspection.onEnter({});
#ifdef Q_OS_MACOS
    const QString keyName = QStringLiteral("Option");
#else
    const QString keyName = QStringLiteral("Alt");
#endif
    if (!instruction || !checkbox || !instruction->isVisible() || checkbox->isVisible() ||
        bridge->previewCursorSnapEnabled() || !instruction->property("text").toString().contains(keyName))
        return 16;
    const auto initialWidth = hintRoot->property("implicitWidth").toReal();
    QTest::keyPress(&window, Qt::Key_Alt);
    QTest::qWait(20);
    if (!bridge->previewInspectModifierPressed() || instruction->isVisible() || !checkbox->isVisible())
        return 17;
    const auto checkboxPosition = checkbox->mapToScene(QPointF(10, checkbox->height()/2)).toPoint();
    QTest::mouseClick(&window, Qt::LeftButton, Qt::AltModifier, checkboxPosition);
    QTest::qWait(20);
    if (!bridge->previewCursorSnapEnabled() || !checkbox->property("checked").toBool() ||
        !checkbox->isVisible() || hintRoot->property("implicitWidth").toReal() != initialWidth)
        return 18;
    QTest::keyRelease(&window, Qt::Key_Alt);
    QTest::qWait(20);
    if (bridge->previewInspectModifierPressed() || !instruction->isVisible() || checkbox->isVisible() ||
        !bridge->previewCursorSnapEnabled())
        return 19;
    QTest::keyPress(&window, Qt::Key_Alt);
    QTest::qWait(20);
    if (!checkbox->isVisible() || !checkbox->property("checked").toBool()) return 20;
    QTest::mouseClick(&window, Qt::LeftButton, Qt::AltModifier, checkboxPosition);
    QTest::keyRelease(&window, Qt::Key_Alt);
    if (bridge->previewCursorSnapEnabled()) return 21;
    hintRoot->setProperty("compact", true);
    QTest::qWait(10);
    if (!instruction->property("text").toString().contains(keyName) || !instruction->isVisible()) return 22;
    bridge->setPreviewCursorSnapEnabled(true);
    bridge->setPreviewPanelVisible(false);
    bridge->setPreviewPanelVisible(true);
    if (bridge->previewCursorSnapEnabled() || bridge->previewInspectModifierPressed()) return 23;
    inspection.onExit();
    if (warning)
        return 14;
    // Validate the process options through the real parser and the actual shared QML row delegate.
    QFile fiberFile(dir.filePath("fiber.gcode"));
    if (!fiberFile.open(QIODevice::WriteOnly)) return 40;
    fiberFile.write("G90\nM83\n;LAYER_CHANGE\n;Z:0.2\n;HEIGHT:0.2\nG1 X0 Y0 Z0.2 F3000\n"
        ";FIBER_BEGIN v=3 occurrence=1 purpose=contour width=1 height=0.2 e_units_per_mm=1\n"
        ";FIBER_START\nG1 X10 Y0 E10 F600\n;FIBER_CUT\nM400\nS0\nM400\n;FIBER_TAIL_BEGIN\n"
        "G1 X20 Y0 F600\nG1 X20 Y13\n;FIBER_DEPLETED\n;FIBER_FINISH_BEGIN\nG1 X20 Y15 F600\n"
        ";FIBER_FINISH\n;FIBER_END\nG1 X30 Y15 F3000\n");
    fiberFile.close();
    // Use the same process-level SDK owner as the real importer below. Opening
    // another full vendor catalog here duplicates its cold-start I/O and memory.
    QElapsedTimer backendSetup;
    backendSetup.start();
    auto& backend = GeoPlatform::SlicingBackend::instance();
    if (!backend.available()) return 71;
    std::cerr << "Backend fixture initialization=" << backendSetup.elapsed() << " ms" << std::endl;
    const auto imported = backend.loadGCodePreview({fiberFile.fileName().toStdString()});
    if (!imported.success || !imported.preview) return 41;
    auto fiberPreview = trans::TransDB::create<GeoPlatform::ToolpathPreviewDB>();
    auto prepared = GeoPlatform::prepareToolpathPreview(*imported.preview, GeoPlatform::captureToolpathSource(fiberFile.fileName()));
    if (!prepared.error.isEmpty()) return 62;
    fiberPreview->setPreviewData(std::move(prepared.data));
    if (!fiberPreview->getShowFiberProcess()) return 61;
    bridge->addToolpathPreview(100, "fiber", fiberPreview);
    bridge->setPreviewPanelViewType("lineType");
    QTest::qWait(150);
    auto rows = bridge->previewPanelData("lineType").value("featureRows").toList();
    int processCount = 0;
    for (const auto& value : rows) {
        const auto row = value.toMap();
        if (!row.value("id").toString().startsWith("move.fiber")) continue;
        ++processCount;
        if (!row.value("displayEnabled").toBool() || row.value("usagePrimary").toString().isEmpty()) return 42;
        auto* rowList = visualItem(qobject_cast<QQuickItem*>(panel.get()), "slicing.preview.featureTable.legendList");
        if (!rowList || !QMetaObject::invokeMethod(rowList, "positionViewAtIndex",
                Q_ARG(int, rows.indexOf(value)), Q_ARG(int, 0))) return 56;
        QTest::qWait(20);
        const auto name = "slicing.preview.featureTable.legendToggle." + row.value("id").toString();
        auto* control = visualItem(qobject_cast<QQuickItem*>(panel.get()), name);
        if (!control || !control->isVisible()) {
            std::cerr << "Missing shared legend control: " << name.toStdString()
                      << " found=" << bool(control) << " view=" << bridge->previewPanelViewType().toStdString()
                      << " tab=" << bridge->previewInspectorTab().toStdString()
                      << " rows=" << rows.size() << " model=" << bridge->currentModelId() << '\n';
            return 43;
        }
        const bool before = control->property("checked").toBool();
        const auto point = control->mapToScene(QPointF(control->width()/2,control->height()/2)).toPoint();
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, point);
        QTest::qWait(15);
        control = visualItem(qobject_cast<QQuickItem*>(panel.get()), name);
        if (!control || control->property("checked").toBool() == before) return 44;
    }
    if (processCount != 3 || bridge->previewPanelData("lineType").contains("fiberProcessRows")) return 45;
    auto* featureTable = panel->findChild<QQuickItem*>("slicing.preview.featureTable");
    // Both tables exist, including the hidden options table. Their input names
    // must remain distinct without filtering by visibility in the Journal engine.
    auto* featureList = visualItem(qobject_cast<QQuickItem*>(panel.get()), "slicing.preview.featureTable.legendList");
    auto* optionsList = visualItem(qobject_cast<QQuickItem*>(panel.get()), "slicing.preview.optionsTable.legendList");
    if (!featureList || !optionsList || featureList == optionsList || optionsList->isVisible() ||
        visualItem(qobject_cast<QQuickItem*>(panel.get()), "slicing.preview.legendList")) return 65;
    if (!featureTable || !QMetaObject::invokeMethod(featureTable,"setAllRowsVisible",Q_ARG(QVariant,QVariant(true)))) return 46;
    if (!fiberPreview->getShowFiberProcess() || !fiberPreview->getHighlightFiberTail() || !fiberPreview->getShowFiberCutPoints()) return 47;
    if (!QMetaObject::invokeMethod(featureTable,"setAllRowsVisible",Q_ARG(QVariant,QVariant(false)))) return 48;
    if (fiberPreview->getShowFiberProcess() || fiberPreview->getHighlightFiberTail() || fiberPreview->getShowFiberCutPoints()) return 49;
    bridge->resetPreviewLegendVisibility();
    if (!fiberPreview->getShowFiberProcess() || !fiberPreview->getHighlightFiberTail() || !fiberPreview->getShowFiberCutPoints() || fiberPreview->hasHiddenLegendItems()) return 50;
    bridge->setPreviewLegendGroupVisible("lineType",true);
    if (!fiberPreview->getShowFiberProcess() || !fiberPreview->getHighlightFiberTail() || !fiberPreview->getShowFiberCutPoints()) return 51;
    QTest::qWait(100);
    window.grabWindow();
    if (auto* rowList = visualItem(qobject_cast<QQuickItem*>(panel.get()), "slicing.preview.featureTable.legendList"))
        rowList->setProperty("contentY", std::max(0.0, rowList->property("contentHeight").toDouble()-rowList->height()));
    QTest::qWait(50);
    bridge->setPreviewPanelViewType("speed");
    QTest::qWait(80);
    auto* optionsTable = panel->findChild<QQuickItem*>("slicing.preview.optionsTable");
    if (!optionsTable || !optionsTable->isVisible() || optionsTable->property("rows").toList().size() < 3) return 52;
    QQuickItem* rangeViewport = nullptr;
    // Color-mode switching instantiates a Loader. Wait for its real layout
    // frame instead of treating the previous fixed 80 ms sleep as readiness.
    if (!QTest::qWaitFor([&] {
        window.grabWindow();
        rangeViewport = visualItem(qobject_cast<QQuickItem*>(panel.get()), "slicing.preview.rangeViewport");
        return rangeViewport && rangeViewport->clip()
            && rangeViewport->mapToScene(QPointF(0,rangeViewport->height())).y()
                <= optionsTable->mapToScene(QPointF()).y();
    }, 1000)) {
        std::cerr << "Range/options layout: viewport=" << bool(rangeViewport)
                  << " clip=" << (rangeViewport ? rangeViewport->clip() : false)
                  << " height=" << (rangeViewport ? rangeViewport->height() : -1)
                  << " bottom=" << (rangeViewport ? rangeViewport->mapToScene(QPointF(0,rangeViewport->height())).y() : -1)
                  << " optionsTop=" << optionsTable->mapToScene(QPointF()).y() << '\n';
        return 55;
    }

    if (!QMetaObject::invokeMethod(optionsTable,"setAllRowsVisible",Q_ARG(QVariant,QVariant(false))) || fiberPreview->getShowFiberProcess()) return 53;
    QMetaObject::invokeMethod(optionsTable,"setAllRowsVisible",Q_ARG(QVariant,QVariant(true)));
    QTest::qWait(50);
    {
        if (!fiberFile.open(QIODevice::ReadOnly)) return 57;
        const auto zeroFinish = fiberFile.readAll().replace("G1 X20 Y15 F600\n", "");
        fiberFile.close();
        QFile zeroFile(dir.filePath("zero-finish.gcode"));
        if (!zeroFile.open(QIODevice::WriteOnly)) return 58;
        zeroFile.write(zeroFinish); zeroFile.close();
        const auto zero = backend.loadGCodePreview({zeroFile.fileName().toStdString()});
        if (!zero.success || !zero.preview) return 59;
        auto zeroPreview = trans::TransDB::create<GeoPlatform::ToolpathPreviewDB>();
        auto zeroPrepared = GeoPlatform::prepareToolpathPreview(*zero.preview, GeoPlatform::captureToolpathSource(zeroFile.fileName()));
        if (!zeroPrepared.error.isEmpty()) return 63;
        zeroPreview->setPreviewData(std::move(zeroPrepared.data));
        bridge->addToolpathPreview(101, "zero finish", zeroPreview);
        bool found = false;
        for (const auto& value : bridge->previewPanelData("speed").value("optionRows").toList()) {
            const auto row = value.toMap();
            if (row.value("id") != "move.fiberProcess") continue;
            found = row.value("usagePrimary").toString() == QString::fromUtf8("0.00 mm\n0 段");
        }
        if (!found) return 60;
    }
    // Drive the production import handler rather than supplying the model ID
    // manually, then inspect the actual shared Toolpath/G-code QML panel.
    auto importBed = trans::TransDB::create<PrintBedDB>();
    QFile importedFile(dir.filePath("handler-import.gcode"));
    if (!importedFile.open(QIODevice::WriteOnly)) return 70;
    importedFile.write("G90\nM83\nG1 Z0.2 F3000\n;TYPE:Sparse infill\nG1 X10 E1 F600\nG1 X20 E1\n");
    importedFile.close();
    GCodeImportHandler importer;
    QSignalSpy importCompletedSpy(&importer, &GCodeImportHandler::importCompleted);
    QObject::connect(&importer, &IActionHandlerBase::requestBackgroundExecution, &importer, [&] { importer.onSuspend(); });
    QObject::connect(&importer, &IActionHandlerBase::requestResume, &importer, [&] { importer.onResume(); });
    auto context = std::make_shared<ActionContext>();
    context->setActionCode("load_gcode_file");
    context->setParams({{"filePath", importedFile.fileName()}, {"confirm", true}});
    importer.onEnter(context);
    if (!QTest::qWaitFor([&] { return importCompletedSpy.count() == 1; }, 5000) || !importCompletedSpy.at(0).at(1).toBool()) {
        std::cerr << "Import callback count=" << importCompletedSpy.count()
                  << " context=" << context->getError().toStdString()
                  << " error=" << (importCompletedSpy.isEmpty() ? std::string{} : importCompletedSpy.at(0).at(2).toString().toStdString()) << '\n';
        return 71;
    }
    bridge->setPreviewInspectorOpen(true);
    bridge->setPreviewPanelFolded(false);
    QTest::qWait(30);
    if (bridge->currentModelId() < 0 || importCompletedSpy.at(0).at(0).toString() != QString::number(bridge->currentModelId()) ||
        !qobject_cast<QQuickItem*>(panel.get())->isVisible()) return 72;
    if (!click("slicing.preview.typesTab") || !types->isVisible()) return 73;
    if (!click("slicing.preview.gcodeTab") || !code->isVisible() || model->rowCount() != 6 ||
        model->data(model->index(4), GCodeLineModel::TextRole).toString() != QStringLiteral("G1 X10 E1 F600")) return 74;
    importer.onExit();
    // Keep large layer-count coverage independently of the small fixtures.
    // Generate known square paths rather than depending on a Downloads file.
    QFile manyLayers(dir.filePath("212-layers.gcode"));
    if (!manyLayers.open(QIODevice::WriteOnly)) return 81;
    QByteArray manyLayerBytes("; total layer number: 212\nG21\nG90\nM83\n");
    for (int i = 0; i < 212; ++i) {
        const auto z = QByteArray::number(.2 * (i + 1), 'f', 1);
        manyLayerBytes += ";LAYER_CHANGE\n;Z:" + z + "\n;HEIGHT:0.2\n;WIDTH:0.4\n;TYPE:Outer wall\n"
            "G1 X10 Y10 Z" + z + " F3000\nG1 X20 Y10 E.5 F1200\nG1 X20 Y20 E.5\n"
            "G1 X10 Y20 E.5\nG1 X10 Y10 E.5\n";
    }
    if (manyLayers.write(manyLayerBytes) != manyLayerBytes.size()) return 82;
    manyLayers.close();
    // Actual importer, production QML handles and numeric bridge/DB assertions;
    // screenshots are not an oracle for either small or large layer counts.
    const QStringList fixtures{
        QDir(QStringLiteral(PANEL_FIXTURES)).filePath("three_layers_absolute.gcode"),
        QDir(QStringLiteral(PANEL_FIXTURES)).filePath("three_layers_relative.gcode"),
        manyLayers.fileName()};
    for (const auto& fixturePath : fixtures) {
        const int layerCount = fixturePath == manyLayers.fileName() ? 212 : 3;
        QFile source(fixturePath);
        if (!source.open(QIODevice::ReadOnly)) return 75;
        const auto originalBytes = source.readAll();
        importCompletedSpy.clear();
        auto fixtureContext = std::make_shared<ActionContext>();
        fixtureContext->setActionCode("load_gcode_file");
        fixtureContext->setParams({{"filePath", source.fileName()}, {"confirm", true}});
        importer.onEnter(fixtureContext);
        if (!QTest::qWaitFor([&] { return importCompletedSpy.count() == 1; }, 5000) ||
            !importCompletedSpy.at(0).at(1).toBool()) return 76;
        const auto actual = bridge->currentToolpathPreview();
        if (!actual || actual->getLayers().size() != layerCount || actual->getSegments().empty() ||
            bridge->totalLayers() != layerCount || bridge->layerRangeStart() != 0 || bridge->layerRangeEnd() != layerCount - 1 ||
            importCompletedSpy.at(0).at(0).toString() != QString::number(bridge->currentModelId())) return 77;
        for (int i = 0; i < layerCount; ++i)
            if (std::abs(actual->getLayers()[i].printZMm - .2f * (i + 1)) > 1e-5f) return 78;
        QTest::qWait(30);
        const auto dragHandle = [&](const char* name, int deltaY, int expectedStart, int expectedEnd) {
            auto* handle = layerPanel->findChild<QQuickItem*>(QString::fromLatin1(name));
            if (!handle || !handle->isVisible()) return false;
            const auto start = handle->mapToScene(QPointF(handle->width()/2, handle->height()/2)).toPoint();
            QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, start);
            QTest::mouseMove(&window, start + QPoint(0, deltaY));
            QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, start + QPoint(0, deltaY));
            return QTest::qWaitFor([&] {
                return bridge->layerRangeStart() == expectedStart && bridge->layerRangeEnd() == expectedEnd &&
                    actual->getShowLayerRangeStart() == expectedStart && actual->getShowLayerRangeEnd() == expectedEnd;
            }, 1000);
        };
        const auto* lower = "slicing.preview.layerPanel.slider.firstHandle";
        const auto* upper = "slicing.preview.layerPanel.slider.secondHandle";
        if (layerCount == 3) {
            if (!dragHandle(lower, -230, 1, 2) || !dragHandle(upper, 230, 1, 1) ||
                !dragHandle(lower, 500, 0, 1) || !dragHandle(upper, -500, 0, 2)) return 79;
        } else {
            const auto centerY = [&](const char* name) {
                auto* handle = layerPanel->findChild<QQuickItem*>(QString::fromLatin1(name));
                return handle->mapToScene(QPointF(handle->width()/2, handle->height()/2)).y();
            };
            const auto bottom = centerY(lower), top = centerY(upper);
            const auto dragToLayer = [&](const char* name, int layer, int start, int end) {
                const int targetY = qRound(bottom - (bottom - top) * layer / (layerCount - 1));
                return dragHandle(name, targetY - qRound(centerY(name)), start, end);
            };
            if (!dragToLayer(lower, 100, 100, 211) || !dragToLayer(upper, 150, 100, 150) ||
                !dragToLayer(lower, 150, 150, 150) || !dragToLayer(lower, 0, 0, 150) ||
                !dragToLayer(upper, 211, 0, 211)) return 83;
        }
        source.seek(0);
        if (source.readAll() != originalBytes) return 80;
        importer.onExit();
    }
    if (warning) return 54;
    std::cout << "Shared process legend rows, real clicks, all/reset and color-mode controls passed\n";
    std::cout << "G-code inspector tabs, shared Step, bridge close/reopen and folding passed\n";
    return navigationFailures == 0 ? 0 : 25;
}
