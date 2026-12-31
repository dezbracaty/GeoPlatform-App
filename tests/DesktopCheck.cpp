#include "SynchronousReadback.hpp"
#include <iostream>
#include <AppDBTypes.hpp>
#include <string_view>

#ifdef DESKTOP_UI
#include "IsolatedSettingsFixture.hpp"
#include <QDir>
#include <QGuiApplication>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QJSValue>
#include <QPointer>
#include <QQuickItem>
#include <QtQml/QQmlExtensionPlugin>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <iostream>
#include <stdexcept>
#include <ActionContext.hpp>
#include <ActionHandlerRegistry.hpp>
#include <ActionManager.hpp>
#include "TestModelGraphFixture.hpp"
#include <DBRelationsRegistration.hpp>
#include <DocumentManager.hpp>
#include <LightDB.hpp>
#include <InteractionRegistration.hpp>
#include <SceneHandler.hpp>
#include <TempDBScope.hpp>
#include <ThemeDB.hpp>
#include <TransDBSerialization.hpp>
#include <QCoreApplication>
#include <QScopeGuard>
#include <QStandardPaths>
#include <atomic>
#include <thread>
#include <NotificationManager.h>
#include <BaseUIRegistration.hpp>
#include <QThread>
#include <cstdlib>
#include <vector>
#ifdef Q_OS_MACOS
#include <CoreFoundation/CoreFoundation.h>
#endif
#endif

#ifdef DESKTOP_THEME_SYNC
#include <AppRenderingRegistration.hpp>
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <SkyboxDB.hpp>
#include <StudioBackgroundResource.hpp>
#include <TempDBScope.hpp>
#include <ThemeDB.hpp>
#include "SkyboxDBSync.hpp"
#include "FilamentEnvironmentController.hpp"
#include "FilamentSceneAdapter.hpp"
#include <filament/Engine.h>
#include <filament/IndirectLight.h>
#include <filament/Scene.h>
#include <filament/Skybox.h>
#include <utils/EntityManager.h>
#include <QCoreApplication>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <vtkRenderer.h>
#include <vtkSkybox.h>
#include <vtkTexture.h>
#include <iostream>
#include <stdexcept>
#endif

#ifdef DESKTOP_UI
Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)
#endif

#ifdef DESKTOP_PLATE
#include <AppDBRegistration.hpp>
#include "PrintBedToolbar.hpp"
#include <AppRenderingRegistration.hpp>
#include <CameraDB.hpp>
#include <DBRelationsRegistration.hpp>
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include <RendererBackendCatalog.hpp>
#include <UndoRedoManager.hpp>
#include <QGuiApplication>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <array>
#include <stdexcept>

static void removeUnlockedPlateIcon() { Q_CLEANUP_RESOURCE(plate_toolbar_open); }
static void removeLockedPlateIcon() { Q_CLEANUP_RESOURCE(plate_toolbar_closed); }
#endif

#ifdef DESKTOP_FILAMENT_APP
#include <AppRenderingRegistration.hpp>
#include <Foundation/Log.h>
#include <RenderingBootstrap.hpp>
#include "OffscreenRendererFixture.hpp"
#include "DBRelationsRegistration.hpp"
#include <DocumentManager.hpp>
#include <DocumentManagerReadView.hpp>
#include <ManualSupportOrcaScaffold.hpp>
#include <MaterialDB.hpp>
#include "TestModelGraphFixture.hpp"
#include <ModelSurfaceColorCodec.hpp>
#include <ModelSurfaceColorDB.hpp>
#include <SlicingConfigDB.hpp>
#include <SurfaceColorRenderProjection.hpp>
#include <QGuiApplication>
#include <QOpenGLExtraFunctions>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <QTimer>
#include <cstdio>
#include <vector>
#endif

namespace {

#ifdef DESKTOP_UI
namespace browser {

namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
QVariant evaluate(QObject* scope, const QString& code) {
    QQmlExpression expression(qmlContext(scope), scope, code);
    const auto result = expression.evaluate();
    if (expression.hasError()) throw std::runtime_error(expression.error().toString().toStdString());
    return result;
}
void configure(QObject* dialog, const QVariantMap& options) {
    check(QMetaObject::invokeMethod(dialog, "configure", Q_ARG(QVariant, "openFile"),
                                   Q_ARG(QVariant, options)), "configure failed");
}
void waitFor(QObject* scope, const QString& condition) {
    for (int i = 0; i < 100; ++i) {
        if (evaluate(scope, condition).toBool()) return;
        QTest::qWait(20);
    }
    std::cerr << "Scope state: " << evaluate(scope, "JSON.stringify({folder: typeof currentFolder !== 'undefined' ? currentFolder : '', count: typeof visibleEntries !== 'undefined' ? visibleEntries.count : -1, first: typeof visibleEntries !== 'undefined' && visibleEntries.count ? visibleEntries.get(0, 'fileName') : '', sort: typeof sortField !== 'undefined' ? sortField : -1})").toString().toStdString() << '\n';
    throw std::runtime_error(("Timed out: " + condition).toStdString());
}

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
bool createFolderShortcut(const QString& target, const QString& link) {
#ifdef Q_OS_MACOS
    const auto sourceUrl = QUrl::fromLocalFile(target + '/').toCFURL();
    const auto bookmark = CFURLCreateBookmarkData(kCFAllocatorDefault, sourceUrl,
        kCFURLBookmarkCreationSuitableForBookmarkFile, nullptr, nullptr, nullptr);
    CFRelease(sourceUrl);
    if (!bookmark) return false;
    const auto linkUrl = QUrl::fromLocalFile(link).toCFURL();
    const bool created = CFURLWriteBookmarkDataToFile(bookmark, linkUrl, 0, nullptr);
    CFRelease(linkUrl);
    CFRelease(bookmark);
    return created;
#else
    return QFile::link(target, link);
#endif
}

void checkFolderShortcuts(QObject* dialog, QQuickWindow* window, const QDir& root) {
    check(root.mkdir("shortcuts") && root.mkdir("target folder") && root.mkdir("missing folder"),
          "Shortcut fixture directories failed");
    const QString links = root.filePath("shortcuts");
    const QString target = root.filePath("target folder");
#ifdef Q_OS_MACOS
    const QString shortcutName = "models";
    const QString brokenName = "missing";
#else
    const QString shortcutName = "models.lnk";
    const QString brokenName = "missing.lnk";
#endif
    const QString shortcut = links + '/' + shortcutName;
    const QString broken = links + '/' + brokenName;
    check(createFolderShortcut(target, shortcut), "Folder shortcut fixture failed");
    check(createFolderShortcut(root.filePath("missing folder"), broken) && root.rmdir("missing folder"),
          "Broken folder shortcut fixture failed");
    QFile model(target + "/target.stl");
    check(model.open(QIODevice::WriteOnly), "Target STL fixture failed");
    model.close();

    const auto checkCurrentFolder = [&](const QString& expected) {
        const auto path = dialog->property("currentFolder").toUrl().toLocalFile();
        const QFileInfo folder(path);
        check(folder.isDir() && !folder.isShortcut() && !folder.isAlias() &&
                  QDir(path) == QDir(expected), "Unexpected current folder");
    };

    configure(dialog, {{"currentFolder", QUrl::fromLocalFile(links)},
                       {"nameFilters", QStringList{"STL Files (*.stl)"}}});
    evaluate(dialog, "open()");
    waitFor(dialog, "active && folderModel.status === FolderListModel.Ready && visibleEntries.count > 0");
    const int row = evaluate(dialog, QString(R"((function() {
        for (let row = 0; row < visibleEntries.count; ++row) {
            if (visibleEntries.get(row, 'fileName') === '%1' && visibleEntries.isFolder(row)) return row
        }
        return -1
    })())").arg(shortcutName)).toInt();
    check(row >= 0, "Folder shortcut missing from file list");
    evaluate(dialog, QString("fileList.forceActiveFocus(); fileList.currentIndex = %1").arg(row));
    QTest::keyClick(window, Qt::Key_Return);
    waitFor(dialog, "visibleEntries.count === 1 && visibleEntries.get(0, 'fileName') === 'target.stl'");
    checkCurrentFolder(target);

    auto* address = dialog->findChild<QQuickItem*>("fileBrowserLocation");
    check(address && address->setProperty("text", broken), "Broken shortcut address setup failed");
    address->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_Return);
    waitFor(dialog, "folderShortcutUnavailable && navigationHistory.length === 2");
    checkCurrentFolder(target);
    evaluate(dialog, "goBack()");
    checkCurrentFolder(links);
    evaluate(dialog, "goForward()");
    checkCurrentFolder(target);
    check(!dialog->property("folderShortcutUnavailable").toBool(), "Navigation left the shortcut error visible");
    QTest::keyClick(window, Qt::Key_Escape);
    waitFor(dialog, "!visible");

    configure(dialog, {{"currentFolder", QUrl::fromLocalFile(shortcut)}});
    checkCurrentFolder(target);
}
#endif

