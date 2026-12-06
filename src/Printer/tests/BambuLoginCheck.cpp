#include "Bambu/BambuPrinterAgent.hpp"
#include "Bambu/OrcaBambuDevice.hpp"
#include "FixturePrinterAgent.hpp"
#include "Printer/PrinterQtFacade.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QLocale>
#include <QTemporaryDir>
#include <QTimer>
#include <QTcpSocket>
#include <QUrlQuery>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#ifdef GPLATFORM_TEST_BAMBU_WEBENGINE
#include "BambuWebFixture.hpp"
#include <QEventLoop>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QSignalSpy>
#include <QTest>
#include <QWindow>
#include <QtWebEngineQuick>
#endif

namespace {

bool require(bool result, const char* message) {
    if (!result)
        std::cerr << message << '\n';
    return result;
}

bool waitFor(const std::function<bool()>& condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return condition();
}

bool writeFile(const QString& path, const QByteArray& contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        && file.write(contents) == contents.size();
}

QVariantMap account(const GPlatform::Printer::PrinterQtFacade& facade, const QString& source) {
    for (const auto& row : facade.printingAccounts()) {
        const auto account = row.toMap();
        if (account.value("source").toString() == source)
            return account;
    }
    return {};
}

bool waitForCloud(const GPlatform::Printer::PrinterQtFacade& facade, int state) {
    return waitFor([&] { return account(facade, "bambu").value("cloudState").toInt() == state; });
}

QString bambuDeviceId(GPlatform::Printer::PrinterQtFacade& facade) {
    using GPlatform::Printer::PrinterDeviceModel;
    const auto* devices = facade.devices();
    for (int row = 0; row < devices->rowCount(); ++row) {
        const auto index = devices->index(row, 0);
        if (devices->data(index, PrinterDeviceModel::SourceRole) == "bambu")
            return devices->data(index, PrinterDeviceModel::DeviceIdRole).toString();
    }
    return {};
}

#include "BambuLanCheck.hpp"

#ifdef GPLATFORM_TEST_BAMBU_WEBENGINE
bool browserCallbackCheck(GPlatform::Printer::PrinterQtFacade& facade,
                          GPlatform::Printer::BambuPrinterAgent& agent, const QString& origin,
                          const QDir& installation)
{
    using GPlatform::Printer::PrinterQtFacade;
    BrowserProbe browser;
    QDesktopServices::setUrlHandler(QStringLiteral("https"), &browser, "open");
    const auto send = [&](const QString& command) {
        return agent.receiveMessage(origin, command, agent.authorizationRequest());
    };
    const auto open = [&](const QString& launchPath) {
        facade.loginAccount("bambu", "", "");
        const auto script = send(QStringLiteral(R"({"command":"get_localhost_url","sequence_id":"fixture-sequence"})"));
        const auto base = QRegularExpression(QStringLiteral("http://localhost:[0-9]+")).match(script).captured();
        send(QStringLiteral(R"({"command":"thirdparty_login","data":{"url":"%1%2"}})").arg(origin, launchPath));
        return QUrl(base);
    };
    const auto startCallback = [](QTcpSocket& socket, const QUrl& base, const QUrlQuery& query) {
        QUrl target;
        target.setPath(QStringLiteral("/"));
        target.setQuery(query);
        QObject::connect(&socket, &QTcpSocket::connected, &socket, [&socket, target, base] {
            socket.write("GET " + target.toEncoded() + " HTTP/1.1\r\nHost: localhost:" +
                         QByteArray::number(base.port()) + "\r\nConnection: close\r\n\r\n");
        });
        socket.connectToHost(QHostAddress::LocalHost, base.port());
    };
    const auto callback = [&](const QUrl& base, const QUrlQuery& query) {
        QByteArray response;
        QTcpSocket socket;
        QObject::connect(&socket, &QTcpSocket::readyRead, &socket, [&] { response += socket.readAll(); });
        startCallback(socket, base, query);
        waitFor([&] { return socket.state() == QAbstractSocket::UnconnectedState; });
        return response;
    };
    const auto check = [&] {
        const auto unbound = open("/auth");
        if (!require(unbound.port() > 0 && browser.url.isEmpty() && !agent.authorizationError().isEmpty()
                     && !agent.authorizationUrl().isEmpty(), "unbound browser launch closed embedded sign-in or opened a browser"))
            return false;
        QUrlQuery unboundTicket;
        unboundTicket.addQueryItem("ticket", "fixture%2Bticket%25%3D1");
        unboundTicket.addQueryItem("redirect_url", origin + "/complete");
        if (!require(callback(unbound, unboundTicket).isEmpty() && !facade.signedIn(),
                     "an unbound ticket reached the authorization handler"))
            return false;
        facade.cancelAccountLogin("bambu");
        const auto old = open("/auth?state=fixture-state");
        if (!require(old.port() > 0 && browser.url == QUrl(origin + "/auth?state=fixture-state"), "approved browser launch did not open"))
            return false;
        send(QStringLiteral(R"({"command":"new_webpage","data":{"url":"https://unapproved.example.invalid/"}})"));
        if (!require(browser.url == QUrl(origin + "/auth?state=fixture-state"), "unapproved external URL was opened"))
            return false;
        send(QStringLiteral(R"({"command":"new_webpage","data":{"url":"%1/help"}})").arg(origin));
        if (!require(browser.url == QUrl(origin + "/help"), "approved new webpage did not open"))
            return false;

        auto query = unboundTicket;
        query.addQueryItem("state", "fixture-state");
        auto wrongState = unboundTicket;
        wrongState.addQueryItem("state", "wrong-state");
        auto ambiguousState = query;
        ambiguousState.addQueryItem("orca_state", "fixture-state");
        QTemporaryDir rejectedGate;
        if (!rejectedGate.isValid() || !writeFile(rejectedGate.filePath("release"), "release"))
            return false;
        qputenv("GPLATFORM_BAMBU_TEST_TICKET_GATE", rejectedGate.path().toUtf8());
        bool rejected = true;
        for (const auto& unverified : {unboundTicket, wrongState, ambiguousState}) {
            rejected &= callback(old, unverified).startsWith("HTTP/1.1 400");
        }
        qunsetenv("GPLATFORM_BAMBU_TEST_TICKET_GATE");
        if (!require(rejected && !QFile::exists(rejectedGate.filePath("started")) && !facade.signedIn(),
                     "a ticket without one matching state reached the SDK"))
            return false;
        auto wrongRedirect = query;
        wrongRedirect.removeAllQueryItems("redirect_url");
        wrongRedirect.addQueryItem("redirect_url", "https://unapproved.example.invalid/complete");
        if (!require(callback(old, wrongRedirect).startsWith("HTTP/1.1 400") && !facade.signedIn(),
                     "the callback accepted an unapproved redirect"))
            return false;
        auto wrongTicket = query;
        wrongTicket.removeAllQueryItems("ticket");
        wrongTicket.addQueryItem("ticket", "fixture-wrong");
        if (!require(callback(old, wrongTicket).startsWith("HTTP/1.1 400") && !facade.signedIn(),
                     "the SDK did not reject the invalid fixture ticket"))
            return false;
        facade.cancelAccountLogin("bambu");
        if (!require(callback(old, query).isEmpty() && !facade.signedIn(), "cancelled callback port remained active"))
            return false;
        const auto current = open("/auth?state=fixture-state");
        if (!require(current.port() > 0 && current != old && callback(old, query).isEmpty(),
                     "a callback from the replaced request was accepted"))
            return false;
        auto* listener = agent.findChild<QTcpServer*>();
        auto* deadline = listener ? listener->findChild<QTimer*>() : nullptr;
        if (!require(deadline && deadline->isActive(), "the callback listener lacks a deadline"))
            return false;
        deadline->start(0);
        if (!require(waitFor([&] { return !listener->isListening(); }) && callback(current, query).isEmpty()
                     && send(QStringLiteral(R"({"command":"get_localhost_url","sequence_id":"fixture-expired"})")).isEmpty(),
                     "the expired request reopened or accepted a callback"))
            return false;
        facade.cancelAccountLogin("bambu");
        for (const bool expires : {false, true}) {
            QTemporaryDir gate;
            if (!gate.isValid())
                return false;
            const auto pending = open("/auth?state=fixture-state");
            qputenv("GPLATFORM_BAMBU_TEST_TICKET_GATE", gate.path().toUtf8());
            QTcpSocket socket;
            startCallback(socket, pending, query);
            const bool exchanging = waitFor([&] { return QFile::exists(gate.filePath("started")); });
            const bool canCancel = exchanging && !agent.authorizationUrl().isEmpty() && !facade.signedIn();
            if (expires)
                deadline->start(0);
            else
                facade.cancelAccountLogin("bambu");
            const bool interrupted = waitFor([&] { return socket.state() == QAbstractSocket::UnconnectedState; });
            if (!expires)
                facade.loginAccount("bambu", "", "");
            const bool released = writeFile(gate.filePath("release"), "release");
            qunsetenv("GPLATFORM_BAMBU_TEST_TICKET_GATE");
            const bool resumed = waitFor([&] {
                return !agent.authorizationUrl().isEmpty() &&
                       !send(QStringLiteral(R"({"command":"get_login_cmd"})")).isEmpty();
            });
            if (!require(canCancel && interrupted && released && resumed && !facade.signedIn(),
                         "late SDK exchange closed or authorized a cancelled, expired or replacement request"))
                return false;
            facade.cancelAccountLogin("bambu");
        }
        QUrlQuery boundCode;
        boundCode.addQueryItem("code", "fixture-code");
        boundCode.addQueryItem("state", "fixture-state");
        for (const bool expires : {false, true}) {
            QTemporaryDir gate;
            if (!gate.isValid())
                return false;
            const auto pending = open("/auth?state=fixture-state");
            qputenv("GPLATFORM_BAMBU_TEST_RESTART", "1");
            qputenv("GPLATFORM_BAMBU_TEST_ADOPTION_GATE", gate.path().toUtf8());
            QTcpSocket socket;
            startCallback(socket, pending, expires ? query : boundCode);
            const bool inSdk = waitFor([&] { return QFile::exists(gate.filePath("started")); });
            const auto saved = installation.filePath("fixture-account-state");
            const auto marker = installation.filePath("pending-browser-session");
            const bool staging = inSdk && QFile::exists(saved) && QFile::exists(marker) &&
                                 !agent.authorizationUrl().isEmpty() && !facade.signedIn();
            if (expires)
                deadline->start(0);
            else
                facade.cancelAccountLogin("bambu");
            const bool interrupted = waitFor([&] { return socket.state() == QAbstractSocket::UnconnectedState; });
            if (!expires)
                facade.loginAccount("bambu", "", "");
            const bool released = writeFile(gate.filePath("release"), "release");
            const bool resumed = waitFor([&] {
                return !QFile::exists(saved) && !QFile::exists(marker) && !agent.authorizationUrl().isEmpty()
                       && !send(QStringLiteral(R"({"command":"get_login_cmd"})")).isEmpty();
            });
            qunsetenv("GPLATFORM_BAMBU_TEST_ADOPTION_GATE");
            qunsetenv("GPLATFORM_BAMBU_TEST_RESTART");
            if (!require(staging && interrupted && released && resumed && !facade.signedIn(),
                         "interrupted SDK adoption left a stale session or blocked GUI cancellation"))
                return false;
            facade.cancelAccountLogin("bambu");
        }
        const auto fresh = open("/auth?state=fixture-state");
        const auto response = callback(fresh, query);
        if (!require(response.startsWith("HTTP/1.1 302") && response.contains("result=success") &&
                       waitForCloud(facade, PrinterQtFacade::DiscoveryReady) && facade.signedIn() &&
                       callback(fresh, query).isEmpty(), "ticket callback was not adopted exactly once"))
            return false;
        facade.logoutAccount("bambu");
        if (!waitFor([&] { return !facade.signedIn(); }))
            return false;
        const auto codePort = open("/auth?state=fixture-state");
        QUrlQuery code;
        code.addQueryItem("code", "fixture-code");
        code.addQueryItem("state", "wrong-state");
        if (!require(callback(codePort, code).startsWith("HTTP/1.1 400") && !facade.signedIn(),
                     "an authorization code crossed its state boundary"))
            return false;
        code.removeAllQueryItems("state");
        code.addQueryItem("state", "fixture-state");
        return require(callback(codePort, code).startsWith("HTTP/1.1 200") &&
                       waitForCloud(facade, PrinterQtFacade::DiscoveryReady) && facade.signedIn(),
                       "the SDK did not adopt the state-bound authorization code");
    }();
    QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    return check;
}

bool restartWithPendingBrowserSessionCheck(const QDir& installation)
{
    using GPlatform::Printer::BambuPrinterAgent;
    using GPlatform::Printer::FixturePrinterAgent;
    using GPlatform::Printer::PrinterQtFacade;
    const auto saved = installation.filePath("fixture-account-state");
    const auto marker = installation.filePath("pending-browser-session");
    if (!writeFile(saved, "US") || !writeFile(marker, "pending\n"))
        return false;
    qputenv("GPLATFORM_BAMBU_TEST_RESTART", "1");
    qputenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE", "1");
    const auto check = [&] {
        {
            auto bambu = BambuPrinterAgent::fromInstallation(installation.absolutePath());
            if (!bambu)
                return false;
            auto* browser = bambu.get();
            PrinterQtFacade facade(std::make_unique<FixturePrinterAgent>("discovered"), std::move(bambu), nullptr);
            QCoreApplication::processEvents();
            facade.loginAccount("bambu", "", "");
            if (!require(waitFor([&] {
                return account(facade, "bambu").value("state").toInt() == PrinterQtFacade::AuthError;
            }) && !facade.signedIn() && browser->authorizationUrl().isEmpty()
                && QFile::exists(saved) && QFile::exists(marker),
                "restart or another login adopted an interrupted SDK session after cleanup failed"))
                return false;
        }
        qunsetenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE");
        auto bambu = BambuPrinterAgent::fromInstallation(installation.absolutePath());
        if (!bambu)
            return false;
        PrinterQtFacade facade(std::make_unique<FixturePrinterAgent>("discovered"), std::move(bambu), nullptr);
        return require(waitFor([&] { return !QFile::exists(saved) && !QFile::exists(marker); }) && !facade.signedIn(),
                       "restart did not discard a session left by interrupted browser adoption");
    }();
    qunsetenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE");
    qunsetenv("GPLATFORM_BAMBU_TEST_RESTART");
    return check;
}

bool restartAfterLogoutCheck(const QDir& installation)
{
    using GPlatform::Printer::BambuPrinterAgent;
    using GPlatform::Printer::FixturePrinterAgent;
    using GPlatform::Printer::PrinterQtFacade;
    if (!writeFile(installation.filePath("fixture-account-state"), "US"))
        return false;
    qputenv("GPLATFORM_BAMBU_TEST_RESTART", "1");
    const bool check = [&] {
        for (int step = 0; step < 3; ++step) {
            auto bambu = BambuPrinterAgent::fromInstallation(installation.absolutePath());
            if (!bambu)
                return false;
            PrinterQtFacade facade(std::make_unique<FixturePrinterAgent>("discovered"), std::move(bambu), nullptr);
            QCoreApplication::processEvents();
            if (step == 2)
                return require(!facade.signedIn() && bambuDeviceId(facade).isEmpty(),
                               "confirmed logout restored a session on restart");
            if (!require(waitForCloud(facade, PrinterQtFacade::DiscoveryReady) && facade.signedIn(),
                         "the fixture session was not restored across restart"))
                return false;
            if (step == 0)
                qputenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE", "1");
            facade.logoutAccount("bambu");
            const bool completed = waitFor([&] { return !account(facade, "bambu").value("logoutPending").toBool(); });
            qunsetenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE");
            if (!require(completed && facade.signedIn() == (step == 0),
                         "logout did not preserve the SDK's confirmed state"))
                return false;
        }
        return false;
    }();
    qunsetenv("GPLATFORM_BAMBU_TEST_RESTART");
    return check;
}

bool restoredSessionCheck(const QDir& installation) {
    using GPlatform::Printer::BambuPrinterAgent;
    using GPlatform::Printer::FixturePrinterAgent;
    using GPlatform::Printer::PrinterQtFacade;
    struct Case {
        const char* preference;
        const char* sdkRegion;
        bool expired;
        bool signedIn;
    };
    for (const auto& test : {Case{"china", "CN", false, true}, Case{"global", "US", false, true},
                             Case{"china", "US", false, false}, Case{"global", "CN", false, false},
                             Case{"china", "CN", true, false}, Case{"global", "", false, false}}) {
        qputenv("GPLATFORM_BAMBU_TEST_RETAINED_REGION", test.sdkRegion);
        if (test.expired)
            qputenv("GPLATFORM_BAMBU_TEST_SDK_EXPIRED", "1");
        if (!writeFile(installation.filePath("preferences.ini"), QByteArray("[General]\nloginRegion=")
                       + test.preference + '\n'))
            return false;
        auto bambu = BambuPrinterAgent::fromInstallation(installation.absolutePath());
        if (!require(bool(bambu) && bambu->loginRegion() == QLatin1String(test.preference),
                     "the saved Bambu region did not become the SDK's startup region"))
            return false;
        auto* browser = bambu.get();
        PrinterQtFacade facade(std::make_unique<FixturePrinterAgent>("discovered"), std::move(bambu), nullptr);
        QCoreApplication::processEvents();
        if (test.signedIn && !waitForCloud(facade, PrinterQtFacade::DiscoveryReady))
            return false;
        const auto bambuAccount = account(facade, "bambu");
        const QString deviceId = bambuDeviceId(facade);
        if (!require(facade.signedIn() == test.signedIn && browser->authorizationUrl().isEmpty()
                     && bambuAccount.value("state").toInt() ==
                        (test.signedIn ? PrinterQtFacade::SignedIn : PrinterQtFacade::SignedOut)
                     && bambuAccount.value("cloudState").toInt() ==
                        (test.signedIn ? PrinterQtFacade::DiscoveryReady : PrinterQtFacade::DiscoveryIdle)
                     && (test.signedIn ? bambuAccount.value("name") == "Fixture" &&
                            deviceId.startsWith("bambu/cloud/") && facade.deviceInfo(deviceId).value("online").toBool()
                        : deviceId.isEmpty()),
                     "the facade did not restore the correct SDK account and devices on startup"))
            return false;
        if (test.signedIn) {
            facade.startDiscovery();
            const QString otherId = "flashforge/lan/ff-online-ready";
            const auto otherDevice = facade.deviceInfo(otherId);
            qputenv("GPLATFORM_BAMBU_TEST_SDK_EXPIRED", "1");
            facade.refreshAccountDevices("bambu");
            if (!require(waitFor([&] { return account(facade, "bambu").value("state").toInt() == PrinterQtFacade::AuthExpired; })
                         && facade.deviceInfo(deviceId).isEmpty() && !otherDevice.isEmpty()
                         && facade.deviceInfo(otherId) == otherDevice,
                         "a restored session did not expire with its own device generation"))
                return false;
        }
        qunsetenv("GPLATFORM_BAMBU_TEST_SDK_EXPIRED");
    }
    if (!writeFile(installation.filePath("preferences.ini"), "[General]\nloginRegion=china\n"))
        return false;
    qputenv("GPLATFORM_BAMBU_TEST_CHINA_ORIGIN", "https://unapproved.example.invalid");
    auto unapproved = BambuPrinterAgent::fromInstallation(installation.absolutePath());
    qunsetenv("GPLATFORM_BAMBU_TEST_CHINA_ORIGIN");
    if (!require(!unapproved, "the saved region allowed startup on an unapproved SDK origin"))
        return false;

    qputenv("GPLATFORM_BAMBU_TEST_RETAINED_REGION", "CN");
    auto bambu = BambuPrinterAgent::fromInstallation(installation.absolutePath());
    qunsetenv("GPLATFORM_BAMBU_TEST_RETAINED_REGION");
    if (!require(bool(bambu), "could not prepare an existing SDK session for the generation check"))
        return false;
    auto* browser = bambu.get();
    PrinterQtFacade facade(std::make_unique<FixturePrinterAgent>("discovered"), std::move(bambu), nullptr);
    facade.loginAccount("bambu", "", "");
    const auto interactiveRequest = browser->authorizationRequest();
    QCoreApplication::processEvents();
    if (!require(!facade.signedIn() && !browser->authorizationUrl().isEmpty()
                 && browser->authorizationRequest() == interactiveRequest
                 && account(facade, "bambu").value("state").toInt() == PrinterQtFacade::SigningIn
                 && bambuDeviceId(facade).isEmpty(),
                 "a queued startup restore replaced an interactive authorization generation"))
        return false;
    return writeFile(installation.filePath("preferences.ini"), "[General]\nloginRegion=global\n");
}

bool webCheck(GPlatform::Printer::PrinterQtFacade& facade, GPlatform::Printer::BambuPrinterAgent& browser,
              const QString& viewFile, BambuWebFixture& fixture)
{
    using GPlatform::Printer::PrinterQtFacade;
    const bool hidden = qEnvironmentVariableIntValue("GPLATFORM_BAMBU_TEST_HIDDEN") == 1;
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("testAuthorization", &browser);
    engine.rootContext()->setContextProperty("testFacade", &facade);
    engine.rootContext()->setContextProperty("testHidden", hidden);
    const auto base = QUrl::fromLocalFile(QFileInfo(viewFile).absolutePath() + "/BambuLoginCheck.qml");
    QQmlComponent component(&engine);
    component.setData(R"(
        import QtQuick
        BambuLoginWindow {
            authorization: testAuthorization
            visible: !testHidden && requestActive
            onCancellationRequested: testFacade.cancelAccountLogin("bambu")
        }
    )", base);
    if (!require(component.isReady(), qPrintable(component.errorString())))
        return false;

    const auto open = [&]() {
        facade.loginAccount("bambu", "", "");
        return std::unique_ptr<QObject>(component.create());
    };

    const auto setPage = [&](const QString& submitScript) {
#if defined(Q_OS_MACOS)
        const QString handler = QStringLiteral("window.webkit?.messageHandlers?.wx");
#else
        const QString handler = QStringLiteral("window.wx");
#endif
        const QString html = QStringLiteral(R"(
            <!doctype html><title>Fixture</title>
            <script>
            const nativeHandler = %2;
            const agent = navigator.userAgent;
            if (!agent.includes(" GPlatform/0.0.6 ") || !agent.includes(" BBL-Slicer/v02.08.01.55 ")
                || !agent.includes(" BBL-Language/zh")) {
                document.title = "Fixture: desktop compatibility or client identity is missing";
            } else if (!nativeHandler || nativeHandler !== window.wx) {
                document.title = "Fixture: wx native handler is missing";
            } else {
            window.addEventListener("message", function(event) {
                if (event.origin !== window.location.origin || event.source !== window
                    || event.data.command !== "studio_bambu_userlogin") return;
                document.title = "GPlatform fixture bridge ready";
                %1
            });
            nativeHandler.postMessage(JSON.stringify({command: "get_login_cmd"}));
            }
            </script>
        )").arg(submitScript, handler);
        fixture.setHtml(html);
    };

    setPage({});
    auto window = open();
    if (!require(bool(window), qPrintable(component.errorString())))
        return false;
    auto* view = window->findChild<QObject*>("bambuAuthorizationWebView");
    if (!require(view != nullptr, "the production Qt WebEngineView did not load fixture HTML"))
        return false;
    auto* profile = view->property("profile").value<QObject*>();
    if (!require(profile && profile->property("offTheRecord").toBool(), "authorization did not use an off-record profile"))
        return false;
    QEventLoop wait;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &wait, &QEventLoop::quit);
    QObject::connect(view, SIGNAL(titleChanged()), &wait, SLOT(quit()));
    const QString expectedTitle = "GPlatform fixture bridge ready";
    timeout.start(8000);
    while (timeout.isActive() && view->property("title").toString() != expectedTitle)
        wait.exec();
    if (!require(view->property("title").toString() == expectedTitle,
                 "the embedded main-frame get_login_cmd round trip did not complete")) {
        std::cerr << "Final webpage title: " << view->property("title").toString().toStdString()
                  << " and error: " << window->property("loadError").toString().toStdString() << '\n';
        return false;
    }

    const auto requestAgent = fixture.signInUserAgent();
    if (!require(requestAgent.startsWith("Mozilla/") && requestAgent.contains(" GPlatform/0.0.6 ")
                 && requestAgent.contains(" BBL-Slicer/v02.08.01.55 ") && requestAgent.contains(" BBL-Language/zh"),
                 "the sign-in HTTP request did not carry both the compatibility marker and the GPlatform identity"))
        return false;

    if (hidden) {
        if (!require(!window->property("visible").toBool(), "the hidden WebEngine check showed a window"))
            return false;
        facade.cancelAccountLogin("bambu");
    } else {
        auto* nativeWindow = qobject_cast<QWindow*>(window.get());
        auto* cancel = window->findChild<QQuickItem*>("bambuAuthorizationCancel");
        if (!require(nativeWindow && cancel && QTest::qWaitForWindowExposed(nativeWindow),
                     "the user-visible Cancel control or its window is missing"))
            return false;
        const auto center = cancel->mapToScene(QPointF(cancel->width() / 2, cancel->height() / 2));
        QTest::mouseClick(nativeWindow, Qt::LeftButton, Qt::NoModifier, center.toPoint());
        if (!require(account(facade, "bambu").value("state").toInt() == PrinterQtFacade::AuthCancelled
                     && !facade.signedIn() && browser.authorizationUrl().isEmpty() && !nativeWindow->isVisible(),
                     "clicking Cancel did not close the active WebEngine authorization"))
            return false;
        window.reset();

        window = open();
        nativeWindow = qobject_cast<QWindow*>(window.get());
        if (!require(nativeWindow && QTest::qWaitForWindowActive(nativeWindow), "the replacement window did not receive focus"))
            return false;
        QTest::keyClick(nativeWindow, Qt::Key_Escape);
        if (!require(!nativeWindow->isVisible() && browser.authorizationUrl().isEmpty()
                     && account(facade, "bambu").value("state").toInt() == PrinterQtFacade::AuthCancelled,
                     "Escape did not close the active WebEngine authorization"))
            return false;
    }
    window.reset();

    const QString submit = QStringLiteral(R"(
        window.wx.postMessage(JSON.stringify({command: "autotest_token", data: {token: "fixture-test"}}));
        window.wx.postMessage(JSON.stringify({command: "user_ticket_login", data: {ticket: "fixture+ticket%=1"}}));
    )");
    setPage(submit);
    window = open();
    if (!require(bool(window), "the replacement fixture view did not load"))
        return false;
    QSignalSpy cancellation(window.get(), SIGNAL(cancellationRequested()));
    QObject::connect(&facade, &PrinterQtFacade::authChanged, &wait, &QEventLoop::quit);
    timeout.start(8000);
    while (timeout.isActive() && bambuDeviceId(facade).isEmpty())
        wait.exec();
    auto* nativeWindow = qobject_cast<QWindow*>(window.get());
    if (!require(facade.signedIn() && !bambuDeviceId(facade).isEmpty() && browser.authorizationUrl().isEmpty()
                 && nativeWindow && !nativeWindow->isVisible() && cancellation.isEmpty(),
                 "the web page did not complete the upstream ticket exchange and device refresh"))
        return false;
    window.reset();
    facade.logoutAccount("bambu");
    return require(waitFor([&] { return !facade.signedIn(); }) && bambuDeviceId(facade).isEmpty(),
                   "sign-out after Qt WebEngine authorization retained cloud devices");
}
#endif

} // namespace

int main(int argc, char* argv[]) {
    std::unique_ptr<QCoreApplication> app;
#ifdef GPLATFORM_TEST_BAMBU_WEBENGINE
    const bool web = argc == 5 && std::string_view(argv[2]) == "--web";
    if (web) {
        QtWebEngineQuick::initialize();
        app = std::make_unique<QGuiApplication>(argc, argv);
        QGuiApplication::setQuitOnLastWindowClosed(false);
    }
#endif
    if (!app)
        app = std::make_unique<QCoreApplication>(argc, argv);
    QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
    if (app->arguments().size() < 2)
        return EXIT_FAILURE;

    using GPlatform::Printer::BambuPrinterAgent;
    using GPlatform::Printer::FixturePrinterAgent;
    using GPlatform::Printer::PrinterQtFacade;

    QString fixtureOrigin = "https://vendor.example.invalid";
#ifdef GPLATFORM_TEST_BAMBU_WEBENGINE
    std::unique_ptr<BambuWebFixture> webFixture;
    if (web) {
        webFixture = std::make_unique<BambuWebFixture>();
        if (!require(webFixture->start(app->arguments().at(4)), "could not start the test TLS endpoint"))
            return EXIT_FAILURE;
        fixtureOrigin = webFixture->origin();
        qputenv("GPLATFORM_BAMBU_TEST_ORIGIN", fixtureOrigin.toUtf8());
    }
#endif

    const bool lan = app->arguments().value(2) == "--lan";
    const QDir installation(app->arguments().at(1));
    QTemporaryDir missing;
    if (!require(missing.isValid() && !BambuPrinterAgent::fromInstallation(missing.path()),
                 "missing SDK deployment exposed an account source"))
        return EXIT_FAILURE;

    if (!require(writeFile(installation.filePath("integration.json"),
        QStringLiteral(R"({"pluginVersion":"02.08.04","region":"US","certificate":"fixture.cer","userAgent":"GPlatform/0.0.6","origin":"%1","chinaOrigin":"https://china.vendor.example.invalid","headers":{"X-BBL-Client-Name":"GPlatform","X-BBL-Client-Version":"00.00.06.00"}})").arg(fixtureOrigin).toUtf8())
        && writeFile(installation.filePath("fixture.cer"), "fixture")
        && writeFile(installation.filePath("preferences.ini"), "[General]\nloginRegion=global\n"),
        "could not write the offline SDK settings"))
        return EXIT_FAILURE;

#ifdef GPLATFORM_TEST_BAMBU_WEBENGINE
    if (!web && !lan && !restoredSessionCheck(installation))
        return EXIT_FAILURE;
    if (!web && !lan && !restartAfterLogoutCheck(installation))
        return EXIT_FAILURE;
    if (!web && !lan && !restartWithPendingBrowserSessionCheck(installation))
        return EXIT_FAILURE;
#endif

    if (lan) {
        qputenv("GPLATFORM_BAMBU_TEST_LAN", "1");
        qputenv("GPLATFORM_BAMBU_TEST_RETAINED_REGION", "US");
        qputenv("GPLATFORM_BAMBU_TEST_DEVICE_RESPONSE", "request-failure");
    }
    auto bambu = BambuPrinterAgent::fromInstallation(installation.absolutePath());
    if (!require(bool(bambu), "the upstream loader did not load the versioned ABI fixture"))
        return EXIT_FAILURE;
    auto* browser = bambu.get();
    PrinterQtFacade facade(std::make_unique<FixturePrinterAgent>("discovered"), std::move(bambu), nullptr);
    if (lan)
        return lanCheck(facade, installation) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (!require(account(facade, "bambu").value("available").toBool()
                 && account(facade, "bambu").value("webAuthorization").toBool()
                 && !account(facade, "flashforge").value("webAuthorization").toBool(),
                 "the facade did not select the host authorization mode per source"))
        return EXIT_FAILURE;

#ifdef GPLATFORM_TEST_BAMBU_WEBENGINE
    if (web)
        return webCheck(facade, *browser, app->arguments().at(3), *webFixture) ? EXIT_SUCCESS : EXIT_FAILURE;
#endif

    facade.refreshDevices();
    const QString otherId = "flashforge/lan/ff-online-ready";
    const auto otherDevice = facade.deviceInfo(otherId);
    if (!require(!otherDevice.isEmpty(), "the primary source fixture was not discovered"))
        return EXIT_FAILURE;

    const QString origin = QStringLiteral("https://vendor.example.invalid");
    const QString chinaOrigin = QStringLiteral("https://china.vendor.example.invalid");
    const QString ticket = QStringLiteral(R"({"command":"user_ticket_login","data":{"ticket":"fixture+ticket%=1"}})");
    const QString autotest = QStringLiteral(R"({"command":"autotest_token","data":{"token":"fixture-test"}})");
    const QString getCommand = QStringLiteral(R"({"command":"get_login_cmd"})");

    qputenv("GPLATFORM_BAMBU_TEST_CHINA_ORIGIN", "https://unapproved.example.invalid");
    const bool acceptedUnapprovedRegion = facade.setBambuLoginRegion("china");
    qunsetenv("GPLATFORM_BAMBU_TEST_CHINA_ORIGIN");
    if (!require(!acceptedUnapprovedRegion && browser->authorizationOrigin() == origin
                 && account(facade, "bambu").value("loginRegion") == "global",
                 "the SDK's unapproved regional origin was accepted"))
        return EXIT_FAILURE;

    facade.loginAccount("flashforge", "", "");
    if (!require(account(facade, "flashforge").value("state").toInt() == PrinterQtFacade::SignedOut,
                 "missing credentials were allowed for the primary source"))
        return EXIT_FAILURE;
    facade.loginAccount("bambu", "", "");
    const auto first = browser->authorizationRequest();
    const auto authTimers = facade.findChildren<QTimer*>();
    if (!require(std::none_of(authTimers.cbegin(), authTimers.cend(), [](const QTimer* timer) {
                     return timer->isActive() && timer->interval() == 45000;
                 }), "interactive Bambu authorization started the credential request timeout"))
        return EXIT_FAILURE;
    if (!require(browser->allowsAuthorizationUrl(browser->authorizationUrl())
                 && !browser->allowsAuthorizationUrl(QUrl("https://vendor.example.invalid.evil.test/sign-in"))
                 && browser->receiveMessage("https://vendor.example.invalid.evil.test", getCommand, first).isEmpty()
                 && browser->receiveMessage(origin, getCommand, first)
                       == QStringLiteral("window.postMessage({\"command\":\"studio_bambu_userlogin\"}, '*')"),
                 "origin validation or upstream login command mismatch"))
        return EXIT_FAILURE;

    browser->receiveMessage(origin, autotest, first);
    browser->receiveMessage(origin, ticket, first);
    if (!require(browser->authorizationUrl().isEmpty() && !facade.signedIn(),
                 "the SDK adopted a session before the modal was closed"))
        return EXIT_FAILURE;
    if (!require(facade.setBambuLoginRegion("china")
                 && account(facade, "bambu").value("loginRegion") == "china",
                 "the regional choice did not cancel the old request and switch the SDK"))
        return EXIT_FAILURE;
    facade.loginAccount("bambu", "", "");
    const auto second = browser->authorizationRequest();
    browser->receiveMessage(origin, autotest, first);
    browser->receiveMessage(origin, ticket, first);
    QCoreApplication::processEvents();
    if (!require(first != second && !facade.signedIn() && browser->authorizationOrigin() == chinaOrigin
                 && browser->allowsAuthorizationUrl(browser->authorizationUrl())
                 && !browser->allowsAuthorizationUrl(QUrl(origin + "/sign-in")),
                 "a late result crossed into the replacement request"))
        return EXIT_FAILURE;

    browser->receiveMessage(chinaOrigin, autotest, second);
    browser->receiveMessage(chinaOrigin, ticket, second);
    if (!require(waitForCloud(facade, PrinterQtFacade::DiscoveryReady), "login device refresh did not complete"))
        return EXIT_FAILURE;
    const auto deviceId = bambuDeviceId(facade);
    const auto device = facade.deviceInfo(deviceId);
    if (!require(facade.signedIn() && account(facade, "bambu").value("name") == "Fixture"
                 && deviceId.startsWith("bambu/cloud/") && deviceId.endsWith("/fixture-device")
                 && device.value("sourceKey") == "bambu" && device.value("model") == "Fixture model"
                 && device.value("online").toBool() && facade.deviceInfo(otherId) == otherDevice,
                 "the SDK did not confirm the exact ticket payload or devices crossed sources"))
        return EXIT_FAILURE;

    qputenv("GPLATFORM_BAMBU_TEST_DEVICE_RESPONSE", "keyed-list");
    facade.refreshAccountDevices("bambu");
    if (!require(waitForCloud(facade, PrinterQtFacade::DiscoveryReady)
                 && facade.deviceInfo(deviceId) == device,
                 "the SDK's keyed device collection was not read as in Orca"))
        return EXIT_FAILURE;

    for (const char* response : {"request-failure", "invalid-json", "missing-list", "nested-list", "null-list",
                                 "success-envelope", "alternate-list", "invalid-list", "invalid-row",
                                 "missing-id", "empty-id", "invalid-field"}) {
        qputenv("GPLATFORM_BAMBU_TEST_DEVICE_RESPONSE", response);
        facade.refreshAccountDevices("bambu");
        if (!require(waitForCloud(facade, PrinterQtFacade::DiscoveryError), "invalid list did not finish with an error"))
            return EXIT_FAILURE;
        const auto cachedDevice = facade.deviceInfo(deviceId);
        if (!require(account(facade, "bambu").value("cloudState").toInt() == PrinterQtFacade::DiscoveryError
                     && !cachedDevice.isEmpty() && !cachedDevice.value("online").toBool()
                     && facade.signedIn() && facade.deviceInfo(otherId) == otherDevice,
                     "a cloud device error changed account state or did not mark cached devices offline"))
            return EXIT_FAILURE;
    }
    qputenv("GPLATFORM_BAMBU_TEST_DEVICE_RESPONSE", "empty-array");
    facade.refreshAccountDevices("bambu");
    const bool empty = waitForCloud(facade, PrinterQtFacade::DiscoveryEmpty);
    qunsetenv("GPLATFORM_BAMBU_TEST_DEVICE_RESPONSE");
    if (!require(empty
                 && facade.deviceInfo(deviceId).isEmpty() && facade.signedIn(),
                 "a valid empty device list was treated as a failure"))
        return EXIT_FAILURE;
    facade.refreshAccountDevices("bambu");
    if (!require(waitForCloud(facade, PrinterQtFacade::DiscoveryReady)
                 && facade.deviceInfo(deviceId) == device,
                 "a successful refresh after errors did not restore the device"))
        return EXIT_FAILURE;

    qputenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE", "1");
    const bool failedSwitch = facade.setBambuLoginRegion("global") && waitFor([&] {
        return !account(facade, "bambu").value("logoutPending").toBool();
    });
    qunsetenv("GPLATFORM_BAMBU_TEST_LOGOUT_FAILURE");
    if (!require(failedSwitch && facade.signedIn() && facade.deviceInfo(deviceId) == device
                 && account(facade, "bambu").value("loginRegion") == "china"
                 && !account(facade, "bambu").value("error").toString().isEmpty(),
                 "an unconfirmed sign-out lost the account or switched region"))
        return EXIT_FAILURE;
    facade.refreshAccountDevices("bambu");
    if (!require(account(facade, "bambu").value("cloudState").toInt() == PrinterQtFacade::DiscoveryScanning
                 && facade.setBambuLoginRegion("global")
                 && waitFor([&] { return account(facade, "bambu").value("loginRegion") == "global"; })
                 && !facade.signedIn()
                 && account(facade, "bambu").value("loginRegion") == "global" && facade.deviceInfo(deviceId).isEmpty()
                 && facade.deviceInfo(otherId) == otherDevice
                 && !account(facade, "bambu").value("logoutPending").toBool(),
                 "switching away from an active region did not isolate account-scoped devices"))
        return EXIT_FAILURE;
#ifdef GPLATFORM_TEST_BAMBU_WEBENGINE
    if (!browserCallbackCheck(facade, *browser, origin, installation))
        return EXIT_FAILURE;
#endif
    return EXIT_SUCCESS;
}
