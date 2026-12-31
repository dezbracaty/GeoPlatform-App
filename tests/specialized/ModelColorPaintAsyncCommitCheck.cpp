#include "DBRelationsRegistration.hpp"
#include <AppDBTypes.hpp>
#include "DocumentManager.hpp"
#include "TestModelGraphFixture.hpp"
#include "ModelColorPaintComputeCoordinator.hpp"
#include "ModelSurfaceColorCodec.hpp"
#include "ModelSurfaceColorDB.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <iostream>

namespace {
int fail(const char* message) {
    std::cerr << message << std::endl;
    return 1;
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    auto* document = DocumentManager::instance();
    GeoPlatform::DBRelations::registerModule();
    DocumentManager::instance()->transactionDocument().clearHistory();

    auto topology = std::make_shared<OrcaIndexedMesh>();
    std::vector<GeomTriangle> source;
    // Enough untouched triangles to make worker initialization observable,
    // while the first triangle remains the only connected painted component.
    topology->vertices.reserve(180003);
    topology->triangles.reserve(60001);
    topology->neighbors.reserve(60001);
    topology->faceNormals.reserve(60001);
    source.reserve(60001);
    topology->vertices.insert(topology->vertices.end(), {
        {-10.0f, -10.0f, 0.0f}, {10.0f, -10.0f, 0.0f}, {0.0f, 10.0f, 0.0f}});
    topology->triangles.push_back({0, 1, 2});
    topology->neighbors.push_back({-1, -1, -1});
    topology->faceNormals.push_back({0.0f, 0.0f, 1.0f});
    source.push_back(
        {{-10.0f, -10.0f, 0.0f}, {10.0f, -10.0f, 0.0f}, {0.0f, 10.0f, 0.0f}});
    for (int i = 0; i < 60000; ++i) {
        const int base = static_cast<int>(topology->vertices.size());
        const float x = 1000.0f + static_cast<float>(i) * 2.0f;
        topology->vertices.insert(topology->vertices.end(), {
            {x, 0.0f, 0.0f}, {x + 1.0f, 0.0f, 0.0f}, {x, 1.0f, 0.0f}});
        topology->triangles.push_back({base, base + 1, base + 2});
        topology->neighbors.push_back({-1, -1, -1});
        topology->faceNormals.push_back({0.0f, 0.0f, 1.0f});
        source.push_back(
            {{x, 0.0f, 0.0f}, {x + 1.0f, 0.0f, 0.0f}, {x, 1.0f, 0.0f}});
    }

    const auto graph = createTestModelGraph(source, "async-paint-check");
    auto mesh = graph.instance;
    auto part = graph.part;
    if (!document || !mesh || !part) return fail("failed to create test model");

    ModelColorStrokeRequest request;
    request.modelId = mesh->getDBInstanceID();
    request.partId = part->getDBInstanceID();
    request.meshRevision = part->geometry()->revision();
    request.baseRevision = 0;
    request.sourceTriangleCount = static_cast<int>(topology->triangles.size());
    request.topologyFingerprint = ModelSurfaceColorCodec::topologyFingerprint(source);
    request.topology = topology;
    request.labelId = 1;
    request.palette = {QColor("#e53935")};
    ModelColorStrokeSample sample;
    sample.screenPosition = {1, 1};
    sample.facetId = 0;
    sample.paintHit = {0.0f, 0.0f, 0.0f};
    sample.cameraPaintPosition = {0.0f, 0.0f, 100.0f};
    sample.radiusWorld = 5.0f;
    request.samples.push_back(sample);

    auto* coordinator = ModelColorPaintComputeCoordinator::instance();
    QEventLoop loop;
    QTimer heartbeat;
    int heartbeatTicks = 0;
    heartbeat.setInterval(1);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { ++heartbeatTicks; });
    bool finished = false;
    bool resultOnGuiThread = false;
    std::shared_ptr<const ModelColorStrokeResult> committed;
    const auto strokeConnection = QObject::connect(
        coordinator, &ModelColorPaintComputeCoordinator::strokeFinished,
        &loop, [&](std::shared_ptr<const ModelColorStrokeResult> result) {
        if (result->modelId != mesh->getDBInstanceID()) return;
        finished = true;
        resultOnGuiThread = QThread::currentThread() == app.thread();
        committed = std::move(result);
        loop.quit();
    });
    heartbeat.start();
    QElapsedTimer submitTimer;
    submitTimer.start();
    const auto token = coordinator->submit(request);
    const qint64 submitMs = submitTimer.elapsed();
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    loop.exec();
    heartbeat.stop();