void checkLiveThemeInheritance(QQmlEngine& engine) {
    QQmlComponent component(&engine);
    component.setData(R"(
import QtQuick
import SmoothUI.Controls
import SmoothUI.impl
Item {
    id: root
    SmoothUI.dark: Theme.dark
    SmoothUI.primaryColor: Theme.primaryColor
    Item { id: lightParent; SmoothUI.dark: false; SmoothUI.primaryColor: Colors.red }
    Item { id: darkParent; SmoothUI.dark: true; SmoothUI.primaryColor: Colors.blue }
    Component { id: factory; ListTile { text: "Live inheritance" } }
    property Item subject: factory.createObject(lightParent)
    property Item globalSubject: factory.createObject(root)
}
)", QUrl());
    std::unique_ptr<QObject> host(component.create());
    if (!host) throw std::runtime_error(component.errorString().toStdString());
    check(evaluate(host.get(), "!subject.SmoothUI.dark && subject.SmoothUI.primaryColor === Colors.red").toBool(),
          "Initial live theme inheritance failed");
    evaluate(host.get(), "subject.parent = darkParent");
    check(evaluate(host.get(), "subject.SmoothUI.dark && subject.SmoothUI.primaryColor === Colors.blue && subject.SmoothUI.theme.res === Theme.darkResource").toBool(),
          "Live reparent did not inherit the new theme immediately");
    evaluate(host.get(), "darkParent.SmoothUI.dark = false; darkParent.SmoothUI.primaryColor = Colors.green");
    check(evaluate(host.get(), "!subject.SmoothUI.dark && subject.SmoothUI.primaryColor === Colors.green && subject.SmoothUI.theme.res === Theme.lightResource").toBool(),
          "Live parent theme changes stopped propagating");
    evaluate(host.get(), "subject.parent = lightParent");
    check(evaluate(host.get(), "!subject.SmoothUI.dark && subject.SmoothUI.primaryColor === Colors.red").toBool(),
          "Live reparent back lost theme inheritance");
    for (const auto* mode : {"Light", "Dark", "Light"}) {
        evaluate(host.get(), QString("Theme.darkMode = SmoothUI.") + mode);
        check(evaluate(host.get(), "globalSubject.SmoothUI.dark === Theme.dark && globalSubject.SmoothUI.theme.res === Theme.res").toBool(),
              "Manual theme mode changes stopped propagating");
    }
    evaluate(host.get(), "Theme.darkMode = SmoothUI.System");
}

void checkPickerTeardown(const QVariantMap& options, bool clearSingletons) {
    QPointer<QObject> pickerGuard;
    QPointer<QObject> browserGuard;
    int warningCount = 0;
    {
        QQmlEngine engine;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine,
                         [&](const QList<QQmlError>& errors) { warningCount += errors.size(); });
        engine.addImportPath(QStringLiteral(SMOOTHUI_TEST_IMPORTS));
        QQmlComponent component(&engine);
        component.setData("import QtQml\nimport SmoothUI.Controls\nQtObject { property var picker: FilePicker }", QUrl());
        std::unique_ptr<QObject> host(component.create());
        if (!host) throw std::runtime_error(component.errorString().toStdString());
        pickerGuard = evaluate(host.get(), "picker").value<QObject*>();
        check(pickerGuard, "Teardown picker singleton unavailable");
        browserGuard = pickerGuard->property("browserDialog").value<QObject*>();
        check(browserGuard, "Teardown browser unavailable");
        check(QMetaObject::invokeMethod(pickerGuard, "openFile", Q_ARG(QVariant, options)),
              "Teardown picker open failed");
        waitFor(browserGuard, "visible");
        // Populate a popup's delegate model before tearing down its owning singleton.
        QObject* popup = nullptr;
        for (QObject* child : browserGuard->findChildren<QObject*>()) {
            if (child->inherits("QQuickComboBox")) {
                popup = child->property("popup").value<QObject*>();
                break;
            }
        }
        check(popup, "Teardown popup unavailable");
        check(QMetaObject::invokeMethod(popup, "open"), "Teardown popup open failed");
        waitFor(popup, "visible");
        check(QMetaObject::invokeMethod(popup, "close"), "Teardown popup close failed");
        check(QMetaObject::invokeMethod(browserGuard, "rejectSelection"), "Teardown picker reject failed");
        check(!pickerGuard->property("busy").toBool(), "Teardown picker remained busy");
        host.reset();
        if (clearSingletons) {
            engine.clearSingletons();
            check(!pickerGuard && !browserGuard, "clearSingletons retained picker objects");
        }
    }
    check(!pickerGuard && !browserGuard, "Engine destruction retained picker objects");
    check(warningCount == 0, "Picker teardown evaluated invalid QML bindings");
}
}

int run(int argc, char** argv) {
    IsolatedSettingsFixture settingsFixture;
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    settingsFixture.initialize("FileBrowser");
    int exitCode = 0;
    try {
        QTemporaryDir fixtures;
        check(fixtures.isValid(), "Fixture directory failed");
        QDir root(fixtures.path());
        check(root.mkdir("last 目录"), "Unicode fixture directory failed");
        const QString folder = root.filePath("last 目录");
        const QStringList names = {"a.stl", "b.obj", "c.stl"};
        for (int i = 0; i < names.size(); ++i) {
            QFile file(folder + '/' + names[i]);
            check(file.open(QIODevice::WriteOnly), "Fixture file failed");
            file.write(QByteArray((i + 1) * 100, 'x'));
            file.flush();
            check(file.setFileTime(QDateTime::fromSecsSinceEpoch(1700000000 + i * 100),
                                   QFileDevice::FileModificationTime), "Fixture time failed");
        }
        auto* settings = settingsFixture.reopen();
        check(settings->getDisplayMode() == 2, "Unset navigation mode must default to Minimal");
        for (int mode : {0, 4}) {
            settings->saveDisplayMode(mode);
            settingsFixture.reopen();
            check(settings->getDisplayMode() == mode, "Saved navigation mode was not restored");
        }
        QVariantMap saved{{"currentFolder", QUrl::fromLocalFile(folder)},
                          {"sortKey", "size"}, {"sortReversed", true}};
        settings->saveImportFileDialogState(saved);
        // Reopen the settings file, so this checks persisted state, not UI memory.
        settingsFixture.reopen();
        check(settings->getImportFileDialogState() == saved, "Saved dialog state was not restored");

        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(SMOOTHUI_TEST_IMPORTS));
        checkLiveThemeInheritance(engine);
        QQmlComponent component(&engine);
        component.loadFromModule(QStringLiteral("SmoothUI.Controls"), QStringLiteral("FileBrowserDialog"));
        std::unique_ptr<QObject> dialog(component.create());
        if (!dialog) throw std::runtime_error(component.errorString().toStdString());
        auto* window = qobject_cast<QQuickWindow*>(dialog.get());
        check(window, "Dialog is not a window");
        QSignalSpy rejected(dialog.get(), SIGNAL(rejected()));
        check(rejected.isValid(), "Missing rejected signal");
        auto filterOptions = settings->getImportFileDialogState();
        filterOptions.insert("nameFilters", QStringList{"All Files (*)", "OBJ Files (*.obj)"});
        configure(dialog.get(), filterOptions);
        waitFor(dialog.get(), "visibleEntries.count === 3 && visibleEntries.get(0, 'fileName') === 'c.stl'");
        evaluate(dialog.get(), "filterCombo.currentIndex = 1; filterCombo.activated(1)");
        waitFor(dialog.get(), "visibleEntries.count === 1 && visibleEntries.get(0, 'fileName') === 'b.obj'");
        evaluate(dialog.get(), "filterCombo.currentIndex = 0; filterCombo.activated(0)");
        waitFor(dialog.get(), "visibleEntries.count === 3 && visibleEntries.get(0, 'fileName') === 'c.stl'");
        check(evaluate(dialog.get(), "sortCombo.currentText").toString() == "Size", "Sort label was not restored");
        check(evaluate(dialog.get(), "sortReversed").toBool(), "Descending sort was not restored");

        // SmoothUI's delegate assigns currentIndex imperatively when clicked.
        evaluate(dialog.get(), "sortCombo.currentIndex = 1; sortCombo.activated(1)");
        check(evaluate(dialog.get(), "viewState().sortKey").toString() == "modified", "Sort selection failed");
        saved["sortKey"] = "name";
        saved["sortReversed"] = false;
        configure(dialog.get(), saved);
        waitFor(dialog.get(), "visibleEntries.count === 3 && visibleEntries.get(0, 'fileName') === 'a.stl'");
        check(evaluate(dialog.get(), "sortCombo.currentText").toString() == "Name", "Sort control lost its binding after user selection");
        saved["sortKey"] = "modified";
        saved["sortReversed"] = true;
        configure(dialog.get(), saved);
        waitFor(dialog.get(), "visibleEntries.get(0, 'fileName') === 'c.stl'");
        check(evaluate(dialog.get(), "sortCombo.currentText").toString() == "Date Modified", "Date sort label mismatch");

        for (const auto& focus : {"fileList", "addressBox", "searchBox", "sortCombo", "filterCombo"}) {
            configure(dialog.get(), saved);
            evaluate(dialog.get(), "open()");
            waitFor(dialog.get(), "active");
            // open() schedules its list focus; let that finish before focusing a control.
            QTest::qWait(30);
            evaluate(dialog.get(), QString(focus) + ".forceActiveFocus()");
            if (QString(focus) == "searchBox") evaluate(dialog.get(), "searchBox.text = 'search'");
            const int before = rejected.count();
            QTest::keyClick(window, Qt::Key_Escape);
            waitFor(dialog.get(), "!visible");
            check(rejected.count() == before + 1, "Escape did not reject exactly once");
        }

        configure(dialog.get(), saved);
        evaluate(dialog.get(), "open()");
        waitFor(dialog.get(), "active");
        QTest::qWait(30);
        evaluate(dialog.get(), "sortCombo.forceActiveFocus(); sortCombo.popup.open()");
        waitFor(dialog.get(), "sortCombo.popup.visible");
        const int beforePopup = rejected.count();
        QTest::keyClick(window, Qt::Key_Escape);
        waitFor(dialog.get(), "!sortCombo.popup.visible");
        check(window->isVisible() && rejected.count() == beforePopup, "First Escape closed the dialog behind its popup");
        QTest::keyClick(window, Qt::Key_Escape);
        waitFor(dialog.get(), "!visible");
        check(rejected.count() == beforePopup + 1, "Second Escape did not close dialog");

        // Exercise the real singleton's cancellation path and state handoff.
        QQmlComponent pickerComponent(&engine);
        pickerComponent.setData("import QtQml\nimport SmoothUI.Controls\nQtObject { property var picker: FilePicker }", QUrl());
        std::unique_ptr<QObject> host(pickerComponent.create());
        if (!host) throw std::runtime_error(pickerComponent.errorString().toStdString());
        QObject* picker = evaluate(host.get(), "picker").value<QObject*>();
        check(picker, "Picker singleton unavailable");
        QSignalSpy stateChanged(picker, SIGNAL(viewStateChanged(int,QVariant)));
        QSignalSpy pickerRejected(picker, SIGNAL(rejected(int)));
        check(stateChanged.isValid() && pickerRejected.isValid(), "Picker signals unavailable");
        QVariant requestId;
        check(QMetaObject::invokeMethod(picker, "openFile", Q_RETURN_ARG(QVariant, requestId),
                                       Q_ARG(QVariant, saved)), "Picker open failed");
        waitFor(host.get(), "picker.browserDialog.visible");
        evaluate(host.get(), "picker.browserDialog.rejectSelection()");
        check(stateChanged.count() == 1 && pickerRejected.count() == 1, "Cancel did not hand off state exactly once");
        check(stateChanged.at(0).at(0).toInt() == requestId.toInt(), "State returned for wrong request");
        const auto state = qvariant_cast<QJSValue>(stateChanged.at(0).at(1)).toVariant().toMap();
        settings->saveImportFileDialogState(state);
        settingsFixture.reopen();
        check(settings->getImportFileDialogState() == saved, "Cancel state did not survive settings reload");
        check(!picker->property("busy").toBool(), "Cancel left picker busy");

        checkPickerTeardown(saved, true);
        checkPickerTeardown(saved, false);

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        checkFolderShortcuts(dialog.get(), window, root);
#endif

        // A deleted last directory must not strand the next import dialog.
        check(QDir(folder).removeRecursively(), "Fixture cleanup failed");
        check(settings->getImportFileDialogState().value("currentFolder").toUrl() ==
                  QUrl::fromLocalFile(QDir::homePath()), "Missing directory did not fall back to home");
        settings->saveImportFileDialogState({{"currentFolder", QUrl("https://example.invalid")}, {"sortKey", "invalid"}});
        check(settings->getImportFileDialogState().value("sortKey") == saved.value("sortKey"), "Invalid state replaced valid sort preference");
        std::cout << "File browser navigation, escape, sorting, persistence and singleton teardown passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        exitCode = 1;
    }
    return exitCode;
}
} // namespace browser

