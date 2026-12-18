#include "ModelSurfaceColorCodec.hpp"
#include "SurfaceColorRenderProjection.hpp"

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {

int fail(const char* message) {
    std::cerr << message << '\n';
    return 1;
}

} // namespace

int main() {
    const std::vector<GeomTriangle> triangles{
        {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
    ManualSupportOrcaScaffold::TriangleSplittingData state;
    std::string encodedState;
    if (!ModelSurfaceColorCodec::encode(state, &encodedState)) {
        return fail("unable to encode projection test state");
    }
    const std::string fingerprint =
        ModelSurfaceColorCodec::topologyFingerprint(triangles);
    const auto key = makeSurfaceColorRenderProjectionKey(
        fingerprint, encodedState, static_cast<int>(triangles.size()));
    if (!key.valid) return fail("content projection key is invalid");

    std::mutex mutex;
    std::condition_variable condition;
    bool releaseFactory = false;
    int factoryCalls = 0;
    int callbackCalls = 0;
    std::vector<std::shared_ptr<const SurfaceColorRenderProjectionResult>> results;
    const auto diagnosticsBefore = surfaceColorRenderProjectionDiagnostics();

    const auto makeInput = [&] {
        {
            std::unique_lock lock(mutex);
            ++factoryCalls;
            condition.notify_all();
            condition.wait(lock, [&] { return releaseFactory; });
        }
        SurfaceColorRenderProjectionInput input;
        input.sourceTriangles = triangles;
        input.encodedState = encodedState;
        input.topologyFingerprint = fingerprint;
        input.indexedTriangleCount = static_cast<int>(triangles.size());
        return input;
    };
    const auto receive = [&](
        std::shared_ptr<const SurfaceColorRenderProjectionResult> result) {
        std::lock_guard lock(mutex);
        results.push_back(std::move(result));
        ++callbackCalls;
        condition.notify_all();
    };

    auto first = SurfaceColorRenderProjectionRequestDisposition::Rejected;
    std::thread firstRequester([&] {
        first = requestSurfaceColorRenderProjection(
            {key, makeInput}, receive);
    });
    bool factoryStarted = false;
    {
        std::unique_lock lock(mutex);
        factoryStarted = condition.wait_for(
            lock, std::chrono::seconds(2),
            [&] { return factoryCalls == 1; });
    }
    if (!factoryStarted) {
        {
            std::lock_guard lock(mutex);
            releaseFactory = true;
        }
        condition.notify_all();
        firstRequester.join();
        return fail("projection snapshot did not start");
    }
    const auto second = requestSurfaceColorRenderProjection(
        {key, makeInput}, receive);
    const auto third = requestSurfaceColorRenderProjection(
        {key, makeInput}, receive);
    if (second != SurfaceColorRenderProjectionRequestDisposition::Coalesced ||
        third != SurfaceColorRenderProjectionRequestDisposition::Coalesced) {
        {
            std::lock_guard lock(mutex);
            releaseFactory = true;
        }
        condition.notify_all();
        firstRequester.join();
        return fail("concurrent projection requests were not coalesced");
    }
    {
        std::lock_guard lock(mutex);
        releaseFactory = true;
    }
    condition.notify_all();
    firstRequester.join();
    if (first != SurfaceColorRenderProjectionRequestDisposition::Scheduled) {
        return fail("first content projection request was not scheduled");
    }
    {
        std::unique_lock lock(mutex);
        if (!condition.wait_for(lock, std::chrono::seconds(5),
                                [&] { return callbackCalls == 3; })) {
            return fail("coalesced consumers did not all receive a result");
        }
    }
    if (factoryCalls != 1 || results.size() != 3 || !results.front() ||
        !results.front()->valid || results[0] != results[1] ||
        results[1] != results[2]) {
        return fail("single-flight consumers did not share one immutable result");
    }

    bool cachedCallback = false;
    const auto cached = requestSurfaceColorRenderProjection(
        {key, makeInput},
        [&](std::shared_ptr<const SurfaceColorRenderProjectionResult> result) {
            cachedCallback = result == results.front();
        });
    if (cached != SurfaceColorRenderProjectionRequestDisposition::Cached ||
        !cachedCallback || factoryCalls != 1) {
        return fail("completed projection was not served from content cache");
    }

    const auto diagnosticsAfter = surfaceColorRenderProjectionDiagnostics();
    if (diagnosticsAfter.scheduled != diagnosticsBefore.scheduled + 1 ||
        diagnosticsAfter.coalesced < diagnosticsBefore.coalesced + 2 ||
        diagnosticsAfter.cacheHits < diagnosticsBefore.cacheHits + 1 ||
        diagnosticsAfter.inFlight != diagnosticsBefore.inFlight) {
        return fail("projection service diagnostics do not match execution");
    }
    return 0;
}
