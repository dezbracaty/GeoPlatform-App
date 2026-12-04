#include "MoonrakerPrinterAgentImpl.hpp"
#include "Moonraker/MoonrakerPrinterAgent.hpp"

#include <QFile>
#include <QFileInfo>
#include <QHttpMultiPart>
#include <QJsonArray>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace GPlatform::Printer {
using namespace PrinterCore;

MoonrakerPrinterAgentImpl::MoonrakerPrinterAgentImpl(QUrl endpoint, QByteArray apiKey, int timeoutMs, int pollMs, int uploadTimeoutMs)
    : m_endpoint(std::move(endpoint)), m_apiKey(std::move(apiKey)), m_timeoutMs(timeoutMs),
      m_uploadTimeoutMs(uploadTimeoutMs) {
    m_poll.setInterval(pollMs);
    connect(&m_poll, &QTimer::timeout, this, [this] {
        if (m_connected) queryStatus(); else handshake();
    });
}
MoonrakerPrinterAgentImpl::~MoonrakerPrinterAgentImpl() { m_sink = {}; shutdown(); }

bool MoonrakerPrinterAgentImpl::validEndpoint(const QUrl& url) {
    return url.isValid() && (url.scheme() == "http" || url.scheme() == "https")
        && !url.host().isEmpty() && url.userInfo().isEmpty()
        && !url.hasQuery() && !url.hasFragment();
}
void MoonrakerPrinterAgentImpl::publish(Event event) {
    event.deviceId = m_device.deviceId;
    event.sessionId = m_device.sessionId;
    const auto generation = m_generation;
    QMetaObject::invokeMethod(this, [this, generation, event = std::move(event)] {
        if (generation != m_generation) return;
        const auto sink = m_sink;
        if (sink) sink(event); // No access to this after an external callback.
    }, Qt::QueuedConnection);
}
void MoonrakerPrinterAgentImpl::initialize() {
    Event event;
    event.type = EventType::Availability;
    event.available = validEndpoint(m_endpoint) && !m_apiKey.contains('\r') && !m_apiKey.contains('\n');
    event.version = "Moonraker HTTP";
    if (!event.available) event.error = "Invalid Moonraker endpoint or API key";
    publish(event);
}
void MoonrakerPrinterAgentImpl::shutdown() {
    releaseDevice();
    m_apiKey.fill('\0');
    m_apiKey.clear();
}
void MoonrakerPrinterAgentImpl::releaseDevice() {
    const bool refreshCanceled = m_refreshPending;
    const bool wasOnline = m_device.online;
    ++m_generation;
    m_refreshPending = false;
    m_poll.stop();
    m_connected = m_queryPending = m_busy = m_fileManager = m_statusFresh = m_handshakePending = false;
    m_startDispatched = false;
    m_uncertain = false;
    m_activeReply.clear();
    m_activeCommand.clear();
    m_activeFileName.clear();
    m_currentFileName.clear();
    m_objects.clear();
    m_state.clear();
    const auto replies = m_replies;
    for (auto* reply : replies) reply->abort();
    m_activeRequestId = 0;
    m_device = {};
    m_caps = {false, false, false, false, false, false, false, false, false};
    if (refreshCanceled) publishConfiguredDevice(wasOnline);
}
void MoonrakerPrinterAgentImpl::scan() {
    publishConfiguredDevice(true);
}
void MoonrakerPrinterAgentImpl::publishConfiguredDevice(bool online, const QString& error) {
    Event event;
    event.type = EventType::ScanFinished;
    event.success = validEndpoint(m_endpoint) && error.isEmpty();
    event.error = error.toStdString();
    if (validEndpoint(m_endpoint)) {
        Device device;
        device.deviceId = "moonraker:" + m_endpoint.toString(QUrl::FullyEncoded).toStdString();
        device.name = "Moonraker";
        device.model = "Klipper";
        device.ip = m_endpoint.toString().toStdString();
        device.route = DeviceRoute::LocalNetwork;
        device.online = online;
        event.devices.push_back(device);
    }
    publish(event);
}
void MoonrakerPrinterAgentImpl::refreshDevices() {
    if (m_refreshPending) return;
    m_refreshPending = true;
    Event started; started.type = EventType::ScanStarted; started.success = true;
    publish(started);
    json("/server/info", {}, false, false, [this](const Response& response) {
        m_refreshPending = false;
        const auto info = response.result.toObject();
        const bool online = response.ok && info.value("klippy_connected").toBool()
            && info.value("klippy_state").toString() == "ready";
        const QString error = online ? QString{} : response.ok ? QStringLiteral("Klipper is not ready") : response.error;
        if (!online && m_connected)
            connectionFailed(error, response.code == 401 || response.code == 403);
        publishConfiguredDevice(online, error);
        if (online && m_connected) queryStatus();
    });
}
void MoonrakerPrinterAgentImpl::login(const std::string&, const std::string&) {
    Event event; event.type = EventType::LoginFinished;
    event.error = "Moonraker uses the configured API key, not a cloud account";
    publish(event);
}
void MoonrakerPrinterAgentImpl::logout() { releaseDevice(); Event event; event.type = EventType::LogoutFinished; publish(event); }
void MoonrakerPrinterAgentImpl::selectDevice(const Device& device) {
    releaseDevice();
    m_device = device;
    if (!validEndpoint(m_endpoint) || m_apiKey.contains('\r') || m_apiKey.contains('\n')) {
        connectionFailed("Invalid Moonraker endpoint or API key");
        return;
    }
    handshake();
}
void MoonrakerPrinterAgentImpl::provideDeviceAccess(const std::string& credential) {
    const auto device = m_device;
    m_apiKey = QByteArray::fromStdString(credential);
    selectDevice(device);
}
QNetworkRequest MoonrakerPrinterAgentImpl::request(const QString& path) const {
    QUrl url = m_endpoint;
    QString prefix = url.path();
    while (prefix.endsWith('/')) prefix.chop(1);
    url.setPath(prefix + path);
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    req.setRawHeader("Accept", "application/json");
    if (!m_apiKey.isEmpty()) req.setRawHeader("X-Api-Key", m_apiKey);
    return req;
}
void MoonrakerPrinterAgentImpl::json(const QString& path, const QJsonObject& body,
                                bool post, bool mutating, Completion done, uint64_t requestId) {
    auto req = request(path);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    auto* reply = post ? m_network.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact))
                       : m_network.get(req);
    watch(reply, mutating, std::move(done), 0, false, requestId);
}
void MoonrakerPrinterAgentImpl::watch(QNetworkReply* reply, bool mutating, Completion done, int timeoutMs, bool allowBareUpload, uint64_t requestId) {
    const auto generation = m_generation;
    m_replies.insert(reply);
    if (requestId != 0) m_activeReply = reply;
    auto* deadline = new QTimer(reply);
    deadline->setSingleShot(true);
    deadline->start(timeoutMs > 0 ? timeoutMs : m_timeoutMs);
    connect(deadline, &QTimer::timeout, reply, [reply] { reply->abort(); });
    connect(reply, &QIODevice::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > 2 * 1024 * 1024) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, deadline, generation, mutating, allowBareUpload, requestId, done = std::move(done)] {
        deadline->stop(); // Completion ends the deadline, even if deleteLater is deferred.
        m_replies.remove(reply);
        reply->deleteLater();
        if (m_activeReply == reply) m_activeReply.clear();
        if (generation != m_generation || (requestId != 0 && requestId != m_activeRequestId)) return;
        Response response;
        response.code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QJsonParseError parse;
        const auto document = QJsonDocument::fromJson(reply->isOpen() ? reply->readAll() : QByteArray{}, &parse);
        const auto envelope = document.object();
        // FileUploadHandler is a real exception to Moonraker's usual HTTP
        // envelope: application.py returns the upload result directly with 201.
        // Only uploads permit that shape. Queries and controls still require result.
        const bool wrapped = envelope.contains("result");
        const bool bareUpload = allowBareUpload && response.code == 201
            && !wrapped && envelope.value("item").isObject();
        response.ok = reply->error() == QNetworkReply::NoError && response.code >= 200
            && response.code < 300 && parse.error == QJsonParseError::NoError
            && document.isObject() && (wrapped || bareUpload) && !envelope.contains("error");
        response.result = wrapped ? envelope.value("result") : QJsonValue(envelope);
        // Only an explicit client rejection is safely known not to have executed.
        // 5xx, redirects, lost replies, and malformed success replies are ambiguous.
        response.unknown = mutating && !response.ok
            && !(response.code == 401 || response.code == 403
                 || response.code == 404 || response.code == 405);
        if (!response.ok) response.error = response.code == 401 || response.code == 403
            ? QStringLiteral("Moonraker authorization failed. Check the API key.")
            : QStringLiteral("Moonraker HTTP request failed (HTTP %1, network %2). Check the printer before retrying.").arg(response.code).arg(static_cast<int>(reply->error()));
        done(response);
    }, Qt::SingleShotConnection);
}
void MoonrakerPrinterAgentImpl::connectionFailed(const QString& error, bool access) {
    const bool refreshCanceled = m_refreshPending;
    m_refreshPending = false;
    ++m_generation;
    m_connected = m_statusFresh = m_queryPending = m_handshakePending = false;
    m_state.clear();
    // Retire the old request before aborting: its finished callback cannot lock a
    // later submission. Recovery is read-only and keeps this selected session.
    if (m_activeRequestId != 0) {
        Response lost; lost.unknown = true; lost.error = error;
        finishCommand(m_activeCommand, m_activeRequestId, lost, m_activeFileName);
    }
    const auto replies = m_replies;
    for (auto* reply : replies) reply->abort();
    updateCapabilities();
    Event event; event.type = EventType::ConnectionChanged;
    event.error = error.toStdString(); event.accessRequired = access;
    publish(event);
    if (!m_device.deviceId.empty()) m_poll.start();
    if (refreshCanceled) publishConfiguredDevice(false, error);
}
void MoonrakerPrinterAgentImpl::handshake() {
    if (m_handshakePending || m_device.deviceId.empty()) return;
    m_handshakePending = true;
    json("/server/info", {}, false, false, [this](const Response& response) {
        const auto info = response.result.toObject();
        if (!response.ok || !info.value("klippy_connected").toBool()
            || info.value("klippy_state").toString() != "ready") {
            connectionFailed(response.ok ? "Klipper is not ready" : response.error,
                             response.code == 401 || response.code == 403);
            return;
        }
        m_fileManager = info.value("components").toArray().contains("file_manager")
            && info.value("registered_directories").toArray().contains("gcodes");
        json("/printer/info", {}, false, false, [this](const Response& response) {
            if (!response.ok || response.result.toObject().value("state").toString() != "ready") {
                connectionFailed(response.ok ? "Klipper is not ready" : response.error); return;
            }
            json("/printer/objects/list", {}, false, false, [this](const Response& response) {
                const auto objects = response.result.toObject().value("objects");
                if (!response.ok || !objects.isArray()) {
                    connectionFailed(response.ok ? "Invalid printer object list" : response.error); return;
                }
                m_objects.clear();
                for (const auto& value : objects.toArray()) m_objects.insert(value.toString());
                if (!m_objects.contains("webhooks")) {
                    connectionFailed("Klipper readiness status is unavailable"); return;
                }
                queryStatus(true);
            });
        });
    });
}
void MoonrakerPrinterAgentImpl::updateCapabilities() {
    m_caps = {false, false, m_connected && m_statusFresh && m_fileManager,
        m_connected && m_statusFresh && m_fileManager && m_objects.contains("virtual_sdcard") && m_objects.contains("print_stats"),
        m_connected && m_statusFresh && m_objects.contains("pause_resume") && m_objects.contains("print_stats"),
        m_connected && m_statusFresh && m_objects.contains("pause_resume") && m_objects.contains("print_stats"),
        false, false, false};
    Event event; event.type = EventType::CapabilitiesChanged; publish(event);
}
std::vector<std::string> MoonrakerPrinterAgentImpl::supportedPrintFormats() const {
    return m_caps.upload ? std::vector<std::string>{"gcode"} : std::vector<std::string>{};
}
void MoonrakerPrinterAgentImpl::queryStatus(bool initial) {
    if (m_queryPending || (!initial && !m_connected)) return;
    m_queryPending = true;
    const auto queryId = ++m_querySerial;
    QJsonObject objects;
    for (const auto* name : {"webhooks", "print_stats", "virtual_sdcard", "pause_resume", "extruder", "heater_bed", "toolhead", "gcode_move", "fan", "configfile"})
        if (m_objects.contains(QString::fromLatin1(name))) objects.insert(QString::fromLatin1(name), QJsonValue::Null);
    if (m_objects.contains("configfile")) objects.insert("configfile", QJsonArray{"settings"});
    static const QRegularExpression extruderObject(QStringLiteral("^extruder[0-9]*$"));
    for (const auto& name : m_objects)
        if (extruderObject.match(name).hasMatch()) objects.insert(name, QJsonValue::Null);
    json("/printer/objects/query", {{"objects", objects}}, true, false, [this, initial, queryId](const Response& response) {
        m_queryPending = false;
        if (queryId <= m_statusFence) { queryStatus(initial); return; }
        const auto status = response.result.toObject().value("status").toObject();
        if (!response.ok || status.value("webhooks").toObject().value("state").toString() != "ready") {
            connectionFailed(response.ok ? "Klipper is not ready or returned invalid status" : response.error); return;
        }
        const auto stats = status.value("print_stats").toObject();
        const QString state = stats.value("state").toString();
        if (m_objects.contains("print_stats") && !QStringList{"standby", "printing", "paused", "complete", "cancelled", "error"}.contains(state)) {
            connectionFailed("Invalid print status"); return;
        }
        const bool restoreReadiness = !m_statusFresh;
        m_state = state;
        m_statusFresh = true;
        m_handshakePending = false;
        m_currentFileName = stats.value("filename").toString();
        if (initial || !m_connected) {
            m_connected = true;
            updateCapabilities();
            Event event; event.type = EventType::ConnectionChanged; event.success = true; publish(event);
            m_poll.start();
        } else if (restoreReadiness) {
            updateCapabilities();
        }
        Event event; event.type = EventType::StatusChanged;
        auto& out = event.status;
        out.deviceId = m_device.deviceId;
        out.name = m_device.name;
        out.ip = m_device.ip;
        out.state = state == "paused" ? "pause" : state == "complete" ? "completed"
            : state == "cancelled" ? "cancel" : state == "standby" || state.isEmpty() ? "ready" : state.toStdString();
        out.fileName = stats.value("filename").toString().toStdString();
        out.printDurationSeconds = stats.value("print_duration").toDouble();
        out.estimatedTimeSeconds = -1.0; // No metadata estimate was requested or inferred.
        const double progress = status.value("virtual_sdcard").toObject().value("progress").toDouble();
        out.progress = std::isfinite(progress) ? 100.0 * std::clamp(progress, 0.0, 1.0) : 0.0;
        const auto active = status.value("toolhead").toObject().value("extruder").toString("extruder");
        const bool validHeater = m_objects.contains(active) && QRegularExpression("^extruder[0-9]*$").match(active).hasMatch();
        m_activeExtruder = validHeater ? active : QString();
        out.nozzleName = m_activeExtruder.toStdString();
        const auto extruder = validHeater ? status.value(active).toObject() : QJsonObject{};
        const auto bed = status.value("heater_bed").toObject();
        out.nozzleTemperature = extruder.value("temperature").toDouble();
        out.targetNozzleTemperature = extruder.value("target").toDouble();
        out.bedTemperature = bed.value("temperature").toDouble();
        out.targetBedTemperature = bed.value("target").toDouble();
        if (state == "error") event.error = stats.value("message").toString().toStdString();
        // Device state, not an HTTP acknowledgement, closes a stop. A different
        // task is displayed as that task; it must never trigger another cancel.
        if (m_activeCommand == "send" && m_startDispatched && m_activeRequestId != 0
            && !m_activeFileName.isEmpty() && m_activeFileName == m_currentFileName
            && state != "standby") {
            const auto reply = m_activeReply;
            Response observed; observed.ok = true;
            finishCommand("send", m_activeRequestId, observed, m_activeFileName);
            if (reply) reply->abort();
        }
        if (m_activeCommand == "cancel" && m_activeRequestId != 0
            && (state == "cancelled" || state == "complete" || state == "error"
                || (state == "standby" && status.value("virtual_sdcard").toObject().value("is_active").isBool()
                    && !status.value("virtual_sdcard").toObject().value("is_active").toBool())
                || (!m_activeFileName.isEmpty() && !m_currentFileName.isEmpty() && m_activeFileName != m_currentFileName))) {
            const auto reply = m_activeReply;
            Response observed; observed.ok = true;
            finishCommand("cancel", m_activeRequestId, observed, m_activeFileName);
            if (reply) reply->abort();
        }
        auto& c = out.controls;
        c.nozzle = validHeater;
        c.bed = m_objects.contains("heater_bed");
        c.homing = m_objects.contains("toolhead");
        const auto homed = status.value("toolhead").toObject().value("homed_axes").toString();
        c.motion = c.homing && m_objects.contains("gcode_move") && homed.contains('x') && homed.contains('y') && homed.contains('z');
        c.extrusion = c.nozzle && m_objects.contains("gcode_move");
        c.fan = m_objects.contains("fan");
        c.fanPercentage = c.fan;
        const auto config = status.value("configfile").toObject().value("settings").toObject();
        auto bounded = [](double value, double fallback) { return std::isfinite(value) && value > 0 ? std::min(value, fallback) : fallback; };
        c.maxNozzleTemperature = bounded(config.value(active).toObject().value("max_temp").toDouble(), 280);
        c.maxBedTemperature = bounded(config.value("heater_bed").toObject().value("max_temp").toDouble(), 110);
        c.minExtrudeTemperature = std::max(170.0, config.value(active).toObject().value("min_extrude_temp").toDouble());
        const auto positions = status.value("toolhead").toObject().value("position").toArray();
        out.positionAvailable = positions.size() >= 3;
        for (int i = 0; i < 3 && out.positionAvailable; ++i) out.position[i] = positions[i].toDouble();
        out.fanSpeed = status.value("fan").toObject().value("speed").toDouble() * 100;
        m_lastStatus = out;
        m_homedAxes = status.value("toolhead").toObject().value("homed_axes").toString();
        publish(event);
    });
}
void MoonrakerPrinterAgentImpl::rejectCommand(const std::string& command, uint64_t id, const QString& error) {
    Event event; event.type = EventType::JobCommandFinished;
    event.command = command; event.requestId = id; event.error = error.toStdString();
    publish(event);
}
void MoonrakerPrinterAgentImpl::finishCommand(const std::string& command, uint64_t id,
                                         const Response& response, const QString& fileName) {
    if (id == 0 || id != m_activeRequestId) return;
    const auto completedCommand = command; // May refer to m_activeCommand.
    m_busy = false; m_activeRequestId = 0; m_activeReply.clear();
    m_activeCommand.clear(); m_startDispatched = false;
    if (response.unknown) {
        m_statusFresh = false;
        m_statusFence = m_querySerial;
        updateCapabilities();
    }
    const bool deviceCommand = completedCommand.rfind("device:", 0) == 0;
    if (deviceCommand) m_uncertain |= response.unknown;
    Event event; event.type = deviceCommand ? EventType::DeviceCommandFinished : EventType::JobCommandFinished;
    event.requestId = id; event.command = deviceCommand ? completedCommand.substr(7) : completedCommand; event.success = response.ok;
    event.cancelled = response.cancelled;
    event.outcomeUnknown = response.unknown; event.error = response.error.toStdString();
    event.status.fileName = fileName.toStdString();
    publish(event);
}
bool MoonrakerPrinterAgentImpl::cancelSubmission(uint64_t id) {
    if (id == 0 || id != m_activeRequestId || m_activeCommand != "send" || m_startDispatched) return false;
    const auto reply = m_activeReply;
    Response stopped; stopped.cancelled = true;
    finishCommand("send", id, stopped, m_activeFileName);
    if (reply) reply->abort();
    return true;
}
bool MoonrakerPrinterAgentImpl::refreshStatus() {
    if (m_device.deviceId.empty()) return false;
    if (m_connected) queryStatus(); else handshake();
    return true;
}
void MoonrakerPrinterAgentImpl::submitJob(const PrintJob& job) {
    Response invalid; invalid.error = "Moonraker submission is unavailable or unsupported";
    if (job.requestId == 0 || m_uncertain || m_busy || !m_statusFresh || !m_caps.upload || (job.printNow && !m_caps.start)
        || m_state == "printing" || m_state == "paused" || job.formatId != "gcode"
        || job.levelingBeforePrint || job.flowCalibration || job.firstLayerInspection
        || job.timeLapseVideo || job.useMaterialStation) {
        rejectCommand("send", job.requestId, invalid.error); return;
    }
    auto input = std::make_shared<QFile>(QString::fromStdString(job.filePath));
    auto snapshot = std::make_shared<QTemporaryFile>();
    if (!input->open(QIODevice::ReadOnly) || !QFileInfo(*input).isFile() || input->size() <= 0
        || input->peek(4).startsWith("PK\x03\x04") || !snapshot->open()) {
        rejectCommand("send", job.requestId, "Cannot snapshot the G-code file"); return;
    }
    m_busy = true;
    m_activeRequestId = job.requestId;
    m_activeCommand = "send";
    m_activeFileName.clear();
    m_startDispatched = false;
    snapshotChunk(job, input, snapshot, m_generation, input->size(), QFileInfo(*input).lastModified());
}
void MoonrakerPrinterAgentImpl::snapshotChunk(PrintJob job, std::shared_ptr<QFile> input,
        std::shared_ptr<QTemporaryFile> snapshot, uint64_t generation, qint64 size, QDateTime modified) {
    if (generation != m_generation || job.requestId != m_activeRequestId) return;
    Response failed; failed.error = "Cannot snapshot the G-code file, or the source changed";
    if (!input->atEnd()) {
        const auto chunk = input->read(1024 * 1024);
        if (chunk.isEmpty() || chunk.size() > size - snapshot->size()
            || snapshot->write(chunk) != chunk.size()) {
            finishCommand("send", job.requestId, failed); return;
        }
        QTimer::singleShot(0, this, [this, job, input, snapshot, generation, size, modified] {
            snapshotChunk(job, input, snapshot, generation, size, modified);
        });
        return;
    }
    if (snapshot->size() != size || input->size() != size || QFileInfo(*input).lastModified() != modified
        || !snapshot->flush() || !snapshot->seek(0)) {
        finishCommand("send", job.requestId, failed); return;
    }
    input->close();
    job.sourceLease.reset();
    upload(std::move(job), snapshot);
}
void MoonrakerPrinterAgentImpl::upload(PrintJob job, std::shared_ptr<QTemporaryFile> snapshot) {
    if (job.requestId != m_activeRequestId) return;
    const QByteArray requestedBytes = QByteArray::fromStdString(job.destinationName);
    QString stem = QString::fromUtf8(requestedBytes).trimmed();
    bool invalid = stem.startsWith('.') || stem.toUtf8() != requestedBytes.trimmed();
    for (const auto ch : stem)
        invalid |= ch.unicode() < 32 || ch.unicode() == 127 || QStringLiteral("\\/:*?\"<>|").contains(ch);
    if (invalid) {
        Response failed; failed.error = "Invalid Moonraker destination filename";
        finishCommand("send", job.requestId, failed); return;
    }
    if (stem.endsWith(".gcode", Qt::CaseInsensitive)) stem.chop(6);
    if (stem.isEmpty()) stem = "print";
    const QString suffix = "-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".gcode";
    const auto bytes = stem.toUtf8();
    qsizetype keep = 255 - suffix.toUtf8().size();
    if (bytes.size() > keep) {
        while (keep > 0 && (static_cast<unsigned char>(bytes[keep]) & 0xc0) == 0x80) --keep;
        stem = QString::fromUtf8(bytes.constData(), keep);
    }
    const QString name = stem + suffix;
    m_activeFileName = name;
    // Announce the immutable remote identity even if a later upload/start reply is lost.
    Event prepared; prepared.type = EventType::TransferProgress; prepared.requestId = job.requestId;
    prepared.status.fileName = name.toStdString(); prepared.progress = 0; publish(prepared);
    auto* multipart = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    QHttpPart root;
    root.setHeader(QNetworkRequest::ContentDispositionHeader, "form-data; name=\"root\"");
    root.setBody("gcodes"); multipart->append(root);
    // Deliberately omit the optional `print` part. Moonraker defaults to false.
    // Omission also avoids treating a nonempty string (even "false") as truthy.
    QHttpPart file;
    file.setHeader(QNetworkRequest::ContentDispositionHeader,
                   QByteArray("form-data; name=\"file\"; filename=\"") + name.toUtf8() + '"');
    file.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
    file.setBodyDevice(snapshot.get());
    multipart->append(file);
    m_busy = true;
    m_activeRequestId = job.requestId;
    auto* reply = m_network.post(request("/server/files/upload"), multipart);
    multipart->setParent(reply);
    // The network reply can still own multipart upload data after an abort emits finished.
    // Keep its body device alive until the multipart object is destroyed.
    connect(multipart, &QObject::destroyed, [snapshot = std::move(snapshot)]() mutable {
        snapshot.reset();
    });
    const auto generation = m_generation;
    connect(reply, &QNetworkReply::uploadProgress, this, [this, generation, id = job.requestId](qint64 sent, qint64 total) {
        if (generation != m_generation || id != m_activeRequestId || total <= 0) return;
        Event event; event.type = EventType::TransferProgress; event.requestId = id;
        event.progress = double(sent) / double(total); publish(event);
    });
    watch(reply, true, [this, job, name](Response response) {
        const auto result = response.result.toObject();
        const auto item = result.value("item").toObject();
        if (response.ok && (item.value("root").toString() != "gcodes" || item.value("path").toString() != name
            || !result.value("print_started").isBool() || result.value("print_started").toBool()
            || !result.value("print_queued").isBool() || result.value("print_queued").toBool())) {
            response.ok = false; response.unknown = true;
            response.error = "Upload outcome is unexpected. Check the printer before retrying.";
        }
        if (!response.ok || !job.printNow) {
            finishCommand("send", job.requestId, response, name);
            if (response.unknown) queryStatus();
            return;
        }
        // Refresh authoritative readiness AFTER upload. A previous idle status is
        // not permission to start after another client starts a job or Klipper fails.
        json("/printer/objects/query", {{"objects", QJsonObject{{"webhooks", QJsonValue::Null},
             {"print_stats", QJsonValue::Null}}}}, true, false,
             [this, id = job.requestId, name](const Response& checked) {
            const auto status = checked.result.toObject().value("status").toObject();
            const auto state = status.value("print_stats").toObject().value("state").toString();
            if (!checked.ok || !m_connected || !m_caps.start
                || status.value("webhooks").toObject().value("state").toString() != "ready"
                || !QStringList{"standby", "complete", "cancelled"}.contains(state)) {
                Response stopped;
                stopped.error = "File uploaded, but readiness could not be confirmed. Printing was not requested.";
                finishCommand("send", id, stopped, name);
                return;
            }
            if (id != m_activeRequestId) return;
            m_startDispatched = true;
            m_statusFresh = false; m_statusFence = m_querySerial;
            Event starting; starting.type = EventType::TransferProgress; starting.requestId = id;
            starting.command = "start"; starting.status.fileName = name.toStdString(); starting.progress = 1;
            publish(starting);
            // Never retry: a lost response may already have started physical motion.
            json("/printer/print/start", {{"filename", name}}, true, true,
                 [this, id, name](Response started) {
                if (started.ok && started.result.toString() != "ok") {
                    started.ok = false; started.unknown = true;
                    started.error = "Print start could not be confirmed";
                }
                finishCommand("send", id, started, name);
                queryStatus();
            }, id);
        }, job.requestId);
    }, m_uploadTimeoutMs, true, job.requestId);
}
void MoonrakerPrinterAgentImpl::controlJob(const std::string& action, uint64_t requestId) {
    const bool resume = action == "continue";
    const bool pause = action == "pause";
    const bool cancel = action == "cancel";
    if (requestId == 0 || m_uncertain || m_busy || !m_statusFresh || !m_connected || (!(resume || pause || cancel))
        || ((resume || pause) && !m_caps.pauseResume) || (cancel && !m_caps.cancel)
        || (pause && m_state != "printing") || (resume && m_state != "paused")
        || (cancel && m_state != "printing" && m_state != "paused")) {
        Response response; response.error = "Print control is unavailable. Check the printer state.";
        rejectCommand(action, requestId, response.error); return;
    }
    m_busy = true;
    m_activeRequestId = requestId;
    m_activeCommand = action;
    m_activeFileName = m_currentFileName;
    m_statusFresh = false; m_statusFence = m_querySerial;
    const QString command = resume ? "resume" : QString::fromStdString(action);
    json("/printer/print/" + command, {}, true, true, [this, action, requestId](Response response) {
        if (response.ok && response.result.toString() != "ok") {
            response.ok = false; response.unknown = true; response.error = "Print control outcome is unknown";
        }
        finishCommand(action, requestId, response);
        queryStatus();
    }, requestId);
}
void MoonrakerPrinterAgentImpl::controlDevice(const DeviceCommand& command) {
    const auto reject = [this, command](const char* error) {
        Event event; event.type = EventType::DeviceCommandFinished;
        event.command = command.action; event.requestId = command.requestId; event.error = error;
        publish(event);
    };
    if (!m_connected || !m_statusFresh || m_busy || m_uncertain || !command.requestId || !std::isfinite(command.value)) {
        reject("Device control is unavailable"); return;
    }
    m_busy = true;
    m_activeRequestId = command.requestId;
    m_activeCommand = "device:" + command.action;
    // Refresh readiness and interlocks at dispatch time, not only on the GUI.
    QJsonObject objects;
    for (const auto* name : {"webhooks", "print_stats", "toolhead", "extruder"})
        if (m_objects.contains(name)) objects.insert(name, QJsonValue::Null);
    if (!m_activeExtruder.isEmpty()) objects.insert(m_activeExtruder, QJsonValue::Null);
    json("/printer/objects/query", {{"objects", objects}}, true, false, [this, command, reject](const Response& checked) {
        const auto s = checked.result.toObject().value("status").toObject();
        const auto job = s.value("print_stats").toObject().value("state").toString();
        const bool idle = QStringList{"standby", "complete", "cancelled"}.contains(job);
        const auto& c = m_lastStatus.controls;
        const auto& a = command.action;
        const double v = command.value;
        const bool numeric = std::isfinite(v);
        const auto homed = s.value("toolhead").toObject().value("homed_axes").toString();
        const auto active = s.value("toolhead").toObject().value("extruder").toString("extruder");
        const bool heaterUnchanged = active == m_activeExtruder
            && (command.heater.empty() || QString::fromStdString(command.heater) == active);
        const double temp = s.value(m_activeExtruder).toObject().value("temperature").toDouble();
        const bool valid = numeric && (
            (a == "nozzle" && c.nozzle && v >= 0 && v <= c.maxNozzleTemperature)
            || (a == "bed" && c.bed && v >= 0 && v <= c.maxBedTemperature)
            || (a == "preheatPLA" && c.nozzle && c.bed && c.maxNozzleTemperature >= 210 && c.maxBedTemperature >= 60)
            || (a == "preheatPETG" && c.nozzle && c.bed && c.maxNozzleTemperature >= 240 && c.maxBedTemperature >= 80)
            || (a == "heatersOff" && (c.nozzle || c.bed))
            || (a == "home" && c.homing && idle)
            || (a == "move" && c.motion && idle && (command.axis == "x" || command.axis == "y" || command.axis == "z")
                && homed.contains(QString::fromStdString(command.axis)) && v != 0 && std::abs(v) <= 10)
            || (a == "extrude" && c.extrusion && idle && temp >= c.minExtrudeTemperature && v != 0 && std::abs(v) <= 100)
            || (a == "fan" && c.fan && v >= 0 && v <= 100));
        const bool heaterOperation = a == "nozzle" || a == "extrude" || a == "preheatPLA" || a == "preheatPETG";
        if (!checked.ok || s.value("webhooks").toObject().value("state").toString() != "ready" || !valid || (heaterOperation && !heaterUnchanged)) {
            m_busy = false; m_activeRequestId = 0; m_activeCommand.clear(); m_activeReply.clear();
            reject("Device state changed or operation is unsupported"); return;
        }
        const QString number = QString::number(v, 'f', 3);
        QString script;
        if (a == "nozzle") script = "SET_HEATER_TEMPERATURE HEATER=" + m_activeExtruder + " TARGET=" + number;
        else if (a == "bed") script = "SET_HEATER_TEMPERATURE HEATER=heater_bed TARGET=" + number;
        else if (a == "preheatPLA" || a == "preheatPETG") script = "SET_HEATER_TEMPERATURE HEATER=" + m_activeExtruder + " TARGET=" + QString(a == "preheatPLA" ? "210" : "240") + "\nSET_HEATER_TEMPERATURE HEATER=heater_bed TARGET=" + QString(a == "preheatPLA" ? "60" : "80");
        else if (a == "heatersOff") {
            for (const auto& name : m_objects)
                if (QRegularExpression("^extruder[0-9]*$").match(name).hasMatch()) script += "SET_HEATER_TEMPERATURE HEATER=" + name + " TARGET=0\n";
            if (c.bed) script += "SET_HEATER_TEMPERATURE HEATER=heater_bed TARGET=0";
        } else if (a == "home") script = "G28";
        else if (a == "fan") script = "M106 S" + QString::number(std::round(v * 255 / 100));
        else {
            script = "SAVE_GCODE_STATE NAME=GPLATFORM_CONTROL\n";
            if (a == "move") script += "G91\nG1 " + QString::fromStdString(command.axis).toUpper() + number + " F600\n";
            else script += "M83\nG1 E" + number + " F120\n";
            script += "RESTORE_GCODE_STATE NAME=GPLATFORM_CONTROL";
        }
        m_statusFresh = false; m_statusFence = m_querySerial;
        json("/printer/gcode/script", {{"script", script}}, true, true, [this, command](Response response) {
            if (response.ok && response.result.toString() != "ok") { response.ok = false; response.unknown = true; }
            finishCommand("device:" + command.action, command.requestId, response);
            queryStatus();
        }, command.requestId);
    }, command.requestId);
}