namespace sceneTheme {
namespace {
class PersistentTool final : public StandardActionHandler {
public:
    ActionState onEnter(std::shared_ptr<ActionContext> context) override {
        activate(context);
        return ActionState::FinishedAndKeepActive;
    }
    bool isPersistent() const override { return true; }
    void onExit() override {
        ++exitCount;
        StandardActionHandler::onExit();
    }
    int exitCount{0};
};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

ActionContext::SPtr setTheme(SceneHandler& handler, const QVariantMap& params) {
    auto context = std::make_shared<ActionContext>();
    context->setActionCode(QStringLiteral("scene.theme.set"));
    context->setParams(params);
    require(handler.onEnter(context) == ActionState::FinishedAndExit, "Theme must finish synchronously");
    handler.onExit();
    return context;
}

void checkTheme() {
    GeoPlatform::DBRelations::registerModule();
    GeoPlatform::Interaction::registerModule();
    auto* document = DocumentManager::instance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    transactions.clearHistory();

    SceneHandler handler;
    auto& registry = ActionHandlerRegistry::instance();
    auto* actions = ActionManager::getInstance();
    const auto cleanupActions = qScopeGuard([&] { actions->cleanupBeforeShutdown(); });
    const auto registeredTheme = registry.getOrCreateHandler("scene.theme.set");
    require(registeredTheme &&
                registeredTheme->getHandlerType() == HandlerType::Background &&
                registry.getOrCreateHandler("scene.init")->getHandlerType() == HandlerType::Exclusive,
            "Theme registration must run in background without changing other scene actions");
    require(setTheme(handler, {{"dark", true}})->getErrorCode() ==
                ActionErrorCode::SystemUnavailable,
            "Theme action must reject a missing application ThemeDB");
    require(document->getDBInstancesByType(AppDBTypes::THEME_DB).empty(),
            "Theme action created a ThemeDB");

    auto light = AutoRegisterDB::create<LightDB>();
    {
        auto userEdit = DocumentManager::instance()->transactionDocument().beginTransaction("first user edit").value();
        light->setIntensity(2.0f);
        userEdit.commit();
    }
    {
        auto userEdit = DocumentManager::instance()->transactionDocument().beginTransaction("second user edit").value();
        light->setIntensity(3.0f);
        userEdit.commit();
    }
    require(transactions.undo(), "Could not prepare user redo history");
    require(transactions.getUndoStackSize() == 1 &&
                transactions.getRedoStackSize() == 1,
            "Invalid user history fixture");

    TempDBScope applicationTheme;
    const auto cleanupTheme = qScopeGuard([&] {
        TransientUpdateGuard transientUpdate;
        applicationTheme.clear();
    });
    std::shared_ptr<ThemeDB> theme;
    DBInstanceID themeId;
    std::size_t themeChanges = 0;
    bool notificationValid = true;
    const auto listenerId = document->addChangeListener(
        [&](const DocumentManager::ChangeNotification& change) {
            if (change.dbType != AppDBTypes::THEME_DB ||
                change.changeType != ChangeType::PROPERTY_CHANGED) return;
            ++themeChanges;
            notificationValid = notificationValid && change.id == themeId &&
                change.propertyName == "EffectiveTheme";
        });
    const auto removeListener = qScopeGuard([&] {
        document->removeChangeListener(listenerId);
    });

    // Run the application creation, update and cleanup patterns under an
    // already-open user transaction, with both history stacks populated.
    {
        auto userTransaction = DocumentManager::instance()->transactionDocument().beginTransaction("theme during a user operation").value();
        {
            TransientUpdateGuard transientUpdate;
            theme = applicationTheme.create<ThemeDB>();
        }
        themeId = theme->getDBInstanceID();
        require(themeId.getValue() < 0 && theme->isTempDB() &&
                    applicationTheme.ids().size() == 1 &&
                    document->getDBInstancesByType(AppDBTypes::THEME_DB).size() == 1 &&
                    document->getDBInstance(themeId) == theme,
                "Application scope must own one registered negative-ID ThemeDB");
        require(!theme->needsVTKSync() &&
                    typeIdToString(theme->getTypeID()) == "THEME_DB",
                "ThemeDB type contract changed");
        require(theme->theme() == ThemeDB::Mode::Light,
                "ThemeDB must start in light mode");
        require(!theme->setTheme(ThemeDB::Mode::Light) && themeChanges == 0,
                "Unchanged theme must not notify");

        const auto lightSnapshot = trans::serializeState(*theme);
        const auto tool = std::make_shared<PersistentTool>();
        require(registry.registerFactory("test.theme.persistent", [tool] { return tool; }) &&
                    actions->triggerAction("test.theme.persistent"),
                "Could not activate persistent editing tool");
        require(actions->triggerAction("scene.theme.set", {{"dark", true}}) &&
                    theme->theme() == ThemeDB::Mode::Dark && themeChanges == 1,
                "Theme update must notify immediately inside a user transaction");
        require(tool->isActive() && tool->exitCount == 0 &&
                    (transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle),
                "Theme action interrupted the active persistent editing tool");
        require(!theme->setTheme(ThemeDB::Mode::Dark) && themeChanges == 1 &&
                    notificationValid,
                "Theme notification identity, field or count is incorrect");
        require(theme->serialize().isEmpty() &&
                    !theme->deserialize({}) &&
                    !theme->deserialize({{"EffectiveTheme", false}}) &&
                    theme->theme() == ThemeDB::Mode::Dark && themeChanges == 1 &&
                    trans::serializeState(*theme) == lightSnapshot,
                "Runtime theme was serialized or restored");

        for (const QVariantMap& invalid : {
                 QVariantMap{}, QVariantMap{{"dark", 1}},
                 QVariantMap{{"dark", QStringLiteral("true")}}}) {
            require(setTheme(handler, invalid)->getErrorCode() ==
                        ActionErrorCode::InvalidParams && themeChanges == 1,
                    "Theme action must require an actual boolean");
        }

        TempDBScope duplicateScope;
        {
            TransientUpdateGuard transientUpdate;
            duplicateScope.create<ThemeDB>();
        }
        require(setTheme(handler, {{"dark", false}})->getErrorCode() ==
                    ActionErrorCode::SystemUnavailable &&
                    theme->theme() == ThemeDB::Mode::Dark && themeChanges == 1,
                "Theme action must reject ambiguous application instances");
        {
            TransientUpdateGuard transientUpdate;
            duplicateScope.clear();
        }
        require((transactions.transactionState() != GeoPlatform::Document::TransactionState::Idle) &&
                    transactions.getUndoStackSize() == 1 &&
                    transactions.getRedoStackSize() == 1,
                "Theme lifecycle disturbed the active user transaction/history");
        userTransaction.commit();
    }
    require(transactions.getUndoStackSize() == 1 &&
                transactions.getRedoStackSize() == 1,
            "Theme changes added undo entries or cleared redo history");
    require(transactions.redo() && light->getIntensity() == 3.0f &&
                theme->theme() == ThemeDB::Mode::Dark,
            "User redo affected the runtime theme");
    require(transactions.undo() && light->getIntensity() == 2.0f &&
                theme->theme() == ThemeDB::Mode::Dark,
            "User undo affected the runtime theme");

    {
        auto userEdit = DocumentManager::instance()->transactionDocument().beginTransaction("edit while switching theme").value();
        light->setIntensity(4.0f);
        require(!setTheme(handler, {{"dark", false}})->hasError(),
                "Light mode action failed");
        userEdit.commit();
    }
    require(transactions.getUndoTransactionSummary().changeCount == 1 &&
                transactions.undo() && light->getIntensity() == 2.0f &&
                theme->theme() == ThemeDB::Mode::Light,
            "Theme entered the user's transaction payload");

    std::atomic_bool stop{false};
    std::atomic_bool validRead{true};
    std::atomic_size_t readCount{0};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire)) {
            const auto mode = theme->theme();
            if (mode != ThemeDB::Mode::Light && mode != ThemeDB::Mode::Dark)
                validRead.store(false, std::memory_order_relaxed);
            readCount.fetch_add(1, std::memory_order_relaxed);
        }
    });
    while (readCount.load(std::memory_order_relaxed) == 0) std::this_thread::yield();
    for (int index = 0; index < 128; ++index)
        theme->setTheme(index % 2 ? ThemeDB::Mode::Light : ThemeDB::Mode::Dark);
    stop.store(true, std::memory_order_release);
    reader.join();
    require(validRead.load(std::memory_order_relaxed) && notificationValid,
            "Concurrent render reads observed an invalid theme");

    const auto geometryGraph = createTestModelGraph();
    const auto geometry = geometryGraph.instance;
    document->clearAllGeometry();
    require(!document->getDBInstance(geometry->getDBInstanceID()) &&
                document->getDBInstance(themeId) == theme,
            "Clearing scene geometry removed the application theme");

    transactions.clearHistory();
    {
        auto userEdit = DocumentManager::instance()->transactionDocument().beginTransaction("prepare cleanup undo").value();
        light->setIntensity(5.0f);
        userEdit.commit();
    }
    {
        auto userEdit = DocumentManager::instance()->transactionDocument().beginTransaction("prepare cleanup redo").value();
        light->setIntensity(6.0f);
        userEdit.commit();
    }
    require(transactions.undo(), "Could not prepare cleanup redo history");
    {
        auto userTransaction = DocumentManager::instance()->transactionDocument().beginTransaction("theme cleanup during user operation").value();
        TransientUpdateGuard transientUpdate;
        applicationTheme.clear();
        userTransaction.commit();
    }
    require(!document->getDBInstance(themeId) &&
                applicationTheme.ids().empty() &&
                document->getDBInstancesByType(AppDBTypes::THEME_DB).empty() &&
                transactions.getUndoStackSize() == 1 &&
                transactions.getRedoStackSize() == 1,
            "Application theme cleanup affected user history or left a DB registered");
    require(transactions.redo() &&
                document->getDBInstancesByType(AppDBTypes::THEME_DB).empty(),
            "Redo resurrected the application theme");
    transactions.clearHistory();
    document->unregisterDBInstance(light->getDBInstanceID());
}
} // namespace

