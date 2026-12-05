// SPDX-License-Identifier: AGPL-3.0-only
// Adapted from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
// src/slic3r/GUI/WebUserLoginDialog.cpp and GUI_App.cpp
#include "WebUserLoginDialog.hpp"
#include "BBLCloudServiceAgent.hpp"

#include <QPointer>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDesktopServices>
#include <QFile>
#include <QSaveFile>
#include <QTcpSocket>
#include <QUrlQuery>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>
#include <utility>

namespace Slic3r {

using nlohmann::json;

namespace {

constexpr auto localhost = "http://localhost:";
constexpr auto defaultPort = "13618";
constexpr qint64 maxHeaders = 8192;

QString singleParameter(const QUrlQuery& query, const QString& name)
{
    const auto values = query.allQueryItemValues(name, QUrl::FullyEncoded);
    return values.size() == 1 ? QUrl::fromPercentEncoding(values.front().toUtf8()) : QString{};
}

QString authorizationState(const QUrlQuery& query)
{
    const auto alternate = QStringLiteral("orca_state");
    const auto standard = QStringLiteral("state");
    if (query.hasQueryItem(alternate) && query.hasQueryItem(standard))
        return {};
    return singleParameter(query, query.hasQueryItem(alternate) ? alternate : standard);
}

QByteArray browserReply(bool success, QUrl redirect = {})
{
    constexpr auto headers = "\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n";
    if (!redirect.isEmpty()) {
        QUrlQuery query(redirect);
        query.removeAllQueryItems(QStringLiteral("result"));
        query.addQueryItem(QStringLiteral("result"), success ? QStringLiteral("success") : QStringLiteral("fail"));
        redirect.setQuery(query);
        return QByteArray("HTTP/1.1 302 Found") + headers + "Location: " + redirect.toEncoded()
             + "\r\nContent-Length: 0\r\n\r\n";
    }
    const QByteArray body = success ? "Authentication complete. You can return to GPlatform."
                                    : "Authentication failed. Return to GPlatform and try again.";
    return QByteArray(success ? "HTTP/1.1 200 OK" : "HTTP/1.1 400 Bad Request") + headers
         + "Content-Type: text/plain; charset=utf-8\r\nContent-Length: " + QByteArray::number(body.size())
         + "\r\n\r\n" + body;
}

} // namespace

ZUserLogin::ZUserLogin(QObject* parent, BBLCloudServiceAgent& cloud_agent, QString pending_session_path,
                       std::function<void()> end_modal,
                       std::function<void(const QString&)> show_error,
                       std::function<bool(const QUrl&)> approved_url,
                       std::function<void(bool)> resume_login,
                       std::function<void(uint64_t, bool)> result)
    : QObject(parent), m_cloud_agent(cloud_agent), m_pendingSessionPath(std::move(pending_session_path)),
      m_end_modal(std::move(end_modal)),
      m_show_error(std::move(show_error)), m_approvedUrl(std::move(approved_url)),
      m_resumeLogin(std::move(resume_login)), m_result(std::move(result)),
      m_loopback(this), m_loopbackDeadline(&m_loopback)
{
    m_loopbackDeadline.setSingleShot(true);
    connect(&m_loopbackDeadline, &QTimer::timeout, this, [this] {
        m_loopbackExpired = true;
        m_adoptionCancelled = true;
        stopLoopback();
        m_show_error({});
    });
    connect(&m_loopback, &QTcpServer::newConnection, this, [this] {
        while (auto* socket = m_loopback.nextPendingConnection()) {
            const auto requestId = m_request_id;
            if (m_loopback.findChildren<QTcpSocket*>(QString(), Qt::FindDirectChildrenOnly).size() > 8) {
                delete socket;
                continue;
            }
            socket->setReadBufferSize(maxHeaders);
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            auto* headerTimeout = new QTimer(socket);
            headerTimeout->setSingleShot(true);
            connect(headerTimeout, &QTimer::timeout, socket, [socket] { socket->abort(); socket->deleteLater(); });
            headerTimeout->start(5000);
            const auto read = [this, socket, requestId, headerTimeout] {
                const auto bytes = socket->peek(maxHeaders);
                if (bytes.contains("\r\n\r\n") || bytes.size() == maxHeaders) {
                    headerTimeout->stop();
                    socket->disconnect(this);
                    socket->readAll();
                    handleLoopback(*socket, bytes, requestId);
                }
            };
            connect(socket, &QTcpSocket::readyRead, this, read);
            read();
        }
    });
}

void ZUserLogin::begin(uint64_t request_id)
{
    cancel();
    m_request_id = request_id;
}

void ZUserLogin::cancel()
{
    m_adoptionCancelled = true;
    m_request_id = 0;
    m_finishing = false;
    m_AutotestToken.clear();
    stopLoopback();
    m_loopbackExpired = false;
    m_preferredPort = 0;
    m_callbackPath.clear();
}

bool ZUserLogin::hasPendingSession() const
{
    return QFile::exists(m_pendingSessionPath);
}

bool ZUserLogin::clearPendingSession()
{
    if (!hasPendingSession())
        return true;
    const int result = m_cloud_agent.user_logout(true);
    if (result == 0 && !m_cloud_agent.is_user_login() && QFile::remove(m_pendingSessionPath))
        return true;
    BOOST_LOG_TRIVIAL(warning) << "Bambu discarded browser session could not be cleared";
    return false;
}

void ZUserLogin::discardPendingSession()
{
    if (!m_sdkWorker || m_externalSdkBusy)
        return;
    m_externalSdkBusy = true;
    QMetaObject::invokeMethod(m_sdkWorker, [this] {
        const bool cleared = clearPendingSession();
        QMetaObject::invokeMethod(this, [this, cleared] {
            m_externalSdkBusy = false;
            m_resumeLogin(cleared);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void ZUserLogin::drainSdk()
{
    if (m_sdkWorker) {
        QMetaObject::invokeMethod(m_sdkWorker, [this] {
            // Runs after any adoption already in the SDK. A failed cleanup leaves the marker for restart.
            clearPendingSession();
        }, Qt::BlockingQueuedConnection);
    }
}

bool ZUserLogin::startLoopback()
{
    if (m_loopback.isListening())
        return true;
    if (m_loopbackExpired || !m_loopback.listen(QHostAddress::LocalHost, m_preferredPort))
        return false;
    if (!m_preferredPort && m_loopback.serverPort() == m_previousPort) {
        m_loopback.close();
        if (!m_loopback.listen(QHostAddress::LocalHost) || m_loopback.serverPort() == m_previousPort) {
            m_loopback.close();
            return false;
        }
    }
    m_loopbackDeadline.start(10 * 60 * 1000);
    return true;
}

void ZUserLogin::closeListener()
{
    if (m_loopback.isListening()) {
        m_previousPort = m_loopback.serverPort();
        m_loopback.close();
    }
    m_browserLaunched = false;
    m_expectedState.clear();
    const auto sockets = m_loopback.findChildren<QTcpSocket*>(QString(), Qt::FindDirectChildrenOnly);
    for (auto* socket : sockets) {
        socket->abort();
        socket->deleteLater();
    }
}

void ZUserLogin::stopLoopback()
{
    closeListener();
    m_loopbackDeadline.stop();
    if (m_externalSocket) {
        m_externalSocket->abort();
        m_externalSocket->deleteLater();
        m_externalSocket.clear();
    }
}

QString ZUserLogin::OnScriptMessage(uint64_t request_id, const std::string& str_input)
{
    if (!request_id || request_id != m_request_id || m_finishing || m_externalSdkBusy)
        return {};

    try {
        json j = json::parse(str_input);
        const std::string strCmd = j["command"];

        if (strCmd == "get_login_cmd") {
            BOOST_LOG_TRIVIAL(info) << "Bambu authorization received the page handshake";
            const std::string login_cmd = m_cloud_agent.build_login_cmd();
            if (login_cmd.empty()) {
                finish(request_id, {});
                return {};
            }
            if (!m_loopback.isListening()) {
                const auto config = json::parse(login_cmd, nullptr, false);
                if (config.is_object() && config.contains("pkce") && config["pkce"].is_object()) {
                    const auto& pkce = config["pkce"];
                    const auto port = pkce.value("loopback_port", json{});
                    bool validPort = false;
                    m_preferredPort = QString::fromStdString(port.is_string() ? port.get<std::string>() : port.dump())
                                          .toUShort(&validPort);
                    const auto uri = pkce.value("redirect_uri", json{});
                    if (uri.is_string()) {
                        const QUrl redirect(QString::fromStdString(uri.get<std::string>()));
                        if (redirect.scheme() == QStringLiteral("http") &&
                            (redirect.host() == QStringLiteral("localhost") || redirect.host() == QStringLiteral("127.0.0.1"))) {
                            if (!validPort && redirect.port() > 0)
                                m_preferredPort = redirect.port();
                            m_callbackPath = redirect.path();
                        }
                    }
                }
            }
            return QStringLiteral("window.postMessage(") + QString::fromStdString(login_cmd)
                 + QStringLiteral(", '*')");
        }
        if (strCmd == "autotest_token")
            m_AutotestToken = j["data"]["token"];

        if (strCmd == "user_ticket_login") {
            BOOST_LOG_TRIVIAL(info) << "Bambu authorization received the embedded ticket event";
            if (!j.contains("data") || !j["data"].is_object() || !j["data"].contains("ticket")) {
                m_show_error({});
                return {};
            }

            std::string ticket = j["data"]["ticket"].get<std::string>();

            const auto login = exchangeTicket(ticket, true);
            if (login.empty()) {
                m_show_error({});
                return {};
            }
            finish(request_id, login);
        } else if (strCmd == "user_login") {
            BOOST_LOG_TRIVIAL(info) << "Bambu authorization received the embedded login event";
            j["data"]["autotest_token"] = m_AutotestToken;
            finish(request_id, j.dump());
        } else if (strCmd == "get_localhost_url") {
            const auto sequence = j.at("sequence_id").get<std::string>();
            if (!startLoopback()) {
                m_show_error({});
                return {};
            }
            const json reply{{"command", "get_localhost_url"}, {"sequence_id", sequence},
                             {"response", {{"base_url", localhost + std::to_string(m_loopback.serverPort())},
                                           {"result", "success"}}}};
            return QStringLiteral("window.postMessage(") + QString::fromStdString(reply.dump()) + QStringLiteral(")");
        } else if (strCmd == "thirdparty_login" || strCmd == "new_webpage") {
            auto address = QString::fromStdString(j.at("data").at("url").get<std::string>());
            if (!m_approvedUrl(QUrl(address, QUrl::StrictMode)))
                return {};
            if (strCmd == "thirdparty_login") {
                const auto state = authorizationState(QUrlQuery(QUrl(address)));
                if (state.isEmpty()) {
                    stopLoopback();
                    m_show_error(QCoreApplication::translate(
                        "BambuPrinterAgent", "Browser sign-in requires a verifiable state. Continue signing in here."));
                    return {};
                }
                if (m_browserLaunched || !startLoopback())
                    return {};
                for (const auto* prefix : {localhost, "http://127.0.0.1:", "http%3A%2F%2Flocalhost%3A",
                                           "http%3A%2F%2F127.0.0.1%3A"})
                    address.replace(QString::fromLatin1(prefix) + QLatin1String(defaultPort),
                                    QString::fromLatin1(prefix) + QString::number(m_loopback.serverPort()));
                m_expectedState = state;
                m_browserLaunched = true;
            }
            if (!QDesktopServices::openUrl(QUrl(address, QUrl::StrictMode))) {
                if (strCmd == "thirdparty_login")
                    stopLoopback();
                m_show_error({});
            }
        }
    } catch (const std::exception&) {
        m_show_error({});
        finish(request_id, {});
    }
    return {};
}

void ZUserLogin::handleLoopback(QTcpSocket& socket, const QByteArray& headers, uint64_t requestId)
{
    const auto complete = [&socket](const QByteArray& reply) {
        socket.write(reply);
        socket.disconnectFromHost();
    };
    const auto lines = headers.split('\n');
    const auto request = lines.front().trimmed().split(' ');
    const QByteArray port = QByteArray::number(m_loopback.serverPort());
    int localHosts = 0;
    int hostHeaders = 0;
    for (const auto& line : lines) {
        if (line.toLower().startsWith("host:")) {
            ++hostHeaders;
            const auto host = line.mid(5).trimmed().toLower();
            if (host == "localhost:" + port || host == "127.0.0.1:" + port)
                ++localHosts;
        }
    }
    if (!m_browserLaunched || m_finishing || requestId != m_request_id || hostHeaders != 1 || localHosts != 1 ||
        !headers.contains("\r\n\r\n") || request.size() != 3 || request[0] != "GET" ||
        !request[1].startsWith('/') || request[1].startsWith("//") ||
        (request[2] != "HTTP/1.1" && request[2] != "HTTP/1.0")) {
        complete(browserReply(false));
        return;
    }

    const auto target = QUrl::fromEncoded(request[1], QUrl::StrictMode);
    if (!target.isValid() || target.hasFragment() || (!m_callbackPath.isEmpty() && target.path() != m_callbackPath)) {
        complete(browserReply(false));
        return;
    }
    const QUrlQuery query(target);
    const auto ticket = singleParameter(query, QStringLiteral("ticket"));
    const auto code = singleParameter(query, QStringLiteral("code"));
    const auto state = authorizationState(query);
    if (m_expectedState.isEmpty() || state != m_expectedState) {
        complete(browserReply(false));
        return;
    }
    std::string login;
    QUrl redirect;
    if (query.hasQueryItem(QStringLiteral("code")) && !query.hasQueryItem(QStringLiteral("ticket"))) {
        if (!code.isEmpty()) {
            login = json{{"command", "user_login"},
                         {"data", {{"code", code.toStdString()}, {"state", state.toStdString()}}}}.dump();
        }
    } else if (!ticket.isEmpty() && !query.hasQueryItem(QStringLiteral("code"))) {
        redirect = QUrl(singleParameter(query, QStringLiteral("redirect_url")), QUrl::StrictMode);
        if (m_approvedUrl(redirect) && m_sdkWorker) {
            exchangeBrowserTicket(requestId, ticket.toStdString(), redirect, socket);
            return;
        }
    }
    if (login.empty()) {
        complete(browserReply(false));
        return;
    }

    socket.setParent(this);
    m_externalSocket = &socket;
    closeListener();
    adoptBrowserSession(requestId, std::move(login), {});
}

void ZUserLogin::exchangeBrowserTicket(uint64_t requestId, std::string ticket, QUrl redirect, QTcpSocket& socket)
{
    socket.setParent(this);
    m_externalSocket = &socket;
    m_externalSdkBusy = true;
    closeListener();
    // Keep the request deadline and dialog active while the SDK reads the ticket and profile.
    QMetaObject::invokeMethod(m_sdkWorker, [this, requestId, ticket = std::move(ticket), redirect = std::move(redirect)] {
        auto login = exchangeTicket(ticket, false);
        QMetaObject::invokeMethod(this, [this, requestId, login = std::move(login), redirect] {
            m_externalSdkBusy = false;
            if (requestId != m_request_id) {
                m_resumeLogin(true);
                return;
            }
            if (m_loopbackExpired)
                return;
            if (m_loopbackDeadline.remainingTime() <= 0) {
                m_loopbackExpired = true;
                stopLoopback();
                m_show_error({});
                return;
            }
            if (login.empty()) {
                if (m_externalSocket) {
                    m_externalSocket->write(browserReply(false));
                    m_externalSocket->disconnectFromHost();
                    m_externalSocket.clear();
                }
                m_loopbackDeadline.stop();
                m_show_error({});
                return;
            }
            adoptBrowserSession(requestId, std::move(login), redirect);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void ZUserLogin::adoptBrowserSession(uint64_t requestId, std::string login, QUrl redirect)
{
    if (!m_sdkWorker)
        return;
    const QDeadlineTimer deadline(qMax(0, m_loopbackDeadline.remainingTime()));
    m_adoptionCancelled = false;
    m_externalSdkBusy = true;
    QMetaObject::invokeMethod(m_sdkWorker, [this, requestId, login = std::move(login), redirect, deadline] {
        bool authorized = false;
        if (!m_adoptionCancelled && !deadline.hasExpired()) {
            // Persist before the SDK can change its stored account. Only a current GUI result
            // can confirm it. Failed cleanup leaves the marker to block startup restoration.
            QSaveFile marker(m_pendingSessionPath);
            if (marker.open(QIODevice::WriteOnly) && marker.write("pending\n") == 8 && marker.commit()) {
                if (!m_adoptionCancelled && !deadline.hasExpired()) {
                    authorized = m_cloud_agent.change_user(login) == 0 && m_cloud_agent.is_user_login()
                                 && !m_cloud_agent.get_user_id().empty();
                } else {
                    QFile::remove(m_pendingSessionPath);
                }
            } else {
                BOOST_LOG_TRIVIAL(warning) << "Bambu browser session could not be marked pending";
            }
        }
        QMetaObject::invokeMethod(this, [this, requestId, redirect, deadline, authorized] {
            m_externalSdkBusy = false;
            if (requestId != m_request_id || m_loopbackExpired || deadline.hasExpired()) {
                discardPendingSession();
                return;
            }
            const bool accepted = authorized && QFile::remove(m_pendingSessionPath);
            if (!accepted && hasPendingSession())
                discardPendingSession();
            BOOST_LOG_TRIVIAL(info) << (accepted ? "Bambu SDK confirmed the browser login"
                                                 : "Bambu SDK browser session was not adopted");
            const auto response = m_externalSocket;
            m_externalSocket.clear();
            if (response) {
                response->write(browserReply(accepted, redirect));
                response->disconnectFromHost();
            }
            cancel();
            m_end_modal();
            m_result(requestId, accepted);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

std::string ZUserLogin::exchangeTicket(const std::string& ticket, bool embedded)
{
    unsigned int token_http_code = 0;
    std::string  token_body;
    int          token_result = m_cloud_agent.get_my_token(ticket, &token_http_code, &token_body);
    if (token_result != 0) {
        BOOST_LOG_TRIVIAL(warning) << "Bambu get_my_token failed, http_code=" << token_http_code;
        return {};
    }

    std::string access_token;
    std::string refresh_token;
    std::string expires_in_str;
    std::string refresh_expires_in_str;
    try {
        json token_j = json::parse(token_body);
        if (token_j.contains("accessToken"))
            access_token = token_j["accessToken"].get<std::string>();
        if (token_j.contains("refreshToken"))
            refresh_token = token_j["refreshToken"].get<std::string>();
        if (token_j.contains("expiresIn"))
            expires_in_str = std::to_string(token_j["expiresIn"].get<double>());
        if (token_j.contains("refreshExpiresIn"))
            refresh_expires_in_str = std::to_string(token_j["refreshExpiresIn"].get<double>());
    } catch (...) {
        return {};
    }

    if (access_token.empty()) {
        return {};
    }

    unsigned int profile_http_code = 0;
    std::string  profile_body;
    int          profile_result = m_cloud_agent.get_my_profile(access_token, &profile_http_code, &profile_body);
    if (profile_result != 0) {
        BOOST_LOG_TRIVIAL(warning) << "Bambu get_my_profile failed, http_code=" << profile_http_code;
        return {};
    }

    std::string user_id;
    std::string user_name;
    std::string user_account;
    std::string user_avatar;
    try {
        json user_j = json::parse(profile_body);
        if (user_j.contains("uidStr"))
            user_id = user_j["uidStr"].get<std::string>();
        if (user_j.contains("name"))
            user_name = user_j["name"].get<std::string>();
        if (user_j.contains("avatar"))
            user_avatar = user_j["avatar"].get<std::string>();
        if (user_j.contains("account"))
            user_account = user_j["account"].get<std::string>();
    } catch (...) {
        BOOST_LOG_TRIVIAL(warning) << "embedded_login: profile JSON parse failed";
    }

    json login_j;
    if (embedded) {
        login_j["command"] = "user_login";
        login_j["data"]["autotest_token"] = m_AutotestToken;
    }
    login_j["data"]["refresh_token"]     = refresh_token;
    login_j["data"]["token"]             = access_token;
    login_j["data"]["expires_in"]        = expires_in_str;
    login_j["data"]["refresh_expires_in"] = refresh_expires_in_str;
    login_j["data"]["user"]["uid"]       = user_id;
    login_j["data"]["user"]["name"]      = user_name;
    login_j["data"]["user"]["account"]   = user_account;
    login_j["data"]["user"]["avatar"]    = user_avatar;
    return login_j.dump();
}

void ZUserLogin::finish(uint64_t request_id, const std::string& message_json)
{
    m_finishing = true;
    stopLoopback();
    const QPointer<ZUserLogin> receiver(this);
    const auto end_modal = m_end_modal;
    end_modal();
    if (!receiver)
        return;
    // GUI_App::handle_script_message runs after the modal view ends.
    QMetaObject::invokeMethod(this, [this, request_id, message_json] {
        if (m_request_id != request_id)
            return;
        cancel();
        if (message_json.empty()) {
            BOOST_LOG_TRIVIAL(info) << "Bambu authorization ended before calling the SDK";
            m_result(request_id, false);
            return;
        }
        const bool signed_in = m_cloud_agent.change_user(message_json) == 0 && m_cloud_agent.is_user_login()
                               && !m_cloud_agent.get_user_id().empty();
        BOOST_LOG_TRIVIAL(info) << (signed_in ? "Bambu SDK confirmed the login" : "Bambu SDK did not confirm the login");
        m_result(request_id, signed_in);
    }, Qt::QueuedConnection);
}

} // namespace Slic3r
