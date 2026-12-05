#pragma once

#include <QCryptographicHash>
#include <QFile>
#include <QHostAddress>
#include <QProcess>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QUrl>

class BrowserProbe : public QObject {
    Q_OBJECT
public:
    QUrl url;
public slots:
    void open(const QUrl& target) { url = target; }
};

class BambuWebFixture {
public:
    bool start(const QString& openssl)
    {
        if (!m_files.isValid())
            return false;

        const auto keyPath = m_files.filePath("fixture.key");
        const auto certPath = m_files.filePath("fixture.crt");
        const auto configPath = m_files.filePath("fixture.conf");
        {
            QFile config(configPath);
            if (!config.open(QIODevice::WriteOnly))
                return false;
            config.write("[req]\ndistinguished_name=dn\nx509_extensions=extensions\nprompt=no\n"
                         "[dn]\nCN=127.0.0.1\n[extensions]\nsubjectAltName=IP:127.0.0.1\n");
        }
        QProcess keygen;
        keygen.start(openssl, {"req", "-config", configPath, "-newkey", "rsa:2048", "-nodes",
                               "-x509", "-days", "1", "-keyout", keyPath, "-out", certPath});
        if (!keygen.waitForFinished(10000) || keygen.exitCode() != 0)
            return false;
        QProcess publicKey;
        publicKey.start(openssl, {"pkey", "-in", keyPath, "-pubout", "-outform", "DER"});
        if (!publicKey.waitForFinished(10000) || publicKey.exitCode() != 0)
            return false;
        const auto der = publicKey.readAllStandardOutput();
        if (der.isEmpty())
            return false;

        const auto certs = QSslCertificate::fromPath(certPath);
        QFile keyFile(keyPath);
        if (certs.isEmpty() || !keyFile.open(QIODevice::ReadOnly))
            return false;
        const QSslKey key(&keyFile, QSsl::Rsa);
        if (key.isNull())
            return false;

        auto ssl = QSslConfiguration::defaultConfiguration();
        ssl.setLocalCertificateChain(certs);
        ssl.setPrivateKey(key);
        m_server.setSslConfiguration(ssl);
        if (!m_server.listen(QHostAddress::LocalHost, 0))
            return false;

        // Trust only the freshly generated loopback key in this browser test process.
        const auto pin = QCryptographicHash::hash(der, QCryptographicHash::Sha256).toBase64();
        qputenv("QTWEBENGINE_CHROMIUM_FLAGS",
                QByteArray("--ignore-certificate-errors-spki-list=") + pin);
        QObject::connect(&m_server, &QSslServer::pendingConnectionAvailable, &m_server, [this] {
            while (auto* socket = qobject_cast<QSslSocket*>(m_server.nextPendingConnection())) {
                QObject::connect(socket, &QSslSocket::readyRead, socket, [this, socket] {
                    auto request = socket->property("request").toByteArray() + socket->readAll();
                    if (!request.contains("\r\n\r\n")) {
                        socket->setProperty("request", request);
                        return;
                    }
                    if (request.first(request.indexOf('\n')).contains("/sign-in ")) {
                        for (const auto& header : request.first(request.indexOf("\r\n\r\n")).split('\n')) {
                            const auto separator = header.indexOf(':');
                            if (separator < 0 || header.left(separator).compare("User-Agent", Qt::CaseInsensitive) != 0)
                                continue;
                            m_signInUserAgent = header.mid(separator + 1).trimmed();
                            break;
                        }
                    }
                    const auto html = m_html.toUtf8();
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                                  "Connection: close\r\nContent-Length: "
                                  + QByteArray::number(html.size()) + "\r\n\r\n" + html);
                    socket->disconnectFromHost();
                });
                QObject::connect(socket, &QSslSocket::disconnected, socket, &QSslSocket::deleteLater);
            }
        });
        return true;
    }

    QString origin() const { return QStringLiteral("https://127.0.0.1:%1").arg(m_server.serverPort()); }
    QByteArray signInUserAgent() const { return m_signInUserAgent; }
    void setHtml(QString html) { m_html = std::move(html); }

private:
    QTemporaryDir m_files;
    QSslServer m_server;
    QString m_html;
    QByteArray m_signInUserAgent;
};