int run(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication application(argc, argv);
    static_assert(noexcept(std::declval<const ThemeDB&>().theme()));
    try {
        checkTheme();
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
    return 0;
}
} // namespace sceneTheme

namespace notifications {
using namespace GeoPlatform::Notifications;
namespace {
void require(bool ok, const char* message) {
    if (!ok) { std::cerr << message << '\n'; std::exit(1); }
}
struct BackendState {
    QList<Notification> sent;
    int starts = 0, stops = 0;
    bool available = true, accepts = true;
};
class Backend final : public IDesktopNotificationBackend {
public:
    explicit Backend(std::shared_ptr<BackendState> state) : state(std::move(state)) {}
    void start() override { ++state->starts; }
    void stop() override { ++state->stops; }
    bool isAvailable() const override { return state->available; }
    bool send(const Notification& notification) override {
        require(QThread::currentThread() == thread(), "backend called off GUI thread");
        if (!state->accepts) return false;
        state->sent.append(notification);
        return true;
    }
    std::shared_ptr<BackendState> state;
};
}
int run(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    GeoPlatform::BaseUI::registerModule();
    auto* manager = NotificationManager::instance();
    NotificationManager::initialize(app);
    require(manager == NotificationManager::instance() && manager->parent() == &app, "application-owned singleton");
    require(QQmlEngine::objectOwnership(manager) == QQmlEngine::CppOwnership, "QML ownership");
    { QQmlEngine engine; require(NotificationManager::create(&engine, nullptr) == manager, "singleton factory"); }
    require(NotificationManager::instance() == manager, "QML engine destroyed manager");

    auto state = std::make_shared<BackendState>();
    auto backend = std::make_unique<Backend>(state);
    auto* fake = backend.get();
    bool foreground = true;
    manager->configureDesktopNotifications(std::move(backend), [&] { return foreground; });
    require(state->starts == 1 && manager->desktopAvailable(), "backend setup");
    int successes = 0, errors = 0, activations = 0;
    QObject::connect(manager, &NotificationManager::successOccurred, &app, [&](const QString&, const QString&) {
        require(QThread::currentThread() == app.thread(), "in-app notification off GUI thread"); ++successes;
    });
    QObject::connect(manager, &NotificationManager::errorOccurred, &app, [&](const QString&, const QString&) { ++errors; });
    QObject::connect(manager, &NotificationManager::activationRequested, &app, [&] { ++activations; });
    require(manager->notify("完成", "结果", Severity::Success) == NotificationManager::Disabled
        && successes == 1 && state->sent.isEmpty(), "disabled desktop must preserve in-app notification");
    manager->setDesktopNotificationsEnabled(true);
    require(manager->notify("完成", "结果", Severity::Success) == NotificationManager::Foreground
        && successes == 2 && state->sent.isEmpty(), "foreground routing");
    foreground = false;
    require(manager->notify("完成", "结果", Severity::Success) == NotificationManager::SubmittedToQt, "background routing");
    require(manager->notify("完成", "结果", Severity::Success) == NotificationManager::SubmittedToQt
        && state->sent.size() == 2, "independent one-shot events were deduplicated");
    state->available = false;
    require(manager->notify("t", "b") == NotificationManager::Unavailable && !manager->desktopAvailable(), "unavailable backend");
    state->available = true; state->accepts = false;
    require(manager->notify("t", "b") == NotificationManager::Unavailable, "backend rejection");
    state->accepts = true;
    state->available = false; manager->refreshDesktopStatus();
    const auto disableOnStatus = QObject::connect(manager, &NotificationManager::desktopStatusChanged,
        &app, [&] { manager->setDesktopNotificationsEnabled(false); });
    state->available = true;
    require(manager->notify("t", "b") == NotificationManager::Disabled, "status observer disabled notification before send");
    QObject::disconnect(disableOnStatus);
    manager->setDesktopNotificationsEnabled(true);
    require(manager->notify(" ", " ") == NotificationManager::Invalid
        && manager->notify("t", "b", static_cast<Severity>(99)) == NotificationManager::Invalid, "invalid event");

    auto workerResult = NotificationManager::Closed;
    const auto beforeWorker = state->sent.size();
    std::thread worker([&] {
        manager->showError("错误", "工作线程");
        workerResult = manager->notify("中文 😀", "工作线程内容", Severity::Success);
    });
    worker.join();
    require(workerResult == NotificationManager::Queued && errors == 0 && state->sent.size() == beforeWorker, "worker bypassed GUI queue");
    QCoreApplication::processEvents();
    require(errors == 1 && manager->lastErrorMessage() == "工作线程"
        && state->sent.size() == beforeWorker + 1 && state->sent.last().title == "中文 😀", "worker notification lost");

    // The default-argument overload and result enum are used by the settings QML.
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQml\nimport GeoPlatform 1.0\nQtObject { property int result: NotificationManager.notify('QML', '正文'); property int submitted: NotificationManager.SubmittedToQt }", QUrl());
        std::unique_ptr<QObject> object(component.create());
        if (!object) std::cerr << component.errorString().toStdString();
        require(object && object->property("result").toInt() == NotificationManager::SubmittedToQt
            && object->property("submitted").toInt() == NotificationManager::SubmittedToQt, "QML notification API");
    }
    emit fake->activationRequested();
    require(activations == 1, "activation forwarding");

    // Queued one-shot events check current policy when the GUI consumes them.
    const auto beforeDisable = state->sent.size();
    std::thread disabled([&] { manager->notify("queued", "disable before delivery"); }); disabled.join();
    manager->setDesktopNotificationsEnabled(false);
    QCoreApplication::processEvents();
    require(state->sent.size() == beforeDisable, "queued send ignored current enable setting");
    manager->setDesktopNotificationsEnabled(true);
    std::thread active([&] { manager->notify("queued", "foreground before delivery"); }); active.join();
    foreground = true;
    QCoreApplication::processEvents();
    require(state->sent.size() == beforeDisable, "queued send ignored current foreground state");
    foreground = false;

    // Shutdown discards pending desktop events and rejects live producers.
    std::atomic<int> ready{0}; std::atomic_bool closed{false};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) workers.emplace_back([&] {
        require(manager->notify("queued", "before close") == NotificationManager::Queued, "worker enqueue");
        ++ready;
        while (!closed.load()) std::this_thread::yield();
        require(manager->notify("late", "after close") == NotificationManager::Closed, "shutdown admitted event");
    });
    while (ready.load() != 8) std::this_thread::yield();
    manager->closeDesktopNotifications(); closed = true;
    for (auto& worker : workers) worker.join();
    QCoreApplication::processEvents(); manager->closeDesktopNotifications();
    require(state->stops == 1 && !manager->desktopAvailable() && state->sent.size() == beforeDisable, "shutdown submitted pending events");
    std::cout << "Lightweight manager routing, QML, threading and shutdown passed\n";
    return 0;
}
} // namespace notifications
#endif

