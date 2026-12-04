#include "Printer/PrinterDeviceModel.hpp"

#include <algorithm>

namespace GPlatform::Printer {

PrinterDeviceModel::PrinterDeviceModel(QObject* parent)
    : QAbstractListModel(parent) {}

int PrinterDeviceModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : m_devices.size();
}

QVariant PrinterDeviceModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_devices.size()) {
        return {};
    }

    const auto& device = m_devices.at(index.row());
    switch (role) {
    case DeviceIdRole: return device.deviceId;
    case NameRole: return device.name;
    case ModelRole: return device.model;
    case IpRole: return device.ip;
    case OnlineRole: return device.online;
    case StateRole: return device.state;
    case AvailabilitySectionRole: return device.online ? QStringLiteral("online")
                                                       : QStringLiteral("offline");
    case RouteRole: return device.route;
    case SourceRole: return device.source;
    default: return {};
    }
}

QHash<int, QByteArray> PrinterDeviceModel::roleNames() const {
    return {
        {DeviceIdRole, "deviceId"},
        {NameRole, "name"},
        {ModelRole, "model"},
        {IpRole, "ip"},
        {OnlineRole, "online"},
        {StateRole, "state"},
        {AvailabilitySectionRole, "availabilitySection"},
        {RouteRole, "route"},
        {SourceRole, "source"},
    };
}

void PrinterDeviceModel::replaceDevices(const QList<PrinterDevice>& devices) {
    beginResetModel();
    m_devices = devices;
    std::stable_sort(m_devices.begin(), m_devices.end(),
                     [](const PrinterDevice& left, const PrinterDevice& right) {
        if (left.online != right.online) {
            return left.online;
        }
        return left.name.localeAwareCompare(right.name) < 0;
    });
    endResetModel();
}

int PrinterDeviceModel::indexOf(const QString& deviceId) const {
    for (int row = 0; row < m_devices.size(); ++row) {
        if (m_devices.at(row).deviceId == deviceId) return row;
    }
    return -1;
}

const PrinterDevice* PrinterDeviceModel::findById(const QString& deviceId) const {
    const int row = indexOf(deviceId);
    return row < 0 ? nullptr : &m_devices.at(row);
}

} // namespace GPlatform::Printer
