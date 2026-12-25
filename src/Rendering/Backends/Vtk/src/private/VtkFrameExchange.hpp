#pragma once

#include <PresentableFrame.hpp>
#include <FrameSynchronization.hpp>
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace GeoPlatform::Rendering {

// CPU ownership only. Native FBOs/fences belong exclusively to RenderThread.
class VtkFrameExchange {
public:
    // Retired consumer + displayed current + Published + one producer can
    // overlap without making GPU completion part of the next frame's clock.
    static constexpr std::size_t buffersPerGeneration = 4;
    static constexpr std::size_t maximumBuffers = buffersPerGeneration * 2;
    static constexpr std::size_t maximumProducers = 2;
    enum class State { Free, Rendering, AwaitProducer, Published, Acquired, Retired };
    enum class PublishResult { Published, Blocked, Discarded };
    struct Slot {
        std::uint64_t bufferId{};
        std::uint64_t generation{};
        State state{State::Free};
        PresentableFrame frame;
        FrameCompletion consumer;
        bool installed{};
        FrameId dbRefreshFrameId{};
    };

    bool addBuffer(std::uint64_t bufferId, std::uint64_t generation,
                   const PresentableFrame& texture) {
        std::lock_guard lock(m_mutex);
        if (m_slots.size() >= maximumBuffers) return false;
        m_slots.push_back({bufferId, generation, State::Free, texture, {}, false});
        return true;
    }
    void activate(std::uint64_t generation) {
        std::lock_guard lock(m_mutex);
        m_generation = generation;
        for (auto& s : m_slots)
            if (s.generation != generation && s.state == State::Published)
                free(s);
    }
    std::optional<Slot> reserveForRender() {
        std::lock_guard lock(m_mutex);
        if (m_suspended || m_stopping || m_faulted) return {};
        if (producerCount() >= maximumProducers) return {};
        for (auto& s : m_slots) {
            if (s.generation == m_generation && s.state == State::Free) {
                s.state = State::Rendering;
                s.frame.frameId = m_nextFrame++;
                return s;
            }
        }
        return {};
    }
    bool canRender() const {
        std::lock_guard lock(m_mutex);
        if (m_suspended || m_stopping || m_faulted) return false;
        if (m_slots.empty()) return true; // first task allocates the initial generation
        if (producerCount() >= maximumProducers) return false;
        for (const auto& s : m_slots)
            if (s.generation == m_generation && s.state == State::Free) return true;
        return false;
    }
    void cancelUnsubmitted(FrameId id) {
        std::lock_guard lock(m_mutex);
        if (auto* slot = find(id); slot && slot->state == State::Rendering) free(*slot);
    }
    bool markSubmitted(FrameId id, bool dbUpdated = false, qint64 sceneSyncStartedNs = 0) {
        std::lock_guard lock(m_mutex);
        auto* s = find(id);
        if (!s || s->state != State::Rendering) return false;
        s->frame.sceneSyncStartedNs = sceneSyncStartedNs;
        // Inherit the last submitted refresh even if its slot was discarded.
        if (dbUpdated) m_latestDbRefreshFrameId = id;
        s->dbRefreshFrameId = m_latestDbRefreshFrameId;
        s->state = State::AwaitProducer;
        return true;
    }
    PublishResult producerCompleted(FrameId id) {
        std::lock_guard lock(m_mutex);
        auto* s = find(id);
        if (!s || s->state != State::AwaitProducer) return PublishResult::Discarded;
        if (m_stopping || m_suspended || s->generation != m_generation) {
            free(*s);
            return PublishResult::Discarded;
        }
        // Preserve FIFO even when physical slots are recycled out of order.
        // GPU completion never permits overwriting a Published owner.
        for (const auto& other : m_slots)
            if (other.state == State::Published ||
                ((other.state == State::Rendering || other.state == State::AwaitProducer) &&
                 other.frame.frameId < id)) return PublishResult::Blocked;
        s->state = State::Published;
        return PublishResult::Published;
    }
    std::optional<PresentableFrame> acquire() {
        std::lock_guard lock(m_mutex);
        if (m_stopping || m_suspended || m_faulted) return {};
        for (auto& s : m_slots) {
            if (s.state == State::Published) {
                s.state = State::Acquired;
                return s.frame;
            }
        }
        return {};
    }
    bool installed(FrameId id) {
        std::lock_guard lock(m_mutex);
        auto* s = find(id);
        if (!s || s->state != State::Acquired || s->installed) return false;
        s->installed = true;
        return true;
    }
    bool acknowledgeOutput(FrameId id) {
        std::lock_guard lock(m_mutex);
        auto* s = find(id);
        if (!s || s->state != State::Acquired || !s->installed ||
            s->dbRefreshFrameId <= m_acknowledgedDbRefreshFrameId) return false;
        m_acknowledgedDbRefreshFrameId = s->dbRefreshFrameId;
        return true;
    }
    bool discard(FrameId id) {
        std::lock_guard lock(m_mutex);
        auto* s = find(id);
        if (!s || (s->state != State::Published &&
                   !(s->state == State::Acquired && !s->installed))) return false;
        free(*s);
        return true;
    }
    bool release(const FrameRelease& release) {
        std::lock_guard lock(m_mutex);
        auto* s = find(release.frameId);
        if (!release.isValid() || !s || s->state != State::Acquired || !s->installed)
            return false;
        s->consumer = release.consumerCompletion;
        s->state = State::Retired;
        return true;
    }
    bool consumerCompleted(FrameId id) {
        FrameCompletion completed;
        {
            std::lock_guard lock(m_mutex);
            auto* s = find(id);
            if (!s || s->state != State::Retired) return false;
            completed = std::move(s->consumer);
            free(*s);
        }
        return true;
    }
    std::vector<Slot> snapshot() const {
        std::lock_guard lock(m_mutex);
        return m_slots;
    }
    bool removeFreeGeneration(std::uint64_t generation) {
        std::lock_guard lock(m_mutex);
        for (const auto& s : m_slots)
            if (s.generation == generation && s.state != State::Free) return false;
        std::erase_if(m_slots, [generation](const Slot& s) { return s.generation == generation; });
        return true;
    }
    void suspend(bool suspended) {
        std::lock_guard lock(m_mutex);
        m_suspended = suspended;
        if (suspended)
            for (auto& s : m_slots) if (s.state == State::Published) free(s);
    }
    void stop() {
        std::lock_guard lock(m_mutex);
        m_stopping = true;
        for (auto& s : m_slots) if (s.state == State::Published) free(s);
    }
    void fault() { std::lock_guard lock(m_mutex); m_faulted = true; }
    bool drained() const {
        std::lock_guard lock(m_mutex);
        for (const auto& s : m_slots) if (s.state != State::Free) return false;
        return true;
    }
private:
    // Caller holds m_mutex; reserve and the scheduling hint use the same bound.
    std::size_t producerCount() const {
        std::size_t count = 0;
        for (const auto& s : m_slots)
            if (s.state == State::Rendering || s.state == State::AwaitProducer) ++count;
        return count;
    }
    Slot* find(FrameId id) {
        if (!id) return nullptr;
        for (auto& s : m_slots) if (s.frame.frameId == id) return &s;
        return nullptr;
    }
    static void free(Slot& s) {
        s.state = State::Free;
        s.frame.frameId = 0;
        s.frame.sceneSyncStartedNs = 0;
        s.installed = false;
        s.consumer.reset();
    }
    mutable std::mutex m_mutex;
    std::vector<Slot> m_slots;
    std::uint64_t m_generation{};
    FrameId m_nextFrame{1};
    FrameId m_latestDbRefreshFrameId{}, m_acknowledgedDbRefreshFrameId{};
    bool m_suspended{}, m_stopping{}, m_faulted{};
};

} // namespace GeoPlatform::Rendering
