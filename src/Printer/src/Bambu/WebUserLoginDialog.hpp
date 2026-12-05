// SPDX-License-Identifier: AGPL-3.0-only
// Adapted from OrcaSlicer v2.5.3 (40c05129f566f3aef354ef4f9a6b3761fc678365).
// src/slic3r/GUI/WebUserLoginDialog.cpp and GUI_App.cpp
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTcpServer>
#include <QTimer>
#include <QUrl>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace Slic3r {

class BBLCloudServiceAgent;

// Host for the embedded Bambu page's script messages. The view must restrict
// messages to the approved Bambu origin and close before SDK session adoption.
class ZUserLogin : public QObject {
public:
    ZUserLogin(QObject* parent, BBLCloudServiceAgent& cloud_agent, QString pending_session_path,
               std::function<void()> end_modal,
               std::function<void(const QString&)> show_error,
               std::function<bool(const QUrl&)> approved_url,
               std::function<void(bool)> resume_login,
               std::function<void(uint64_t, bool)> result);

    void setSdkWorker(QObject* worker) { m_sdkWorker = worker; }
    bool externalSdkBusy() const { return m_externalSdkBusy; }
    bool hasPendingSession() const;
    void discardPendingSession();
    void drainSdk();
    void begin(uint64_t request_id);
    void cancel();
    QString OnScriptMessage(uint64_t request_id, const std::string& message);

private:
    bool startLoopback();
    void closeListener();
    void stopLoopback();
    void handleLoopback(QTcpSocket& socket, const QByteArray& headers, uint64_t requestId);
    std::string exchangeTicket(const std::string& ticket, bool embedded);
    void exchangeBrowserTicket(uint64_t requestId, std::string ticket, QUrl redirect, QTcpSocket& socket);
    void adoptBrowserSession(uint64_t requestId, std::string login, QUrl redirect);
    bool clearPendingSession();
    void finish(uint64_t request_id, const std::string& message_json);
    BBLCloudServiceAgent& m_cloud_agent;
    const QString m_pendingSessionPath;
    const std::function<void()> m_end_modal;
    const std::function<void(const QString&)> m_show_error;
    const std::function<bool(const QUrl&)> m_approvedUrl;
    const std::function<void(bool)> m_resumeLogin;
    const std::function<void(uint64_t, bool)> m_result;
    uint64_t m_request_id{0};
    bool m_finishing{false};
    std::string m_AutotestToken;
    QTcpServer m_loopback;
    QTimer m_loopbackDeadline;
    QObject* m_sdkWorker{nullptr};
    QPointer<QTcpSocket> m_externalSocket;
    bool m_externalSdkBusy{false};
    std::atomic_bool m_adoptionCancelled{false};
    bool m_browserLaunched{false};
    bool m_loopbackExpired{false};
    quint16 m_preferredPort{0};
    quint16 m_previousPort{0};
    QString m_callbackPath;
    QString m_expectedState;
};

} // namespace Slic3r
