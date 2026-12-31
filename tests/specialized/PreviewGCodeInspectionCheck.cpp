#include <SnapService.hpp>
#include <AppDBTypes.hpp>
#include <SnapPreviewHandler.hpp>
#include <InteractionRuntime.hpp>
#include <GCodeLineModel.hpp>
#include <ToolpathInspectHandler.hpp>
#include <SlicingPreviewBridge.hpp>
#include "../TestPickViewport.hpp"
#include <ViewportInputRouter.hpp>
#include <DocumentManager.hpp>
#include <WindowDB.hpp>
#include <CameraDB.hpp>
#include <SnapPreviewDB.hpp>
#include <ImmediateNotifyGuard.hpp>
#include <LibSlicerToolpathAdapter.hpp>
#include <ToolpathPreviewPreparation.hpp>
#include <ToolpathPreviewUtils.hpp>
#include <libslicer/api/Library.hpp>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QCursor>
#include <QWindow>
#include <QQuickWindow>
#include <QQuickItem>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTest>
#include <QSignalSpy>
#include <ActionManager.hpp>
#include <ActionHandlerRegistry.hpp>
#include <QFocusEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <iostream>
#include <stdexcept>

using namespace GeoPlatform;

void checkToolpathPreviewPreparation(const QString& path);
namespace {
    std::unique_ptr<libslicer::Library> previewLibrary() {
        // These cases parse supplied G-code, not the full printer catalog.
        libslicer::LibraryOptions options;
        options.resource_directory = PREPARATION_RESOURCE_ROOT;
        options.vendors = {"Flashforge"};
        return libslicer::Library::open(options);
    }
    void check(bool value, const char* text) {
        if (!value)
            throw std::runtime_error(text);
    }
    void write(const QString& path, const QByteArray& bytes) {
        QFile file(path);
        check(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Cannot write fixture");
        check(file.write(bytes) == bytes.size(), "Cannot write all fixture bytes");
    }
    void sourceModel(const QString& path) {
        const QByteArray bytes = "; unicode \xe4\xb8\xad\xe6\x96\x87\r\n\r\nG1 X1\r\nG1 X2";
        write(path, bytes);
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        ToolpathPreviewData data;
        data.printGCodePath = path.toStdString();
        data.gcodeSource = captureToolpathSource(path).source;
        preview->setPreviewData(std::move(data));
        GCodeLineModel model;
        model.setPreview(preview);
        model.inspect(4, "segment");
        check(model.rowCount() == 4 && model.highlightedLine() == 4, "Source lines/newline accounting failed");
        check(model.data(model.index(1), GCodeLineModel::TextRole).toString().isEmpty(), "Blank source line lost");
        check(model.data(model.index(3), GCodeLineModel::TextRole).toString() == "G1 X2", "Final unterminated line lost");
        check(model.data(model.index(0), GCodeLineModel::TextRole).toString().contains(QString::fromUtf8("中文")), "Unicode text corrupted");
        write(path, "changed\n");
        GCodeLineModel second;
        second.setPreview(preview);
        check(second.rowCount() == 4 && second.data(second.index(3), GCodeLineModel::TextRole).toString() == "G1 X2", "Snapshot followed mutable original");
        model.setPinned(true);
        model.inspect(1, "other");
        check(model.highlightedLine() == 4, "Pinned code changed");
        data = {};
        data.printGCodePath = path.toStdString();
        data.gcodeSource = captureToolpathSource(path).source;
        preview->setPreviewData(std::move(data));
        model.setPreview(preview);
        check(!model.pinned() && model.highlightedLine() == 0 && model.rowCount() == 1, "Generation replacement kept old inspection");
        // Clearing a model must release its installed source.
        model.setPreview({});
        model.setPreview(preview);
        model.setPreview({});
        QCoreApplication::processEvents();
        check(model.rowCount() == 0, "Cleared model retained its source");
        write(path, "G1 X0\n");
        data = {};
        data.printGCodePath = path.toStdString();
        data.gcodeSource = captureToolpathSource(path).source;
        preview->setPreviewData(std::move(data));
        write(path, "a different file\n");
        model.setPreview(preview);
        check(model.rowCount() == 1 && model.data(model.index(0), GCodeLineModel::TextRole).toString() == "G1 X0", "Prepared snapshot followed a changed original");
    }
    void parsedSource(const QString& path) {
        const QByteArray bytes = "; source mapping fixture\nG90\nM83\nG1 Z0.2 F600\n;TYPE:Outer wall\n;WIDTH:0.4\n;HEIGHT:0.2\nG1 X10 Y10 F1200\nG1 X20 Y10 E1\n\n; comment\nG1 X20 Y20 E1\nG2 X10 Y20 I-5 J0 E1\nG1 X10 Y10 E1\n";
        write(path, bytes);
        auto library = previewLibrary();
        check(bool(library), "Cannot open slicer library");
        auto result = library->load_gcode_preview({path.toStdString()});
        for (const auto& diagnostic : result.diagnostics)
            std::cerr << diagnostic.code << ": " << diagnostic.message << "\n";
        check(result.success && result.preview, "G-code preview parser failed");
        auto prepared = prepareToolpathPreview(*result.preview, captureToolpathSource(path));
        check(prepared.error.isEmpty(), "Cannot prepare preview");
        auto data = std::move(prepared.data);
        const auto lines = bytes.split('\n');
        check(!data.segments.empty(), "Parser supplied no path segments");
        bool arc = false;
        for (const auto& segment : data.segments) {
            check(segment.sourceCommandId > 0 && segment.sourceCommandId <= unsigned(lines.size()), "Invalid source line from parser");
            const auto line = lines[int(segment.sourceCommandId) - 1];
            check(line.startsWith("G1 ") || line.startsWith("G2 "), "Path mapped to a comment or wrong source line");
            if (line.startsWith("G2 "))
                arc = true;
        }
        check(arc, "Arc subdivisions lost original source line");
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        preview->setPreviewData(std::move(data));
        preview->setVisible(true);
        preview->setCurrentStep(-1);
        check(preview->snapGeometry() && preview->snapGeometry()->features.size() >= preview->getSegments().size(), "DB did not author path primitives");
        for (bool travel : {false, true})
            for (int step : {-1, 0, 1}) {
                preview->setShowTravel(travel);
                preview->setCurrentStep(step);
                auto alpha = ToolpathPreviewUtils::collectFilterPassAlpha(*preview);
                auto spans = ToolpathPreviewUtils::computeVisibleSegmentSpans(*preview);
                for (std::size_t feature = 0; feature < preview->inspectionElements().size(); ++feature) {
                    const auto& element = preview->inspectionElements()[feature];
                    if (element.kind != ToolpathPreviewDB::InspectionElement::Kind::Segment) continue;
                    const auto i = element.index;
                    bool inSpan = false;
                    for (auto span : spans)
                        if (i >= span.begin && i < span.end)
                            inSpan = true;
                    check(preview->inspectionElementVisible(feature) == (inSpan && alpha[i]), "Pick visibility differs from rendered path visibility");
                    check(element.sourceLine == preview->getSegments()[i].sourceCommandId, "DB lost source mapping");
                }
            }
        preview->clearPreviewData();
        check(!preview->snapGeometry(), "Cleared preview kept pickable primitives");
    }
    // Optional read-only check against an exported job, useful for large-file regressions.
    void exportedJob(const QString& path) {
        QFile file(path);
        check(file.open(QIODevice::ReadOnly), "Cannot read exported job");
        const auto lines = file.readAll().split('\n');
        auto library = previewLibrary();
        check(bool(library), "Cannot open slicer library for exported job");
        auto result = library->load_gcode_preview({path.toStdString()});
        check(result.success && result.preview, "Cannot parse exported job");
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        QElapsedTimer timer;
        timer.start();
        auto prepared = prepareToolpathPreview(*result.preview, captureToolpathSource(path));
        check(prepared.error.isEmpty(), "Cannot prepare exported preview");
        preview->setPreviewData(std::move(prepared.data));
        const auto buildMs = timer.elapsed();
        preview->setVisible(true);
        preview->setShowTravel(true);
        for (const auto& segment : preview->getSegments()) {
            check(segment.sourceCommandId > 0 && segment.sourceCommandId <= unsigned(lines.size()),
                  "Exported segment has an invalid source line");
            check(lines[int(segment.sourceCommandId) - 1].trimmed().startsWith('G'),
                  "Exported motion points to a comment/non-motion source line");
        }
        for (const auto& event : preview->getOptions()) {
            if (event.kind != ToolpathEventKind::FiberCut && event.kind != ToolpathEventKind::FiberDepleted) continue;
            check(event.sourceCommandId > 0 && event.sourceCommandId <= unsigned(lines.size()), "Invalid exported fiber event line");
            check(lines[int(event.sourceCommandId)-1].trimmed() == (event.kind == ToolpathEventKind::FiberCut ?
                  ";FIBER_CUT" : ";FIBER_DEPLETED"), "Exported fiber marker points to wrong source line");
            check(bool(event.fiberRoute), "Exported marker lost route association");
            const auto& route = *event.fiberRoute;
            check(lines[int(route.beginSourceLine)-1].startsWith(";FIBER_BEGIN"), "Wrong block begin");
            check(lines[int(route.endSourceLine)-1].trimmed() == ";FIBER_END", "Wrong block end");
            const auto verify = [&](const auto& ranges, bool tail) {
                for (const auto& range : ranges) for (auto i = range.begin; i < range.end; ++i) {
                    const auto& s = preview->getSegments().at(i);
                    check(tail ? ToolpathPreviewUtils::isFiberTail(s) : ToolpathPreviewUtils::isFiberFinish(s), "Range crossed a process boundary");
                    check(s.sourceCommandId > route.cutSourceLine && s.sourceCommandId < route.endSourceLine, "Route escaped explicit block bounds");
                }
            };
            verify(route.tailRanges, true); verify(route.finishRanges, false);
        }
        const auto bounds = preview->localBounds();
        const auto center = (bounds.min + bounds.max) * .5f;
        auto camera = trans::TransDB::create<CameraDB>();
        camera->setOrbitMode(false);
        camera->setPosition(center + Vector3{0, 0, 1000});
        camera->setTarget(center);
        camera->setUpVector({0, 1, 0});
        ViewportCoordinateSystem coordinates;
        coordinates.setActiveCamera(camera);
        coordinates.setLogicalViewportSize({1200, 800});
        GeoPlatform::Interaction::SnapPointerQuery query;
        query.projection = coordinates.projectionSnapshot();
        query.forPicking = false;
        query.preferPoints = true;
        GeoPlatform::Interaction::SnapTarget target{preview};
        target.eligible = [preview, visibility = preview->inspectionVisibility()](std::size_t i, const auto&) { return preview->inspectionElementVisible(i, visibility); };
        std::vector<double> durations;
        const auto& segments = preview->getSegments();
        for (std::size_t i = 0; i < 100; ++i) {
            const auto& segment = segments[i * (segments.size() - 1) / 99];
            const auto screen = query.projection.screenFromWorld((segment.startMm + segment.endMm) * .5f);
            query.position = {screen.x, screen.y};
            timer.restart();
            interactionSnapService().query(query, {target});
            durations.push_back(timer.nsecsElapsed() / 1.0e6);
        }
        std::sort(durations.begin(), durations.end());
        std::cout << "Exported job: " << segments.size() << " segments, " << lines.size()
                  << " source lines, index " << buildMs << " ms, hover p50 " << durations[50]
                  << " ms, p95 " << durations[95] << " ms\n";
    }

    void navigation(const QString& path) {
        TransientUpdateGuard transient;
        write(path, "; header\nG1 X1\nG1 X2\nG1 X3\n; layer\nG1 X4\nG1 X5\n");
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        ToolpathPreviewData data;
        data.printGCodePath = path.toStdString();
        data.gcodeSource = captureToolpathSource(path).source;
        for (auto id : {10u, 20u, 30u}) {
            ToolpathPreviewLayer layer;
            layer.id = id;
            layer.segmentBegin = id == 10 ? 0 : id == 20 ? 4
                                                         : 6;
            layer.segmentCount = id == 10 ? 4 : id == 20 ? 2
                                                         : 0;
            data.layers.push_back(layer);
        }
        const std::uint32_t sources[] = {0, 2, 3, 4, 6, 7};
        for (int i = 0; i < 6; ++i) {
            ToolpathPreviewSegment segment;
            segment.sourceCommandId = sources[i];
            segment.layerId = i < 4 ? 10 : 20;
            data.segments.push_back(segment);
        }
        preview->setPreviewData(std::move(data));
        preview->setVisible(true);
        auto* bridge = SlicingPreviewBridge::instance();
        bridge->addToolpathPreview(99, "navigation", preview);
        auto* model = bridge->gcodeLines();
        bridge->setLayerRange(0, 1); // Also exercise navigation while indexing is in flight.
        QCoreApplication::processEvents();
        check(model->highlightedLine() == 6, "Layer range did not select upper layer's first command");
        bridge->setCurrentStep(3);
        check(model->highlightedLine() == 7, "Shared Step did not clamp to short current layer");
        bridge->setCurrentStep(0);
        model->setPinned(true);
        model->inspect(2, "hover");
        check(model->highlightedLine() == 6, "Hover ignored pin");
        bridge->setCurrentStep(1);
        check(model->highlightedLine() == 7 && model->pinned(), "Explicit Step navigation was blocked by hover pin");
        bridge->setLayerRange(0, 0);
        check(model->highlightedLine() == 2, "Layer start did not skip unmapped geometry");
        bridge->setCurrentStep(0);
        check(model->highlightedLine() == 0, "Unmapped Step jumped forward to a future command");
        bridge->setCurrentStep(-1);
        check(model->highlightedLine() == 4, "All did not seek to the last current-layer command");
        bridge->setLayerRange(0, 2);
        check(model->highlightedLine() == 0, "Empty current layer retained a previous source line");
        bridge->setPreviewPanelVisible(true);
        bridge->setPreviewInspectorTab("gcode");
        bridge->setPreviewInspectorOpen(false);
        bridge->setLayerRange(1, 1);
        check(model->highlightedLine() == 6 && !bridge->previewInspectorOpen() && bridge->previewPanelVisible(),
              "Navigation reopened the panel or disabled the layer controls");
        const auto color = preview->getColorMode();
        bridge->setPreviewInspectorOpen(true);
        bridge->setPreviewInspectorTab("types");
        check(preview->getColorMode() == color, "Switching inspector tabs changed path color mode");
        bridge->setPreviewInspectorTab("invalid");
        check(bridge->previewInspectorTab() == "types", "Invalid tab accepted");
        auto previewView = trans::TransDB::create<WindowDB>();
        TestPickViewport::Attachment attachment;
        attachment.viewId = previewView->getDBInstanceID();
        attachment.generation = 1;
        attachment.role = GeoPlatform::Rendering::RendererRole::Preview;
        TestPickViewport::attach(attachment);
        auto prepareView = trans::TransDB::create<WindowDB>();
        auto prepareAttachment = attachment;
        prepareAttachment.viewId = prepareView->getDBInstanceID();
        prepareAttachment.role = GeoPlatform::Rendering::RendererRole::Prepare;
        TestPickViewport::attach(prepareAttachment);
        {
            ToolpathInspectHandler handler;
            handler.onEnter({});
            const auto press = [&](DBInstanceID view, int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
                QKeyEvent event(QEvent::KeyPress, key, modifiers);
                return static_cast<IActionHandlerBase&>(handler).onKeyPressEvent(
                    KeyInputEvent{std::uint64_t(view.getValue()), &event});
            };
            bridge->setLayerRange(0, 2);
            check(press(attachment.viewId, Qt::Key_Up) && bridge->layerRangeStart() == 2 &&
                  bridge->layerRangeEnd() == 2, "Up did not collapse the preview to one layer at the boundary");
            check(press(attachment.viewId, Qt::Key_Down) && bridge->layerRangeStart() == 1 &&
                  bridge->layerRangeEnd() == 1 && bridge->currentStep() == -1,
                  "Down did not select the previous single layer with all steps visible");
            check(press(attachment.viewId, Qt::Key_Left) && bridge->currentStep() == 0,
                  "Left did not step back from the fully visible layer");
            check(press(attachment.viewId, Qt::Key_Left) && bridge->currentStep() == 0,
                  "Left passed the first step");
            int pauseRequests = 0;
            const auto pauseConnection = QObject::connect(
                bridge, &SlicingPreviewBridge::playbackPauseRequested, &handler,
                [&pauseRequests] { ++pauseRequests; });
            bridge->updatePlaybackPlaying(true);
            check(press(attachment.viewId, Qt::Key_Right) && bridge->currentStep() == 1 &&
                  pauseRequests == 1, "Right did not advance one step and pause playback");
            bridge->updatePlaybackPlaying(false);
            QObject::disconnect(pauseConnection);
            check(press(attachment.viewId, Qt::Key_Right) && bridge->currentStep() == 1,
                  "Right passed the last step");
            check(press(attachment.viewId, Qt::Key_Up) && bridge->layerRangeStart() == 2 &&
                  bridge->currentStep() == -1, "Changing layers did not reset the step cap");
            check(!press(attachment.viewId, Qt::Key_Left), "Empty layer consumed step navigation");
            check(press(attachment.viewId, Qt::Key_Down) && bridge->layerRangeEnd() == 1,
                  "Down did not leave an empty layer");
            check(!press(prepareAttachment.viewId, Qt::Key_Down) && bridge->layerRangeEnd() == 1,
                  "Prepare view changed preview layer");
            check(!press(attachment.viewId, Qt::Key_Down, Qt::ShiftModifier) && bridge->layerRangeEnd() == 1,
                  "Modified direction key changed preview layer");
            check(press(attachment.viewId, Qt::Key_Up, Qt::KeypadModifier) && bridge->layerRangeEnd() == 2,
                  "Keypad-marked Up did not select the next layer");
            check(press(attachment.viewId, Qt::Key_Down, Qt::KeypadModifier) &&
                  bridge->layerRangeStart() == 1 && bridge->layerRangeEnd() == 1 && bridge->currentStep() == -1,
                  "Keypad-marked Down did not select the previous single layer");
            check(press(attachment.viewId, Qt::Key_Left, Qt::KeypadModifier) && bridge->currentStep() == 0,
                  "Keypad-marked Left did not step back");
            check(press(attachment.viewId, Qt::Key_Right, Qt::KeypadModifier) && bridge->currentStep() == 1,
                  "Keypad-marked Right did not step forward");
            for (const auto keypad : {Qt::NoModifier, Qt::KeypadModifier}) {
                for (const auto modifier : {Qt::ShiftModifier, Qt::ControlModifier, Qt::AltModifier, Qt::MetaModifier}) {
                    for (const auto key : {Qt::Key_Up, Qt::Key_Down, Qt::Key_Left, Qt::Key_Right}) {
                        check(!press(attachment.viewId, key, keypad | modifier) &&
                              bridge->layerRangeStart() == 1 && bridge->layerRangeEnd() == 1 &&
                              bridge->currentStep() == 1,
                              "Modified direction key changed preview navigation");
                    }
                }
            }
            QKeyEvent repeatedDown(QEvent::KeyPress, Qt::Key_Down, Qt::KeypadModifier, QString(), true);
            check(static_cast<IActionHandlerBase&>(handler).onKeyPressEvent(
                      KeyInputEvent{std::uint64_t(attachment.viewId.getValue()), &repeatedDown}) &&
                  bridge->layerRangeStart() == 0 && bridge->layerRangeEnd() == 0,
                  "Repeated keypad-marked Down did not change layer");
            check(repeatedDown.modifiers() == Qt::KeypadModifier,
                  "Preview navigation modified the original key event");
            bridge->setLayerRange(1, 1);
            bridge->setPreviewPanelVisible(false);
            check(!press(attachment.viewId, Qt::Key_Down) && bridge->layerRangeEnd() == 1,
                  "Hidden preview panel accepted layer navigation");
            bridge->setPreviewPanelVisible(true);
            handler.onExit();
        }
        TestPickViewport::detach(prepareAttachment.viewId, 1);
        TestPickViewport::detach(attachment.viewId, 1);
        bridge->clearAllToolpathPreviews();
    }
    void snapPreviewSnapshot() {
        TransientUpdateGuard transient;
        auto* document = DocumentManager::instance();
        DBInstanceID id;
        {
            TempDBScope scope;
            const auto db = scope.create<SnapPreviewDB>();
            id = db->getDBInstanceID();
            check(!db->isVisible() && !db->isPickable() && !db->isDragable() && !db->snapGeometry(),
                  "Snap presentation entered normal picking or candidate geometry");
            check(!db->preview() && !db->localBounds().valid, "Empty preview has geometry");
            db->setPreview(DBInstanceID(101), {{{-2, 3, 0}, {4, -1, 2}}});
            const auto original = db->preview();
            db->setPreview(DBInstanceID(102), {{{10, 11, 12}, {13, 14, 15}}});
            const auto current = db->preview();
            check(original != current && original->ownerViewId == DBInstanceID(101) &&
                  original->lines[0].start.x == -2 && original->bounds.min.y == -1 &&
                  original->bounds.max.x == 4 && current->ownerViewId == DBInstanceID(102) &&
                  current->bounds.min.x == 10, "Publishing a preview mutated a retained snapshot");
            db->setPreview(DBInstanceID(102), {});
            check(db->preview()->lines.empty() && !db->localBounds().valid &&
                  current->lines.size() == 1, "Clearing preview retained bounds or mutated old geometry");
        }
        check(!document->getDB<SnapPreviewDB>(id), "Snap presentation leaked after its scope ended");
    }
    void commandSnapGeometry() {
        TransientUpdateGuard transient;
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        ToolpathPreviewData data;
        ToolpathPreviewLayer layer;
        layer.id = 0; layer.segmentCount = 6;
        data.layers.push_back(layer);
        const Vector3 points[] = {{-20,0,0}, {-15,0,0}, {-5,0,0}, {0,0,0},
                                  {5,5,0}, {10,5,0}, {15,0,0}};
        for (unsigned i = 0; i < 6; ++i) {
            ToolpathPreviewSegment segment;
            segment.startMm = points[i]; segment.endMm = points[i+1];
            segment.layerId = 0; segment.sourceCommandId = i < 3 ? 10 : 20;
            segment.motion = ToolpathMotionKind::Extrusion;
            data.segments.push_back(segment);
        }
        preview->setPreviewData(std::move(data));
        preview->setVisible(true); preview->setShowTravel(true); preview->setCurrentStep(-1);
        const auto geometry = preview->snapGeometry();
        check(geometry && geometry->features.size() == 10, "Expected two commands and four authored endpoints");
        check(geometry->features[0].groupCount == 5 && geometry->features[5].groupBegin == 5,
              "Commands were not grouped independently");
        auto camera = trans::TransDB::create<CameraDB>();
        camera->setOrbitMode(false); camera->setPosition({0,0,100});
        camera->setTarget({}); camera->setUpVector({0,1,0});
        ViewportCoordinateSystem coordinates;
        coordinates.setActiveCamera(camera); coordinates.setLogicalViewportSize({800,600});
        GeoPlatform::Interaction::SnapPointerQuery query;
        query.projection = coordinates.projectionSnapshot(); query.preferPoints = true;
        const auto position = [&](Vector3 p) {
            const auto screen = query.projection.screenFromWorld(p);
            return QPointF(screen.x, screen.y);
        };
        GeoPlatform::Interaction::SnapTarget target{preview};
        const auto visibility = [&] {
            target.eligible = [preview, state=preview->inspectionVisibility()](auto i, const auto&) {
                return preview->inspectionElementVisible(i, state);
            };
        };
        visibility();
        query.position = position(points[0]) + QPointF(4,0);
        auto hit = interactionSnapService().query(query, {target});
        check(hit && hit->kind == SnapFeatureKind::Point && std::abs(hit->worldPosition.x+20) < 1e-4,
              "Endpoint did not win over the nearer line interior");
        query.position = position(points[0]) + QPointF(9,0);
        hit = interactionSnapService().query(query, {target}, hit);
        check(hit && hit->kind == SnapFeatureKind::Point, "Endpoint released inside its hysteresis band");
        query.position = position(points[0]) + QPointF(11,0);
        hit = interactionSnapService().query(query, {target}, hit);
        check(hit && hit->kind == SnapFeatureKind::Segment, "Endpoint prevented moving back onto the path");
        query.position = position(points[1]);
        hit = interactionSnapService().query(query, {target}, hit);
        check(hit && hit->kind == SnapFeatureKind::Segment, "Speed boundary was exposed as a snap point");
        const auto render = [&](Vector3 point, unsigned expectedLines) {
            query.position = position(point);
            GeoPlatform::Interaction::SnapPreviewHandler snap;
            const auto result = interactionSnapService().query(query, {target});
            check(result.has_value(), "No command hit");
            snap.show(DBInstanceID(991), query, {target}, result);
            const auto overlays = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB);
            check(overlays.size() == 1, "Unexpected overlay count");
            const auto overlay = std::dynamic_pointer_cast<SnapPreviewDB>(overlays.front());
            check(overlay->preview()->lines.size() == expectedLines+24, "Logical path highlight lost members or revealed hidden members");
            const auto snapshot = overlay->preview();
            for (unsigned i = 0; i < expectedLines; ++i) {
                const auto& a = snapshot->lines[i].start;
                const auto& b = snapshot->lines[i].end;
                const auto begin = preview->inspectionElements()[geometry->features[result->featureIndex].groupBegin].index;
                check(std::abs(a.x-points[begin+i].x)<1e-4 && std::abs(a.y-points[begin+i].y)<1e-4 &&
                      std::abs(b.x-points[begin+i+1].x)<1e-4 && std::abs(b.y-points[begin+i+1].y)<1e-4,
                      "Arc highlight was replaced by a chord or crossed commands");
            }
        };
        render({-10,0,0}, 3);
        render({7,5,0}, 3);
        query.position = position({-10,0,0}) + QPointF(0,4);
        hit = interactionSnapService().query(query, {target});
        check(hit && std::abs(query.projection.screenFromWorld(hit->worldPosition).y-position({-10,0,0}).y()) < .1,
              "Snap cursor followed raw input instead of the path");
        {
            query.position = {790,590};
            GeoPlatform::Interaction::SnapPreviewHandler snap;
            snap.setShowCursor(true);
            const auto result = interactionSnapService().query(query, {target});
            check(!result, "Distant cursor remained snapped");
            snap.show(DBInstanceID(991), query, {target}, result);
            const auto overlays = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB);
            check(overlays.size() == 1, "Free operation cursor was missing");
            const auto overlay = std::dynamic_pointer_cast<SnapPreviewDB>(overlays.front());
            check(overlay->preview()->lines.size() == 4, "Free cursor retained the previous highlight");
        }
        preview->setCurrentStep(0); visibility();
        render({-17,0,0}, 1);
        query.position = position({-5,0,0});
        check(!interactionSnapService().query(query,{target}), "Hidden future command members remained snappable");
        check(!preview->inspectionElementVisible(4), "Hidden command end remained snappable");
        preview->setHiddenToolIds({0}); visibility();
        query.position = position(points[0]);
        // Endpoints share exactly the same visibility as their adjacent motion.
        check(preview->inspectionElementVisible(3) == preview->inspectionElementVisible(0),
              "Endpoint visibility diverged from its motion");
    }
    void cursorOwnership() {
        TransientUpdateGuard transient;
        QWindow window;
        window.resize(800,600); window.show(); window.requestActivate();
        QCoreApplication::processEvents();
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        ToolpathPreviewData data;
        ToolpathPreviewSegment segment;
        segment.startMm = {-10,0,0}; segment.endMm = {10,0,0};
        data.segments.push_back(segment);
        preview->setPreviewData(std::move(data));
        auto camera = trans::TransDB::create<CameraDB>();
        camera->setOrbitMode(false); camera->setPosition({0,0,100});
        camera->setTarget({}); camera->setUpVector({0,1,0});
        ViewportCoordinateSystem coordinates;
        coordinates.setActiveCamera(camera); coordinates.setLogicalViewportSize({800,600});
        GeoPlatform::Interaction::SnapPointerQuery query;
        query.projection = coordinates.projectionSnapshot(); query.position = {400,300};
        GeoPlatform::Interaction::SnapPreviewHandler first, second;
        first.setShowCursor(true); second.setShowCursor(true);
        const auto result = interactionSnapService().query(query, {{preview}});
        check(result.has_value(), "Operation could not snap");
        first.show(DBInstanceID(2001), query, {{preview}}, result, &window);
        const auto firstOverlay = std::dynamic_pointer_cast<SnapPreviewDB>(
            DocumentManager::instance()->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB).front());
        const auto firstToken = window.cursor().pixmap().cacheKey();
        check(window.cursor().shape() == Qt::BitmapCursor, "First operation did not own its cursor");
        second.show(DBInstanceID(2002), query, {{preview}}, result, &window);
        const auto secondToken = window.cursor().pixmap().cacheKey();
        check(!firstOverlay->isVisible() && firstToken != secondToken, "Cursor transfer retained the previous operation");
        first.clear();
        check(window.cursor().pixmap().cacheKey() == secondToken, "Old operation restored over a new owner's cursor");
        second.clear();
        check(window.cursor().shape() == Qt::ArrowCursor, "Cursor transfer restored another transparent cursor");
        first.show(DBInstanceID(2001), query, {{preview}}, result, &window);
        window.destroy();
        first.clear();
    }
    void hoverIntegration(const QString& path) {
        QQuickWindow nativeWindow;
        nativeWindow.resize(800, 600);
        nativeWindow.show();
        nativeWindow.requestActivate();
        QCoreApplication::processEvents();
        auto* document = DocumentManager::instance();
        std::optional<TransientUpdateGuard> transient(std::in_place);
        write(path, "; header\nG1 X10\n");
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        ToolpathPreviewData data;
        data.printGCodePath = path.toStdString();
        data.gcodeSource = captureToolpathSource(path).source;
        ToolpathPreviewLayer layer;
        layer.id = 0;
        layer.segmentBegin = 0;
        layer.segmentCount = 3;
        data.layers.push_back(layer);
        ToolpathPreviewSegment segment;
        segment.startMm = {-10, 0, 0};
        segment.endMm = {-3, 0, 0};
        segment.sourceCommandId = 2;
        segment.layerId = 0;
        segment.motion = ToolpathMotionKind::Extrusion;
        data.segments.push_back(segment);
        segment.startMm = {-3, 0, 0}; segment.endMm = {3, 0, 0};
        data.segments.push_back(segment);
        segment.startMm = {3, 0, 0}; segment.endMm = {10, 0, 0};
        data.segments.push_back(segment);
        preview->setPreviewData(std::move(data));
        preview->setVisible(true);
        preview->setShowTravel(true);
        auto* bridge = SlicingPreviewBridge::instance();
        bridge->addToolpathPreview(99, "test", preview);
        bridge->setPreviewPanelVisible(true);
        bridge->setPreviewInspectorOpen(true);
        bridge->setPreviewInspectorTab("types");
        QCoreApplication::processEvents();
        auto camera = trans::TransDB::create<CameraDB>();
        camera->setOrbitMode(false);
        camera->setPosition({0, 0, 100});
        camera->setTarget({});
        camera->setUpVector({0, 1, 0});
        auto window = trans::TransDB::create<WindowDB>();
        document->registerDBInstance(window, AppDBTypes::WINDOW_DB);
        check(window->bindCameraId(camera->getDBInstanceID()), "Cannot bind hover camera");
        window->getCoordinateSystem()->setLogicalViewportSize({800, 600});
        const auto view = window->getDBInstanceID();
        TestPickViewport::Attachment attachment;
        attachment.viewId = view;
        attachment.generation = 1;
        attachment.logicalSize = {800, 600};
        attachment.role = GeoPlatform::Rendering::RendererRole::Preview;
        TestPickViewport::attach(attachment);
        const auto pump = [] {QElapsedTimer timer;timer.start();while(timer.elapsed()<70) {QCoreApplication::processEvents();QThread::msleep(1);} };
        transient.reset();
        DocumentManager::instance()->transactionDocument().clearHistory();
        {
            auto ownedHandler = std::make_shared<ToolpathInspectHandler>();
            auto& handler = *ownedHandler;
            auto& registry = ActionHandlerRegistry::instance();
            check(registry.registerFactory("test.previewInspect", [weak=std::weak_ptr(ownedHandler)] { return weak.lock(); }),
                  "Could not register preview input handler");
            auto* actions = ActionManager::getInstance();
            check(actions->triggerAction("test.previewInspect"), "Could not activate preview input handler");
            actions->setEnvironment("preview");
            auto hoverTransaction = DocumentManager::instance()->transactionDocument().beginTransaction("Inspect G-code");
            check(hoverTransaction.has_value(), "Could not begin inspection fixture edit");
            QMouseEvent event(QEvent::MouseMove, QPointF(400, 300), QPointF(400, 300), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &event});
            pump();
            check(document->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB).empty(), "Hover activated without Alt");
            QKeyEvent altPress(QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
            static_cast<IActionHandlerBase&>(handler).onKeyPressEvent(KeyInputEvent{std::uint64_t(view.getValue()), &altPress});
            check(nativeWindow.cursor().shape() == Qt::ArrowCursor && !bridge->previewCursorSnapEnabled() &&
                  bridge->previewInspectModifierPressed(), "Default inspection replaced the pointer or lost its held-key state");
            check(bridge->gcodeLines()->highlightedLine() == 2, "Stationary Alt press did not resolve source line");
            auto overlays = document->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB);
            check(overlays.size() == 1, "Hover did not create exactly one reusable hint");
            auto hint = std::dynamic_pointer_cast<SnapPreviewDB>(overlays.front());
            check(hint && hint->isVisible() && !hint->isPickable() && hint->ownerViewId() == view, "Hint is pickable or belongs to wrong view");
            check(hint->preview()->lines.size() == 27, "Default inspection should show the path and marker without a snap cursor");
            bridge->setPreviewCursorSnapEnabled(true);
            check(nativeWindow.cursor().shape() == Qt::BitmapCursor && hint->preview()->lines.size() == 31,
                  "Enabling cursor snapping did not refresh a stationary hover");
            bridge->setPreviewCursorSnapEnabled(false);
            check(nativeWindow.cursor().shape() == Qt::ArrowCursor && hint->isVisible() &&
                  hint->preview()->lines.size() == 27 && bridge->gcodeLines()->highlightedLine() == 2,
                  "Disabling cursor snapping also disabled inspection");
            bridge->setPreviewCursorSnapEnabled(true);
            const auto bounds = hint->localBounds();
            check(std::abs(bounds.min.x + 10) < 1e-4 && std::abs(bounds.max.x - 10) < 1e-4,
                  "G1 highlight only covered a speed subdivision");
            const auto moveInView = [&](DBInstanceID targetView, double x) {
                QMouseEvent move(QEvent::MouseMove, QPointF(x,300), QPointF(x,300),
                                 Qt::NoButton, Qt::NoButton, Qt::AltModifier);
                static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(
                    MouseInputEvent{std::uint64_t(targetView.getValue()), &move});
            };
            const auto beforeBurst = hint->preview();
            for (int i = 0; i < 20; ++i) moveInView(view, 401+i);
            check(hint->preview() == beforeBurst, "Preview input bypassed query coalescing");
            pump();
            const auto afterBurst = hint->preview();
            const auto projection = window->getCoordinateSystem()->projectionSnapshot();
            check(afterBurst != beforeBurst && afterBurst->lines.size() == 31 &&
                  std::abs(projection.screenFromWorld(afterBurst->lines[3].start).x + 9 - 420) < .1,
                  "Coalesced query did not present the latest pointer position");
            moveInView(view, 421);
            {
                TransientUpdateGuard update;
                ImmediateNotifyGuard immediate;
                preview->setVisible(false);
            }
            pump();
            check(!hint->isVisible(), "Queued query retained outdated target visibility");
            {
                TransientUpdateGuard update;
                ImmediateNotifyGuard immediate;
                preview->setVisible(true);
            }
            pump();
            check(hint->isVisible(), "Target visibility change did not refresh inspection");
            // Dispatch must use the latest view, even when an earlier view has
            // already scheduled a refresh. No presentation object owns queries.
            std::shared_ptr<WindowDB> otherWindow;
            {
                TransientUpdateGuard update;
                otherWindow = trans::TransDB::create<WindowDB>();
                document->registerDBInstance(otherWindow, AppDBTypes::WINDOW_DB);
                check(otherWindow->bindCameraId(camera->getDBInstanceID()), "Cannot bind second camera view");
                otherWindow->getCoordinateSystem()->setLogicalViewportSize({800,600});
            }
            auto otherAttachment = attachment;
            otherAttachment.viewId = otherWindow->getDBInstanceID();
            TestPickViewport::attach(otherAttachment);
            moveInView(view, 410);
            moveInView(otherAttachment.viewId, 415);
            pump();
            check(hint->isVisible() && hint->ownerViewId() == otherAttachment.viewId,
                  "Queued inspection published to the previous view");
            moveInView(view, 400);
            const auto beforeExit = hint->preview();
            ViewportInputRouter::getInstance()->pushPointerExited(view.getValue());
            pump();
            check(!hint->isVisible() && hint->preview() == beforeExit && bridge->previewInspectModifierPressed(),
                  "Pointer exit did not cancel a pending inspection query");
            TestPickViewport::detach(otherAttachment.viewId, 1);
            moveInView(view, 400);
            pump();
            QKeyEvent altRelease(QEvent::KeyRelease, Qt::Key_Alt, Qt::NoModifier);
            nativeWindow.setCursor(QCursor(Qt::WaitCursor));
            QGuiApplication::setOverrideCursor(QCursor(Qt::CrossCursor));
            static_cast<IActionHandlerBase&>(handler).onKeyReleaseEvent(KeyInputEvent{std::uint64_t(view.getValue()), &altRelease});
            check(nativeWindow.cursor().shape() == Qt::WaitCursor && QGuiApplication::overrideCursor() &&
                  QGuiApplication::overrideCursor()->shape() == Qt::CrossCursor,
                  "Releasing snap overwrote another tool's cursor");
            QGuiApplication::restoreOverrideCursor();
            nativeWindow.setCursor(QCursor(Qt::ArrowCursor));
            static_cast<IActionHandlerBase&>(handler).onKeyPressEvent(KeyInputEvent{std::uint64_t(view.getValue()), &altPress});
            static_cast<IActionHandlerBase&>(handler).onKeyReleaseEvent(KeyInputEvent{std::uint64_t(view.getValue()), &altRelease});
            check(!hint->isVisible() && nativeWindow.cursor().shape() == Qt::ArrowCursor &&
                  !bridge->previewInspectModifierPressed() && bridge->previewCursorSnapEnabled(),
                  "Alt release retained its UI state or reset the cursor preference");
            static_cast<IActionHandlerBase&>(handler).onKeyPressEvent(KeyInputEvent{std::uint64_t(view.getValue()), &altPress});
            auto* model = bridge->gcodeLines();
            bridge->setCurrentStep(0);
            const auto navigationLabel = model->description();
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &event});
            pump();
            check(!hint->isVisible() && model->description() == navigationLabel, "Stationary hover stole Step navigation");
            bridge->setCurrentStep(-1);
            QMouseEvent moved(QEvent::MouseMove, QPointF(401, 300), QPointF(401, 300), Qt::NoButton, Qt::NoButton, Qt::AltModifier);
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &moved});
            pump();
            check(hint->isVisible() && model->description() != navigationLabel, "Pointer movement did not resume hover");
            QObject inputSink;
            QMouseEvent cameraPress(QEvent::MouseButtonPress, QPointF(401,300), QPointF(401,300),
                                    Qt::RightButton, Qt::RightButton, Qt::AltModifier);
            QCoreApplication::sendEvent(&inputSink, &cameraPress);
            check(!hint->isVisible() && nativeWindow.cursor().shape() == Qt::ArrowCursor, "Consumed camera press left snap active");
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &moved});
            pump();
            QFocusEvent focusOut(QEvent::FocusOut);
            QCoreApplication::sendEvent(&inputSink, &focusOut);
            check(!hint->isVisible() && nativeWindow.cursor().shape() == Qt::ArrowCursor, "Focus loss left snap active");
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &moved});
            pump();
            QCoreApplication::sendEvent(&inputSink, &altRelease);
            check(!hint->isVisible() && nativeWindow.cursor().shape() == Qt::ArrowCursor, "Consumed Alt release left snap active");
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &moved});
            pump();
            bridge->setPreviewInspectorOpen(false);
            pump();
            check(hint->isVisible() && !bridge->previewInspectorOpen(), "Closing inspector disabled snap or reopened the panel");
            bridge->setPreviewInspectorOpen(true);
            bridge->setPreviewInspectorTab("gcode");
            pump();
            check(hint->isVisible(), "Changing inspector tabs interrupted snap");
            bridge->setPreviewInspectorTab("types");
            bridge->setPreviewPanelFolded(true);
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &event});
            static_cast<IActionHandlerBase&>(handler).onKeyPressEvent(KeyInputEvent{std::uint64_t(view.getValue()), &altPress});
            pump();
            check(hint->isVisible() && bridge->previewPanelFolded() && bridge->previewInspectorTab() == "types",
                  "Folded types inspector blocked snap or was changed by snapping");
            bridge->setPreviewPanelVisible(false);
            pump();
            check(!hint->isVisible(), "Leaving preview mode left snap active");
            bridge->setPreviewPanelVisible(true);
            pump();
            check(!hint->isVisible() && !bridge->previewCursorSnapEnabled() && !bridge->previewInspectModifierPressed(),
                  "Reentering preview did not reset cursor snapping and held-key state");
            moveInView(view, 400);
            pump();
            check(hint->isVisible() && nativeWindow.cursor().shape() == Qt::ArrowCursor,
                  "Inspection did not resume with the normal pointer");
            ViewportInputRouter::getInstance()->pushPointerExited(view.getValue());
            pump();
            check(!hint->isVisible() && bridge->gcodeLines()->highlightedLine() == 2, "Exit left geometry or lost readable source");
            static_cast<IActionHandlerBase&>(handler).onMouseMoveEvent(MouseInputEvent{std::uint64_t(view.getValue()), &event});
            pump();
            static_cast<IActionHandlerBase&>(handler).onKeyPressEvent(KeyInputEvent{std::uint64_t(view.getValue()), &altPress});
            hoverTransaction.reset();
            {
                TransientUpdateGuard update;
                ImmediateNotifyGuard immediate;
                preview->setVisible(false);
            }
            pump();
            check(!hint->isVisible() && bridge->gcodeLines()->highlightedLine() == 0, "Hidden preview left stale hover");
            check(DocumentManager::instance()->transactionDocument().getUndoStackSize() == 0, "Hover polluted undo history");
            // Exercise the actual QML -> router -> ActionManager chain with the
            // default types tab, not only synthetic direct handler calls.
            {
                TransientUpdateGuard update;
                ImmediateNotifyGuard immediate;
                preview->setVisible(true);
            }
            bridge->setPreviewInspectorTab("types");
            bridge->setPreviewInspectorOpen(false);
            QQmlEngine engine;
            QQmlComponent component(&engine);
            component.setData(R"QML(import QtQuick
Item {
    property double viewId: 0
    width: 800; height: 600
    ControlMouseArea { objectName: "input"; rendererItem: parent }
})QML", QUrl::fromLocalFile(QStringLiteral(PREVIEW_QML_COMPONENTS "/InputHarness.qml")));
            std::unique_ptr<QObject> input(component.createWithInitialProperties({{"viewId", double(view.getValue())}}));
            if (!input) std::cerr << component.errorString().toStdString();
            check(bool(input), "Could not instantiate viewport input QML");
            auto* item = qobject_cast<QQuickItem*>(input.get());
            item->setParentItem(nativeWindow.contentItem());
            auto* mouseArea = item->findChild<QQuickItem*>("input");
            check(mouseArea, "Missing input MouseArea");
            nativeWindow.requestActivate();
            mouseArea->forceActiveFocus();
            QTest::mouseMove(&nativeWindow, QPoint(400,304));
            pump();
            QTest::keyPress(&nativeWindow, Qt::Key_Alt);
            pump();
            check(hint->isVisible() && model->highlightedLine() == 2 && !bridge->previewInspectorOpen() &&
                  bridge->previewInspectorTab() == "types", "QML Option input failed outside the G-code tab");
            QTest::keyRelease(&nativeWindow, Qt::Key_Alt);
            pump();
            check(!hint->isVisible() && !bridge->previewInspectModifierPressed(), "QML Option release did not clear snap");
            QTest::keyPress(&nativeWindow, Qt::Key_Alt);
            pump();
            QEvent deactivate(QEvent::WindowDeactivate);
            QCoreApplication::sendEvent(&nativeWindow, &deactivate);
            check(!hint->isVisible() && !bridge->previewInspectModifierPressed(),
                  "Window deactivation retained inspection UI or geometry");
            QTest::keyRelease(&nativeWindow, Qt::Key_Alt);
            actions->cleanupBeforeShutdown();
            registry.clearCache();
        }
        check(DocumentManager::instance()->transactionDocument().getUndoStackSize() == 0, "Hover committed an undo transaction");
        check(document->getDBInstancesByType(AppDBTypes::SNAP_PREVIEW_DB).empty(), "Temporary hint leaked on handler destruction");
        TestPickViewport::detach(view, 1);
        bridge->clearAllToolpathPreviews();
    }
}
namespace {
void fiberProcessPreview(const QString& path) {
    const QByteArray code =
        "G90\nM83\n;LAYER_CHANGE\n;Z:0.2\n;HEIGHT:0.2\nG1 X0 Y0 Z0.2 F3000\n"
        ";FIBER_BEGIN v=3 occurrence=1 purpose=contour width=1 height=0.2 e_units_per_mm=1\n"
        ";FIBER_START\nG1 X10 Y0 E10 F600\n;FIBER_CUT\nM400\nS0\nM400\n;FIBER_TAIL_BEGIN\n"
        "G1 X20 Y0 F600\nG1 X20 Y13\n;FIBER_DEPLETED\n;FIBER_FINISH_BEGIN\nG1 X20 Y15 F600\n"
        ";FIBER_FINISH\n;FIBER_END\nG1 X30 Y15 F3000\n";
    write(path, code);
    auto library = previewLibrary();
    auto imported = library->load_gcode_preview({path.toStdString()});
    check(imported.success && bool(imported.preview), "Cannot parse fiber preview fixture");
    auto wrongSchema = *imported.preview;
    wrongSchema.schema_version = libslicer::toolpath_schema_version + 1;
    bool rejected = false;
    try { adaptLibSlicerToolpath(wrongSchema); } catch (const std::invalid_argument&) { rejected = true; }
    check(rejected, "Adapter accepted an incompatible toolpath schema");
    auto preview = trans::TransDB::create<ToolpathPreviewDB>();
    auto prepared = prepareToolpathPreview(*imported.preview, captureToolpathSource(path));
    check(prepared.error.isEmpty(), "Cannot prepare fiber preview");
    preview->setPreviewData(std::move(prepared.data));
    DocumentManager::instance()->registerDBInstance(preview, AppDBTypes::TOOLPATH_PREVIEW_DB);
    preview->setShowFiberCutPoints(true);
    preview->setHighlightFiberTail(true);
    preview->setShowFiberProcess(true);
    preview->setShowTravel(false);
    preview->setColorMode(ToolpathPreviewColorMode::Speed);
    const auto cut = std::find_if(preview->getOptions().begin(), preview->getOptions().end(),
        [](const auto& event) { return event.kind == ToolpathEventKind::FiberCut; });
    check(cut != preview->getOptions().end() && bool(cut->fiberRoute), "Missing fiber event association");
    const auto lengths = ToolpathPreviewUtils::fiberRouteLengths(*preview, *cut->fiberRoute);
    check(std::abs(lengths.first - 23) < 1e-5 && std::abs(lengths.second - 2) < 1e-5,
          "Tail/finish include ordinary travel or lost actual-speed subdivisions");
    const auto cutIndex = std::size_t(cut - preview->getOptions().begin());
    const auto feature = std::find_if(preview->inspectionElements().begin(), preview->inspectionElements().end(),
        [cutIndex](const auto& item) { return item.kind == ToolpathPreviewDB::InspectionElement::Kind::Event && item.index == cutIndex; });
    check(feature != preview->inspectionElements().end(), "Missing inspectable cut point");
    const auto featureIndex = std::size_t(feature - preview->inspectionElements().begin());
    check(preview->inspectionElementVisible(featureIndex), "Cut point incorrectly restricted to Feature Type view");
    check(cut->afterSegment > 0, "Cut point has no preceding deposition");
    preview->setCurrentStep(int(cut->afterSegment) - 2);
    check(!preview->inspectionElementVisible(featureIndex), "Cut point appeared before preceding motion completed");
    preview->setCurrentStep(int(cut->afterSegment) - 1);
    check(preview->inspectionElementVisible(featureIndex), "Cut point missing at its exact motion boundary");
    preview->setCurrentStep(-1);
    auto alpha = ToolpathPreviewUtils::collectFilterPassAlpha(*preview);
    for (const auto& range : cut->fiberRoute->tailRanges)
        for (auto i = range.begin; i < range.end; ++i) check(alpha[i], "ShowTravel hid depositing tail");
    for (const auto& range : cut->fiberRoute->finishRanges)
        for (auto i = range.begin; i < range.end; ++i) check(alpha[i], "ShowTravel hid enabled finish");
    preview->setShowFiberProcess(false);
    alpha = ToolpathPreviewUtils::collectFilterPassAlpha(*preview);
    for (const auto& range : cut->fiberRoute->finishRanges)
        for (auto i = range.begin; i < range.end; ++i) check(!alpha[i], "Disabled finish remains visible");
    preview->setShowFiberProcess(true);
    preview->setHiddenExtrusionRoles({cut->fiberDisplayRole});
    alpha = ToolpathPreviewUtils::collectFilterPassAlpha(*preview);
    check(!preview->inspectionElementVisible(featureIndex), "Hidden role left a pickable cut event");
    for (const auto& range : cut->fiberRoute->finishRanges)
        for (auto i = range.begin; i < range.end; ++i) check(!alpha[i], "Hidden role leaked Finish through Travel filters");
    preview->setHiddenExtrusionRoles({});
    for (const auto& element : preview->inspectionElements()) {
        if (element.kind != ToolpathPreviewDB::InspectionElement::Kind::Segment) continue;
        const auto index = std::size_t(&element - preview->inspectionElements().data());
        alpha = ToolpathPreviewUtils::collectFilterPassAlpha(*preview);
        check(preview->inspectionElementVisible(index) == bool(alpha[element.index]), "Renderer/picker filters diverged");
    }
    GCodeLineModel model;
    model.setPreview(preview); QCoreApplication::processEvents();
    model.inspect(cut->sourceCommandId, "cut", int(featureIndex));
    check(model.hasFiberRoute(), "Generic inspection did not select related routes");
    model.setPinned(true);
    model.inspect(1, "other");
    check(preview->getInspectedElementIndex() == int(featureIndex), "Pinned inspection lost route selection");
    QSignalSpy changed(&model, &GCodeLineModel::inspectionChanged);
    preview->setShowFiberCutPoints(false);
    QTest::qWait(10);
    check(!model.hasFiberRoute() && changed.count()>0, "Pinned route actions did not refresh after hiding the marker");
    preview->setShowFiberCutPoints(true);
    QTest::qWait(10);
    check(model.hasFiberRoute(), "Pinned route actions did not restore after showing the marker");
    model.navigateFiberEvent(true);
    check(model.highlightedLine() == int(cut->fiberRoute->depletedSourceLine), "Cannot navigate coincident event partner");
    const auto selectedDepleted = preview->getOptions()[preview->inspectionElements().at(preview->getInspectedElementIndex()).index];
    check(selectedDepleted.kind == ToolpathEventKind::FiberDepleted && model.description().contains("Fiber depleted") &&
          model.description().contains("XYZ") && model.description().contains("Passive tail"), "Depleted navigation retained old description/selection");
    model.navigateFiberEvent(false);
    check(model.highlightedLine() == int(cut->sourceCommandId) && model.description().contains("Fiber cut command") &&
          preview->getInspectedElementIndex() == int(featureIndex), "Cut navigation retained depleted description/selection");
    model.navigate(1, "navigation");
    check(preview->getInspectedElementIndex() == -1, "Source navigation left independent fiber selection");
    preview->setShowFiberCutPoints(false);
    check(!preview->inspectionElementVisible(featureIndex), "Disabled marker remains pickable");
    preview->clearPreviewData();
    check(preview->getInspectedElementIndex() == -1 && !model.hasFiberRoute(), "Replacement retained stale route selection");
}
}

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    qmlRegisterSingletonInstance("GeoPlatform", 1, 0, "ViewportInputRouter", ViewportInputRouter::getInstance());
    try {
        if (argc > 1) {
            exportedJob(QString::fromLocal8Bit(argv[1]));
            return 0;
        }
        QTemporaryDir dir;
        check(dir.isValid(), "No temp directory");
        const auto run = [](const char* name, auto&& scenario) {
            QElapsedTimer timer;
            timer.start();
            std::cerr << "BEGIN " << name << std::endl;
            scenario();
            std::cerr << "END " << name << " " << timer.elapsed() << " ms" << std::endl;
        };
        run("preparation", [&] { checkToolpathPreviewPreparation(dir.filePath("preparation.gcode")); });
        run("sourceModel", [&] { sourceModel(dir.filePath("source.gcode")); });
        run("parsedSource", [&] { parsedSource(dir.filePath("parsed.gcode")); });
        run("fiberProcessPreview", [&] { fiberProcessPreview(dir.filePath("fiber-process.gcode")); });
        run("navigation", [&] { navigation(dir.filePath("navigation.gcode")); });
        run("snapPreviewSnapshot", [&] { snapPreviewSnapshot(); });
        run("commandSnapGeometry", [&] { commandSnapGeometry(); });
        run("cursorOwnership", [&] { cursorOwnership(); });
        run("hoverIntegration", [&] { hoverIntegration(dir.filePath("hover.gcode")); });
        std::cout << "G-code source snapshots, real parser mapping and visibility passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