#ifdef DESKTOP_THEME_SYNC
namespace themeSync {
namespace {
using namespace GeoPlatform::Rendering;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::shared_ptr<SkyboxDBSync> vtkSync(
    const std::shared_ptr<IDocumentReadView>& document,
    const std::shared_ptr<SkyboxDB>& skybox,
    vtkSmartPointer<vtkRenderer> renderer) {
    auto sync = std::make_shared<SkyboxDBSync>();
    sync->setDocumentReadView(document);
    sync->initialize(skybox->getDBInstanceID(), renderer, {});
    return sync;
}

vtkSkybox* actor(const std::shared_ptr<SkyboxDBSync>& sync) {
    return vtkSkybox::SafeDownCast(sync->getPrimaryVTKObject());
}

void checkWithoutTheme(filament::Engine& engine,
                       const std::shared_ptr<IDocumentReadView>& document,
                       filament::Camera& camera) {
    TempDBScope scope;
    const auto cleanup = qScopeGuard([&] { scope.clear(); });
    const auto skybox = scope.create<SkyboxDB>();
    skybox->applyPrintStudioPreset();
    auto renderer = vtkSmartPointer<vtkRenderer>::New();
    const auto sync = vtkSync(document, skybox, renderer);
    require(actor(sync) && renderer->GetEnvironmentTexture() &&
                actor(sync)->GetTexture() != renderer->GetEnvironmentTexture(),
            "VTK without ThemeDB did not load the Light background and HDR IBL");
    auto* texture = actor(sync)->GetTexture();
    sync->synchronizeView();
    require(actor(sync)->GetTexture() == texture,
            "VTK reloaded an unchanged Light background");

    auto* scene = engine.createScene();
    const auto cleanupScene = qScopeGuard([&] { engine.destroy(scene); });
    FilamentSceneAdapter adapter(engine, *scene, camera, {}, document, [] {});
    require(scene->getSkybox() && scene->getIndirectLight(),
            "Filament without ThemeDB failed to initialize");
    auto* background = scene->getSkybox();
    auto* light = scene->getIndirectLight();
    adapter.environmentController().apply(
        FilamentEnvironmentController::defaultSettings());
    require(scene->getSkybox() == background && scene->getIndirectLight() == light,
            "Filament without ThemeDB did not retain the default Light resources");
}

void checkThemeSynchronization(filament::Engine& engine,
                               const std::shared_ptr<IDocumentReadView>& document,
                               filament::Camera& camera) {
    TempDBScope scope;
    const auto cleanup = qScopeGuard([&] { scope.clear(); });
    const auto theme = scope.create<ThemeDB>();
    theme->setTheme(ThemeDB::Mode::Dark);
    auto* scene = engine.createScene();
    const auto cleanupScene = qScopeGuard([&] { engine.destroy(scene); });
    std::size_t frameRequests = 0;
    FilamentSceneAdapter adapter(
        engine, *scene, camera, {}, document, [&] { ++frameRequests; });
    auto settings = FilamentEnvironmentController::defaultSettings();
    settings.backgroundPath = kStudioDarkBackgroundResource;
    auto* initialBackground = scene->getSkybox();
    auto* light = scene->getIndirectLight();
    require(initialBackground && light, "Dark startup resources are missing");
    require(light->getReflectionsTexture(), "Filament startup IBL texture is missing");
    adapter.environmentController().apply(settings);
    require(scene->getSkybox() == initialBackground,
            "Filament startup frame used Light before SkyboxDB existed");

    const auto skybox = scope.create<SkyboxDB>();
    skybox->applyPrintStudioPreset();
    adapter.synchronize(QSize(64, 64));
    require(scene->getSkybox() == initialBackground &&
                scene->getIndirectLight() == light,
            "Creating SkyboxDB rebuilt matching startup resources");
    auto firstRenderer = vtkSmartPointer<vtkRenderer>::New();
    auto secondRenderer = vtkSmartPointer<vtkRenderer>::New();
    const auto first = vtkSync(document, skybox, firstRenderer);
    const auto second = vtkSync(document, skybox, secondRenderer);
    vtkSmartPointer<vtkTexture> firstIbl = firstRenderer->GetEnvironmentTexture();
    vtkSmartPointer<vtkTexture> secondIbl = secondRenderer->GetEnvironmentTexture();
    require(firstIbl && secondIbl && actor(first) && actor(second),
            "VTK Dark startup resources are missing");
    auto* hdrImage = firstIbl->GetInput();
    auto* firstActor = actor(first);
    auto* secondActor = actor(second);
    auto* firstBackground = firstActor->GetTexture();
    auto* secondBackground = secondActor->GetTexture();

    const auto requestsBeforeTheme = frameRequests;
    theme->setTheme(ThemeDB::Mode::Light);
    require(frameRequests > requestsBeforeTheme, "Theme change did not wake the Filament renderer");
    first->synchronizeView();
    second->synchronizeView();
    adapter.synchronize(QSize(64, 64));
    require(actor(first) == firstActor && actor(second) == secondActor &&
                actor(first)->GetTexture() != firstBackground &&
                actor(second)->GetTexture() != secondBackground &&
                firstRenderer->GetEnvironmentTexture() == firstIbl &&
                secondRenderer->GetEnvironmentTexture() == secondIbl &&
                firstIbl->GetInput() == hdrImage,
            "VTK theme switch failed to replace only the visible backgrounds");
    require(scene->getSkybox() && scene->getSkybox() != initialBackground &&
                scene->getIndirectLight() && scene->getIndirectLight()->getReflectionsTexture(),
            "Filament theme switch did not update the background with IBL available");
    auto* stableBackground = scene->getSkybox();
    auto* stableVtkBackground = actor(first)->GetTexture();
    for (int frame = 0; frame != 4; ++frame) {
        first->synchronizeView();
        adapter.synchronize(QSize(64, 64));
    }
    require(scene->getSkybox() == stableBackground &&
                actor(first)->GetTexture() == stableVtkBackground,
            "An unchanged resource key rebuilt its background");

    // A hidden renderer can miss several notifications. Its first resumed
    // synchronization must resolve the current theme without a queued frame.
    skybox->setVisible(false);
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED, "Visible");
    adapter.synchronize(QSize(64, 64));
    require(!scene->getSkybox(), "Filament ignored background visibility");
    theme->setTheme(ThemeDB::Mode::Dark);
    skybox->setVisible(true);
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED,
                  SkyboxDB::PROP_Visible());
    first->synchronizeView();
    adapter.synchronize(QSize(64, 64));
    require(scene->getSkybox() && scene->getSkybox() != stableBackground &&
                actor(first)->GetTexture() != stableVtkBackground &&
                scene->getIndirectLight() &&
                firstRenderer->GetEnvironmentTexture() == firstIbl,
            "The first resumed frame did not use the latest theme and existing IBL");

    QTemporaryDir missingResource;
    require(missingResource.isValid(), "Could not create failure fixture directory");
    const auto missingPath = missingResource.filePath("late-background.png");
    auto* previous = actor(first)->GetTexture();
    skybox->setBackgroundTexturePath(missingPath.toStdString());
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED,
                  "BackgroundTexturePath");
    require(actor(first)->GetTexture() == previous &&
                firstRenderer->GetEnvironmentTexture() == firstIbl,
            "A missing VTK background discarded the current background or IBL");
    require(QFile::copy(QString::fromUtf8(kStudioLightBackgroundResource.data()),
                        missingPath), "Could not prepare the delayed resource fixture");
    for (int frame = 0; frame != 4; ++frame) first->synchronizeView();
    require(actor(first)->GetTexture() == previous,
            "VTK retried the same failed resource on a later frame");
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED,
                  SkyboxDB::PROP_BackgroundTexturePath());
    require(actor(first)->GetTexture() != previous &&
                firstRenderer->GetEnvironmentTexture() == firstIbl,
            "An explicit background update could not recover a failed resource");

    skybox->applyMinimalPreset();
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED,
                  SkyboxDB::PROP_PresetType());
    adapter.synchronize(QSize(64, 64));
    require(!actor(first) && scene->getSkybox(),
            "The solid-color preset lost its original semantics");
    auto* solidBackground = scene->getSkybox();
    theme->setTheme(ThemeDB::Mode::Light);
    first->synchronizeView();
    adapter.synchronize(QSize(64, 64));
    require(!actor(first) && scene->getSkybox() == solidBackground,
            "Theme changes overrode the solid-color preset");

    skybox->applyDefaultGradient();
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED, "PresetType");
    adapter.synchronize(QSize(64, 64));
    require(actor(first) && actor(first)->GetProjection() == vtkSkybox::Cube,
            "The gradient preset was not restored");
    auto* gradientTexture = actor(first)->GetTexture();
    theme->setTheme(ThemeDB::Mode::Dark);
    first->synchronizeView();
    adapter.synchronize(QSize(64, 64));
    require(actor(first)->GetTexture() == gradientTexture,
            "Theme changes replaced a gradient texture");

    skybox->applyPrintStudioPreset();
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED, "PresetType");
    adapter.synchronize(QSize(64, 64));
    auto* restored = scene->getSkybox();
    settings.backgroundPath = kStudioDarkBackgroundResource;
    adapter.environmentController().apply(settings);
    require(actor(first) && actor(first)->GetTexture() !=
                firstRenderer->GetEnvironmentTexture() && scene->getSkybox() == restored,
            "Restoring the studio preset did not immediately use the current Dark theme");

    // Other supported URIs keep their own background, independent of ThemeDB.
    skybox->setBackgroundTexturePath("builtin://geoplatform/showcase/pillars-2k");
    first->update(skybox->getDBInstanceID(), ChangeType::PROPERTY_CHANGED,
                  "BackgroundTexturePath");
    adapter.synchronize(QSize(64, 64));
    auto* pillars = scene->getSkybox();
    theme->setTheme(ThemeDB::Mode::Light);
    first->synchronizeView();
    adapter.synchronize(QSize(64, 64));
    require(actor(first)->GetTexture() == firstRenderer->GetEnvironmentTexture() &&
                scene->getSkybox() == pillars,
            "Theme changes overrode an explicitly selected environment URI");
    auto* fallbackLight = scene->getIndirectLight();
    settings.backgroundPath = "unsupported://background";
    adapter.environmentController().apply(settings);
    require(scene->getSkybox() && scene->getSkybox() != pillars &&
                fallbackLight && scene->getIndirectLight() == fallbackLight,
            "An unsupported background changed IBL or lost its fallback behavior");
}