void MoonrakerPrinterAgentImpl::setCameraStreamEnabled(bool enabled) {
    Event event; event.type = EventType::CameraStreamCommandFinished;
    event.command = enabled ? "open" : "close"; event.success = !enabled;
    if (enabled) event.error = "Moonraker camera is not supported";
    publish(event);
}
} // namespace GPlatform::Printer

namespace GPlatform::Printer {
class MoonrakerPrinterAgent::Impl final : public MoonrakerPrinterAgentImpl {
public:
    explicit Impl(const MoonrakerConfig& config)
        : MoonrakerPrinterAgentImpl(QUrl(QString::fromStdString(config.endpoint)),
              QByteArray::fromStdString(config.apiKey), config.requestTimeoutMs, config.pollIntervalMs, config.uploadTimeoutMs) {}
};
MoonrakerPrinterAgent::MoonrakerPrinterAgent(MoonrakerConfig config)
    : m_impl(std::make_unique<Impl>(config)) {}
MoonrakerPrinterAgent::~MoonrakerPrinterAgent() = default;
bool MoonrakerPrinterAgent::validConfig(const MoonrakerConfig& config) {
    return MoonrakerPrinterAgentImpl::validEndpoint(QUrl(QString::fromStdString(config.endpoint)))
        && config.apiKey.find_first_of("\r\n") == std::string::npos
        && config.requestTimeoutMs > 0 && config.pollIntervalMs > 0 && config.uploadTimeoutMs > 0;
}
void MoonrakerPrinterAgent::setEventSink(EventSink sink) { m_impl->setEventSink(std::move(sink)); }
void MoonrakerPrinterAgent::initialize() { m_impl->initialize(); }
void MoonrakerPrinterAgent::shutdown() { m_impl->shutdown(); }
void MoonrakerPrinterAgent::scan() { m_impl->scan(); }
void MoonrakerPrinterAgent::refreshDevices() { m_impl->refreshDevices(); }
void MoonrakerPrinterAgent::login(const std::string& a, const std::string& b) { m_impl->login(a, b); }
void MoonrakerPrinterAgent::logout() { m_impl->logout(); }
void MoonrakerPrinterAgent::selectDevice(const PrinterCore::Device& device) { m_impl->selectDevice(device); }
void MoonrakerPrinterAgent::provideDeviceAccess(const std::string& credential) { m_impl->provideDeviceAccess(credential); }
void MoonrakerPrinterAgent::releaseDevice() { m_impl->releaseDevice(); }
std::vector<std::string> MoonrakerPrinterAgent::supportedPrintFormats() const { return m_impl->supportedPrintFormats(); }
PrinterCore::Capabilities MoonrakerPrinterAgent::capabilities() const { return m_impl->capabilities(); }
void MoonrakerPrinterAgent::submitJob(const PrinterCore::PrintJob& job) { m_impl->submitJob(job); }
bool MoonrakerPrinterAgent::cancelSubmission(uint64_t id) { return m_impl->cancelSubmission(id); }
void MoonrakerPrinterAgent::acknowledgeDeviceControlOutcome() { m_impl->acknowledgeDeviceControlOutcome(); }
bool MoonrakerPrinterAgent::refreshStatus() { return m_impl->refreshStatus(); }
void MoonrakerPrinterAgent::controlJob(const std::string& action, uint64_t id) { m_impl->controlJob(action, id); }
void MoonrakerPrinterAgent::controlDevice(const PrinterCore::DeviceCommand& command) { m_impl->controlDevice(command); }
void MoonrakerPrinterAgent::setCameraStreamEnabled(bool enabled) { m_impl->setCameraStreamEnabled(enabled); }
} // namespace GPlatform::Printer
