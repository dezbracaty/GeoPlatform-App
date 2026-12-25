#include "VtkAntialiasingSettings.hpp"

#include <RenderPreferencesStorage.hpp>
#include <QGuiApplication>
#include <QThread>
#include <utility>

namespace {
using GeoPlatform::Rendering::RendererRole;

std::mutex ownerMutex;
VtkAntialiasingSettings* guiOwner = nullptr;
std::weak_ptr<VtkAntialiasingSettings::WorkerAccess> activeAccess;

bool isMsaaSampleCount(int samples) {
    return samples == 2 || samples == 4 || samples == 8;
}

bool onGuiThread() {
    const auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    return app && QThread::currentThread() == app->thread();
}
}

VtkAntialiasingSettings::VtkAntialiasingSettings() {
    if (!onGuiThread() || guiOwner) {
        qFatal("VTK antialiasing preferences require a single owner on the GUI thread");
    }
    auto settings = GeoPlatform::Rendering::openRenderPreferences();
    settings.beginGroup("Quality");
    m_access->m_preference.enabled = settings.value("Antialiasing", true).toBool();
    m_access->m_preference.type = settings.value("AntialiasingType").toString() == QStringLiteral("MSAA")
        ? Msaa : Fxaa;
    const int samples = settings.value("AntialiasingSamples", 4).toInt();
    if (isMsaaSampleCount(samples)) {
        m_access->m_preference.samples = samples;
    }

    const std::lock_guard lock(ownerMutex);
    m_access->m_owner = this;
    guiOwner = this;
    activeAccess = m_access;
}

VtkAntialiasingSettings::~VtkAntialiasingSettings() {
    const std::lock_guard lock(ownerMutex);
    const std::lock_guard accessLock(m_access->m_mutex);
    // Detach before QObject destruction. Workers keep only the snapshot.
    m_access->m_owner = nullptr;
    activeAccess.reset();
    guiOwner = nullptr;
}

VtkAntialiasingSettings& VtkAntialiasingSettings::guiInstance() {
    if (!onGuiThread() || !guiOwner) {
        qFatal("VTK antialiasing preferences are not initialized on the GUI thread");
    }
    return *guiOwner;
}

std::shared_ptr<VtkAntialiasingSettings::WorkerAccess> VtkAntialiasingSettings::workerAccess() {
    const std::lock_guard lock(ownerMutex);
    return activeAccess.lock();
}

VtkAntialiasingSettings::AntialiasingPreference VtkAntialiasingSettings::WorkerAccess::preference() const {
    const std::lock_guard lock(m_mutex);
    return m_preference;
}

void VtkAntialiasingSettings::WorkerAccess::subscribe(QObject* context,
                                                    std::function<void()> callback) {
    const std::lock_guard lock(m_mutex);
    if (m_owner) {
        QObject::connect(m_owner, &VtkAntialiasingSettings::antialiasingChanged,
                         context, std::move(callback), Qt::QueuedConnection);
    }
}

void VtkAntialiasingSettings::WorkerAccess::report(RendererRole role, quint64 revision,
                                                 AntialiasingResult result) {
    const std::lock_guard lock(m_mutex);
    if (auto* owner = m_owner) {
        QMetaObject::invokeMethod(owner, [owner, role, revision, result] {
            owner->applyResult(role, revision, result);
        }, Qt::QueuedConnection);
    }
}

void VtkAntialiasingSettings::saveSettings() {
    auto settings = GeoPlatform::Rendering::openRenderPreferences();
    settings.beginGroup("Quality");
    const auto preference = antialiasingPreference();
    settings.setValue("Antialiasing", preference.enabled);
    settings.setValue("AntialiasingType", preference.type == Msaa ? QStringLiteral("MSAA")
                                                                 : QStringLiteral("FXAA"));
    settings.setValue("AntialiasingSamples", preference.samples);
    settings.endGroup();
    settings.sync();
}

void VtkAntialiasingSettings::setAntialiasingEnabled(bool enabled) {
    auto preference = antialiasingPreference();
    preference.enabled = enabled;
    setAntialiasingPreference(preference);
}

void VtkAntialiasingSettings::setAntialiasingType(AntialiasingType type) {
    if (type != Fxaa && type != Msaa) {
        return;
    }
    auto preference = antialiasingPreference();
    preference.type = type;
    setAntialiasingPreference(preference);
}

void VtkAntialiasingSettings::setAntialiasingSamples(int samples) {
    if (!isMsaaSampleCount(samples)) {
        return;
    }
    auto preference = antialiasingPreference();
    preference.samples = samples;
    setAntialiasingPreference(preference);
}

void VtkAntialiasingSettings::setAntialiasingPreference(AntialiasingPreference preference) {
    {
        const std::lock_guard lock(m_access->m_mutex);
        if (m_access->m_preference == preference) {
            return;
        }
        ++preference.revision;
        m_access->m_preference = preference;
    }
    m_antialiasingResults = {};
    saveSettings();
    emit antialiasingChanged();
    emit antialiasingResultChanged();
}

void VtkAntialiasingSettings::applyResult(RendererRole role, quint64 revision,
                                         AntialiasingResult result) {
    if (revision != antialiasingPreference().revision) {
        return;
    }
    auto& last = m_antialiasingResults[role == RendererRole::Prepare ? 0 : 1];
    if (last != result) {
        last = result;
        emit antialiasingResultChanged();
    }
}

std::optional<VtkAntialiasingSettings::AntialiasingResult>
VtkAntialiasingSettings::antialiasingResult(RendererRole role) const {
    return m_antialiasingResults[role == RendererRole::Prepare ? 0 : 1];
}