void checkDefaultLifecycle(filament::Engine& engine,
                           const std::shared_ptr<IDocumentReadView>& document,
                           filament::Camera& camera) {
    TempDBScope themeScope;
    const auto cleanupTheme = qScopeGuard([&] { themeScope.clear(); });
    const auto theme = themeScope.create<ThemeDB>();
    theme->setTheme(ThemeDB::Mode::Dark);
    auto* scene = engine.createScene();
    const auto cleanupScene = qScopeGuard([&] { engine.destroy(scene); });
    FilamentSceneAdapter adapter(engine, *scene, camera, {}, document, [] {});
    auto* light = scene->getIndirectLight();
    require(light, "Lifecycle fixture has no default IBL");
    TempDBScope skyboxScope;
    const auto cleanupSkybox = qScopeGuard([&] { skyboxScope.clear(); });
    auto skybox = skyboxScope.create<SkyboxDB>();
    skybox->applyPrintStudioPreset();
    skybox->setBackgroundTexturePath("builtin://geoplatform/showcase/pillars-2k");
    adapter.synchronize(QSize(64, 64));
    auto* customBackground = scene->getSkybox();

    skyboxScope.clear();
    adapter.synchronize(QSize(64, 64));
    auto* deletedBackground = scene->getSkybox();
    auto settings = FilamentEnvironmentController::defaultSettings();
    settings.backgroundPath = kStudioDarkBackgroundResource;
    adapter.environmentController().apply(settings);
    require(deletedBackground && deletedBackground != customBackground &&
                scene->getSkybox() == deletedBackground &&
                scene->getIndirectLight() == light,
            "Deleting SkyboxDB in Dark mode did not restore the Dark default");

    theme->setTheme(ThemeDB::Mode::Light);
    adapter.synchronize(QSize(64, 64));
    auto* lightBackground = scene->getSkybox();
    settings.backgroundPath = kStudioLightBackgroundResource;
    adapter.environmentController().apply(settings);
    require(lightBackground && lightBackground != deletedBackground &&
                scene->getSkybox() == lightBackground && scene->getIndirectLight(),
            "The default background stopped following ThemeDB after SkyboxDB deletion");
    adapter.synchronize(QSize(64, 64));
    require(scene->getSkybox() == lightBackground,
            "An unchanged default background was rebuilt without SkyboxDB");

    theme->setTheme(ThemeDB::Mode::Dark);
    adapter.synchronize(QSize(64, 64));
    auto* darkBackground = scene->getSkybox();
    auto* defaultLight = scene->getIndirectLight();
    const auto* defaultReflections = defaultLight ? defaultLight->getReflectionsTexture() : nullptr;
    require(defaultReflections,
            "The default themed scene has no IBL texture");
    skybox = skyboxScope.create<SkyboxDB>();
    skybox->applyPrintStudioPreset();
    adapter.synchronize(QSize(64, 64));
    require(darkBackground && darkBackground != lightBackground &&
                scene->getSkybox() == darkBackground &&
                scene->getIndirectLight() == defaultLight &&
                defaultLight->getReflectionsTexture() == defaultReflections,
            "Recreating SkyboxDB did not reuse the current themed default and IBL");
}

} // namespace

int run(int argc, char** argv) {
    GeoPlatform::Rendering::registerAppRendering();
    QCoreApplication app(argc, argv);
    TransientUpdateGuard transientUpdate;
    ImmediateNotifyGuard immediateNotifications;
    static_assert(resolveStudioBackgroundResource(kPrintStudioEnvironmentUri, false) ==
                  kStudioLightBackgroundResource);
    static_assert(resolveStudioBackgroundResource(kPrintStudioEnvironmentUri, true) ==
                  kStudioDarkBackgroundResource);
    static_assert(resolveStudioBackgroundResource("custom.hdr", true) == "custom.hdr");
    auto* engine = filament::Engine::create(filament::Engine::Backend::NOOP);
    if (!engine) return 1;
    const auto destroyEngine = qScopeGuard([&] { filament::Engine::destroy(&engine); });
    auto cameraEntity = utils::EntityManager::get().create();
    auto* camera = engine->createCamera(cameraEntity);
    const auto destroyCamera = qScopeGuard([&] {
        engine->destroyCameraComponent(cameraEntity);
        utils::EntityManager::get().destroy(cameraEntity);
    });
    const auto document = std::make_shared<DocumentManagerReadView>(
        *DocumentManager::instance());
    try {
        checkWithoutTheme(*engine, document, *camera);
        checkThemeSynchronization(*engine, document, *camera);
        checkDefaultLifecycle(*engine, document, *camera);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
    std::cout << "Theme backgrounds synchronized and environment fallbacks and lifecycle passed.\n";
    return 0;
}
} // namespace themeSync
#endif

#ifdef DESKTOP_PLATE
namespace platePresentation {
using namespace GeoPlatform::Rendering;

struct View {
    std::shared_ptr<IRendererSession> session;
    QImage pixels;
    FrameId frameId{0};
    QString error;
};

class ReadbackCompleted final : public IFrameCompletion {
public:
    CompletionStatus poll() noexcept override { return CompletionStatus::Complete; }
    bool wait() noexcept override { return true; }
};

int run(int argc, char** argv) {
    QTemporaryDir renderPreferences;
    if (!renderPreferences.isValid()) return 1;
    qputenv("GEOPLATFORM_CONFIG_ROOT", renderPreferences.path().toUtf8());
    QGuiApplication app(argc, argv);
    const auto vtkAntialiasing = createAppVtkAntialiasingPreferences();
    const bool names = app.arguments().contains("--names");
    const auto button = PrintBedToolbar::Button::Lock;
    const bool missingOpen = app.arguments().contains("--missing-open");
    const bool missingClosed = app.arguments().contains("--missing-closed");
    if (missingOpen) removeUnlockedPlateIcon();
    if (missingClosed) removeLockedPlateIcon();
    for (const bool locked : {false, true}) {
        const auto& normal = PrintBedToolbar::icon(button, false, locked);
        const auto& hover = PrintBedToolbar::icon(button, true, locked);
        const bool missing = locked ? missingClosed : missingOpen;
        if (normal.isNull() != missing || hover.isNull() != missing ||
            PrintBedToolbar::covers(button, .5f, .5f, locked) == missing ||
            PrintBedToolbar::covers(button, 0.f, 0.f, locked)) return 1;
        for (int y = 0; y < normal.height(); ++y) {
            for (int x = 0; x < normal.width(); ++x) {
                const int alpha = qAlpha(normal.pixel(x, y));
                if (alpha != qAlpha(hover.pixel(x, y)) || bool(alpha) != PrintBedToolbar::covers(
                        button, (x + .5f) / normal.width(), (y + .5f) / normal.height(), locked)) return 2;
            }
        }
    }
    registerAppRendering();
    GeoPlatform::AppDB::registerModule();
    GeoPlatform::DBRelations::registerModule();

    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(4, 1);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(24);
    format.setStencilBufferSize(8);
    QOpenGLContext root;
    root.setFormat(format);
    if (!root.create()) return 4;
    QOffscreenSurface readSurface;
    readSurface.setFormat(root.format());
    readSurface.create();
    const auto device = reinterpret_cast<DeviceIdentity>(root.shareGroup());
    if (!readSurface.isValid() || !GraphicsRuntime::instance().configureApi(GraphicsApi::OpenGL) ||
        !GraphicsRuntime::instance().bindDevice(GraphicsApi::OpenGL, device)) return 5;

    auto* document = DocumentManager::instance();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    const auto bed = trans::TransDB::create<PrintBedDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    const auto camera = trans::TransDB::create<CameraDB>();
    camera->setOrbitMode(false);
    Vector3 focus{100, 100, 0};
    if (!names) {
        const auto toolbar = PrintBedToolbar::geometry(*bed);
        if (!toolbar) return 5;
        const auto& lockQuad = (*toolbar)[static_cast<std::size_t>(button)];
        focus = (lockQuad[0] + lockQuad[2]) * 0.5f;
        // Resolve the open and closed shackle separately on the real raster.
        camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
        camera->setOrthographicSize(38.0f);
    }
    camera->setPosition(focus + Vector3{0, 0, 430});
    camera->setTarget(focus);
    camera->setUpVector({0, 1, 0});
    int observed = 0;
    const auto listener = document->addChangeListener([&](const auto& change) {
        if (change.id == bed->getDBInstanceID() && change.propertyName == (names ? "PlateName" : "Locked")) {
            ++observed;
            throw std::runtime_error("Early observer ahead of renderer sessions");
        }
    });
    const auto removeListener = qScopeGuard([&] { document->removeChangeListener(listener); });
    const std::array ids{DBInstanceID(4343), DBInstanceID(4344)};
    std::array<View, 2> views;
    const auto readbackCompleted = std::make_shared<ReadbackCompleted>();
    const auto stop = qScopeGuard([&] {
        for (auto& view : views) if (view.session) view.session->shutdownBlocking(5000, 0);
    });
    const auto mount = [&](std::size_t index, RendererRole role) {
        auto context = std::make_unique<QOpenGLContext>();
        context->setFormat(root.format());
        context->setShareContext(&root);
        if (!context->create()) return false;
        auto surface = std::make_shared<QOffscreenSurface>();
        surface->setFormat(context->format());
        surface->create();
        if (!surface->isValid()) return false;
        RendererSessionCreateInfo info;
        info.physicalSize = {240, 240};
        info.rendererContext.role = role;
        info.rendererContext.windowId = ids[index];
        info.rendererContext.cameraId = camera->getDBInstanceID();
        const auto factory = makeAppViewportFactory(QStringLiteral("vtk"),
            std::make_shared<DocumentManagerReadView>(*document));
        info.graphicsRuntime = GraphicsRuntime::instance().profile();
        info.graphicsContext = GraphicsContextHandle::transferred(
            GraphicsApi::OpenGL, device, reinterpret_cast<quintptr>(context.get()));
        info.nativeRenderSurface = reinterpret_cast<quintptr>(surface.get());
        info.renderSurfaceOwner = surface;
        auto& view = views[index];
        view.session = factory.createSession ? factory.createSession(info) : nullptr;
        if (!view.session) return false;
        context.release();
        if (!view.session->createRenderSurface()) {
            view.session->requestShutdown();
            view.session.reset();
            return false;
        }
        QObject::connect(view.session.get(), &IRendererSession::renderingFailed, &app,
            [&view](const QString& reason) {
                view.error = reason;
                std::cerr << "VTK plate session failed: " << qPrintable(reason) << '\n';
            }, Qt::QueuedConnection);
        QObject::connect(view.session.get(), &IRendererSession::frameReady, &app, [&root, &readSurface, &view, readbackCompleted] {
            const auto frame = view.session->tryAcquireReadyFrame();
            if (!frame) return;
            if (frame->hasTexture() && root.makeCurrent(&readSurface)) {
                view.session->acknowledgeFrameAcquired(frame->frameId);
                auto* gl = root.extraFunctions();
                GLuint fbo = 0;
                gl->glGenFramebuffers(1, &fbo);
                gl->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                           static_cast<GLuint>(frame->nativeTexture), 0);
                if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                    QImage image(frame->pixelSize, QImage::Format_RGBA8888);
                    gl->glReadPixels(0, 0, image.width(), image.height(), GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
                    view.pixels = std::move(image);
                    view.frameId = frame->frameId;
                }
                gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
                gl->glDeleteFramebuffers(1, &fbo);
                root.doneCurrent();
                // Synchronous client-memory readback finished before releasing the frame.
                view.session->releaseFrame({frame->frameId, readbackCompleted});
            } else {
                view.session->discardFrame(frame->frameId);
            }
        }, Qt::QueuedConnection);
        view.session->start();
        view.session->requestRender();
        return QTest::qWaitFor([&] { return view.frameId || !view.error.isEmpty(); }, 5000) &&
            view.frameId && view.error.isEmpty();
    };
    if (!mount(0, RendererRole::Prepare) || !mount(1, RendererRole::Preview)) return 6;
    QTest::qWait(200);
    const auto original = std::array{views[0].pixels, views[1].pixels};
    const auto frameIds = [&] { return std::array{views[0].frameId, views[1].frameId}; };
    const auto advanced = [&](const auto& previous) {
        return views[0].frameId > previous[0] && views[1].frameId > previous[1];
    };
    const auto requestFrames = [&] {
        document->flushPendingChanges();
        for (auto& view : views) view.session->requestRender();
    };
    auto* history = document->getUndoRedoManager();
    history->clear();
    {
        auto mutation = DocumentManager::instance()->transactionDocument().beginTransaction("Change plate presentation").value();
        if (names) bed->setPlateName("<b>First</b> &amp;");
        else bed->setLocked(true);
        mutation.commit();
    }
    const auto colorDistance = [](QRgb a, QRgb b) {
        return std::abs(qRed(a) - qRed(b)) + std::abs(qGreen(a) - qGreen(b)) + std::abs(qBlue(a) - qBlue(b));
    };
    const auto changedPixels = [&](const QImage& baseline, const QImage& frame) {
        int changed = 0;
        for (int y = 0; y < baseline.height(); ++y)
            for (int x = 0; x < baseline.width(); ++x)
                changed += colorDistance(baseline.pixel(x, y), frame.pixel(x, y)) > 18;
        return changed;
    };
    const auto beforeChange = frameIds();
    requestFrames();
    if (!QTest::qWaitFor([&] {
        return advanced(beforeChange) && changedPixels(original[0], views[0].pixels) >= 4 &&
               (!names || changedPixels(original[1], views[1].pixels) >= 4);
    }, 5000)) {
        std::cerr << "Plate edit produced no visible update in a view that presents it\n";
        return 7;
    }
    if (!names && changedPixels(original[1], views[1].pixels) != 0) {
        std::cerr << "Preview displayed a visual change for the Prepare-only Lock control\n";
        return 7;
    }
    const auto changed = std::array{views[0].pixels, views[1].pixels};
    const auto matches = [&](const auto& expected, const auto& other) {
        const auto before = frameIds();
        requestFrames();
        return QTest::qWaitFor([&] {
            if (!advanced(before)) return false;
            for (std::size_t i = 0; i < views.size(); ++i) {
                if (!names && i == 1) {
                    if (changedPixels(original[i], views[i].pixels) != 0) return false;
                    continue;
                }
                int matching = 0, distinguishing = 0;
                for (int y = 0; y < expected[i].height(); ++y) {
                    for (int x = 0; x < expected[i].width(); ++x) {
                        const auto target = expected[i].pixel(x, y);
                        const auto alternate = other[i].pixel(x, y);
                        if (colorDistance(target, alternate) <= 18) continue;
                        ++distinguishing;
                        const auto live = views[i].pixels.pixel(x, y);
                        matching += colorDistance(live, target) < colorDistance(live, alternate);
                    }
                }
                if (distinguishing < 4 || matching * 5 < distinguishing * 4) return false;
            }
            return true;
        }, 5000);
    };
    history->undo();
    if (!history->canRedo() || (names ? !bed->getPlateName().empty() : bed->getLocked())) {
        std::cerr << "Plate Undo did not restore the original property\n";
        return 8;
    }
    if (!matches(original, changed)) {
        std::cerr << "Plate Undo did not restore the original pixels in both views\n";
        return 8;
    }
    history->redo();
    if (!history->canUndo() ||
        (names ? bed->getPlateName() != "<b>First</b> &amp;" : !bed->getLocked())) {
        std::cerr << "Plate Redo did not restore the changed property\n";
        return 8;
    }
    if (!matches(changed, original)) {
        std::cerr << "Plate Redo did not restore the changed pixels in both views\n";
        return 8;
    }
    for (auto& view : views) view.session->setSuspended(true);
    {
        auto mutation = DocumentManager::instance()->transactionDocument().beginTransaction("Restore original plate presentation").value();
        if (names) bed->setPlateName({});
        else bed->setLocked(false);
        mutation.commit();
    }
    document->notifyPropertyChanged(bed.get());
    for (auto& view : views) {
        view.session->setSuspended(false);
        view.session->requestRender();
    }
    if (!matches(original, changed) || observed < 4) return 9;
    std::cout << (names ? "Both views refreshed the plate name through edit and history\n"
                        : "Prepare refreshed Lock through edit and history; Preview stayed unchanged\n");
    return 0;
}
} // namespace platePresentation
#endif

