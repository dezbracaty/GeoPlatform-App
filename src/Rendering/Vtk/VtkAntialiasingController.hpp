#pragma once

#include <VtkAntialiasingSettings.hpp>

class VtkAntialiasingController : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool antialiasing READ antialiasing WRITE setAntialiasing NOTIFY antialiasingChanged)
    Q_PROPERTY(AntialiasingType antialiasingType READ antialiasingType WRITE setAntialiasingType NOTIFY antialiasingChanged)
    Q_PROPERTY(int antialiasingSamples READ antialiasingSamples WRITE setAntialiasingSamples NOTIFY antialiasingChanged)
    Q_PROPERTY(QString prepareAntialiasing READ prepareAntialiasing NOTIFY antialiasingResultChanged)
    Q_PROPERTY(QString previewAntialiasing READ previewAntialiasing NOTIFY antialiasingResultChanged)

public:
    enum AntialiasingType { FXAA = VtkAntialiasingSettings::Fxaa, MSAA = VtkAntialiasingSettings::Msaa };
    Q_ENUM(AntialiasingType)

    explicit VtkAntialiasingController(QObject* parent = nullptr)
        : QObject(parent), m_settings(VtkAntialiasingSettings::guiInstance()) {
        connect(&m_settings, &VtkAntialiasingSettings::antialiasingChanged,
                this, &VtkAntialiasingController::antialiasingChanged);
        connect(&m_settings, &VtkAntialiasingSettings::antialiasingResultChanged,
                this, &VtkAntialiasingController::antialiasingResultChanged);
    }

    bool antialiasing() const {
        return m_settings.antialiasingPreference().enabled;
    }

    void setAntialiasing(bool enabled) {
        m_settings.setAntialiasingEnabled(enabled);
    }

    AntialiasingType antialiasingType() const {
        return static_cast<AntialiasingType>(m_settings.antialiasingPreference().type);
    }

    void setAntialiasingType(AntialiasingType type) {
        m_settings.setAntialiasingType(static_cast<VtkAntialiasingSettings::AntialiasingType>(type));
    }

    int antialiasingSamples() const {
        return m_settings.antialiasingPreference().samples;
    }

    void setAntialiasingSamples(int samples) {
        m_settings.setAntialiasingSamples(samples);
    }

    QString prepareAntialiasing() const {
        return describeAntialiasing(GeoPlatform::Rendering::RendererRole::Prepare);
    }

    QString previewAntialiasing() const {
        return describeAntialiasing(GeoPlatform::Rendering::RendererRole::Preview);
    }

signals:
    void antialiasingChanged();
    void antialiasingResultChanged();

private:
    QString describeAntialiasing(GeoPlatform::Rendering::RendererRole role) const {
        const auto result = m_settings.antialiasingResult(role);
        if (!result) {
            return tr("Waiting for viewport");
        }
        using Fallback = VtkAntialiasingSettings::AntialiasingFallback;
        switch (result->fallback) {
        case Fallback::DepthPeeling: return tr("FXAA (depth peeling is enabled)");
        case Fallback::SampleCount: return tr("FXAA (requested MSAA sample count is unavailable)");
        case Fallback::Framebuffer: return tr("FXAA (MSAA framebuffer or resolve is unavailable)");
        case Fallback::None: break;
        }
        if (result->samples > 0) {
            return tr("MSAA %1×").arg(result->samples);
        }
        return result->fxaa ? QStringLiteral("FXAA") : tr("Off");
    }

    VtkAntialiasingSettings& m_settings;
};
