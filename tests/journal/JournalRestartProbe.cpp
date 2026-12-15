#include "ApplicationModuleRegistration.hpp"
#include "ActionManager.hpp"
#include "ApplicationHelper.h"
#include "JournalSystem.h"

#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTimer>

#include <cstdlib>

namespace {

// Isolated process fixture: real application restart helper + Journal + ActionManager,
// without loading the product UI or touching its configuration.
int runRestartProbe(int argc, char* argv[], QString& executable, QStringList& restartArgs) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    app.setOrganizationName("JournalRestartProbe");
    app.setApplicationName("JournalRestartProbe");
    const auto args = app.arguments();
    const QString evidence = args.value(2);
    const quint16 port = args.value(3).toUShort();
    const QString startupId = args.value(4);
    const auto record = [evidence](const QJsonObject& event) {
        QFile file(evidence);
        if (file.open(QIODevice::WriteOnly | QIODevice::Append)) {
            file.write(QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n');
        }
    };
    registerApplicationModules();
    JournalSystem journal(&app);
    journal.setStartupReplayId(startupId);
    if (journal.init(port) != 0) return 1;
    const quint16 actualPort = journal.findChild<QTcpServer*>()->serverPort();
    record({{"event", "started"}, {"replayId", startupId}, {"port", actualPort}});
    journal.setReplayPreparationHandler([&](const QString& id, QString& error) {
        record({{"event", "restart"}, {"replayId", id}});
        return ApplicationHelper::getInstance()->scheduleRestart(
            {"--restart-probe", evidence, QString::number(actualPort), id}, &error);
    });
    journal.setActionInvoker([&](const QString& code, const QVariantMap& params, const QString&, QString& error) {
        const bool accepted = ActionManager::getInstance()->triggerAction(code, params);
        if (!accepted) error = "ActionManager rejected probe request";
        record({{"event", "action"}, {"replayId", startupId}, {"code", code}, {"accepted", accepted}});
        QTimer::singleShot(1000, &app, &QCoreApplication::quit);
        return accepted;
    });
    // Test-owned safety deadline, not a production replay condition.
    QTimer::singleShot(10000, &app, [] { QCoreApplication::exit(2); });
    const int result = app.exec();
    restartArgs = ApplicationHelper::getInstance()->takeRestartArguments();
    if (result == 0 && !restartArgs.isEmpty()) executable = app.applicationFilePath();
    record({{"event", "exiting"}, {"replayId", startupId}});
    return result;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc > 2 && QString::fromLocal8Bit(argv[1]) == "--restart-probe") {
        QString executable;
        QStringList arguments;
        const int result = runRestartProbe(argc, argv, executable, arguments);
        if (result == 0 && !executable.isEmpty() && !QProcess::startDetached(executable, arguments)) return 1;
        return result;
    }
    return EXIT_FAILURE;
}