#ifdef DESKTOP_FILAMENT_APP
namespace filamentDesktop {
int run(int argc, char** argv) {
    using namespace GeoPlatform::Rendering;
    configureGraphicsBeforeApplication();
    Log::setup(argv, QStringLiteral("FilamentDesktopCheck"));
    const auto stopLogging = qScopeGuard([] { Log::shutdown(); });
    QGuiApplication app(argc, argv);
    configureGraphicsAfterApplication();
    GeoPlatform::Rendering::registerAppRendering();
    GeoPlatform::DBRelations::registerModule();

    QOpenGLContext rootContext;
    rootContext.setFormat(QSurfaceFormat::defaultFormat());
    rootContext.setShareContext(QOpenGLContext::globalShareContext());
    if (!rootContext.create() || !rootContext.isValid()) {
        return 1;
    }

    QOffscreenSurface rootSurface;
    rootSurface.setFormat(rootContext.format());
    rootSurface.create();
    if (!rootSurface.isValid() || !rootContext.makeCurrent(&rootSurface)) {
        return 2;
    }

    rootContext.doneCurrent();

    const std::vector<GeomTriangle> nonPickableTriangles{
        GeomTriangle(Vector3(-1.5f, -1.5f, 0.0f),
                     Vector3(-0.05f, -1.5f, 0.0f),
                     Vector3(-0.05f, 1.5f, 0.0f)),
        GeomTriangle(Vector3(-1.5f, -1.5f, 0.0f),
                     Vector3(-0.05f, 1.5f, 0.0f),
                     Vector3(-1.5f, 1.5f, 0.0f))};
    const std::vector<GeomTriangle> pickableTriangles{
        GeomTriangle(Vector3(0.05f, -1.5f, 0.0f),
                     Vector3(1.5f, -1.5f, 0.0f),
                     Vector3(1.5f, 1.5f, 0.0f)),
        GeomTriangle(Vector3(0.05f, -1.5f, 0.0f),
                     Vector3(1.5f, 1.5f, 0.0f),
                     Vector3(0.05f, 1.5f, 0.0f))};
    const auto nonPickableGraph = createTestModelGraph(
        nonPickableTriangles, "non-pickable quad");
    const auto pickableGraph = createTestModelGraph(
        pickableTriangles, "pickable quad");
    if (!nonPickableGraph || !pickableGraph) {
        std::fprintf(stderr,
                     "failed to create relation-backed model graph: object=%d "
                     "part=%d geometry=%d material=%d instance=%d "
                     "partGeometry=%d partMaterial=%d\n",
                     nonPickableGraph.object && nonPickableGraph.object->isValid(),
                     nonPickableGraph.part && nonPickableGraph.part->isValid(),
                     nonPickableGraph.geometry && nonPickableGraph.geometry->isValid(),
                     nonPickableGraph.material && nonPickableGraph.material->isValid(),
                     nonPickableGraph.instance && nonPickableGraph.instance->isValid(),
                     nonPickableGraph.part && static_cast<bool>(nonPickableGraph.part->geometry()),
                     nonPickableGraph.part && static_cast<bool>(nonPickableGraph.part->getMaterial()));
        return 9;
    }
    auto nonPickableMesh = nonPickableGraph.instance;
    auto pickableMesh = pickableGraph.instance;
    auto material = nonPickableGraph.part->getMaterial();
    material->setDiffuseColor(Vector3(0.8f, 0.3f, 0.1f));
    pickableGraph.part->getMaterial()->copyValuesFrom(*material);

    ManualSupportOrcaScaffold surfacePainter;
    surfacePainter.load_mesh(
        {{0.05f, -1.5f, 0.0f}, {1.5f, -1.5f, 0.0f},
         {1.5f, 1.5f, 0.0f}, {0.05f, 1.5f, 0.0f}},
        {{0, 1, 2}, {0, 2, 3}},
        {{-1, -1, 1}, {0, -1, -1}},
        {{0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}});
    if (!surfacePainter.paint_triangle(0, {1.1f, -1.0f, 0.0f}, 1) ||
        !surfacePainter.paint_triangle(1, {0.4f, 1.0f, 0.0f}, 2)) {
        return 10;
    }
    std::string surfaceColorData;
    if (!ModelSurfaceColorCodec::encode(
            surfacePainter.snapshot_state(), &surfaceColorData)) {
        return 11;
    }
    auto surfaceColors = trans::TransDB::create<ModelSurfaceColorDB>();
    auto slicingConfig = trans::TransDB::create<GeoPlatform::SlicingConfigDB>();
    if (surfaceColors) {
        DocumentManager::instance()->attachOwnedChild(
            pickableGraph.part->getDBInstanceID(),
            surfaceColors->getDBInstanceID(),
            ModelPartDB::kSurfaceColorsRelation);
    }
    if (!surfaceColors || !slicingConfig ||
        pickableGraph.part->surfaceColors() != surfaceColors) {
        return 12;
    }
    slicingConfig->setFilaments({
        {0, {}, {}, {}, {}, QColor(QStringLiteral("#ffff0000")), 1.75},
        {1, {}, {}, {}, {}, QColor(QStringLiteral("#ff00ff00")), 1.75}});
    pickableMesh->setSlicingConfigDBId(slicingConfig->getDBInstanceID());
    RendererInstanceContext rendererContext;
    rendererContext.windowId = DBInstanceID(4242);
    auto renderThread = createOffscreenRenderer(
        rootContext, u"filament", QSize(64, 64), rendererContext, appPickEligibility());
    if (!renderThread) return 3;
    const auto picker = renderThread->pickCapability();
    if (!picker) return 4;

    int result = 5;
    bool receivedFrame = false;
    bool runtimeFilteredPickRequested = false;
    bool pickableHitRequested = false;
    bool receivedPickableHit = false;
    bool receivedRuntimeFilteredMiss = false;
    bool surfaceCommitRequested = false;
    bool renderedSurfaceColors = false;
    bool paletteUpdateRequested = false;
    bool renderedUpdatedPalette = false;
    QTimer frameHeartbeat;
    frameHeartbeat.setInterval(50);
    QObject::connect(
        &frameHeartbeat, &QTimer::timeout, &app,
        [&renderThread] { renderThread->requestRender(); });
    const auto finishWhenComplete = [&]() {
        if (receivedFrame && receivedPickableHit &&
            receivedRuntimeFilteredMiss && renderedSurfaceColors &&
            renderedUpdatedPalette) {
            result = 0;
            frameHeartbeat.stop();
            renderThread->requestShutdown();
            app.quit();
        }
    };
    QObject::connect(
        renderThread.get(),
        &IRendererSession::frameReady,
        &app,
        [&] {
            const auto acquired = renderThread->tryAcquireReadyFrame();
            if (!acquired) return;
            Test::ReadbackFrame lease(*renderThread, acquired->frameId);
            const auto textureId = static_cast<GLuint>(acquired->nativeTexture);
            const auto size = acquired->pixelSize;
            if (textureId == 0 || size != QSize(64, 64)) {
                result = 6;
                lease.discard();
                renderThread->requestShutdown();
                app.quit();
                return;
            }
            if (rootContext.makeCurrent(&rootSurface)) {
                auto* gl = rootContext.extraFunctions();
                GLuint framebuffer = 0;
                gl->glGenFramebuffers(1, &framebuffer);
                gl->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                gl->glFramebufferTexture2D(
                    GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                    GL_TEXTURE_2D, textureId, 0);
                if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                    GL_FRAMEBUFFER_COMPLETE) {
                    std::vector<unsigned char> pixels(
                        static_cast<std::size_t>(size.width() * size.height() * 4));
                    gl->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                    lease.begin();
                    gl->glReadPixels(
                        0, 0, size.width(), size.height(), GL_RGBA,
                        GL_UNSIGNED_BYTE, pixels.data());
                    const bool readbackOk = gl->glGetError() == GL_NO_ERROR;
                    lease.finish(readbackOk);
                    if (!readbackOk) {
                        result = 6;
                        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
                        gl->glDeleteFramebuffers(1, &framebuffer);
                        rootContext.doneCurrent();
                        app.quit();
                        return;
                    }
                    receivedFrame = true;
                    std::size_t redPixels = 0;
                    std::size_t greenPixels = 0;
                    std::size_t bluePixels = 0;
                    std::size_t yellowPixels = 0;
                    for (std::size_t index = 0;
                         index + 3 < pixels.size(); index += 4) {
                        const auto red = pixels[index];
                        const auto green = pixels[index + 1];
                        const auto blue = pixels[index + 2];
                        redPixels += red > 40 && red > green * 3 / 2 &&
                            red > blue * 3 / 2;
                        greenPixels += green > 40 && green > red * 3 / 2 &&
                            green > blue * 3 / 2;
                        bluePixels += blue > 40 && blue > red * 3 / 2 &&
                            blue > green * 3 / 2;
                        yellowPixels += red > 40 && green > 40 &&
                            red > blue * 3 / 2 && green > blue * 3 / 2;
                    }
                    if (!surfaceCommitRequested) {
                        // Simulate the first completed paint stroke after the
                        // Filament scene is already running. These are raw
                        // ModelSurfaceColorDB notifications; the adapter must
                        // not translate them into a model-owner update.
                        surfaceCommitRequested = true;
                        surfaceColors->setSurfaceColorData(surfaceColorData);
                        surfaceColors->setSourceTriangleCount(
                            static_cast<int>(pickableTriangles.size()));
                        surfaceColors->setTopologyFingerprint(
                            ModelSurfaceColorCodec::topologyFingerprint(
                                pickableTriangles));
                        surfaceColors->setDataVersion(static_cast<int>(
                            ModelSurfaceColorCodec::DataVersion));
                        surfaceColors->setRevision(1);
                    } else if (!paletteUpdateRequested &&
                        redPixels >= 2 && greenPixels >= 2) {
                        renderedSurfaceColors = true;
                        paletteUpdateRequested = true;
                        auto filaments = slicingConfig->getFilaments();
                        filaments[0].color = QColor(QStringLiteral("#ff0000ff"));
                        filaments[1].color = QColor(QStringLiteral("#ffffff00"));
                        slicingConfig->setFilaments(filaments);
                    } else if (paletteUpdateRequested &&
                               bluePixels >= 2 && yellowPixels >= 2) {
                        renderedUpdatedPalette = true;
                    }
                }
                gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
                gl->glDeleteFramebuffers(1, &framebuffer);
                rootContext.doneCurrent();
            }
            if (!runtimeFilteredPickRequested && renderedSurfaceColors) {
                runtimeFilteredPickRequested = true;
                // Change Pickable only after the progressively loaded colored
                // entity is present. Submit the two assertions sequentially:
                // same-frame multi-query callbacks are nondeterministic on
                // some OpenGL drivers and are not part of this test's contract.
                nonPickableMesh->setPickable(false);
                GeoPlatform::Rendering::RenderPickRequest request;
                request.requestId = 1;
                request.normalizedPosition = QPointF(0.25, 0.5);
                request.detail = GeoPlatform::Rendering::PickDetail::Surface;
                picker->requestPick(request);
            } else if (receivedRuntimeFilteredMiss &&
                       !pickableHitRequested) {
                pickableHitRequested = true;
                GeoPlatform::Rendering::RenderPickRequest request;
                request.requestId = 2;
                request.normalizedPosition = QPointF(0.75, 0.5);
                request.detail = GeoPlatform::Rendering::PickDetail::Surface;
                picker->requestPick(request);
            }
            finishWhenComplete();
        },
        Qt::QueuedConnection);
    QObject::connect(
        picker.get(),
        &IRenderPickCapability::pickCompleted,
        &app,
        [&](const GeoPlatform::Rendering::RenderPickResult& pick) {
            const bool pickableHit =
                pick.requestId == 2 &&
                pick.status == GeoPlatform::Rendering::PickStatus::Hit &&
                pick.payload.objectId == pickableMesh->getDBInstanceID() &&
                pick.payload.worldPosition.has_value();
            const bool runtimeFilteredMiss =
                pick.requestId == 1 &&
                pick.status == GeoPlatform::Rendering::PickStatus::Miss &&
                !pick.payload.objectId.isValid();
            if (pick.windowId != rendererContext.windowId ||
                (!pickableHit && !runtimeFilteredMiss)) {
                result = 9;
                renderThread->requestShutdown();
                app.quit();
                return;
            }
            if (pickableHit && !receivedPickableHit) {
                receivedPickableHit = true;
            } else if (runtimeFilteredMiss &&
                       !receivedRuntimeFilteredMiss) {
                receivedRuntimeFilteredMiss = true;
                // Cross a completed texture frame before issuing the second
                // assertion so render scheduling cannot race a pick callback.
                renderThread->requestRender();
            }
            finishWhenComplete();
        },
        Qt::QueuedConnection);
    QObject::connect(
        renderThread.get(),
        &IRendererSession::renderingFailed,
        &app,
        [&](const QString& error) {
            std::cerr << qPrintable(error) << '\n';
            result = 7;
            app.quit();
        },
        Qt::QueuedConnection);

