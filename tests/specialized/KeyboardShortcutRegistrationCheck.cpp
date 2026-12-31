#include <DocumentManager.hpp>
#include "ApplicationModuleRegistration.hpp"
#include "ActionHandlerRegistry.hpp"
#include "ActionManager.hpp"
#include "KeyboardShortcutManager.hpp"
#include "ViewportInputRouter.hpp"
#include "TestModelGraphFixture.hpp"
#include "TransDBSerialization.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>

#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication app(argc, argv);
    app.setOrganizationName("GeoPlatformTests");
    app.setApplicationName("Shortcut-" + QUuid::createUuid().toString(QUuid::Id128));
    const QTemporaryDir configDirectory;
    auto* manager = ActionManager::getInstance();
    auto& registry = ActionHandlerRegistry::instance();
    try {
        require(configDirectory.isValid(), "Cannot create isolated configuration directory");
        qputenv("GEOPLATFORM_CONFIG_ROOT", configDirectory.path().toUtf8());
        const bool userOverride = app.arguments().contains("--user-override");
        if (userOverride) {
            QFile config(QDir(configDirectory.path()).filePath("keyboard_shortcuts.json"));
            require(config.open(QIODevice::WriteOnly), "Cannot create user shortcut fixture");
            const auto bytes = QJsonDocument(QJsonObject{{"shortcuts", QJsonObject{
                {"edit.undo", "Ctrl+Alt+z"},
                {"edit.redo", "Ctrl+Alt+y"},
                {"missing.action", "Ctrl+F12"}}}}).toJson();
            require(config.write(bytes) == bytes.size(), "Cannot write user shortcut fixture");
        }

        // Reproduce the product startup order, including construction before any
        // action registration. Do not manually reload to hide an initialization bug.
        require(registry.getRegisteredActions().empty(), "Probe must start in a fresh process");
        auto* shortcuts = KeyboardShortcutManager::getInstance();
        auto* router = ViewportInputRouter::getInstance();
        registerApplicationModules();
        const QString prefix = userOverride ? "Ctrl+Alt+" : "Ctrl+";
        require(shortcuts->getActionForShortcut(prefix + "z") == "edit.undo",
                "Undo binding was lost during startup registration");
        require(shortcuts->getActionForShortcut(prefix + "y") == "edit.redo",
                "Redo binding was lost during startup registration");
        require(shortcuts->getActionForShortcut("Ctrl+c") == "edit.copy",
                "Unmodified application defaults were lost");
        require(shortcuts->getActionForShortcut("Ctrl+F12").isEmpty(),
                "Unknown user Action was retained");
        if (userOverride) {
            require(shortcuts->getActionForShortcut("Ctrl+z").isEmpty() &&
                    shortcuts->getActionForShortcut("Ctrl+y").isEmpty(),
                    "User configuration did not replace application bindings");
        }

        TestModelGraphFixture graph;
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Shortcut model fixture").value();
            graph = createTestModelGraph();
            transaction.commit();
        }
        require(static_cast<bool>(graph), "Cannot create relation-backed model");
        auto& transactions = DocumentManager::instance()->transactionDocument();
        transactions.clearHistory();
        const auto initial = trans::serializeState(*graph.instance);
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Move shortcut target").value();
            graph.instance->setPosition(Vector3(10.0f, -5.0f, 7.0f));
            transaction.commit();
        }
        const auto moved = trans::serializeState(*graph.instance);
        require(initial != moved && transactions.getUndoStackSize() == 1,
                "Fixture did not create exactly one business edit");
        const int modifiers = Qt::ControlModifier | (userOverride ? Qt::AltModifier : Qt::NoModifier);
        const auto press = [&](int key) {
            router->pushKeyEvent(0, false, 1, false, key, modifiers, 0, QString(), 0);
            router->pushKeyEvent(0, false, 1, false, key, modifiers, 0, QString(), 1);
        };
        press(Qt::Key_Z);
        require(trans::serializeState(*graph.instance) == initial &&
                transactions.getUndoStackSize() == 0 && transactions.getRedoStackSize() == 1,
                "Viewport Undo key did not restore the exact initial DB state");
        press(Qt::Key_Y);
        require(trans::serializeState(*graph.instance) == moved &&
                transactions.getUndoStackSize() == 1 && transactions.getRedoStackSize() == 0,
                "Viewport Redo key did not restore the exact edited DB state");
        require(!shortcuts->setShortcut("missing.action", "Ctrl+F11"),
                "Runtime configuration accepted an unregistered Action");
        require(shortcuts->setShortcut("edit.undo", "Ctrl+Shift+z"),
                "Cannot change a valid runtime shortcut");
        registerApplicationModules();
        require(shortcuts->getActionForShortcut("Ctrl+Shift+z") == "edit.undo",
                "Repeated module registration reset runtime shortcut configuration");
        shortcuts->resetToDefaults();
        require(shortcuts->getActionForShortcut("Ctrl+z") == "edit.undo" &&
                shortcuts->getActionForShortcut("Ctrl+y") == "edit.redo",
                "Reset to defaults did not restore Undo/Redo");
        std::cout << "Shortcut startup, configuration and DB Undo/Redo checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        manager->cleanupBeforeShutdown();
        registry.clearCache();
        return 1;
    }
    manager->cleanupBeforeShutdown();
    registry.clearCache();
    return 0;
}
