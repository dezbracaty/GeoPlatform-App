#pragma once

#include <QObject>
#include <RendererRole.hpp>
#include <array>
#include <memory>
#include <mutex>
#include <optional>

class VtkAntialiasingSettings final : public QObject {
    Q_OBJECT
public:
    enum AntialiasingType { Fxaa, Msaa };

    struct AntialiasingPreference {
        bool enabled = true;
        AntialiasingType type = Fxaa;
        int samples = 4;
        quint64 revision = 0;
        bool operator==(const AntialiasingPreference&) const = default;
    };

    enum class AntialiasingFallback { None, DepthPeeling, SampleCount, Framebuffer };

    struct AntialiasingResult {
        bool fxaa = false;
        int samples = 0;
        AntialiasingFallback fallback = AntialiasingFallback::None;
        bool operator==(const AntialiasingResult&) const = default;
    };


    // A retiring render worker may outlive the GUI settings owner.
    class WorkerAccess {
    public:
        AntialiasingPreference preference() const;
        void subscribe(QObject* context, std::function<void()> callback);
        void report(GeoPlatform::Rendering::RendererRole role, quint64 revision,
                    AntialiasingResult result);

    private:
        friend class VtkAntialiasingSettings;
        mutable std::mutex m_mutex;
        AntialiasingPreference m_preference;
        VtkAntialiasingSettings* m_owner = nullptr;
    };

    VtkAntialiasingSettings();
    ~VtkAntialiasingSettings() override;
    static VtkAntialiasingSettings& guiInstance();
    static std::shared_ptr<WorkerAccess> workerAccess();

    AntialiasingPreference antialiasingPreference() const { return m_access->preference(); }
    void setAntialiasingEnabled(bool enabled);
    void setAntialiasingType(AntialiasingType type);
    void setAntialiasingSamples(int samples);
    std::optional<AntialiasingResult> antialiasingResult(GeoPlatform::Rendering::RendererRole role) const;

signals:
    void antialiasingChanged();
    void antialiasingResultChanged();

private:
    void saveSettings();
    void setAntialiasingPreference(AntialiasingPreference preference);
    void applyResult(GeoPlatform::Rendering::RendererRole role, quint64 revision,
                     AntialiasingResult result);

    const std::shared_ptr<WorkerAccess> m_access = std::make_shared<WorkerAccess>();
    std::array<std::optional<AntialiasingResult>, 2> m_antialiasingResults;
};