    if (token == 0 || submitMs >= 20) return fail("stroke submit blocked the GUI thread");
    if (!finished || !committed || !committed->success || !committed->changed) {
        return fail("asynchronous stroke did not commit");
    }
    if (!resultOnGuiThread || heartbeatTicks == 0) {
        return fail("worker blocked the GUI event loop or committed off-thread");
    }
    const auto children = document->getOwnedChildren(part->getDBInstanceID());
    // Geometry, Material and SurfaceColor are all relation-owned Part
    // resources; no resource mirrors the relation in a DBID property.
    if (children.size() != 3) return fail("surface-color component was not owned by part");
    const auto stateId = std::find_if(
        children.begin(), children.end(), [document](DBInstanceID childId) {
            return document->getDBInstanceType(childId) ==
                AppDBTypes::MODEL_SURFACE_COLOR_DB;
        });
    auto state = std::dynamic_pointer_cast<ModelSurfaceColorDB>(
        stateId != children.end() ? document->getDBInstance(*stateId) : nullptr);
    if (!state || state->getRevision() != 1 || state->getSurfaceColorData().empty()) {
        return fail("formal surface-color state was not committed once");
    }
    if (!committed->renderProjection || !committed->renderProjection->valid ||
        findSurfaceColorRenderProjection(makeSurfaceColorRenderProjectionKey(
            state->getTopologyFingerprint(), state->getSurfaceColorData(),
            state->getSourceTriangleCount())) != committed->renderProjection) {
        return fail("committed stroke did not publish its exact render projection");
    }

    // A second ordered command must reuse the worker-side selector instead of
    // reconstructing the increasingly split mesh from serialized state.
    ModelColorStrokeRequest nextRequest = request;
    nextRequest.baseRevision = 1;
    nextRequest.baseState = committed->state;
    nextRequest.labelId = 2;
    nextRequest.palette = {QColor("#e53935"), QColor("#fdd835")};
    finished = false;
    committed.reset();
    const auto nextToken = coordinator->submit(std::move(nextRequest));
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    loop.exec();
    if (nextToken == 0 || !finished || !committed || !committed->success ||
        !committed->changed || !committed->reusedWorkerSession ||
        state->getRevision() != 2) {
        return fail("ordered stroke did not reuse and advance the worker session");
    }
    if (!committed->renderProjection ||
        findSurfaceColorRenderProjection(makeSurfaceColorRenderProjectionKey(
            state->getTopologyFingerprint(), state->getSurfaceColorData(),
            state->getSourceTriangleCount())) != committed->renderProjection) {
        return fail("render projection exchange did not advance atomically by revision");
    }
    const auto revisionTwoState = committed->state;

    // A result computed against revision 0 must not overwrite revision 2.
    finished = false;
    committed.reset();
    const auto staleToken = coordinator->submit(request);
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    loop.exec();
    if (staleToken == 0 || !finished || !committed || committed->success ||
        state->getRevision() != 2) {
        return fail("stale stroke revision was not rejected");
    }

    {
        auto& history = document->transactionDocument();
        auto activeEdit = history.beginTransaction("Competing document edit");
        if (!activeEdit) return fail("could not start competing edit");
        const auto undoCount = history.getUndoStackSize();
        ModelColorStrokeRequest busyRequest = request;
        busyRequest.baseRevision = 2;
        busyRequest.baseState = revisionTwoState;
        finished = false;
        committed.reset();
        const auto busyToken = coordinator->submit(std::move(busyRequest));
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        loop.exec();
        if (busyToken == 0 || !finished || !committed || !committed->changed ||
            committed->success || committed->error.isEmpty() ||
            state->getRevision() != 2 || !activeEdit->isActive() ||
            history.getUndoStackSize() != undoCount) {
            return fail("busy document changed or failed to reject asynchronous paint");
        }
        activeEdit->commit();
    }

