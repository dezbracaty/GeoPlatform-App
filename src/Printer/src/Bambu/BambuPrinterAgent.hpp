#pragma once

#include "BBLCloudServiceAgent.hpp"
#include "BBLNetworkPlugin.hpp"
#include "Printer/IPrinterAgent.hpp"
#include "WebUserLoginDialog.hpp"

#include <QObject>
#include <QThread>
#include <QUrl>
#include <atomic>
#include <memory>

namespace GPlatform::Printer {

class BambuLanSession;

class BambuPrinterAgent final : public QObject, public PrinterCore::IPrinterAgent {
    Q_OBJECT
    Q_PROPERTY(QUrl authorizationUrl READ authorizationUrl NOTIFY authorizationChanged)
    Q_PROPERTY(QString authorizationOrigin READ authorizationOrigin NOTIFY authorizationChanged)
    Q_PROPERTY(QString authorizationUserAgent READ authorizationUserAgent CONSTANT)
    Q_PROPERTY(QString authorizationError READ authorizationError NOTIFY authorizationChanged)
    Q_PROPERTY(QString authorizationRequest READ authorizationRequest NOTIFY authorizationChanged)

public:
    static std::unique_ptr<BambuPrinterAgent> fromInstallation(const QString& directory);
    ~BambuPrinterAgent() override;

    void setEventSink(EventSink sink) override;
    void initialize() override;
    void shutdown() override;
    PrinterCore::Capabilities capabilities() const override;
    void scan() override;
    void refreshDevices() override;
    void login(const std::string&, const std::string&) override {}
    void login(const std::string&, const std::string&, uint64_t requestId) override;
    void cancelLogin() override;
    void logout() override;
    void selectDevice(const PrinterCore::Device& device) override;
    void provideDeviceAccess(const std::string& credential) override;
    void releaseDevice() override;
    std::vector<std::string> supportedPrintFormats() const override { return {}; }
    void submitJob(const PrinterCore::PrintJob&) override {}
    void controlJob(const std::string&, uint64_t) override {}
    void setCameraStreamEnabled(bool) override {}
    void controlDevice(const PrinterCore::DeviceCommand& command) override;

    QUrl authorizationUrl() const { return m_url; }
    QString authorizationOrigin() const { return m_origin; }
    QString authorizationUserAgent() const { return m_userAgent; }
    QString authorizationError() const { return m_error; }
    QString authorizationRequest() const { return QString::number(m_pendingRequest); }
    QString loginRegion() const;
    bool supportsLoginRegion(const QString& selection) const;
    bool setLoginRegion(const QString& selection);
    bool restoreAccount(uint64_t requestId);
    Q_INVOKABLE bool allowsAuthorizationUrl(const QUrl& url) const;
    Q_INVOKABLE QString receiveMessage(const QString& pageOrigin, const QString& message,
                                       const QString& requestId);

signals:
    void authorizationChanged();

private:
    BambuPrinterAgent(QString directory, QString region, QString origin, QString globalRegion, QString globalOrigin,
                      QString chinaOrigin, QString userAgent,
                      std::map<std::string, std::string> headers);
    void finishLogin(uint64_t requestId, bool authorized);
    void publishLoginResult(uint64_t requestId, std::string accountId);
    void closeAuthorization();
    void publish(const PrinterCore::Event& event);

    Slic3r::BBLNetworkPlugin m_plugin;
    Slic3r::BBLCloudServiceAgent m_cloud;
    Slic3r::ZUserLogin m_login;
    EventSink m_sink;
    const QString m_directory;
    QString m_region;
    QString m_origin;
    const QString m_globalRegion;
    const QString m_globalOrigin;
    const QString m_chinaOrigin;
    const QString m_userAgent;
    QUrl m_url;
    QString m_error;
    uint64_t m_pendingRequest{0};
    uint64_t m_accountRequest{0};
    uint64_t m_deviceGeneration{0};
    bool m_refreshing{false};
    bool m_signingOut{false};
    bool m_needsConnection{false};
    QThread m_sdkThread;
    BambuLanSession* m_sdkWorker{nullptr};
    std::atomic<uint64_t> m_lanSessionId{0}; // Invalidated before the SDK worker handles release.
};

} // namespace GPlatform::Printer
