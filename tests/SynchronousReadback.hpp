#pragma once

#include <IRendererSession.hpp>

#include <utility>

namespace GeoPlatform::Rendering::Test {

class ReadbackCompletion final : public IFrameCompletion {
public:
    explicit ReadbackCompletion(bool completed) : m_completed(completed) {}
    CompletionStatus poll() noexcept override {
        return m_completed ? CompletionStatus::Complete : CompletionStatus::Failed;
    }
    bool wait() noexcept override { return m_completed; }

private:
    bool m_completed;
};

class ReadbackFrame final {
public:
    ReadbackFrame(IRendererSession& session, FrameId id) : m_session(session), m_id(id) {}
    ReadbackFrame(const ReadbackFrame&) = delete;
    ReadbackFrame& operator=(const ReadbackFrame&) = delete;

    ~ReadbackFrame() {
        if (!m_id) return;
        if (m_started) finish(false);
        else discard();
    }
    void begin() {
        m_started = true;
        m_session.acknowledgeFrameAcquired(m_id);
    }
    void finish(bool success) {
        const auto completion = std::make_shared<ReadbackCompletion>(success);
        m_session.releaseFrame({std::exchange(m_id, 0), completion});
    }
    void discard() {
        m_session.discardFrame(std::exchange(m_id, 0));
    }

private:
    IRendererSession& m_session;
    FrameId m_id;
    bool m_started{};
};

} // namespace GeoPlatform::Rendering::Test