    // Gap candidates use the same worker service, but remain preview-only and
    // must neither block the event loop nor mutate the formal DB revision.
    auto gapTopology = std::make_shared<OrcaIndexedMesh>();
    gapTopology->vertices = {
        {0, 0, 0}, {1, 0, 0}, {0, 0.1f, 0}, {0, -4, 0}, {0, 2, 0}};
    gapTopology->triangles = {{1, 0, 3}, {0, 1, 2}, {1, 4, 2}};
    gapTopology->neighbors = {{1, -1, -1}, {0, 2, -1}, {1, -1, -1}};
    gapTopology->faceNormals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    ManualSupportOrcaScaffold gapState;
    gapState.load_mesh(gapTopology->vertices, gapTopology->triangles,
                       gapTopology->neighbors, gapTopology->faceNormals);
    if (!gapState.paint_triangle(0, {0.3f, -0.5f, 0.0f}, 1) ||
        !gapState.paint_triangle(2, {0.3f, 0.5f, 0.0f}, 1)) {
        return fail("failed to construct asynchronous gap preview state");
    }
    std::vector<GeomTriangle> gapSource;
    gapSource.reserve(gapTopology->triangles.size());
    const auto asVector3 = [](const QVector3D& point) {
        return Vector3(point.x(), point.y(), point.z());
    };
    for (const auto& triangle : gapTopology->triangles) {
        gapSource.emplace_back(
            asVector3(gapTopology->vertices[static_cast<std::size_t>(triangle[0])]),
            asVector3(gapTopology->vertices[static_cast<std::size_t>(triangle[1])]),
            asVector3(gapTopology->vertices[static_cast<std::size_t>(triangle[2])]));
    }
    const auto gapGraph = createTestModelGraph(
        gapSource, "async-gap-fill-check");
    auto gapMesh = gapGraph.instance;
    auto gapPart = gapGraph.part;
    if (!gapMesh || !gapPart) return fail("failed to create asynchronous gap-fill model");
    ModelColorGapPreviewRequest gapRequest;
    gapRequest.modelId = gapMesh->getDBInstanceID();
    gapRequest.partId = gapPart->getDBInstanceID();
    gapRequest.topology = gapTopology;
    gapRequest.baseState = gapState.snapshot_state();
    gapRequest.gapArea = 0.2f;
    bool gapFinished = false;
    std::shared_ptr<const ModelColorGapPreviewResult> gapResult;
    QObject::connect(coordinator, &ModelColorPaintComputeCoordinator::gapPreviewFinished,
                     &loop, [&](std::shared_ptr<const ModelColorGapPreviewResult> result) {
        if (result->modelId != gapMesh->getDBInstanceID()) return;
        gapFinished = true;
        gapResult = std::move(result);
        loop.quit();
    });
    heartbeatTicks = 0;
    heartbeat.start();
    submitTimer.restart();
    const auto gapToken = coordinator->submitGapPreview(std::move(gapRequest));
    const qint64 gapSubmitMs = submitTimer.elapsed();
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    loop.exec();
    heartbeat.stop();
    if (gapToken == 0 || gapSubmitMs >= 20 || !gapFinished || !gapResult ||
        !gapResult->success || gapResult->candidates.size() != 1 ||
        gapResult->candidates.front().state != 1) {
        std::cerr << "gapToken=" << gapToken << " submitMs=" << gapSubmitMs
                  << " finished=" << gapFinished
                  << " success=" << (gapResult && gapResult->success)
                  << " candidates=" << (gapResult ? gapResult->candidates.size() : 0)
                  << std::endl;
        return fail("asynchronous gap preview did not return the expected candidate");
    }
    if (state->getRevision() != 2 ||
        !document->getOwnedChildren(gapMesh->getDBInstanceID()).empty()) {
        return fail("gap preview mutated formal surface-color data");
    }

