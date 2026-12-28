#include <AppInfo.h>
#include <FiberMaskBridge.hpp>
#include <SliceSettingsBridge.hpp>
#include <SlicingPreviewBridge.hpp>
#include <TaskStateNotifier.hpp>
#include <FiberMaskDB.hpp>
#include <AppDBRegistration.hpp>
#include <DBRelationsRegistration.hpp>
#include "IsolatedSettingsFixture.hpp"
#include "TestModelGraphFixture.hpp"
#include <QGuiApplication>
#include <QFile>
#include <QQuickStyle>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQmlExpression>
#include <QTest>
#include <QFont>
#include <QtQml/QQmlExtensionPlugin>
#include <iostream>
#include <memory>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)
namespace {
void require(bool ok, const QString& message) {
    if (!ok)
        throw std::runtime_error(message.toStdString());
}
QObject* named(QObject* root, const char* name) {
    const auto objectName = QString::fromLatin1(name);
    auto* object = root->findChild<QObject*>(objectName);
    const auto findVisual = [&](auto&& find, QQuickItem* item) -> QObject* {
        if (!item)
            return nullptr;
        if (item->objectName() == objectName)
            return item;
        for (auto* child : item->childItems())
            if (auto* found = find(find, child))
                return found;
        return nullptr;
    };
    if (!object)
        object = findVisual(findVisual, qobject_cast<QQuickItem*>(root));
    require(object, QStringLiteral("Missing component: ") + name);
    return object;
}
} // namespace
int main(int argc, char** argv) {
    IsolatedSettingsFixture settingsFixture;
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    settingsFixture.initialize("FiberMaskPanel");
    try {
        settingsFixture.reopen();
        qmlRegisterSingletonType<AppInfo>("GeoPlatform", 1, 0, "AppInfo", &AppInfo::create);
        qmlRegisterSingletonType<SettingsHelper>("GeoPlatform", 1, 0, "SettingsHelper", &SettingsHelper::create);
        qmlRegisterSingletonType<SliceSettingsBridge>("GeoPlatform", 1, 0, "SliceSettingsBridge",
                                                     &SliceSettingsBridge::create);
        qmlRegisterSingletonType<TaskStateNotifier>("GeoPlatform", 1, 0, "TaskStateNotifier",
                                                   &TaskStateNotifier::create);
        qmlRegisterSingletonInstance("GeoPlatform", 1, 0, "SlicingPreviewBridge",
                                     SlicingPreviewBridge::instance());
        qmlRegisterSingletonType<FiberMaskBridge>("GeoPlatform", 1, 0, "FiberMaskBridge",
                                                  &FiberMaskBridge::create);
        qmlRegisterSingletonType(
            QUrl::fromLocalFile(FIBER_QML_ROOT "/global/PrintWorkspaceStyle.qml"), "GeoPlatform", 1,
            0, "PrintWorkspaceStyle");
        QQmlEngine engine;
        engine.addImportPath(FIBER_TEST_IMPORTS);
        bool warnings = false;
        QObject::connect(&engine, &QQmlEngine::warnings, [&](const QList<QQmlError>& errors) {
            warnings = true;
            for (const auto& error : errors)
                std::cerr << error.toString().toStdString() << '\n';
        });
        auto* bridge = FiberMaskBridge::instance();
        QVariantMap state{
            {"active", true},         {"stage", 0},         {"shape", 0}, {"plane", 0},
            {"modelName", "fixture"}, {"name", "test mask"}};
        bridge->project(state);
        QQmlComponent component(
            &engine,
            QUrl::fromLocalFile(FIBER_QML_ROOT "/workspaces/normal/components/FiberMaskPanel.qml"));
        std::unique_ptr<QObject> panel(component.create());
        require(bool(panel), component.errorString());
        QQuickWindow window;
        window.resize(440, 900);
        auto* item = qobject_cast<QQuickItem*>(panel.get());
        require(item, "Panel is not an Item");
        item->setParentItem(window.contentItem());
        window.show();
        QTest::qWait(20);
        auto* confirm = named(panel.get(), "fiberMaskConfirmButton");
        require(!confirm->property("enabled").toBool(), "Empty creation enabled confirmation");

        int requests = 0;
        QString operation;
        QVariantMap values;
        QObject::connect(bridge, &FiberMaskBridge::requested,
                         [&](const QString& op, const QVariantMap& v) {
                             ++requests;
                             operation = op;
                             values = v;
                         });
        QQmlComponent guideComponent(
            &engine, QUrl::fromLocalFile(FIBER_QML_ROOT "/components/FiberMaskCreationGuide.qml"));
        std::unique_ptr<QObject> guide(guideComponent.create());
        require(bool(guide), guideComponent.errorString());
        auto* guideItem = qobject_cast<QQuickItem*>(guide.get());
        require(guideItem, "Creation guide is not an Item");
        guideItem->setParentItem(window.contentItem());
        auto* newButton = named(panel.get(), "fiberMaskNewButton");
        auto* instruction = named(guide.get(), "fiberMaskCreationInstruction");
        require(!guideItem->isVisible() && newButton->property("text").toString() == "New mask" &&
                    QMetaObject::invokeMethod(newButton, "clicked") && operation == "new",
                "New mask action or idle creation guide is incorrect");
        require(newButton->property("visible").toBool() &&
                    !named(panel.get(), "fiberMaskTabs")->property("visible").toBool() &&
                    !named(panel.get(), "fiberMaskEditorScroll")->property("visible").toBool() &&
                    !named(panel.get(), "fiberMaskActions")->property("visible").toBool(),
                "Opening the panel without a mask expanded the lower editor");
        state["creating"] = true;
        bridge->project(state);
        require(guideItem->isVisible() && instruction->property("text").toString() ==
                    "Click the first corner of the rectangle" &&
                    !newButton->property("visible").toBool() &&
                    !named(panel.get(), "fiberMaskParametersTab")->property("visible").toBool() &&
                    QMetaObject::invokeMethod(named(panel.get(), "fiberMaskDraftCancel"), "clicked") &&
                    operation == "cancelNew",
                "Armed creation did not show guidance or the cancellation action");
        auto* cylinder = named(panel.get(), "fiberMaskShape_cylinder");
        auto* box = named(panel.get(), "fiberMaskShape_box");
        require(box->property("highlighted").toBool() && !cylinder->property("highlighted").toBool() &&
                    QMetaObject::invokeMethod(cylinder, "clicked") && operation == "shape" &&
                    values.value("value").toInt() == 1,
                "Draft shape buttons did not default to box or request the cylinder");
        state["shape"] = 1;
        bridge->project(state);
        require(cylinder->property("highlighted").toBool() &&
                    !named(panel.get(), "fiberMaskDraftSave")->property("enabled").toBool() &&
                    instruction->property("text").toString().contains("drag from the center"),
                "Choosing cylinder did not update selection, guidance or save availability");
        state["drawingEnabled"] = true;
        bridge->project(state);
        require(instruction->property("text").toString() == "Drag from the center to set the diameter",
                "Holding the cylinder drawing modifier did not update the instruction");
        state["creationDragging"] = true;
        state["stage"] = 1;
        bridge->project(state);
        require(!box->property("visible").toBool() &&
                    instruction->property("text").toString() == "Release to set the cylinder height",
                "Dragging did not update the cylinder instruction");
        state["drawingEnabled"] = false;
        bridge->project(state);
        require(instruction->property("text").toString().contains("continue, or release"),
                "Releasing the modifier during drawing did not show the paused instruction");
        state["shape"] = 0;
        state.remove("creationDragging");
        bridge->project(state);
        auto* draftHeight = named(panel.get(), "fiberMaskDraft_height");
        auto* draftSave = named(panel.get(), "fiberMaskDraftSave");
        require(box->property("visible").toBool() && !cylinder->property("enabled").toBool() &&
                    !draftHeight->property("enabled").toBool() && !draftSave->property("visible").toBool() &&
                    instruction->property("text").toString() == "Click the opposite corner of the rectangle",
                "Rectangle footprint did not keep the draft controls and guide in step");
        state["stage"] = 2;
        bridge->project(state);
        require(draftHeight->property("enabled").toBool() && !draftSave->property("visible").toBool() &&
                    instruction->property("text").toString() == "Click to set the height, or enter a height",
                "Rectangle depth did not expose the height input");
        state["stage"] = 3;
        state["canConfirm"] = true;
        bridge->project(state);
        require(draftSave->property("visible").toBool() && draftSave->property("enabled").toBool() &&
                    instruction->property("text").toString() == "Review the dimensions and save the mask",
                "Rectangle review did not expose the explicit save action");
        state["canConfirm"] = false;
        state.remove("creating");
        state.remove("creationDragging");
        state.remove("drawingEnabled");
        state["stage"] = 0;
        bridge->project(state);
        bridge->creationCompleted();
        require(!guideItem->isVisible() &&
                    named(panel.get(), "fiberMaskTabs")->property("currentIndex").toInt() == 0,
                "Creation completion left the guide open or did not return to geometry");
        requests = 0;
        state["stage"] = 1;
        state["width"] = 3;
        state["length"] = 4;
        state["height"] = 2;
        state["depth"] = -2;
        bridge->project(state);
        QTest::qWait(10);
        require(requests == 0, "Projecting handler state generated user edits");
        require(named(panel.get(), "fiberMask_width")->property("text").toString().toDouble() == 3 &&
                    named(panel.get(), "fiberMask_length")->property("text").toString().toDouble() == 4 &&
                    named(panel.get(), "fiberMask_height")->property("text").toString().toDouble() == 2,
                "Numeric text did not follow the full-height drawn dimensions");
        // NumberBox assigns value when the user edits. Later handler projections must still work.
        named(panel.get(), "fiberMask_width")->setProperty("value", 8.5);
        state["width"] = 6.25;
        bridge->project(state);
        QTest::qWait(10);
        require(named(panel.get(), "fiberMask_width")->property("value").toDouble() == 6.25 &&
                    named(panel.get(), "fiberMask_width")->property("text").toString().toDouble() == 6.25,
                "A numeric edit disconnected the handler state projection");
        require(requests == 0, "Synchronizing numeric text generated user edits");
        require(!named(panel.get(), "fiberMask_height")->property("enabled").toBool() &&
                    !named(panel.get(), "fiberMask_z")->property("enabled").toBool() &&
                    !named(panel.get(), "fiberMaskDepthBox")->property("visible").toBool(),
                "Box footprint drawing enabled height, Z or the cylinder depth step");
        state["stage"] = 3;
        state["canConfirm"] = false;
        state["error"] = "Invalid mask dimensions";
        bridge->project(state);
        QTest::qWait(10);
        require(!confirm->property("enabled").toBool(), "Invalid geometry enabled confirmation");
        for (const auto* field : {"fiberMask_height", "fiberMask_z", "fiberMask_rx", "fiberMask_ry", "fiberMask_rz"})
            require(named(panel.get(), field)->property("enabled").toBool(),
                    QString("Saved Box field remains disabled: %1").arg(field));
        require(
            named(panel.get(), "fiberMaskError")->property("text").toString().contains("dimensions"),
            "Geometry error was not shown");
        state["editing"] = true;
        state["canConfirm"] = true;
        state["error"] = "";
        state["showSection"] = true;
        state["section"] = QVariantMap{{"valid", true},
                                       {"minX", 0},
                                       {"minY", 0},
                                       {"maxX", 10},
                                       {"maxY", 10},
                                       {"model", QVariantList{QVariantList{0, 0, 10, 0, 0, 10}}},
                                       {"covered", QVariantList{QVariantList{0, 0, 2, 0, 0, 2}}}};
        bridge->project(state);
        QTest::qWait(30);
        require(confirm->property("enabled").toBool() && confirm->property("text").toString() == "Save changes",
                "Selected mask has no enabled save action");
        require(QMetaObject::invokeMethod(confirm, "clicked"), "Confirm action missing");
        require(operation == "confirm", "Confirm does not request the handler operation");
        require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskDoneButton"), "clicked"),
                "Done action missing");
        require(operation == "finish", "Done invokes cancel instead of saving and finishing");
        GeoPlatform::AppDB::registerModule();
        GeoPlatform::DBRelations::registerModule();
        const auto graph = createTestModelGraph(testModelTriangle(), "list owner");
        auto mask = trans::TransDB::create<FiberMaskDB>();
        mask->setDisplayName("Saved mask");
        require(DocumentManager::instance()->attachOwnedChild(graph.instance->getDBInstanceID(),
                    mask->getDBInstanceID(), FiberMaskDB::kOwnerRelation), "List fixture attachment failed");
        state["modelId"] = QVariant::fromValue<qulonglong>(graph.instance->getDBInstanceID().getValue());
        state["selectedMaskId"] = QVariant::fromValue<qulonglong>(mask->getDBInstanceID().getValue());
        state["name"] = QStringLiteral("Saved mask");
        bridge->project(state);
        QTest::qWait(20);
        const std::string buttonName = "fiberMaskList.model.0.mask.0";
        auto* maskButton = named(panel.get(), buttonName.c_str());
        require(maskButton->property("checked").toBool() && maskButton->property("highlighted").toBool() && maskButton->property("text").toString() == QStringLiteral("1 · Saved mask"),
                "Right-side list did not show and highlight the selected mask");
        auto* maskContent = maskButton->property("contentItem").value<QQuickItem*>();
        require(maskContent, "Mask selection button has no content");
        QStringList rowLabels;
        for (auto* child : maskContent->childItems()) {
            const auto text = child->property("text").toString();
            if (child->isVisible() && !text.isEmpty())
                rowLabels.append(text);
        }
        require(rowLabels == QStringList{QStringLiteral("1 · Saved mask")},
                "Mask row has a redundant state label beside its name");
        auto* foldButton = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskListFoldButton"));
        auto* editorViewport = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskEditorScroll"));
        auto* listPanel = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskListPanel"));
        const auto expandedEditorTop = editorViewport->mapToItem(item, QPointF(0, 0)).y();
        const auto expandedEditorHeight = editorViewport->height();
        const auto beforeFold = requests;
        require(!foldButton->property("folded").toBool() && listPanel->isVisible(),
                "Mask list did not default to expanded");
        const auto clickFold = [&] {
            const auto center = foldButton->mapToScene(QPointF(foldButton->width() / 2, foldButton->height() / 2));
            QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
            QTest::qWait(30);
            window.grabWindow();
        };
        clickFold();
        require(foldButton->property("folded").toBool() && !listPanel->isVisible() &&
                    !named(panel.get(), "fiberMaskOrderHint")->property("visible").toBool() &&
                    !named(panel.get(), "fiberMaskListActions")->property("visible").toBool(),
                "Collapsing did not hide mask rows, order hint, and list operations");
        require(named(panel.get(), "fiberMaskNewButton")->property("visible").toBool() &&
                    named(panel.get(), "fiberMaskDoneButton")->property("visible").toBool() &&
                    editorViewport->mapToItem(item, QPointF(0, 0)).y() < expandedEditorTop &&
                    editorViewport->height() > expandedEditorHeight,
                "Collapsing did not preserve header actions and free editor space");
        require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskParametersTab"), "clicked") &&
                    foldButton->property("folded").toBool() && !listPanel->isVisible() &&
                    QMetaObject::invokeMethod(named(panel.get(), "fiberMaskGeometryTab"), "clicked") &&
                    foldButton->property("folded").toBool(),
                "Changing editor tabs lost the mask-list fold state");
        clickFold();
        require(!foldButton->property("folded").toBool() && listPanel->isVisible() &&
                    maskButton->property("checked").toBool() && maskButton->property("highlighted").toBool() &&
                    named(panel.get(), "fiberMaskListActions")->property("visible").toBool() &&
                    requests == beforeFold,
                "Reopening did not restore selection and operations without a business edit");
        require(QMetaObject::invokeMethod(maskButton, "clicked"), "List mask click missing");
        require(operation == "select" && values.value("id").toULongLong() == mask->getDBInstanceID().getValue(),
                "List click did not select the corresponding mask");
        state["selectedMaskId"] = 0;
        state["editing"] = false;
        bridge->project(state);
        QTest::qWait(10);
        require(!maskButton->property("checked").toBool() &&
                    !named(panel.get(), "fiberMaskTabs")->property("visible").toBool() &&
                    !named(panel.get(), "fiberMaskListActions")->property("visible").toBool(),
                "The mask list retained selection or editing controls after deselection");
        const auto visibilityName = buttonName + ".visible";
        const auto clickVisibility = [&] {
            auto* button = qobject_cast<QQuickItem*>(named(panel.get(), visibilityName.c_str()));
            const auto center = button->mapToScene(QPointF(button->width() / 2, button->height() / 2));
            QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
            QTest::qWait(20);
        };
        clickVisibility();
        require(!mask->getVisible() && !named(panel.get(), visibilityName.c_str())->property("checked").toBool() &&
                    operation == "refresh" && bridge->state().value("selectedMaskId").toULongLong() == 0,
                "Eye button did not hide the mask independently of its selection");
        clickVisibility();
        require(mask->getVisible() && named(panel.get(), visibilityName.c_str())->property("checked").toBool() &&
                    operation == "refresh" && bridge->state().value("selectedMaskId").toULongLong() == 0,
                "Eye button did not restore mask visibility independently of its selection");
        const auto parameterRow = [](const QString& key, const QString& title,
                                     const QString& type, const QString& control,
                                     const QVariant& value) -> QVariantMap {
            return {{"tab", "process"}, {"page", "continuous-fiber"}, {"pageTitle", "Continuous Fiber"},
                    {"section", "reinforcement"}, {"sectionTitle", "Reinforcement"},
                    {"mode", "basic"}, {"key", key}, {"label", title}, {"type", type},
                    {"control", control}, {"value", value}, {"visible", true}, {"enabled", true}};
        };
        auto parameter = parameterRow("reinforced_infill_pattern", "Continuous fiber infill pattern",
                                      "enum", "combo", "rectilinear");
        parameter["options"] = QVariantList{
            QVariantMap{{"value", "rectilinear"}, {"label", "Rectilinear"}},
            QVariantMap{{"value", "concentric"}, {"label", "Concentric"}}};
        state["editing"] = true;
        state["selectedMaskId"] = QVariant::fromValue<qulonglong>(mask->getDBInstanceID().getValue());
        state["enabled"] = true;
        bridge->project(state, {parameter});
        require(named(panel.get(), "fiberMaskTabs")->property("visible").toBool() &&
                    named(panel.get(), "fiberMaskActions")->property("visible").toBool(),
                "Selecting a mask did not expand the editor");
        require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskParametersTab"), "clicked"),
                "Parameter tab cannot be opened");
        QTest::qWait(20);
        auto* tabs = named(panel.get(), "fiberMaskTabs");
        require(tabs->property("currentIndex").toInt() == 1 &&
                    named(panel.get(), "fiberMaskParametersTab")->property("checked").toBool() &&
                    !named(panel.get(), "fiberMaskGeometryTab")->property("checked").toBool(),
                "Tab bar did not select the parameter page exclusively");
        auto* choices = named(panel.get(), "fiberMask.parameters.editor.reinforced_infill_pattern");
        require(choices->property("count").toInt() == 2 && choices->property("enabled").toBool() &&
                    choices->property("currentIndex").toInt() == 0,
                "A mask parameter requires an override checkbox before editing");
        require(!panel->findChild<QObject*>("fiberMaskOverride_reinforced_infill_pattern"),
                "Redundant override checkbox remains in the panel");
        choices->setProperty("currentIndex", 1);
        require(QMetaObject::invokeMethod(choices, "activated", Q_ARG(int, 1)), "Pattern choice cannot be selected");
        require(operation == "parameter" && values.value("value").toString() == "concentric",
                "Pattern choice did not send the selected serialized value");
        parameter["overridden"] = true;
        bridge->project(state, {parameter});
        QTest::qWait(10);
        auto* inherit = named(panel.get(), "fiberMask.parameters.inheritance.reinforced_infill_pattern");
        require(inherit->property("visible").toBool() && QMetaObject::invokeMethod(inherit, "clicked"),
                "An explicitly edited parameter has no restore-inheritance action");
        require(operation == "parameter" && values.value("inherit").toBool() &&
                    values.value("key").toString() == "reinforced_infill_pattern",
                "Restoring inheritance did not send a parameter reset");
        parameter["visible"] = false;
        bridge->project(state, {parameter});
        QTest::qWait(10);
        require(!panel->findChild<QObject*>("fiberMask.parameters.editor.reinforced_infill_pattern"),
                "Panel ignored the SDK parameter visibility");
        auto invalidParameter = parameterRow("fiber_width", "Fiber width", "float", "number", "0");
        invalidParameter["unit"] = "mm";
        invalidParameter["decimals"] = 3;
        invalidParameter["error"] = "Fiber width must be positive";
        bridge->project(state, {invalidParameter});
        QTest::qWait(10);
        require(named(panel.get(), "fiberMask.parameters.editor.fiber_width")->property("text").toString() == "0" &&
                    named(panel.get(), "fiberMask.parameters.error.fiber_width")->property("visible").toBool(),
                "Panel hid the rejected input or its field error");
        auto* textInput = named(panel.get(), "fiberMask.parameters.editor.fiber_width");
        const auto beforeInput = requests;
        require(QMetaObject::invokeMethod(textInput, "editingFinished"), "Text field finish signal missing");
        require(requests == beforeInput, "Finishing an unedited field created an override");
        require(QMetaObject::invokeMethod(textInput, "textEdited") &&
                    QMetaObject::invokeMethod(textInput, "editingFinished"),
                "Text field edit signals missing");
        require(requests == beforeInput + 1 && operation == "parameter" &&
                    values.value("key").toString() == "fiber_width" && values.value("value").toString() == "0",
                "An explicit same-value text edit did not reach the SDK");

        // Actual keyboard input must survive SDK projections without replacing the editor.
        const auto typeText = [&](const QString& text) {
            for (const QChar character : text)
                QTest::keyClick(&window, static_cast<Qt::Key>(character.unicode()));
        };
        auto* textItem = qobject_cast<QQuickItem*>(textInput);
        textItem->forceActiveFocus();
        QTest::keyClick(&window, Qt::Key_A, Qt::ControlModifier);
        typeText("0.72");
        invalidParameter["value"] = "0.6";
        bridge->project(state, {invalidParameter});
        QTest::qWait(10);
        require(named(panel.get(), "fiberMask.parameters.editor.fiber_width") == textInput &&
                    textInput->property("activeFocus").toBool() &&
                    textInput->property("text").toString() == "0.72",
                "Refreshing parameters replaced the focused editor or discarded its draft");
        const auto beforeFlush = requests;
        bridge->flushInputs();
        require(requests == beforeFlush + 1 && operation == "parameter" &&
                    values.value("value") == "0.72",
                "Saving while the parameter still has focus missed the pending input");
        auto* geometryTab = named(panel.get(), "fiberMaskGeometryTab");
        require(QMetaObject::invokeMethod(geometryTab, "clicked"), "Geometry tab click missing");
        state["showSection"] = false;
        bridge->project(state, {invalidParameter});
        QTest::qWait(10);
        auto* widthInput = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMask_width"));
        widthInput->forceActiveFocus();
        QTest::keyClick(&window, Qt::Key_A, Qt::ControlModifier);
        typeText("7.125");
        const auto beforeBlur = requests;
        item->forceActiveFocus();
        QTest::qWait(10);
        require(!widthInput->hasActiveFocus() && requests == beforeBlur + 1 &&
                    operation == "dimensions" && values.value("width").toDouble() == 7.125,
                "A typed numeric value was not committed after losing focus");
        state["width"] = 7.125;
        bridge->project(state, {invalidParameter});
        widthInput->forceActiveFocus();
        QTest::keyClick(&window, Qt::Key_A, Qt::ControlModifier);
        typeText("8.25");
        const auto beforeNumberFlush = requests;
        bridge->flushInputs();
        require(requests == beforeNumberFlush + 1 && operation == "dimensions" &&
                    values.value("width").toDouble() == 8.25,
                "Saving while the numeric editor has focus missed the pending value");
        item->forceActiveFocus();
        for (const auto* key : {"height", "z"}) {
            auto* input = qobject_cast<QQuickItem*>(named(panel.get(), qPrintable(QString("fiberMask_%1").arg(key))));
            input->forceActiveFocus();
            QTest::keyClick(&window, Qt::Key_A, Qt::ControlModifier);
            typeText("1.25");
            const auto beforeGeometryBlur = requests;
            item->forceActiveFocus();
            QTest::qWait(10);
            require(requests == beforeGeometryBlur + 1 &&
                        operation == (QString(key) == "height" ? "dimensions" : "position") &&
                        values.value(key).toDouble() == 1.25,
                    QString("Typed Box %1 was not submitted after losing focus").arg(key));
            state[key] = 1.25;
            bridge->project(state, {invalidParameter});
        }
        invalidParameter["value"] = "0";
        state["width"] = 8.25;
        state["showSection"] = true;
        bridge->project(state, {invalidParameter});
        const auto checkBounds = [&](auto&& visit, QQuickItem* parent) -> void {
            for (auto* child : parent->childItems()) {
                if (!child->isVisible()) continue;
                const auto name = child->objectName();
                if (name.startsWith("fiberMask") && child != item) {
                    const auto origin = child->mapToItem(item, QPointF(0, 0));
                    require(origin.x() >= -1 && origin.x() + child->width() <= item->width() + 1,
                            QString("Control exceeds panel width: %1, x=%2, width=%3, panel=%4")
                                .arg(name).arg(origin.x()).arg(child->width()).arg(item->width()));
                }
                visit(visit, child);
            }
        };
        const auto checkPanel = [&] {
            QTest::qWait(30);
            // Finish the actual scene's polish before reading layout geometry.
            // Hidden section content may be shown in the same turn as a resize.
            window.grabWindow();
            checkBounds(checkBounds, item);
            auto* actions = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskActions"));
            const auto origin = actions->mapToItem(item, QPointF(0, 0));
            require(origin.y() >= 0 && origin.y() + actions->height() <= item->height(),
                    "Action buttons overflow a short panel");
            auto* sectionToggle = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskSectionToggle"));
            const auto toggleOrigin = sectionToggle->mapToItem(item, QPointF(0, 0));
            const bool inlineSection = item->property("sectionInFooter").toBool();
            if (inlineSection) {
                auto* cancel = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskCancelButton"));
                const auto cancelOrigin = cancel->mapToItem(item, QPointF(0, 0));
                require(toggleOrigin.y() >= origin.y() &&
                            toggleOrigin.y() + sectionToggle->height() <= origin.y() + actions->height() &&
                            toggleOrigin.x() + sectionToggle->width() <= cancelOrigin.x(),
                        QString("Geometry section toggle does not fit to the left of the action buttons: panel=%1x%2, toggle=(%3,%4,%5,%6), actions=(%7,%8,%9,%10), cancel x=%11")
                            .arg(item->width()).arg(item->height())
                            .arg(toggleOrigin.x()).arg(toggleOrigin.y()).arg(sectionToggle->width()).arg(sectionToggle->height())
                            .arg(origin.x()).arg(origin.y()).arg(actions->width()).arg(actions->height())
                            .arg(cancelOrigin.x()));
            } else {
                require(toggleOrigin.y() >= 0 &&
                            toggleOrigin.y() + sectionToggle->height() <= origin.y(),
                        "Parameter section toggle is clipped or covered by the action buttons");
            }
            auto* scroll = named(panel.get(), "fiberMaskEditorScroll");
            if (!scroll->property("visible").toBool()) {
                require(named(panel.get(), "fiberMaskParameterPanel")->property("height").toDouble() > 0,
                        "The shared parameter viewport collapsed");
                return;
            }
            require(scroll->property("height").toDouble() > 0 &&
                        scroll->property("contentWidth").toDouble() <= scroll->property("availableWidth").toDouble() + 1,
                    "Editor viewport collapsed or requires horizontal scrolling");
            auto* scrollItem = qobject_cast<QQuickItem*>(scroll);
            const auto scrollOrigin = scrollItem->mapToItem(item, QPointF(0, 0));
            require(scrollOrigin.y() + scrollItem->height() <= (inlineSection ? origin.y() : toggleOrigin.y()),
                    "Section toggle overlaps the scrolling editor");
        };
        invalidParameter["label"] = "纤维轮廓转角稳定长度 / Continuous fiber contour corner stabilization length";
        auto booleanParameter = parameterRow("generate_reinforced_perimeters",
            "生成纤维轮廓 / Generate continuous fiber reinforced perimeters", "bool", "switch", true);
        parameter["visible"] = true;
        parameter["options"] = QVariantList{
            QVariantMap{{"value", "rectilinear"}, {"label", "Rectilinear with a very long translated option name"}},
            QVariantMap{{"value", "concentric"}, {"label", "Concentric"}}};
        bridge->project(state, {booleanParameter, parameter, invalidParameter});
        require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskParametersTab"), "clicked"),
                "Parameter tab cannot be reopened after geometry editing");
        QTest::qWait(20);
        auto* booleanControl = named(panel.get(), "fiberMask.parameters.editor.generate_reinforced_perimeters");
        auto* booleanLabel = named(panel.get(), "fiberMask.parameters.editor.generate_reinforced_perimeters.label");
        require(booleanControl->property("text").toString().isEmpty() &&
                    booleanLabel->property("text").toString() == booleanParameter.value("label").toString(),
                "Boolean setting does not show its schema label exactly once in the parameter row");
        booleanControl->setProperty("checked", false);
        require(QMetaObject::invokeMethod(booleanControl, "toggled"), "Boolean parameter cannot be edited");
        require(operation == "parameter" && !values.value("value").toBool() && !values.value("inherit").toBool(),
                "Editing a boolean parameter still requests override selection");
        mask->setDisplayName("A saved fiber mask with a name much longer than the panel width");
        bridge->refreshModelGroups();
        state["modelName"] = "A source model with a long name and independent fiber masks";
        bridge->project(state, {booleanParameter, parameter, invalidParameter});
        for (const auto size : {QSize(430, 720), QSize(330, 480), QSize(280, 260)}) {
            window.resize(size);
            checkPanel();
            window.grabWindow().save(QString("/tmp/fiber-mask-panel-%1.png").arg(size.width()));
            require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskGeometryTab"), "clicked"),
                    "Geometry tab cannot be opened");
            checkPanel();
            require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskParametersTab"), "clicked"),
                    "Parameter tab cannot be reopened");
        }
        // Larger fonts must not force the editor wider than its containing panel.
        QList<QPair<QQuickItem*, QFont>> fonts;
        const auto collectFonts = [&](auto&& visit, QQuickItem* parent) -> void {
            for (auto* child : parent->childItems()) {
                const auto font = child->property("font");
                if (font.canConvert<QFont>()) fonts.append({child, font.value<QFont>()});
                visit(visit, child);
            }
        };
        collectFonts(collectFonts, item);
        for (const auto& entry : fonts) {
            auto font = entry.second;
            if (font.pixelSize() > 0) font.setPixelSize(qRound(font.pixelSize() * 1.3));
            else font.setPointSizeF(font.pointSizeF() * 1.3);
            entry.first->setProperty("font", font);
        }
        window.resize(330, 480);
        checkPanel();
        window.grabWindow().save("/tmp/fiber-mask-panel-large-font.png");

        // A complete parameter list must not push the section toggle underneath
        // the fixed actions. Exercise a real pointer click in the shortest panel.
        QVariantList allParameters;
        for (int index = 0; index < 39; ++index) {
            auto field = invalidParameter;
            field["key"] = QString("field_%1").arg(index);
            field["error"] = "";
            allParameters.append(field);
        }
        state["showSection"] = false;
        bridge->project(state, allParameters);
        window.resize(280, 260);
        checkPanel();
        auto* sectionToggle = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskSectionToggle"));
        const auto toggleCenter = sectionToggle->mapToScene(
            QPointF(sectionToggle->width() / 2, sectionToggle->height() / 2)).toPoint();
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, toggleCenter);
        require(operation == "section" && values.value("show").toBool(),
                "Section toggle cannot be clicked below the full parameter list");
        state["showSection"] = true;
        bridge->project(state, allParameters);
        checkPanel();
        auto* scroll = named(panel.get(), "fiberMaskEditorScroll");
        auto* flickable = scroll->property("contentItem").value<QObject*>();
        require(flickable, "Editor has no scrolling content");
        const double bottom = qMax(0.0, flickable->property("contentHeight").toDouble() -
                                            flickable->property("height").toDouble());
        flickable->setProperty("contentY", bottom);
        QTest::qWait(30);
        auto* canvas = qobject_cast<QQuickItem*>(named(panel.get(), "fiberMaskSectionCanvas"));
        const auto canvasBottom = canvas->mapToItem(item, QPointF(0, canvas->height()));
        auto* scrollItem = qobject_cast<QQuickItem*>(scroll);
        const auto viewportBottom = scrollItem->mapToItem(item, QPointF(0, scrollItem->height()));
        require(canvasBottom.y() <= viewportBottom.y() + 1,
                QString("Section preview cannot be reached: canvasBottom=%1 viewportBottom=%2 contentHeight=%3 contentY=%4 target=%5")
                    .arg(canvasBottom.y()).arg(viewportBottom.y())
                    .arg(flickable->property("contentHeight").toDouble())
                    .arg(flickable->property("contentY").toDouble()).arg(bottom));
        window.grabWindow().save("/tmp/fiber-mask-panel-section-bottom.png");
        require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskGeometryTab"), "clicked") &&
                    tabs->property("currentIndex").toInt() == 0 &&
                    named(panel.get(), "fiberMaskGeometryTab")->property("checked").toBool(),
                "Tab bar cannot return to the geometry page");
        require(QMetaObject::invokeMethod(named(panel.get(), "fiberMaskParametersTab"), "clicked"),
                "Parameter tab cannot be reopened");
        QTest::qWait(20);
        require(named(panel.get(), "fiberMask.parameters.editor.field_0")->property("text").toString().toDouble() == 0,
                "Tab switching discarded the parameter value");
        QMetaObject::invokeMethod(named(panel.get(), "fiberMaskGeometryTab"), "clicked");
        state["active"] = false;
        bridge->project(state);
        QTest::qWait(10);
        require(!item->isVisible(), "Integrated mask panel remained visible after handler exit");
        state["active"] = true;
        bridge->project(state);
        QTest::qWait(10);
        require(item->isVisible(), "Integrated mask panel did not appear on handler reentry");

        // Load the actual sidebar declaration, including its viewport insets.
        // A detached panel cannot detect occlusion by the host's command bar.
        QFile centralSource(QStringLiteral(FIBER_QML_ROOT "/workspaces/normal/centralPart.qml"));
        require(centralSource.open(QIODevice::ReadOnly), "Cannot read production workspace layout");
        const auto centralQml = centralSource.readAll().replace("\r\n", "\n");
        const int sidebarStart = centralQml.indexOf("    PanelSurface {\n        id: fiberMaskSidebar");
        const int sidebarEnd = centralQml.indexOf("\n    Connections {", sidebarStart);
        require(sidebarStart >= 0 && sidebarEnd > sidebarStart, "Cannot find production mask sidebar");
        QQmlComponent hostComponent(&engine);
        hostComponent.setData(QByteArray(R"(
import QtQuick
import SmoothUI
import SmoothUI.Controls
import GeoPlatform 1.0
import "../../../components"
Item {
    id: centralFragment
    anchors.fill: parent
    property bool renderActive: true
    Item {
        id: rightPrintToolbar
        width: PrintWorkspaceStyle.toolbarWidth
        x: parent.width - width - PrintWorkspaceStyle.space16
    }
)") + centralQml.mid(sidebarStart, sidebarEnd - sidebarStart) + QByteArray(R"(
    Rectangle {
        objectName: "hostCommandBar"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.bottomMargin: PrintWorkspaceStyle.space16
        height: PrintWorkspaceStyle.globalCommandBarHeight
        color: "white"
        z: 1000
        MouseArea { anchors.fill: parent }
    }
}
)"), QUrl::fromLocalFile(FIBER_QML_ROOT "/workspaces/normal/components/MaskSidebarHostCheck.qml"));
        std::unique_ptr<QObject> host(hostComponent.create());
        require(bool(host), hostComponent.errorString());
        item->setParentItem(nullptr);
        auto* hostItem = qobject_cast<QQuickItem*>(host.get());
        hostItem->setParentItem(window.contentItem());
        for (const auto size : {QSize(1382, 894), QSize(800, 600), QSize(640, 480)}) {
            window.resize(size);
            QTest::qWait(40);
            auto* sidebar = qobject_cast<QQuickItem*>(named(host.get(), "fiberMaskSidebar"));
            auto* bar = qobject_cast<QQuickItem*>(named(host.get(), "hostCommandBar"));
            if (size.width() == 1382) {
                const auto geometryHeight = sidebar->height();
                state["showSection"] = false;
                bridge->project(state, allParameters);
                auto* parameterTab = qobject_cast<QQuickItem*>(named(host.get(), "fiberMaskParametersTab"));
                const auto tabCenter = parameterTab->mapToScene(
                    QPointF(parameterTab->width() / 2, parameterTab->height() / 2));
                QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, tabCenter.toPoint());
                QTest::qWait(10);
                require(named(host.get(), "fiberMaskTabs")->property("currentIndex").toInt() == 1,
                        "Host pointer click did not open the fiber parameter tab");
                require(sidebar->height() > geometryHeight &&
                            named(host.get(), "fiberMask.parameters.parameters")->property("height").toDouble() >= 140,
                        "The parameter tab did not grow to show several parameter rows");
            }
            const auto sidebarBottom = sidebar->mapToScene(QPointF(0, sidebar->height()));
            const auto barTop = bar->mapToScene(QPointF(0, 0));
            require(sidebarBottom.y() < barTop.y() &&
                        qAbs(sidebar->height() - sidebar->property("availableHeight").toDouble()) < 1,
                    "The parameter sidebar did not fill the space above the command bar");
            auto* toggle = qobject_cast<QQuickItem*>(named(host.get(), "fiberMaskSectionToggle"));
            const auto center = toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2));
            state["showSection"] = false;
            bridge->project(state, allParameters);
            QTest::qWait(10);
            operation.clear();
            QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
            window.grabWindow().save(QString("/tmp/fiber-mask-sidebar-host-%1.png").arg(size.width()));
            require(operation == "section" && values.value("show").toBool(),
                    QString("Host section click failed: size=%1x%2, center=%3,%4, operation=%5, show=%6")
                        .arg(size.width()).arg(size.height()).arg(center.x()).arg(center.y())
                        .arg(operation).arg(values.value("show").toString()));
            // The real handler publishes the accepted toggle state. This fixture
            // records requests, so publish it before exercising another size.
            state["showSection"] = values.value("show");
            bridge->project(state, allParameters);
        }
        require(!warnings, "Production panel or mask list emitted QML warnings");
        std::cout << "Production mask panel: full-height creation, edit constraints, validation, section drawing and "
                     "confirmation passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