    QTimer::singleShot(15000, &app, [&]() {
        frameHeartbeat.stop();
        std::fprintf(
            stderr,
            "Filament Pick integration timeout: frame=%d "
            "initialHit=%d runtimeMiss=%d surfaceCommit=%d "
            "surfaceColors=%d palette=%d\n",
            receivedFrame, receivedPickableHit,
            receivedRuntimeFilteredMiss, surfaceCommitRequested,
            renderedSurfaceColors,
            renderedUpdatedPalette);
        result = 8;
        renderThread->requestShutdown();
        app.quit();
    });

    renderThread->start();
    frameHeartbeat.start();
    renderThread->requestRender();
    app.exec();
    if (!renderThread->shutdownBlocking(5000, 0)) return 13;
    return result;
}
} // namespace filamentDesktop
#endif

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2) {
        const std::string_view contract = argv[1];
#ifdef DESKTOP_FILAMENT_APP
        if (contract == "filament") return filamentDesktop::run(argc, argv);
#endif
#ifdef DESKTOP_PLATE
        if (contract == "plate") return platePresentation::run(argc, argv);
#endif
#ifdef DESKTOP_UI
        if (contract == "popup") return browser::run(argc, argv);
        if (contract == "theme") return sceneTheme::run(argc, argv);
        if (contract == "notifications") return notifications::run(argc, argv);
#endif

#ifdef DESKTOP_THEME_SYNC
        if (contract == "theme-sync") return themeSync::run(argc, argv);
#endif
    }
    std::cerr << "Specify a registered DesktopCheck contract\n";
    return 1;
}