    // The explicit Perform action commits exactly the candidates exposed by
    // the preview. A follow-up preview must then report no remaining gap.
    ModelColorStrokeRequest gapFillRequest;
    gapFillRequest.modelId = gapMesh->getDBInstanceID();
    gapFillRequest.partId = gapPart->getDBInstanceID();
    gapFillRequest.meshRevision = gapPart->geometry()->revision();
    gapFillRequest.baseRevision = 0;
    gapFillRequest.sourceTriangleCount = static_cast<int>(gapSource.size());
    gapFillRequest.topologyFingerprint =
        ModelSurfaceColorCodec::topologyFingerprint(gapSource);
    gapFillRequest.topology = gapTopology;
    gapFillRequest.baseState = gapState.snapshot_state();
    gapFillRequest.labelId = 1;
    gapFillRequest.palette = {QColor("#e53935")};
    ModelColorStrokeSample gapFillSample;
    gapFillSample.tool = ModelColorPaintTool::GapFill;
    gapFillSample.gapArea = 0.2f;
    gapFillRequest.samples.push_back(gapFillSample);
    bool gapCommitFinished = false;
    std::shared_ptr<const ModelColorStrokeResult> gapCommitResult;
    const auto gapStrokeConnection = QObject::connect(
        coordinator, &ModelColorPaintComputeCoordinator::strokeFinished,
        &loop, [&](std::shared_ptr<const ModelColorStrokeResult> result) {
            if (result->modelId != gapMesh->getDBInstanceID()) return;
            gapCommitFinished = true;
            gapCommitResult = std::move(result);
            loop.quit();
        });
    const auto gapCommitToken = coordinator->submit(std::move(gapFillRequest));
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    loop.exec();
    if (gapCommitToken == 0 || !gapCommitFinished || !gapCommitResult ||
        !gapCommitResult->success || !gapCommitResult->changed) {
        return fail("perform gap fill did not commit previewed candidates");
    }
    const auto gapChildren = document->getOwnedChildren(gapPart->getDBInstanceID());
    const auto gapStateId = std::find_if(
        gapChildren.begin(), gapChildren.end(), [document](DBInstanceID childId) {
            return document->getDBInstanceType(childId) ==
                AppDBTypes::MODEL_SURFACE_COLOR_DB;
        });
    auto gapFormalState = gapStateId != gapChildren.end()
        ? std::dynamic_pointer_cast<ModelSurfaceColorDB>(
              document->getDBInstance(*gapStateId))
        : nullptr;
    if (!gapFormalState || gapFormalState->getRevision() != 1) {
        return fail("perform gap fill did not persist formal surface-color data");
    }
    QObject::disconnect(gapStrokeConnection);

    gapFinished = false;
    gapResult.reset();
    ModelColorGapPreviewRequest filledGapPreview;
    filledGapPreview.modelId = gapMesh->getDBInstanceID();
    filledGapPreview.partId = gapPart->getDBInstanceID();
    filledGapPreview.topology = gapTopology;
    filledGapPreview.baseState = gapCommitResult->state;
    filledGapPreview.gapArea = 0.2f;
    const auto filledGapToken =
        coordinator->submitGapPreview(std::move(filledGapPreview));
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    loop.exec();
    if (filledGapToken == 0 || !gapFinished || !gapResult ||
        !gapResult->success || !gapResult->candidates.empty()) {
        return fail("gap preview did not clear after perform gap fill");
    }

    // Exiting a paint session invalidates the running command immediately.
    // A replacement session must be able to submit without inheriting the old
    // logical pending lock, even while the cancelled worker callback unwinds.
    QObject::disconnect(strokeConnection);
    ModelColorStrokeRequest cancelledRequest = request;
    cancelledRequest.baseRevision = 2;
    cancelledRequest.baseState = revisionTwoState;
    cancelledRequest.labelId = 1;
    cancelledRequest.samples.front().tool = ModelColorPaintTool::HeightRange;
    cancelledRequest.samples.front().heightRange = 0.2f;
    const auto cancelledToken = coordinator->submit(std::move(cancelledRequest));
    if (cancelledToken == 0 || !coordinator->hasPending(mesh->getDBInstanceID())) {
        return fail("failed to create cancellable paint command");
    }
    coordinator->invalidateModel(mesh->getDBInstanceID());
    if (coordinator->hasPending(mesh->getDBInstanceID())) {
        return fail("invalidated paint command retained a logical pending lock");
    }

    ModelColorStrokeRequest recoveryRequest = request;
    recoveryRequest.baseRevision = 2;
    recoveryRequest.baseState = revisionTwoState;
    recoveryRequest.labelId = 1;
    std::uint64_t recoveryToken = 0;
    bool recoveryFinished = false;
    std::shared_ptr<const ModelColorStrokeResult> recoveryResult;
    QObject::connect(
        coordinator, &ModelColorPaintComputeCoordinator::strokeFinished,
        &loop, [&](std::shared_ptr<const ModelColorStrokeResult> result) {
            if (result->token != recoveryToken) return;
            recoveryFinished = true;
            recoveryResult = std::move(result);
            loop.quit();
        });
    recoveryToken = coordinator->submit(std::move(recoveryRequest));
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    loop.exec();
    if (recoveryToken == 0 || !recoveryFinished || !recoveryResult ||
        !recoveryResult->success || !recoveryResult->changed ||
        recoveryResult->reusedWorkerSession || state->getRevision() != 3) {
        return fail("replacement paint session did not recover after cancellation");
    }
    return 0;
}
