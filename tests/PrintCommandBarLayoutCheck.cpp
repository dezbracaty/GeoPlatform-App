#include <SlicingPreviewBridge.hpp>
#include <NotificationManager.h>
#include <ActionManager.hpp>
#include <ActionRegistration.hpp>
#include <ToolpathResultPublication.hpp>
#include <ActionContext.hpp>
#include <DocumentManager.hpp>
#include <ModelInstanceDB.hpp>
#include <ManualSupportDB.hpp>
#include <DebugActorDB.hpp>
#include <FiberMaskDB.hpp>
#include <ManualSupportHandler.hpp>
#include <ManualSupportRelations.hpp>
#include <InteractionRuntime.hpp>
#include <ViewportCoordinateSystem.hpp>
#include <CameraDB.hpp>
#include <WindowDB.hpp>
#include <ModelGraphUtil.hpp>
#include <ModelGraphRelations.hpp>
#include <ModelTranslateWidgetDB.hpp>
#include <ModelWidgetRelations.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPartDB.hpp>
#include <ModelGeometryDB.hpp>
#include <vtkPolyData.h>
#include <vtkCellArray.h>
#include <vtkPoints.h>
#include <vtkSTLReader.h>
#include <PrintBedPlacementUtil.hpp>
#include <PlatePreviewView.hpp>
#include <SlicingHandler.hpp>
#include <GCodeImportHandler.hpp>
#include <QScopeGuard>
#include <QPromise>
#include <PrintBedDB.hpp>
#include <PrintBedRelations.hpp>
#include <PrintBedTemplateDB.hpp>
#include <ProjectImportHandler.hpp>
#include <SlicingConfigDB.hpp>
#include <SelectionBridge.hpp>
#include <ToolpathPreviewRelations.hpp>
#include <TransactionManager.hpp>
#include <QJsonArray>
#include <QJsonDocument>
// Exercise the production command bar and SmoothUI controls with in-memory services.
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <QtQml/QQmlExtensionPlugin>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(SmoothUIPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(SmoothUI_implPlugin)

struct ToolpathHandlerTestAccess {
    static void backendFinished(SlicingHandler& handler, QString task,
        std::shared_ptr<GPlatform::SliceOutputRecord> output, ActionContext::SPtr context) {
        handler.m_state = SlicingHandler::State::Processing;
        handler.m_slicePending = true;
        handler.m_publicationEpoch = SlicingPreviewBridge::instance()->beginOutputTask();
        handler.m_taskId = TaskStateNotifier::instance()->beginTask(task, task);
        handler.m_pendingOutput = std::move(output);
        handler.m_sliceContext = std::move(context);
        handler.m_success = true;
        QPromise<void> finished;
        finished.start();
        finished.finish();
        handler.m_taskWatcher->setFuture(finished.future());
        handler.onTaskCompleted();
    }
    static bool waiting(const SlicingHandler& handler) { return handler.m_waitingForDocument; }
    static void action(SlicingHandler& handler, const QString& name) {
        auto context = std::make_shared<ActionContext>();
        context->setActionCode(name);
        handler.onEnter(context);
    }
    static void cancel(SlicingHandler& handler) { handler.onExit(); }
    static QString exportSupport(DBInstanceID modelId) {
        SlicingHandler handler;
        handler.m_modelId = modelId.toQString();
        return handler.getOrExportSupportMeshSTL();
    }
};

struct ManualSupportPlateReplayTestAccess {
    static auto selection(const ManualSupportHandler& handler) { return handler.m_orcaScaffold.snapshot_state().bitstream; }
    static bool down(const ManualSupportHandler& handler) { return handler.m_scaffoldPointerDown; }
    static bool verified(const ManualSupportHandler& handler) { return handler.m_verifyCurrentPosePicks; }
    static auto previewCache(const ManualSupportHandler& handler) { return handler.m_reusablePreviewPick.id; }
    static auto strokeCache(const ManualSupportHandler& handler) { return handler.m_reusableStrokePick.id; }
    static auto beforeStroke(const ManualSupportHandler& handler) { return handler.m_selectionStateBeforeStroke.bitstream; }
    static auto computation(const ManualSupportHandler& handler) {
        ManualSupportHandler::SupportRegionComputationResult result;
        result.generation = handler.m_latestSupportRegionRequestGeneration;
        result.committed = true;
        result.source = handler.m_scaffoldSource;
        result.support = handler.m_manualSupportDB;
        result.sourceRevision = handler.m_manualSupportDB->getRevision();
        return result;
    }
    static void deliver(ManualSupportHandler& handler, const ManualSupportHandler::SupportRegionComputationResult& result) {
        handler.finishSupportRegionComputation(result);
    }
    static auto acceptedPoint(const ManualSupportHandler& handler) { return handler.m_currentStroke.back().worldPos; }
    static bool hasPickFeedback(const ManualSupportHandler& handler) {
        const auto geometry = handler.m_debugActorPick ? handler.m_debugActorPick->getGeometry() : nullptr;
        return geometry && geometry->GetNumberOfCells() != 0;
    }
};

namespace {
class ChineseCommandBarTranslator final : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char*, const char* text, const char*, int) const override {
        const QString source = QString::fromUtf8(text);
        if (source == "Add Model") return QStringLiteral("添加模型");
        if (source == "Slice Current Plate") return QStringLiteral("切片当前盘");
        if (source == "Send to Printer") return QStringLiteral("发送到打印机");
        if (source == "Connect to Send") return QStringLiteral("连接后发送");
        return {};
    }
};

void check(bool ok, const QString& message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
void write(const QString& path, const QString& text) {
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), path);
    file.write(text.toUtf8());
}

class SupportReplayPick final : public GPlatform::Rendering::IRenderPickCapability {
public:
    DBInstanceID view;
    std::vector<std::uint64_t> requests;
    GPlatform::Rendering::PickFeatures capabilities() const noexcept override {
        using namespace GPlatform::Rendering;
        return pickFeature(PickFeature::Object) | pickFeature(PickFeature::Surface) | pickFeature(PickFeature::Primitive);
    }
    void requestPick(const GPlatform::Rendering::RenderPickRequest& request) override { requests.push_back(request.requestId); }
    void cancelPick(std::uint64_t) override {}
    void complete(std::uint64_t id, const PickResult& payload) {
        using namespace GPlatform::Rendering;
        emit pickCompleted({id, view, payload.objectId.isValid() ? PickStatus::Hit : PickStatus::Miss, payload});
        QCoreApplication::sendPostedEvents(&interactionPickService(), QEvent::MetaCall);
    }
};

void checkManualSupportPlateReplay(bool highPoly) {
    using namespace GPlatform;
    using namespace GPlatform::Rendering;
    using Access = ManualSupportPlateReplayTestAccess;
    auto* document = DocumentManager::instance();
    auto* history = document->getUndoRedoManager();
    registerSharedActionHandler<ProjectControlHandler>({"plate.move_to_front"});
    DBRelations::PrintBedRelations::registerRelations();
    ToolpathPreviewRelations::registerRelations();
    ModelGraphRelations::registerRelations();
    ManualSupportRelations::registerRelations();
    const auto makeBed = [](float left, float width) {
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(width);
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({left, 0, 0});
        return bed;
    };
    const auto first = makeBed(0, 60);
    const auto target = makeBed(80, 110);
    ModelGraphUtil::InstanceCreateInfo modelInfo;
    modelInfo.printBedId = target->getDBInstanceID();
    modelInfo.transform.setPosition({80, 0, 0});
    const auto model = ModelGraphUtil::createSinglePartObject({"Support source"},
        std::vector<GeomTriangle>{{{10,10,20},{230,10,20},{10,170,20}}}, modelInfo);
    check(bool(model) && model.instance, "Create support source triangle");
    const auto higherGeometry = ModelGraphUtil::createSinglePartObject({"Higher geometry"},
        std::vector<GeomTriangle>{{{27,36,35},{64,36,35},{27,68,35}}});
    check(bool(higherGeometry), "Create higher triangle source");
    ModelGraphUtil::PartCreateInfo part;
    part.name = "Visible higher modifier";
    const auto higherMesh = higherGeometry.parts[0]->geometry()->read();
    part.geometry = vtkSmartPointer<vtkPolyData>::New();
    part.geometry->ShallowCopy(const_cast<vtkPolyData*>(&higherMesh.polyData()));
    part.role = ModelPartRole::ParameterModifier;
    part.orderIndex = 1;
    const auto higherPart = ModelGraphUtil::addPart(model.object->getDBInstanceID(), std::move(part));
    check(bool(higherPart), "Add same-model occluder");
    if (highPoly) {
        constexpr int divisions = 224;
        auto points = vtkSmartPointer<vtkPoints>::New();
        auto cells = vtkSmartPointer<vtkCellArray>::New();
        for (int row = 0; row <= divisions; ++row)
            for (int column = 0; column <= divisions; ++column)
                points->InsertNextPoint((column + 1) * 0.75, (row + 1) * 0.75, 2);
        for (int row = 0; row < divisions; ++row) {
            for (int column = 0; column < divisions; ++column) {
                const vtkIdType root = row * (divisions + 1) + column;
                const vtkIdType firstTriangle[] = {root, root + 1, root + divisions + 2};
                const vtkIdType secondTriangle[] = {root, root + divisions + 2, root + divisions + 1};
                cells->InsertNextCell(3, firstTriangle);
                cells->InsertNextCell(3, secondTriangle);
            }
        }
        ModelGraphUtil::PartCreateInfo densePart;
        densePart.name = "Dense lower printable part";
        densePart.geometry = vtkSmartPointer<vtkPolyData>::New();
        densePart.geometry->SetPoints(points);
        densePart.geometry->SetPolys(cells);
        densePart.orderIndex = 2;
        check(bool(ModelGraphUtil::addPart(model.object->getDBInstanceID(), std::move(densePart))),
              "Add 100352-triangle part to the active support source");
        std::cout << "Active model fixture has " << cells->GetNumberOfCells() + 2 << " facets\n";
    }
    ModelGraphUtil::InstanceCreateInfo otherInfo;
    otherInfo.printBedId = first->getDBInstanceID();
    const auto other = ModelGraphUtil::createSinglePartObject({"Other visible instance"},
        std::vector<GeomTriangle>{{{5,39,38},{31,39,38},{5,65,38}}}, otherInfo);
    check(bool(other) && other.instance, "Create other-model occluder");

    const auto view = trans::TransDB::create<WindowDB>();
    const auto camera = trans::TransDB::create<CameraDB>();
    document->registerDBInstance(view, TypeID::WINDOW_DB);
    camera->setOrbitMode(false);
    camera->setPosition({140, 61, 250});
    camera->setTarget({140, 61, 0});
    camera->setUpVector({0, 1, 0});
    camera->setProjectionTypeEnum(CameraDB::ProjectionType::ORTHOGRAPHIC);
    camera->setOrthographicSize(125);
    check(view->bindCameraId(camera->getDBInstanceID()), "Bind fixed support fixture camera");
    view->updateActiveCamera();
    view->getCoordinateSystem()->setLogicalViewportSize({1000, 800});
    auto pick = std::make_shared<SupportReplayPick>();
    pick->view = view->getDBInstanceID();
    RenderViewAttachment attachment;
    attachment.viewId = pick->view;
    attachment.role = RendererRole::Prepare;
    attachment.generation = 1;
    attachment.logicalSize = QSizeF(1000, 800);
    attachment.pickCapability = pick;
    interactionPickService().attachRenderView(attachment);
    const auto detach = qScopeGuard([&] { interactionPickService().detachRenderView(pick->view, 1); });
    const auto position = [&](float x, float y) {
        const auto point = view->getCoordinateSystem()->worldToScreen({x, y, 20});
        return QPoint(qRound(point.x), qRound(point.y));
    };
    const auto cpuHit = [&](const QPoint& point, bool onlyTarget = false) {
        std::vector<DBInstanceID> candidates{model.instance->getDBInstanceID()};
        if (!onlyTarget) candidates.push_back(other.instance->getDBInstanceID());
        const auto hit = interactionPickService().pickCpuForView(pick->view, point, PickDetail::Primitive, &candidates);
        check(hit.status == PickStatus::Hit, "Fixture has no CPU hit at chosen interior point");
        return hit.payload;
    };

    history->clear();
    const auto moved = ActionManager::getInstance()->invokeActionWithReceipt("plate.move_to_front",
        {{"printBedId", target->getDBInstanceID().toQString()}});
    check(moved.value("result").toMap().value("moved").toBool(), "Move target before active support test");
    ActionManager::getInstance()->setEnvironment("slicing");
    ManualSupportHandler handler;
    const auto exit = qScopeGuard([&] { handler.onExit(); });
    auto context = std::make_shared<ActionContext>();
    context->setActionCode("support.manual.enter");
    context->setParam("modelId", model.instance->getDBInstanceID().toQString());
    context->setParam("overhangThresholdDeg", 45);
    context->setParam("clipToOverhang", false);
    context->setParam("switchEnvironment", false);
    handler.onEnter(context);
    check(!context->hasError(), "Enter production manual support session: " + context->getError());
    const auto support = ManualSupportRelations::findForModel(model.instance->getDBInstanceID());
    check(bool(support), "Registered support in active session");
    auto& input = static_cast<IActionHandlerBase&>(handler);
    const auto event = [&](QEvent::Type type, const QPoint& point, bool held = false) {
        const QPointF pos(point);
        QMouseEvent mouse(type, pos, pos, pos, type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type == QEvent::MouseButtonRelease || (!held && type == QEvent::MouseMove) ? Qt::NoButton : Qt::LeftButton,
            Qt::NoModifier);
        const MouseInputEvent data{std::uint64_t(pick->view.getValue()), &mouse};
        if (type == QEvent::MouseButtonPress) return input.onMousePressEvent(data);
        if (type == QEvent::MouseButtonRelease) return input.onMouseReleaseEvent(data);
        return input.onMouseMoveEvent(data);
    };
    const auto hovered = position(122, 44);
    const auto oldHit = cpuHit(hovered);
    check(oldHit.partId == model.parts[0]->getDBInstanceID(), "Preview cache fixture starts on lower facet");
    event(QEvent::MouseMove, hovered);
    const auto oldPreview = pick->requests.back();
    pick->complete(oldPreview, oldHit);
    check(Access::previewCache(handler) == oldPreview, "Prewarm completed ToolPreview");
    const auto prior = Access::selection(handler);
    const auto before = support->getSelectionStateBlob();
    const auto revision = support->getRevision();
    check(event(QEvent::MouseButtonPress, hovered) && Access::down(handler), "Press reused original preview cache");
    const auto sampled = position(129, 44);
    event(QEvent::MouseMove, sampled, true);
    const auto oldStroke = pick->requests.back();
    const auto sampledHit = cpuHit(sampled);
    pick->complete(oldStroke, sampledHit);
    check(Access::strokeCache(handler) == oldStroke && Access::beforeStroke(handler) == prior &&
          Access::selection(handler) != prior, "Half stroke and completed ToolStroke cache were not established");
    event(QEvent::MouseButtonRelease, hovered);
    const auto lateRelease = pick->requests.back();
    check(lateRelease != oldStroke, "Half stroke remained open waiting for Release Pick");
    const auto oldComputation = Access::computation(handler);
    history->undo();
    check(Access::verified(handler) && !Access::down(handler) && Access::selection(handler) == prior &&
          Access::previewCache(handler) == 0 && Access::strokeCache(handler) == 0 &&
          history->redoDescription() == "Move Print Plate to Front" &&
          support->getSelectionStateBlob() == before && support->getRevision() == revision,
          "Undo did not cancel the half stroke without writing history or blob");
    pick->complete(lateRelease, oldHit);
    pick->complete(oldStroke, sampledHit);
    pick->complete(oldPreview, oldHit);
    Access::deliver(handler, oldComputation);
    check(Access::selection(handler) == prior && support->getRevision() == revision && history->canRedo(),
          "Old callbacks or generation changed the cancelled stroke");

    const auto currentOccluder = cpuHit(hovered);
    check(currentOccluder.objectId == oldHit.objectId && currentOccluder.partId == higherPart->getDBInstanceID(),
          "Live CPU nearest hit did not detect higher part of the same model");
    const auto oldPointInCurrentPart = *oldHit.worldPosition - model.instance->getPosition();
    const auto currentFacet = model.parts[0]->intersectPartLocalRay(
        oldPointInCurrentPart + Vector3{0, 0, 10}, {0, 0, -1}, 20);
    check(currentFacet && currentFacet->primitiveIndex == oldHit.primitiveIndex,
          "Old world point no longer overlaps the same target facet");
    check(handler.applySettingsCommand({{"paintMode", "erase"}}), "Use empty selection to test old same-pixel release");
    const auto clearPixel = position(101, 50);
    event(QEvent::MouseMove, clearPixel);
    pick->complete(pick->requests.back(), cpuHit(clearPixel));
    const auto countBeforeCachedPress = pick->requests.size();
    check(event(QEvent::MouseButtonPress, clearPixel) && Access::down(handler) &&
          pick->requests.size() == countBeforeCachedPress, "Fresh preview did not start the second stroke");
    const auto untrustedCache = interactionPickService().cachedForView(pick->view, PickChannel::ToolStroke,
        PickDetail::Primitive, sampled);
    check(untrustedCache && untrustedCache->requestId == oldStroke, "Old ToolStroke snapshot was not retained by the service");
    event(QEvent::MouseButtonRelease, sampled);
    check(pick->requests.size() == countBeforeCachedPress + 1, "Same-pixel release re-used a snapshot from before Undo");
    pick->complete(pick->requests.back(), sampledHit);
    check(!Access::down(handler) && !Access::hasPickFeedback(handler) &&
          support->getRevision() == revision && history->canRedo(),
          "Rejected release retained old pick feedback or modified the registered stroke");

    const auto requestCount = pick->requests.size();
    check(event(QEvent::MouseButtonPress, hovered) && pick->requests.size() == requestCount + 1,
          "Same-pixel press re-used a snapshot from before Undo");
    pick->complete(pick->requests.back(), oldHit);
    check(!Access::down(handler) && Access::selection(handler) == prior && !Access::strokeCache(handler) &&
          !Access::hasPickFeedback(handler),
          "Current request accepted a stale frame hidden by a higher part");
    const auto pressWaiting = position(111, 61);
    const auto oldPressHit = cpuHit(pressWaiting);
    check(event(QEvent::MouseButtonPress, pressWaiting) && !Access::down(handler), "Queue old Press before Redo");
    const auto oldPress = pick->requests.back();
    history->redo();
    pick->complete(oldPress, oldPressHit);
    check(history->undoDescription() == "Move Print Plate to Front" && !history->canRedo() &&
          Access::verified(handler) && !Access::down(handler) && support->getRevision() == revision,
          "Redo could not replay the cancelled move or consumed the old Press");
    check(handler.applySettingsCommand({{"paintMode", "enforce"}}), "Restore selection paint mode");
    const auto otherPixel = position(143, 45);
    const auto unobscuredSubject = cpuHit(otherPixel, true);
    check(cpuHit(otherPixel).objectId == other.instance->getDBInstanceID(),
          "Live CPU nearest hit did not detect the other visible model");
    event(QEvent::MouseButtonPress, otherPixel);
    pick->complete(pick->requests.back(), unobscuredSubject);
    check(!Access::down(handler) && !Access::strokeCache(handler) && Access::selection(handler) == prior &&
          !Access::hasPickFeedback(handler),
          "Old hit was accepted through another visible model");

    const auto good = position(101, 45);
    auto staleWorld = cpuHit(good);
    const auto expectedWorld = *staleWorld.worldPosition;
    staleWorld.worldPosition->z -= 7.f;
    event(QEvent::MouseButtonPress, good);
    pick->complete(pick->requests.back(), staleWorld);
    check(Access::down(handler) && Access::acceptedPoint(handler) == expectedWorld,
          "Unobstructed matching facet did not use the current CPU world coordinate");
    const auto previousRequests = pick->requests.size();
    event(QEvent::MouseButtonRelease, good);
    check(pick->requests.size() == previousRequests, "Current accepted same-pixel release did not reuse confirmed ToolStroke");
    check(support->getRevision() == revision + 1 && history->undoDescription() == "Manual Support Stroke",
          "New verified stroke did not persist independently of the move");
    if (!highPoly) {
        check(QTest::qWaitFor([&] {
            return support->hasGeneratedGeometry() && !TaskStateNotifier::instance()->isBusy();
        }, 5000), "New valid stroke did not generate the support mesh");
        const auto generated = support->getGeneratedGeometry();
        const auto firstExport = ToolpathHandlerTestAccess::exportSupport(model.instance->getDBInstanceID());
        const auto cleanFirst = qScopeGuard([&] { if (!firstExport.isEmpty()) QFile::remove(firstExport); });
        check(!firstExport.isEmpty(), "Export original generated support STL");
        const auto movedBack = ActionManager::getInstance()->invokeActionWithReceipt("plate.move_to_front",
            {{"printBedId", first->getDBInstanceID().toQString()}});
        check(movedBack.value("result").toMap().value("moved").toBool(), "Shift the generated mesh to a nonfirst plate");
        QCoreApplication::processEvents();
        check(support->getGeneratedGeometry() == generated && support->getPosition().x == 80,
              "Repositioning changed the generated cache instead of its Actor transform");
        const auto secondExport = ToolpathHandlerTestAccess::exportSupport(model.instance->getDBInstanceID());
        const auto cleanSecond = qScopeGuard([&] { if (!secondExport.isEmpty()) QFile::remove(secondExport); });
        check(!secondExport.isEmpty(), "Export shifted generated support STL");
        const auto readSTL = [](const QString& path) {
            auto reader = vtkSmartPointer<vtkSTLReader>::New();
            reader->SetFileName(QFile::encodeName(path).constData());
            reader->Update();
            const auto* bounds = reader->GetOutput()->GetBounds();
            return std::pair(reader->GetOutput()->GetNumberOfPolys(),
                             std::array{bounds[0], bounds[1], bounds[2], bounds[3], bounds[4], bounds[5]});
        };
        const auto stl = readSTL(firstExport);
        check(stl.first > 0 && stl == readSTL(secondExport) && stl.second[0] < 110,
              "Support STL exported scene offsets after the source plate moved");
        std::cout << "Generated support STL cells=" << stl.first << " local x bounds=" << stl.second[0]
                  << "," << stl.second[1] << " after +80 mm Actor shift\n";
    }
    std::cout << "Active support half stroke, completed caches, stale callbacks, both occluders and current facet passed\n";
}

std::shared_ptr<GPlatform::SliceOutputRecord> makePlateSourceOutput(
    const std::shared_ptr<PrintBedDB>& bed, const std::shared_ptr<ModelInstanceDB>& instance,
    const QString& path) {
    using namespace GPlatform;
    write(path, QStringLiteral("G90\nG1 X40 E2 F600\n"));
    auto output = std::make_shared<SliceOutputRecord>();
    output->setArtifacts(path, true, {}, false);
    output->sourceScope = ToolpathPreviewSourceScope::Plate;
    output->printBedId = bed->getDBInstanceID();
    output->sourceModelIds = {instance->getDBInstanceID()};
    const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
    output->sourceBedOffset = std::array<double, 3>{offset.x, offset.y, offset.z};
    const auto local = PrintBedPlacementUtil::instancePlateMatrix(*instance);
    SliceOutputRecord::SourceTransform source{instance->getDBInstanceID(), {}};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) source.matrix[row * 4 + col] = local(row, col);
    output->sourceTransforms = {source};
    return output;
}

void checkPreviewPlates(const QTemporaryDir& fixture) {
    using namespace GPlatform;
    using namespace GPlatform::Rendering;
    auto* document = DocumentManager::instance();
    auto* bridge = SlicingPreviewBridge::instance();
    DBRelations::PrintBedRelations::registerRelations();
    ToolpathPreviewRelations::registerRelations();
    ModelGraphRelations::registerRelations();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    definition->setWidth(200);
    definition->setHeight(200);
    const auto config = SlicingConfigDB::createDefault();
    config->setActiveRevision(42);
    const auto makePlate = [&](float offset, float size) {
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({offset, 0, 0});
        ModelGraphUtil::InstanceCreateInfo info;
        info.printBedId = bed->getDBInstanceID();
        info.transform.setPosition({offset + 100, 100, 0});
        const Vector3 p{}, q{size,0,0}, r{0,size,0}, s{0,0,size};
        auto graph = ModelGraphUtil::createSinglePartObject(
            {"Preview fixture"}, std::vector<GeomTriangle>{{p,r,q},{p,q,s},{q,r,s},{r,p,s}}, info);
        check(bool(graph), "Create a distinct model on each print bed");
        return std::make_pair(bed, graph.instance);
    };
    const auto [bedA, modelA] = makePlate(0, 10);
    const auto [bedB, modelB] = makePlate(240, 20);
    const auto idA = bedA->getDBInstanceID();
    const auto idB = bedB->getDBInstanceID();
    config->setActivePrintBedDBId(idA);

    const auto view = WindowDB::createForQmlItem("print.viewport.slicing.renderer", QSize(1200, 800));
    const auto viewId = document->registerDBInstance(view, TypeID::WINDOW_DB).getValue();
    const auto drain = [&] {
        document->flushPendingChanges();
        QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    };
    const auto select = [&](DBInstanceID id) {
        auto action = std::make_shared<ActionContext>();
        action->setActionCode("plate.activate");
        action->setParam("printBedId", id.toQString());
        ProjectControlHandler handler;
        handler.onEnter(action);
        check(!action->hasError() && bridge->currentPrintBedId() == id.toQString(),
              "Plate selection used its stable identity");
    };
    drain();
    auto outputA = makePlateSourceOutput(bedA, modelA, fixture.filePath("first.gcode"));
    auto outputB = makePlateSourceOutput(bedB, modelB, fixture.filePath("second.gcode"));
    outputA->profileRevision = outputB->profileRevision = 42;
    write(outputB->gcode.path, QStringLiteral("G90\nG1 X80 E8 F1000\n"));
    PreparedToolpathPreview geometry;
    geometry.geometryAvailable = true;
    geometry.data.layers.resize(2);
    auto staleOutput = std::make_shared<SliceOutputRecord>(*outputA);
    staleOutput->profileRevision = 41;
    const auto stale = publishToolpathResult(staleOutput, geometry, bridge->beginOutputTask());
    check(!stale.accepted && stale.error.contains("Slice inputs changed") && !bridge->currentOutput(),
          "A result captured before a real configuration revision change was published");
    const auto first = publishToolpathResult(outputA, geometry, bridge->beginOutputTask());
    check(first.accepted && first.preview, "Publish the first plate");
    bridge->updatePlateView(viewId, false, false);
    auto scope = view->platePreview();
    check(includesPlatePreviewObject(scope, *bedA) && includesPlatePreviewObject(scope, *modelA)
          && !includesPlatePreviewObject(scope, *bedB) && !includesPlatePreviewObject(scope, *modelB)
          && includesPlatePreviewObject(scope, *first.preview), "Single preview contains the selected plate");
    bridge->updatePlateView(viewId, true, false);
    scope = view->platePreview();
    check(includesPlatePreviewObject(scope, *bedA) && includesPlatePreviewObject(scope, *bedB)
          && includesPlatePreviewObject(scope, *modelA) && includesPlatePreviewObject(scope, *modelB)
          && bridge->currentOutput() == outputA && bedA->getVisible() && bedB->getVisible(),
          "All plates changes view membership without changing selection or DB visibility");
    select(idB);
    check(!bridge->geometryAvailable() && !bridge->printOutputReady()
          && !bridge->canExportPrintOutput("gcode"), "Pending plate cannot export another plate's output");
    check(publishToolpathResult(outputB, {}, bridge->beginOutputTask()).accepted
          && bridge->printOutputReady() && !bridge->geometryAvailable(), "File-only result remains exportable");
    bridge->updatePlateView(viewId, true, false);
    check(!includesPlatePreviewObject(view->platePreview(), *first.preview), "An inactive preview is excluded");
    select(idA);
    check(bridge->currentToolpathPreview() == first.preview && bridge->printOutputPath() == outputA->gcode.path,
          "Switch back to the original toolpath and file");
    select(idB);
    const auto exported = fixture.filePath("exported.gcode");
    check(bridge->exportCurrentPrintOutputAs("gcode", exported), "Export the selected file-only result");
    QFile bytes(exported);
    check(bytes.open(QIODevice::ReadOnly) && bytes.readAll().contains("X80 E8"), "Export contains the selected plate's distinct G-code");

    modelA->setPosition({110, 100, 0});
    drain();
    check(bridge->currentOutput() == outputB, "Editing an inactive plate preserved the selected output");
    select(idA);
    check(bridge->plateResults().value(idA.toQString()) == QStringLiteral("expired") &&
          !bridge->geometryAvailable() && !bridge->printOutputReady(), "Expired plate exposes neither path nor file");
    bridge->clearPreview();
    drain();
    std::cout << "Preview plate scope, selection, export and invalidation passed\n";
}

void checkMovePrintPlate(const QTemporaryDir& fixture) {
    using namespace GPlatform;
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    auto* bridge = SlicingPreviewBridge::instance();
    auto* history = document->getUndoRedoManager();
    registerSharedActionHandler<ProjectControlHandler>({"plate.move_to_front"});
    DBRelations::PrintBedRelations::registerRelations();
    ToolpathPreviewRelations::registerRelations();
    ModelGraphRelations::registerRelations();
    ManualSupportRelations::registerRelations();
    const auto makeBed = [](float left, float width, const Vector3& origin) {
        const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(width);
        definition->setOrigin(origin);
        const auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({left - origin.x, 2, 3});
        return bed;
    };
    const auto a = makeBed(0, 110, {5, 9, 2});
    const auto b = makeBed(131, 150, {-17, 13, 1});
    const auto c = makeBed(313, 90, {23, 7, 4});
    const auto d = makeBed(455, 70, {-23, 19, 4});
    b->setPlateName("Locked plate");
    b->setLocked(true);
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(c->getDBInstanceID());

    const Vector3 p{0,0,0}, q{5,0,0}, r{0,5,0}, s{0,0,5};
    const auto mesh = std::vector<GeomTriangle>{{p,r,q},{p,q,s},{p,s,r},{q,r,s}};
    const auto addModel = [&](const auto& bed) {
        ModelGraphUtil::InstanceCreateInfo info;
        info.printBedId = bed->getDBInstanceID();
        info.transform.setPosition(PrintBedPlacementUtil::sceneOffset(*bed) + Vector3{30,38,9});
        info.transform.getMatrix()(0, 0) = -1;
        const auto graph = ModelGraphUtil::createSinglePartObject({"Move fixture"}, mesh, info);
        check(bool(graph), "Create mirrored move model");
        return graph.instance;
    };
    const auto model = addModel(b);
    const auto suffixModel = addModel(d);
    const auto mirroredPart = model->parts().front();
    const auto mirrorMesh = mirroredPart->geometry()->read();
    ModelGraphUtil::PartCreateInfo modifier;
    modifier.name = "Mirrored modifier";
    modifier.role = ModelPartRole::ParameterModifier;
    modifier.orderIndex = 1;
    modifier.localTransform.setPosition({1, 2, 3});
    modifier.geometry = vtkSmartPointer<vtkPolyData>::New();
    modifier.geometry->ShallowCopy(const_cast<vtkPolyData*>(&mirrorMesh.polyData()));
    const auto part = ModelGraphUtil::addPart(model->object()->getDBInstanceID(), std::move(modifier));
    check(bool(part), "Add part to mirrored model");
    const auto partPose = part->getLocalTransform();
    document->registerOwnershipRelation(TypeID::MODEL_INSTANCE_DB, TypeID::FIBER_MASK_DB,
        FiberMaskDB::kOwnerRelation, true, DBRelationDeletePolicy::CascadeDelete);
    const auto mask = trans::TransDB::create<FiberMaskDB>();
    check(document->attachOwnedChild(model->getDBInstanceID(), mask->getDBInstanceID(), FiberMaskDB::kOwnerRelation),
          "Attach fiber mask to moved model");
    mask->setPosition({2, 3, 4});
    mask->setDimensions({8, 9, 5});
    const auto maskPose = mask->getTransform();
    const auto support = trans::TransDB::create<ManualSupportDB>();
    document->attachOwnedChild(model->getDBInstanceID(), support->getDBInstanceID(),
        ManualSupportRelations::ManualSupportRelation);
    support->setPosition(PrintBedPlacementUtil::sceneOffset(*b));
    support->replaceSelectionSnapshot("move fixture blob", 4);
    auto geometry = std::make_shared<IndexedTriangleMesh>();
    geometry->positions = {p, q, r};
    geometry->indices = {0, 1, 2};
    geometry->rebuildVertexNormals();
    check(support->setGeneratedGeometry(geometry, 4), "Install support cache in local coordinates");
    history->clear();

    const auto move = [&](const auto& bed) {
        return actions->invokeActionWithReceipt("plate.move_to_front", {{"printBedId", bed->getDBInstanceID().toQString()}});
    };
    const auto assertLayout = [&](const std::vector<std::shared_ptr<PrintBedDB>>& expected,
                                  const std::array<double, 4>& left) {
        check(PrintBedPlacementUtil::physicalOrder(*document) == expected, "Physical plate order changed");
        for (std::size_t index = 0; index < expected.size(); ++index)
            check(PrintBedPlacementUtil::leftEdge(*expected[index]) == left[index], "Plate left edge or gap changed");
        const auto local = PrintBedPlacementUtil::instancePlateMatrix(*model);
        check(local(0, 0) == -1 && local(0, 3) == 30 && local(1, 3) == 38 && local(2, 3) == 9,
              "Mirrored model lost its plate-local pose");
        check(part->getLocalTransform() == partPose && mask->getTransform() == maskPose &&
              mask->getDimensions() == Vector3{8, 9, 5}, "Move changed a part or fiber-mask local pose");
        check(support->getPosition() == PrintBedPlacementUtil::sceneOffset(*b) &&
              support->getGeneratedGeometry() == geometry && support->getRevision() == 4 &&
              support->getSelectionStateBlob() == "move fixture blob" &&
              b->getLocked() && b->getPlateName() == "Locked plate" &&
              config->getActivePrintBedDBId() == c->getDBInstanceID(),
              "Move changed support cache, plate settings or active plate");
    };
    const auto oldPath = fixture.filePath("source.gcode");
    auto affected = makePlateSourceOutput(b, model, oldPath);
    check(publishToolpathResult(affected, {}, bridge->beginOutputTask()).accepted, "Publish movable output");
    auto held = bridge->findOutputLease(oldPath);
    check(bool(held), "Hold source file for an in-flight consumer");
    const auto suffixPath = fixture.filePath("suffix.gcode");
    auto suffix = makePlateSourceOutput(d, suffixModel, suffixPath);
    assertLayout({a,b,c,d}, {0,131,313,455});
    const auto moved = move(b);
    check(moved.value("success").toBool() && moved.value("result").toMap().value("moved").toBool() &&
          history->undoDescription() == "Move Print Plate to Front", "Move did not commit one ordinary DB transaction");
    assertLayout({b,a,c,d}, {0,171,313,455});
    check(!affected->matchesSourceTransforms() && suffix->matchesSourceTransforms() &&
          !bridge->canExportPrintOutput("gcode"), "Source offset alone did not invalidate the moved result");
    check(!publishToolpathResult(affected, {}, bridge->beginOutputTask()).accepted,
          "Pre-move model slice published after its bed moved");
    check(publishToolpathResult(suffix, {}, bridge->beginOutputTask()).accepted,
          "Source recheck queue prevented replacing an invalid result with the valid suffix");
    QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    affected.reset();
    check(bridge->currentOutput() == suffix && QFile::exists(oldPath), "Retirement released a held file or the replacement");
    held.reset();
    check(!QFile::exists(oldPath), "Final holder did not release temporary output");

    history->undo();
    assertLayout({a,b,c,d}, {0,131,313,455});
    const auto noOp = move(a);
    check(noOp.value("success").toBool() && !noOp.value("result").toMap().value("moved").toBool() &&
          history->canRedo() && !history->canUndo(), "First-plate no-op consumed Redo");
    const auto waiting = makePlateSourceOutput(b, model, fixture.filePath("captured-between-undo-redo.gcode"));
    history->redo();
    assertLayout({b,a,c,d}, {0,171,313,455});
    check(!publishToolpathResult(waiting, {}, bridge->beginOutputTask()).accepted,
          "Model slice captured between Undo and Redo survived a changed source offset");
    QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    check(bridge->currentOutput() == suffix && bridge->canExportPrintOutput("gcode"),
          "Layout replay retired a matching suffix");
    for (const auto scope : {ToolpathPreviewSourceScope::ImportedGCode, ToolpathPreviewSourceScope::Calibration}) {
        const auto path = fixture.filePath(scope == ToolpathPreviewSourceScope::ImportedGCode ? "external.gcode" : "calibration.gcode");
        write(path, QStringLiteral("G90\nG1 X40 E2 F600\n"));
        auto anchored = std::make_shared<SliceOutputRecord>();
        anchored->sourceScope = scope;
        anchored->printBedId = b->getDBInstanceID();
        anchored->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        anchored->setArtifacts(path, scope == ToolpathPreviewSourceScope::Calibration, {}, false);
        PreparedToolpathPreview geometry;
        geometry.geometryAvailable = true;
        const auto result = publishToolpathResult(anchored, geometry, bridge->beginOutputTask());
        check(result.accepted && result.preview && result.preview->getPosition() == PrintBedPlacementUtil::sceneOffset(*b),
              "Publish anchored import or calibration");
        history->clear();
        const auto epoch = bridge->publicationEpoch();
        const auto lease = bridge->findOutputLease(path);
        const auto verifyAnchor = [&] {
            QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
            check(document->getDBInstance(result.preview->getDBInstanceID()) == result.preview &&
                  result.preview->getPosition() == PrintBedPlacementUtil::sceneOffset(*b) &&
                  bridge->currentOutput() == anchored && bridge->publicationEpoch() == epoch &&
                  bridge->findOutputLease(path) == lease && anchored->calibrationValidity->load() &&
                  bridge->canExportPrintOutput("gcode") && QFile::exists(path),
                  "Changing preview anchor lost its identity, lease, export qualification or calibration validity");
        };
        check(move(a).value("result").toMap().value("moved").toBool(), "Move adjacent plate to shift preview anchor");
        verifyAnchor();
        history->undo();
        verifyAnchor();
        history->redo();
        verifyAnchor();
        history->undo();
    }
    std::cout << "Move plate transaction, mixed widths and origins, support pose, output source and held file passed\n";
}

void checkCompactPrintPlate(const QTemporaryDir& fixture) {
    using namespace GPlatform;
    auto* document = DocumentManager::instance();
    auto* menu = document->getUndoRedoManager();
    auto& history = TransactionManager::instance();
    auto* selection = SelectionBridge::instance();
    auto* preview = SlicingPreviewBridge::instance();
    auto* actions = ActionManager::getInstance();
    registerSharedActionHandler<ProjectControlHandler>({"plate.delete"});
    DBRelations::PrintBedRelations::registerRelations();
    ToolpathPreviewRelations::registerRelations();
    ModelGraphRelations::registerRelations();
    ManualSupportRelations::registerRelations();
    ModelWidgetRelations::registerRelations();

    const auto makeBed = [](float left, float width, Vector3 origin) {
        auto definition = trans::TransDB::create<PrintBedTemplateDB>();
        definition->setWidth(width);
        definition->setOrigin(origin);
        auto bed = trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        bed->setPosition({left - origin.x, 2, 3});
        return bed;
    };
    const auto a = makeBed(0, 110, {5, 9, 2});
    const auto b = makeBed(131, 150, {-17, 13, 1});
    const auto c = makeBed(313, 90, {23, 7, 4});
    const auto d = makeBed(455, 70, {-23, 19, 4});
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(c->getDBInstanceID());
    c->setLocked(true);
    c->setPlateName("Locked suffix");
    const auto makeModel = [](const std::shared_ptr<PrintBedDB>& bed) {
        const Vector3 p{0,0,0}, q{5,0,0}, r{0,5,0}, s{0,0,5};
        ModelGraphUtil::InstanceCreateInfo info;
        info.printBedId = bed->getDBInstanceID();
        info.transform.setPosition(PrintBedPlacementUtil::sceneOffset(*bed) + Vector3{30,38,9});
        info.transform.getMatrix()(0, 0) = -1;
        const auto graph = ModelGraphUtil::createSinglePartObject({"Compact fixture"},
            std::vector<GeomTriangle>{{p,r,q},{p,q,s},{q,r,s},{r,p,s}}, info);
        check(bool(graph), "Create mirrored model on surviving plate");
        return graph.instance;
    };
    const auto model = makeModel(c);
    const auto modelId = model->getDBInstanceID();
    selection->setSelectedObjects({modelId});
    const auto gizmo = trans::TransDB::create<ModelTranslateWidgetDB>(modelId, model->getPosition());
    const auto support = trans::TransDB::create<ManualSupportDB>();
    check(document->attachOwnedChild(modelId, support->getDBInstanceID(),
        ManualSupportRelations::ManualSupportRelation), "Attach generated support");
    support->setPosition(PrintBedPlacementUtil::sceneOffset(*c));
    support->replaceSelectionSnapshot("compact fixture", 4);
    auto geometry = std::make_shared<IndexedTriangleMesh>();
    geometry->positions = {{0,0,0},{1,0,0},{0,1,0}};
    geometry->indices = {0, 1, 2};
    geometry->rebuildVertexNormals();
    check(support->setGeneratedGeometry(geometry, 4), "Install plate-local generated support");

    const auto tailPose = d->getTransform();
    const auto modelLocal = PrintBedPlacementUtil::instancePlateMatrix(*model);
    const auto bId = b->getDBInstanceID();
    const auto material = b->getMaterial();
    const auto drain = [&] {
        document->flushPendingChanges();
        QCoreApplication::sendPostedEvents(preview, QEvent::MetaCall);
    };
    const auto invoke = [&](const auto& bed, bool succeeds = true) {
        const auto receipt = actions->invokeActionWithReceipt("plate.delete",
            {{"printBedId", bed->getDBInstanceID().toQString()}});
        check(receipt.value("success").toBool() == succeeds, "Unexpected delete receipt: " +
              QJsonDocument::fromVariant(receipt).toJson(QJsonDocument::Compact));
    };
    const auto verifyLayout = [&](const std::vector<std::shared_ptr<PrintBedDB>>& expected,
                                  const std::vector<double>& leftEdges) {
        check(PrintBedPlacementUtil::physicalOrder(*document) == expected, "Unexpected compacted plate order");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto offset = PrintBedPlacementUtil::sceneOffset(*expected[i]);
            check(PrintBedPlacementUtil::leftEdge(*expected[i]) == leftEdges[i] && offset.y == 2 && offset.z == 3,
                  "Compaction changed the reference gap or a non-X offset");
        }
        check(PrintBedPlacementUtil::instancePlateMatrix(*model) == modelLocal &&
              model->getParentPrintBedDBId() == c->getDBInstanceID() &&
              support->getPosition() == PrintBedPlacementUtil::sceneOffset(*c) &&
              support->getGeneratedGeometry() == geometry && support->getRevision() == 4 &&
              support->getSelectionStateBlob() == "compact fixture" && c->getLocked() &&
              c->getPlateName() == "Locked suffix", "Compaction changed local model/support or plate state");
        check(selection->getSelectedIds() == std::vector{modelId} &&
              document->getDBInstance(gizmo->getDBInstanceID()) == gizmo &&
              gizmo->getWidgetCenter() == model->worldBounds().getCenter(),
              "Selected model or linked Gizmo failed to follow the active plate");
    };
    const auto verifyRestored = [&] {
        verifyLayout({a,b,c,d}, {0,131,313,455});
        check(document->getDB<PrintBedDB>(bId) == b && b->getMaterial() == material &&
              document->getOwner(material->getDBInstanceID()) == bId, "Deleted plate material was not restored");
    };
    const auto verifyMiddle = [&] {
        verifyLayout({a,c,d}, {0,131,273});
        check(!document->getDBInstance(bId) && !document->getDBInstance(material->getDBInstanceID()) &&
              config->getActivePrintBedDBId() == c->getDBInstanceID() &&
              history.getUndoStackSize() == 1 && !menu->canRedo() && menu->undoDescription() == "Delete Print Plate",
              "Compaction did not commit one ordinary delete transaction");
    };

    menu->clear();
    invoke(b);
    verifyMiddle();
    menu->undo();
    verifyRestored();
    check(!menu->canUndo() && menu->canRedo(), "One undo must restore the entire row");
    menu->redo();
    verifyMiddle();
    menu->undo();
    menu->clear();
    invoke(a);
    verifyLayout({b,c,d}, {0,182,324});
    menu->undo();
    verifyRestored();
    invoke(d);
    verifyLayout({a,b,c}, {0,131,313});
    check(d->getTransform() == tailPose, "Tail removal prepared an unnecessary transform");
    menu->undo();
    verifyRestored();

    const auto redoCount = history.getRedoStackSize();
    invoke(c, false);
    const auto task = TaskStateNotifier::instance()->beginTask("compact-busy", "Compact busy fixture");
    invoke(b, false);
    TaskStateNotifier::instance()->endTask(task);
    d->setPosition({373, 2, 3}); // Left edge 350 overlaps the preceding 90 mm plate.
    invoke(b, false);
    d->setTransform(tailPose);
    const auto cPose = c->getTransform();
    const auto bPose = b->getTransform();
    c->getTemplateDB()->setOrigin({16777216.0f, 7, 4});
    c->setPosition({313.0f - 16777216.0f, 2, 3});
    b->setPosition({148.25f, 2, 3});
    invoke(b, false); // C's float offset cannot represent the requested left edge 131.25.
    c->getTemplateDB()->setOrigin({23, 7, 4});
    c->setTransform(cPose);
    b->setTransform(bPose);
    verifyRestored();
    check(!menu->canUndo() && history.getRedoStackSize() == redoCount, "Rejected compaction changed history");

    config->setActivePrintBedDBId(bId);
    bool interruptedAfterWrite = false;
    const auto rejectDeletion = document->addChangeListener([&](const auto& change) {
        if (change.changeType == ChangeType::OBJECT_DELETED && change.id == bId) {
            interruptedAfterWrite = PrintBedPlacementUtil::leftEdge(*c) == 131 &&
                config->getActivePrintBedDBId() == c->getDBInstanceID();
            throw std::runtime_error("Injected one-shot lifecycle failure before commit");
        }
    });
    invoke(b, false);
    document->removeChangeListener(rejectDeletion);
    verifyRestored();
    check(interruptedAfterWrite && !history.isInTransaction() && !menu->canUndo() &&
          history.getRedoStackSize() == redoCount && config->getActivePrintBedDBId() == bId,
          "Pre-install failure did not restore history, active plate and graph");
    config->setActivePrintBedDBId(c->getDBInstanceID());
    unsigned lateTransform = 0;
    unsigned lateBounds = 0;
    {
        const auto early = document->addChangeListener([&](const auto& change) {
            if (change.id == modelId && change.propertyName == "Transform")
                throw std::runtime_error("Injected a propagating Transform observer after history installation");
        });
        const auto late = document->addChangeListener([&](const auto& change) {
            if (change.id != modelId) return;
            lateTransform += change.propertyName == "Transform";
            lateBounds += change.propertyName == "WorldBounds";
        });
        const auto remove = qScopeGuard([&] {
            document->removeChangeListener(early);
            document->removeChangeListener(late);
        });
        invoke(b);
        verifyMiddle();
        check(lateTransform == 1 && lateBounds == 1 && !history.isInTransaction(),
              "Committed Transform exception lost the late observer or left the transaction open");
    }
    menu->undo();
    verifyRestored();
    {
        const auto original = history.onTransactionCommitted;
        const auto restore = qScopeGuard([&] { history.onTransactionCommitted = original; });
        history.onTransactionCommitted = [](const auto&) { throw std::runtime_error("Before document dispatch"); };
        invoke(b);
        verifyMiddle();
        check(!history.isInTransaction(), "Pre-dispatch commit observer left history open");
    }
    menu->undo();
    {
        const auto late = history.addTransactionCommittedListener([](const auto&) {
            throw std::runtime_error("After document dispatch");
        });
        const auto remove = qScopeGuard([&] { history.removeTransactionCommittedListener(late); });
        invoke(b);
        verifyMiddle();
        check(!history.isInTransaction(), "Post-dispatch commit observer left history open");
    }
    menu->undo();
    verifyRestored();

    const auto stationaryModel = makeModel(a);
    const auto movingPath = fixture.filePath("compacted-source.gcode");
    auto moving = makePlateSourceOutput(c, model, movingPath);
    const auto stationary = makePlateSourceOutput(a, stationaryModel, fixture.filePath("stationary-source.gcode"));
    check(publishToolpathResult(moving, {}, preview->beginOutputTask()).accepted, "Publish moving plate source");
    auto held = preview->findOutputLease(movingPath);
    check(bool(held), "Acquire lease before compaction");
    invoke(b);
    check(!preview->canExportPrintOutput("gcode") &&
          !publishToolpathResult(moving, {}, preview->beginOutputTask()).accepted,
          "Compaction left a stale source exportable or publishable");
    moving.reset();
    drain();
    check(!preview->currentOutput() && QFile::exists(movingPath), "Compaction lost an in-flight file lease");
    held.reset();
    check(!QFile::exists(movingPath), "Compacted source file remained after its final reader");
    menu->undo();
    check(publishToolpathResult(stationary, {}, preview->beginOutputTask()).accepted, "Publish stationary plate source");
    menu->redo();
    drain();
    check(preview->currentOutput() == stationary && preview->canExportPrintOutput("gcode"),
          "Compaction retired a stationary source");
    menu->undo();

    for (const auto scope : {ToolpathPreviewSourceScope::ImportedGCode, ToolpathPreviewSourceScope::Calibration}) {
        const QString path = fixture.filePath(scope == ToolpathPreviewSourceScope::ImportedGCode
            ? "compact-imported.gcode" : "compact-calibration.gcode");
        write(path, "G90\nG1 X20 E2 F600\n");
        auto anchored = std::make_shared<SliceOutputRecord>();
        anchored->setArtifacts(path, true, {}, false);
        anchored->sourceScope = scope;
        anchored->printBedId = c->getDBInstanceID();
        anchored->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        PreparedToolpathPreview prepared;
        prepared.geometryAvailable = true;
        const auto result = publishToolpathResult(anchored, prepared, preview->beginOutputTask());
        check(result.accepted && bool(result.preview), "Publish anchored preview");
        const auto lease = preview->findOutputLease(path);
        const auto verifyAnchor = [&] {
            drain();
            check(result.preview->getPosition() == PrintBedPlacementUtil::sceneOffset(*c) &&
                  preview->currentOutput() == anchored && preview->findOutputLease(path) == lease &&
                  QFile::exists(path) && preview->canExportPrintOutput("gcode"),
                  "Compaction did not preserve and re-anchor the preview");
        };
        invoke(c, false);
        invoke(b);
        verifyAnchor();
        menu->undo();
        verifyAnchor();
        menu->redo();
        verifyAnchor();
        menu->undo();
        verifyAnchor();
    }
    const auto firstOverlap = makeBed(600, 60, {13, 7, 0});
    const auto secondOverlap = makeBed(600, 40, {-12, 7, 0});
    config->setActivePrintBedDBId(firstOverlap->getDBInstanceID());
    menu->clear();
    const auto secondPose = secondOverlap->getTransform();
    invoke(firstOverlap);
    check(!document->getDBInstance(firstOverlap->getDBInstanceID()) &&
          secondOverlap->getTransform() == secondPose && config->getActivePrintBedDBId() == secondOverlap->getDBInstanceID() &&
          selection->getSelectedIds().empty() && history.getUndoStackSize() == 1,
          "Coincident left edges must retain the old no-movement delete path");
    menu->undo();
    check(document->getDBInstance(firstOverlap->getDBInstanceID()) == firstOverlap &&
          config->getActivePrintBedDBId() == firstOverlap->getDBInstanceID(),
          "Undo did not restore the legacy overlapping plate and active ID");
    std::cout << "Delete compaction, rollback, observer recovery, replay, Gizmo and toolpath sources passed\n";
}

void checkPlateEdit(const QTemporaryDir& fixture, bool rename) {
    using namespace GPlatform;
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    auto* bridge = SlicingPreviewBridge::instance();
    auto* menu = document->getUndoRedoManager();
    auto& history = TransactionManager::instance();
    const auto* action = rename ? "plate.rename" : "plate.toggle_lock";
    registerSharedActionHandler<ProjectControlHandler>({action});
    DBRelations::PrintBedRelations::registerRelations();
    ToolpathPreviewRelations::registerRelations();
    ModelGraphRelations::registerRelations();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    const auto active = trans::TransDB::create<PrintBedDB>();
    const auto target = trans::TransDB::create<PrintBedDB>();
    active->setTemplateDBId(definition->getDBInstanceID());
    target->setTemplateDBId(definition->getDBInstanceID());
    const auto id = target->getDBInstanceID();
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(active->getDBInstanceID());
    const Vector3 a{0,0,0}, b{5,0,0}, c{0,5,0}, d{0,0,5};
    ModelGraphUtil::InstanceCreateInfo info;
    info.printBedId = active->getDBInstanceID();
    const auto graph = ModelGraphUtil::createSinglePartObject({"Lock fixture"}, {{a,c,b},{a,b,d},{a,d,c},{b,c,d}}, info);
    check(bool(graph), "Create model for locked-plate output fixture");
    const auto modelId = graph.instance->getDBInstanceID();
    const auto matrix = graph.instance->getTransform();
    SelectionBridge::instance()->setSelectedObjects({modelId});
    const auto path = fixture.filePath("lock.gcode");
    const QByteArray contents = "G90\nG1 X40 E2 F600\n";
    write(path, QString::fromLatin1(contents));
    const auto output = std::make_shared<SliceOutputRecord>();
    output->setArtifacts(path, false, {}, false);
    output->printBedId = active->getDBInstanceID();
    output->sourceScope = ToolpathPreviewSourceScope::Plate;
    output->sourceModelIds = {modelId};
    SliceOutputRecord::SourceTransform source{modelId, {}};
    const auto placement = PrintBedPlacementUtil::instancePlateMatrix(*graph.instance);
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) source.matrix[row * 4 + col] = placement(row, col);
    output->sourceTransforms = {source};
    check(publishToolpathResult(output, {}, bridge->beginOutputTask()).accepted &&
          bridge->canExportPrintOutput("gcode"), "Publish an exportable plate output");

    QStringList terminals;
    actions->setActionEventFactory([&](const QString& code) -> ActionManager::ActionEventFactory::result_type {
        if (code != action) return {};
        return [&](const QString& event) { terminals.push_back(event); };
    });
    const auto resetEvents = qScopeGuard([&] { actions->setActionEventFactory({}); });
    const auto invoke = [&](QVariantMap params, bool success) {
        terminals.clear();
        const auto receipt = actions->invokeActionWithReceipt(action, params);
        check(receipt.value("success").toBool() == success && !receipt.value("pending").toBool() &&
              terminals == QStringList{success ? "completed" : "failed"}, "Wrong or repeated plate Action terminal");
        return receipt.value("result").toMap();
    };
    const QVariantMap params{{"printBedId", id.toQString()}};
    if (rename) {
        const auto edit = [&](const QVariant& name, bool success) {
            return invoke({{"printBedId", id.toQString()}, {"name", name}}, success);
        };
        const auto preserved = [&] {
            QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
            QFile file(path);
            check(config->getActivePrintBedDBId() == active->getDBInstanceID() && active->getPlateName().empty() &&
                  !active->getLocked() && target->getLocked() && graph.instance->getTransform() == matrix &&
                  graph.instance->getParentPrintBedDBId() == active->getDBInstanceID() &&
                  SelectionBridge::instance()->getSelectedIds() == std::vector{modelId} &&
                  bridge->currentOutput() == output && bridge->canExportPrintOutput("gcode") &&
                  file.open(QIODevice::ReadOnly) && file.readAll() == contents,
                  "Rename or history changed active plate, selection, model, lock or toolpath");
        };
        const auto nameIs = [&](const std::string& expected) {
            const auto snapshot = target->plateNameForRendering();
            check(target->getPlateName() == expected && snapshot && *snapshot == expected,
                  "Stored plate name and render projection disagree");
            preserved();
        };
        target->setLocked(true);
        int failures = 0;
        std::vector<std::string> notifications;
        const auto early = document->addChangeListener([&](const auto& change) {
            if (change.id != id || change.propertyName != "PlateName") return;
            ++failures;
            throw std::runtime_error("Injected PlateName observer failure");
        });
        const auto late = document->addChangeListener([&](const auto& change) {
            if (change.id == id && change.propertyName == "PlateName")
                notifications.push_back(*target->plateNameForRendering());
        });
        const auto removeListeners = qScopeGuard([&] {
            document->removeChangeListener(early);
            document->removeChangeListener(late);
        });
        const auto checkNoOp = [&](const std::string& stored, const QString& submitted) {
            target->setPlateName(stored);
            menu->clear();
            { TransactionGuard previous("Previous name edit"); target->setPlateName("next"); previous.commit(); }
            menu->undo();
            const auto previousNotifications = notifications.size();
            const auto result = edit(submitted, true);
            check(result.value("printBedId") == id.toQString() && result.contains("changed") &&
                  !result.value("changed").toBool() && notifications.size() == previousNotifications &&
                  !menu->canUndo() && menu->canRedo() && menu->redoDescription() == "Previous name edit",
                  "No-op name confirmation wrote a field or discarded redo");
            nameIs(stored);
        };
        checkNoOp(" Legacy Name ", QStringLiteral(" Legacy Name "));
        checkNoOp("Current Name", QStringLiteral("  Current Name "));
        invoke({{"printBedId", QVariant::fromValue<qlonglong>(id.getValue())}, {"name", "valid"}}, false);
        invoke({{"printBedId", definition->getDBInstanceID().toQString()}, {"name", "valid"}}, false);
        for (const QVariant& invalid : {QVariant{}, QVariant(123), QVariant(QString("  ")), QVariant(QString("a\tb")),
                QVariant(QString(QChar(0xD800))), QVariant(QString(QChar(0xFFFF)))})
            edit(invalid, false);
        auto* tasks = TaskStateNotifier::instance();
        const auto busy = tasks->beginTask("name-fixture", "Rename fixture busy");
        edit(QStringLiteral("valid"), false);
        tasks->endTask(busy);
        {
            TransactionGuard blocked("Rename fixture active transaction");
            edit(QStringLiteral("valid"), false);
            blocked.rollback();
        }
        check(!menu->canUndo() && menu->canRedo(), "Rejected name changed undo or redo");
        nameIs("Current Name");

        const QString literal = QStringLiteral("<b>盘名</b> &amp; 🚀");
        notifications.clear();
        failures = 0;
        unsigned commitFailures = 0;
        const auto commit = history.addTransactionCommittedListener([&](const auto&) {
            ++commitFailures;
            throw std::runtime_error("Injected after installing rename in history");
        });
        const auto removeCommit = qScopeGuard([&] { history.removeTransactionCommittedListener(commit); });
        const auto changed = edit(u' ' + literal + u' ', true);
        check(changed.value("changed").toBool() && changed.value("printBedId") == id.toQString() &&
              history.getUndoTransactionSummary().changeCount == 1 && commitFailures == 1 &&
              !history.isInTransaction() && menu->canUndo() && !menu->canRedo() &&
              menu->undoDescription() == "Rename Print Plate", "Rename did not finish the committed transaction");
        nameIs(literal.toStdString());
        menu->undo();
        nameIs("Current Name");
        menu->redo();
        nameIs(literal.toStdString());
        check(failures == 3 && notifications == std::vector{literal.toStdString(), std::string("Current Name"),
              literal.toStdString()}, "Rename, Undo or Redo did not deliver exactly one settled projection");

        struct FailingSnapshot {
            const PrintBedDB& bed;
            FailingSnapshot(const PrintBedDB& value) : bed(value) {}
            FailingSnapshot(const FailingSnapshot& other) : bed(other.bed) {
                if (*bed.plateNameForRendering() == "rollback")
                    throw std::runtime_error("Injected pre-commit name publication failure");
            }
            void operator()(const DocumentManager::ChangeNotification&) const {}
        };
        const auto failing = document->addChangeListener(FailingSnapshot(*target));
        const auto removeFailing = qScopeGuard([&] { document->removeChangeListener(failing); });
        const auto installed = history.getUndoTransactionSummary().id;
        { ImmediateNotifyGuard immediate; edit(QStringLiteral("rollback"), false); }
        nameIs(literal.toStdString());
        check(!history.isInTransaction() && history.getUndoTransactionSummary().id == installed && commitFailures == 1,
              "Pre-commit failure kept a partially published name or history entry");
        std::cout << "Plate rename Action passed legacy no-op, redo, validation, busy, observers and output invariants\n";
        return;
    }
    menu->clear();
    invoke({}, false);
    const auto removed = trans::TransDB::create<PrintBedDB>();
    check(document->unregisterDBInstance(removed->getDBInstanceID()), "Remove lock fixture target");
    for (const QVariant& value : {QVariant::fromValue<qlonglong>(id.getValue()), QVariant(QString(" 1")), QVariant(QString("+1")),
            QVariant(QString("-1")), QVariant(QString("0")), QVariant(QString("9223372036854775808")),
            QVariant(definition->getDBInstanceID().toQString()), QVariant(removed->getDBInstanceID().toQString())})
        invoke({{"printBedId", value}}, false);
    auto* tasks = TaskStateNotifier::instance();
    const auto busy = tasks->beginTask("lock-fixture", "Lock fixture busy");
    invoke(params, false);
    tasks->endTask(busy);
    {
        TransactionGuard blocked("Lock fixture active transaction");
        invoke(params, false);
        blocked.rollback();
    }
    check(!menu->canUndo() && !target->getLocked(), "Rejected operations changed lock or history");

    unsigned thrown = 0;
    const auto early = document->addChangeListener([&](const auto& change) {
        if (change.id == id && change.propertyName == "Locked") {
            ++thrown;
            throw std::runtime_error("Injected early Locked observer exception");
        }
    });
    std::array<std::vector<bool>, 2> observed;
    const auto subscribe = [&](std::size_t consumer) {
        return document->addChangeListener([&, consumer](const auto& change) {
            if (change.id == id && change.propertyName == "Locked")
                observed[consumer].push_back(target->lockedForRendering());
        });
    };
    const auto prepare = subscribe(0), preview = subscribe(1);
    const auto removeListeners = qScopeGuard([&] {
        for (auto listener : {early, prepare, preview}) document->removeChangeListener(listener);
    });
    const auto counts = [&](const std::vector<bool>& expected) {
        check(thrown == expected.size() && observed[0] == expected && observed[1] == expected,
              "Locked notifications skipped, duplicated, or arrived before the projection");
    };
    const auto toggled = [&](bool locked) {
        const auto result = invoke(params, true);
        check(result.value("printBedId") == id.toQString() && result.value("locked") == locked &&
              target->getLocked() == locked && history.getUndoTransactionSummary().changeCount == 1,
              "Lock Action returned a different target/value or recorded multiple changes");
    };
    toggled(true);
    counts({true});
    menu->undo();
    check(!menu->canUndo() && menu->canRedo() && !target->getLocked(), "Locked-only Undo did not migrate history");
    menu->redo();
    check(menu->canUndo() && !menu->canRedo() && target->getLocked(), "Locked-only Redo did not migrate history");
    counts({true,false,true});
    toggled(false);
    counts({true,false,true,false});

    menu->clear();
    { TransactionGuard previous("Previous lock edit"); target->setLocked(true); previous.commit(); }
    menu->undo();
    check(!menu->canUndo() && menu->canRedo() && menu->undoDescription().isEmpty() &&
          menu->redoDescription() == "Previous lock edit", "Prepare a Redo-only menu state");
    unsigned injected = 0;
    const auto commit = history.addTransactionCommittedListener([&](const auto&) {
        ++injected;
        throw std::runtime_error("Injected after document dispatch, before stack notifications");
    });
    auto removeCommit = qScopeGuard([&] { history.removeTransactionCommittedListener(commit); });
    toggled(true);
    check(injected == 1 && !history.isInTransaction() && menu->canUndo() && !menu->canRedo() &&
          menu->undoDescription() == "Toggle Print Plate Lock" && menu->redoDescription().isEmpty(),
          "Committed exception left stale menu state or an open transaction");
    counts({true,false,true,false,true,false,true});
    menu->undo();

    // A snapshot-copy error is outside listener isolation. Deliver immediately
    // for this case so the error happens after the write and before commit.
    struct FailingSnapshot {
        const PrintBedDB& bed;
        bool& armed;
        FailingSnapshot(const PrintBedDB& db, bool& active) : bed(db), armed(active) {}
        FailingSnapshot(const FailingSnapshot& other) : bed(other.bed), armed(other.armed) {
            if (armed && bed.lockedForRendering()) throw std::runtime_error("Injected pre-install notification failure");
        }
        void operator()(const DocumentManager::ChangeNotification&) const {}
    };
    bool armed = false;
    const auto failing = document->addChangeListener(FailingSnapshot(*target, armed));
    const auto removeFailing = qScopeGuard([&] { document->removeChangeListener(failing); });
    {
        ImmediateNotifyGuard immediate;
        armed = true;
        invoke(params, false);
        armed = false;
    }
    counts({true,false,true,false,true,false,true,false,false});
    check(!target->getLocked() && !target->lockedForRendering() && !history.isInTransaction() &&
          injected == 1 && !menu->canUndo() && menu->canRedo(), "Pre-install failure did not roll back cleanly");

    {
        const auto original = history.onTransactionCommitted;
        const auto restore = qScopeGuard([&] { history.onTransactionCommitted = original; });
        history.onTransactionCommitted = [](const auto&) { throw std::runtime_error("Injected before document dispatch"); };
        toggled(true);
        document->flushPendingChanges();
        counts({true,false,true,false,true,false,true,false,false,true});
        check(injected == 1 && !history.isInTransaction() && menu->canUndo() && !menu->canRedo(),
              "Committed exception did not drain the pending lock exactly once");
    }

    QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    QFile file(path);
    check(config->getActivePrintBedDBId() == active->getDBInstanceID() && !active->getLocked() &&
          graph.instance->getTransform() == matrix && SelectionBridge::instance()->getSelectedIds() == std::vector{modelId} &&
          bridge->currentOutput() == output && output->gcode.path == path && bridge->canExportPrintOutput("gcode") &&
          file.open(QIODevice::ReadOnly) && file.readAll() == contents,
          "Lock changed the active plate, selection, model, or existing toolpath and export eligibility");

    // Scope the same legacy Transform exception pattern to this check.
    history.removeTransactionCommittedListener(commit);
    removeCommit.dismiss();
    int earlyTransform = 0, lateTransform = 0;
    const auto observeTransform = [&](bool shouldThrow) {
        return document->addChangeListener([&, shouldThrow](const auto& change) {
            if (change.id != modelId || change.propertyName != "Transform") return;
            if (shouldThrow) {
                ++earlyTransform;
                throw std::runtime_error("Stop Transform batch before later listeners");
            }
            ++lateTransform;
        });
    };
    const auto firstTransform = observeTransform(true), lastTransform = observeTransform(false);
    const auto removeTransform = qScopeGuard([&] {
        document->removeChangeListener(firstTransform);
        document->removeChangeListener(lastTransform);
    });
    TransactionGuard move("Fixture Transform observer isolation boundary");
    graph.instance->setPosition(graph.instance->getPosition() + Vector3{1,0,0});
    bool transformException = false;
    try {
        move.commit();
    } catch (const std::runtime_error& error) {
        transformException = QString::fromUtf8(error.what()).startsWith("Stop Transform batch");
        move.commit();
    }
    document->flushPendingChanges();
    check(transformException && earlyTransform == 1 && lateTransform == 0 && !history.isInTransaction(),
          "Ordinary Transform listeners stopped propagating exceptions");
    std::cout << "Plate lock Action admission, isolated replay, committed exception menu refresh, pre-install rollback and output isolation passed\n";
}
QString source(const QString& path) {
    QFile file(QStringLiteral(PRINTER_QML_ROOT) + '/' + path);
    check(file.open(QIODevice::ReadOnly | QIODevice::Text), "Read production " + path);
    return QString::fromUtf8(file.readAll());
}
QString block(const QString& source, const QString& marker) {
    const auto start = source.indexOf(marker);
    check(start >= 0, "Missing production block: " + marker);
    auto brace = source.indexOf('{', start);
    int depth = 0; QChar quote;
    for (auto i = brace; i < source.size(); ++i) {
        const auto c = source[i];
        if (!quote.isNull()) {
            if (c == '\\') ++i;
            else if (c == quote) quote = QChar();
        } else if (c == '\"' || c == '\'') quote = c;
        else if (c == '{') ++depth;
        else if (c == '}' && --depth == 0) return source.mid(start, i-start+1);
    }
    throw std::runtime_error("Unclosed production block");
}
QVariant eval(QObject* root, const QString& code) {
    QQmlExpression expression(qmlContext(root), root, code);
    auto value = expression.evaluate();
    check(!expression.hasError(), expression.error().toString());
    return value;
}
void verifyItems(QQuickItem* item, QQuickItem* bar, int& actionCount) {
    if (!item->isVisible()) return;
    // Buttons expose down; labels expose text and elide. Ignore shadows/backgrounds.
    const bool button = item->metaObject()->indexOfProperty("down") >= 0;
    const bool label = item->metaObject()->indexOfProperty("elide") >= 0;
    if (button || label) {
        const auto point = item->mapToItem(bar, QPointF());
        const auto description = item->objectName() + " " + item->property("text").toString();
        check(point.x() >= 9 && point.x() + item->width() <= bar->width() - 9,
              "Overflow: " + description + " at " + QString::number(point.x())
              + " width " + QString::number(item->width()) + " bar " + QString::number(bar->width()));
        if (button && item->objectName() != "machineSelectorButton"
                   && item->objectName() != "printerStatusButton"
                   && item->objectName() != "preview.inspection.cursorSnap") {
            ++actionCount;
            check(std::abs(item->width() - item->implicitWidth()) <= 1,
                  "Action stretched/shrunk: " + description);
            // The reviewed theme specifies 12 px on each side. Keep this
            // independent of the implementation's implicit-size expression.
            check(item->property("leftPadding").toReal() == 12
                      && item->property("rightPadding").toReal() == 12,
                  "Action does not use the shared horizontal padding: " + description);
            const auto content = item->property("implicitContentWidth").toReal();
            check(item->width() >= content + 24.0 - 1
                      && item->width() <= std::max(36.0, content + 24.0) + 1,
                  "Excess action padding: " + description);
        }
    }
    for (auto* child : item->childItems()) verifyItems(child, bar, actionCount);
}

void checkPlateOutputReplay(const QTemporaryDir& fixture, QObject* root, SlicingPreviewBridge* bridge) {
    using namespace GPlatform;
    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    const auto drain = [&] {
        document->flushPendingChanges();
        QCoreApplication::sendPostedEvents(bridge, QEvent::MetaCall);
    };
    bridge->clearPreview();
    drain();
    DBRelations::PrintBedRelations::registerRelations();
    ToolpathPreviewRelations::registerRelations();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    definition->setWidth(200);
    definition->setHeight(200);
    const auto a = trans::TransDB::create<PrintBedDB>();
    const auto b = trans::TransDB::create<PrintBedDB>();
    const auto aId = a->getDBInstanceID();
    const auto bId = b->getDBInstanceID();
    a->setTemplateDBId(definition->getDBInstanceID());
    b->setTemplateDBId(definition->getDBInstanceID());
    const auto config = SlicingConfigDB::createDefault();
    config->setActivePrintBedDBId(aId);
    drain();
    history.clear();

    const auto deleteAction = std::make_shared<ActionContext>();
    deleteAction->setActionCode("plate.delete");
    deleteAction->setParam("printBedId", aId.toQString());
    ProjectControlHandler handler;
    handler.onEnter(deleteAction);
    check(!deleteAction->hasError() && !document->getDBInstance(aId) &&
          config->getActivePrintBedDBId() == bId && history.getNextUndoDescription() == "Delete Print Plate",
          "First deletion did not capture the active plate change");
    document->undo();
    check(document->getDB<PrintBedDB>(aId) == a && config->getActivePrintBedDBId() == aId &&
          a->getTemplateDB() == definition && document->canRedo(), "Undo did not restore the source plate");
    drain();

    const auto code = QStringLiteral("G90\nG1 X50 E2 F600\n");
    const auto calibrationPath = fixture.filePath("replayed-calibration.gcode");
    const auto outputFor = [&](DBInstanceID bed, const QString& path, bool temporary = false) {
        auto output = std::make_shared<SliceOutputRecord>();
        output->setArtifacts(path, temporary, {}, false, bridge->currentOutput());
        output->sourceScope = ToolpathPreviewSourceScope::Calibration;
        output->printBedId = bed;
        output->name = "Calibration";
        output->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        return output;
    };
    write(calibrationPath, code);
    check(publishToolpathResult(outputFor(aId, calibrationPath, true), {}, bridge->beginOutputTask()).accepted &&
          !bridge->geometryAvailable() && bridge->canExportPrintOutput("gcode") && document->canRedo(),
          "File-only publication on the restored current plate consumed redo history");
    const auto staleEpoch = bridge->beginOutputTask();
    const auto notifications = QSignalSpy(bridge, &SlicingPreviewBridge::printOutputPathChanged);
    document->redo();
    check(!document->getDBInstance(aId) && config->getActivePrintBedDBId() == bId && !document->canRedo(),
          "Native redo did not consume the deletion and restore its recorded active plate");
    const auto invalidExport = fixture.filePath("removed-plate-export.gcode");
    check(!bridge->currentOutput() && bridge->printOutputPath().isEmpty() &&
          !bridge->printOutputReady() && !bridge->canExportPrintOutput("gcode") &&
          !bridge->exportCurrentPrintOutputAs("gcode", invalidExport) && !QFile::exists(invalidExport),
          "Removed source was readable before the queued deletion callback");
    check(QFile::exists(calibrationPath) && notifications.isEmpty(), "Expected cleanup to be queued");
    const auto latePath = fixture.filePath("late-calibration.gcode");
    write(latePath, code);
    const auto stale = publishToolpathResult(outputFor(aId, latePath), {}, staleEpoch);
    check(!stale.accepted && stale.error.contains("print bed") && bridge->acceptsPublication(staleEpoch),
          "A late result from the removed plate bypassed prepare, or deletion changed the epoch");
    drain();
    check(!QFile::exists(calibrationPath) && notifications.count() == 1, "Redo did not retire and release the old result");
    document->undo();
    drain();
    check(document->getDBInstance(aId) && !bridge->currentOutput() && !QFile::exists(calibrationPath),
          "Undo republished the retired result");
    check(publishToolpathResult(outputFor(bId, latePath), {}, staleEpoch).accepted &&
          bridge->canExportPrintOutput("gcode"), "An unrelated result at the same epoch did not publish");

    const auto previousPath = fixture.filePath("other-plate.gcode");
    const auto candidatePath = fixture.filePath("candidate.gcode");
    write(previousPath, code);
    write(candidatePath, code);
    check(publishToolpathResult(outputFor(bId, previousPath), {}, bridge->beginOutputTask()).accepted,
          "Could not install the other plate's file-only result");
    const auto previousFileOutput = bridge->currentOutput();
    bool noTransactionHook = false;
    const auto fileRejected = publishToolpathResult(outputFor(aId, candidatePath, true), {},
        bridge->beginOutputTask(), [&](auto stage) {
            if (stage != PreviewPublicationStage::AfterRemovePrevious) return;
            noTransactionHook = true;
            check(!history.isInTransaction() && document->unregisterDBInstance(aId),
                  "File-only publication hook did not remove the source outside a transaction");
        });
    drain();
    check(noTransactionHook && !fileRejected.accepted && fileRejected.error.contains("print bed") &&
          !document->getDBInstance(aId) && bridge->currentOutput() == previousFileOutput &&
          bridge->printOutputPath() == previousPath && QFile::exists(previousPath) && !QFile::exists(candidatePath),
          "File-only publication replaced the other plate's output after losing its source");
    check(document->registerDBInstance(a, TypeID::PRINT_BED_DB) == aId, "Restore the hook fixture's plate");
    write(candidatePath, code);

    PreparedToolpathPreview geometry;
    geometry.geometryAvailable = true;
    const auto registered = publishToolpathResult(outputFor(bId, previousPath), geometry, bridge->beginOutputTask());
    check(registered.accepted && registered.preview, "Could not install a registered preview on the other plate");
    const auto previousOutput = bridge->currentOutput();
    const auto previousId = registered.preview->getDBInstanceID();
    const auto previousMaterial = registered.preview->getMaterial();
    bool commitHook = false;
    const auto rejected = publishToolpathResult(outputFor(aId, candidatePath, true), geometry,
        bridge->beginOutputTask(), [&](auto stage) {
            if (stage != PreviewPublicationStage::Commit) return;
            commitHook = true;
            check(history.isInTransaction() && !document->getDBInstance(previousId) &&
                  document->unregisterDBInstance(aId), "Commit hook did not remove the source after retiring the prior preview");
        });
    drain();
    check(commitHook && !rejected.accepted && rejected.error.contains("print bed") &&
          document->getDB<PrintBedDB>(aId) == a && bridge->currentOutput() == previousOutput &&
          bridge->currentToolpathPreview() == registered.preview &&
          document->getDBInstance(previousId) == registered.preview && document->getOwner(previousId) == bId &&
          registered.preview->getMaterial() == previousMaterial && bridge->printOutputPath() == previousPath &&
          QFile::exists(previousPath) && !QFile::exists(candidatePath),
          "Commit-time source loss did not roll back the old preview, its material and file");
    const auto previewEpoch = bridge->beginOutputTask();
    {
        TransactionGuard removal("Roll back preview plate removal");
        check(document->unregisterDBInstance(bId) && !document->getDBInstance(previousId) &&
              !bridge->currentOutput(), "Removing a plate did not cascade to its owned preview");
        removal.rollback();
    }
    drain();
    check(bridge->currentOutput() == previousOutput && bridge->geometryAvailable() &&
          document->getOwner(previousId) == bId && bridge->acceptsPublication(previewEpoch),
          "Queued deletion invalidated the restored plate's current preview");
    {
        TransactionGuard removal("Remove preview plate");
        check(document->unregisterDBInstance(bId) && !document->getDBInstance(previousId),
              "The preview was not owned by its deleted plate");
        removal.commit();
    }
    drain();
    check(!bridge->currentOutput() && !bridge->geometryAvailable() && QFile::exists(previousPath),
          "Deleting the preview's plate retained the result or removed the external file");

    // The real chooser and confirmation handlers keep their original intent
    // invalidated even when another result is published at the same path.
    check(publishToolpathResult(outputFor(aId, previousPath), {}, bridge->beginOutputTask()).accepted,
          "Could not install the result for the confirmation check");
    eval(root, "centralFragment.requestPrintOutputExport('gcode'); root.openPrintConfirmation()");
    check(eval(root, "centralFragment.exportFileRequestId > 0 && sendConfirmation.intentValid").toBool(),
          "The production handlers did not open a save request and valid send intent");
    check(publishToolpathResult(outputFor(aId, previousPath), {}, bridge->beginOutputTask()).accepted,
          "Same-path replacement failed");
    check(eval(root, "sendConfirmation.contextValid && sendConfirmation.invalidated && !sendConfirmation.intentValid").toBool(),
          "Same-path publication revived the old print confirmation");
    eval(root, "root.confirmPrintSend(false)");
    check(eval(root, "sendConfirmation.visible && printerControlOpens === 0").toBool(),
          "An invalidated confirmation reached the send route");
    eval(root, "sendConfirmation.close()");
    const auto staleSavePath = fixture.filePath("stale-chooser.gcode");
    const auto urls = QString::fromUtf8(QJsonDocument(QJsonArray{QUrl::fromLocalFile(staleSavePath).toString()})
        .toJson(QJsonDocument::Compact));
    eval(root, "FilePicker.accepted(centralFragment.exportFileRequestId, " + urls + ")");
    check(!QFile::exists(staleSavePath) && eval(root, "NotificationManager.warnings === 1").toBool(),
          "The stale file chooser accepted a same-path replacement");
    bridge->clearPreview();
    drain();
    std::cout << "Native plate redo, source publication endpoints and stale output intents passed\n";
}
void checkOrientOutputLifecycle(const QTemporaryDir& fixture, SlicingPreviewBridge* bridge,
                               DBInstanceID& throwFor, unsigned& thrown) {
    using namespace GPlatform;
    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    const auto drain = [&] {
        for (int pass = 0; pass < 3; ++pass) QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    };
    const auto bed = trans::TransDB::create<PrintBedDB>();
    const auto otherBed = trans::TransDB::create<PrintBedDB>();
    const auto definition = trans::TransDB::create<PrintBedTemplateDB>();
    bed->setTemplateDBId(definition->getDBInstanceID());
    otherBed->setTemplateDBId(definition->getDBInstanceID());
    bed->setPosition({240, 0, 15});
    const auto bedId = bed->getDBInstanceID();
    const auto otherId = otherBed->getDBInstanceID();
    const auto configs = document->getDBInstancesByType(TypeID::SLICING_CONFIG_DB);
    const auto config = configs.empty() ? SlicingConfigDB::createDefault() :
        std::dynamic_pointer_cast<SlicingConfigDB>(configs.front());
    config->setActivePrintBedDBId(otherId);

    ModelGraphRelations::registerRelations();
    const Vector3 a{0, 0, 0}, b{30, 0, 0}, c{0, 24, 0}, d{0, 0, 10};
    const std::vector<GeomTriangle> mesh{{a,c,b}, {a,b,d}, {a,d,c}, {b,c,d}};
    ModelGraphUtil::InstanceCreateInfo info;
    info.printBedId = bedId;
    auto matrix = Transform::Matrix4(Transform::Matrix4::Identity());
    matrix.block<3, 3>(0, 0) = Eigen::AngleAxisf(0.4f, Eigen::Vector3f::UnitX()).toRotationMatrix() *
        (Eigen::Vector3f{-1.5f, 0.8f, 1.2f}).asDiagonal();
    matrix.block<3, 1>(0, 3) = Eigen::Vector3f{270, 45, 25};
    info.transform.setMatrix(matrix);
    const auto graph = ModelGraphUtil::createSinglePartObject({"Orientation fixture"}, mesh, info);
    check(bool(graph) && graph.instance && graph.instance->isValid(),
        "Create the reflected, scaled model: " + QString::fromStdString(graph.error));
    const auto model = graph.instance;
    const auto id = model->getDBInstanceID();
    info.printBedId = otherId;
    const auto other = ModelGraphUtil::createInstance(graph.object->getDBInstanceID(), info);
    check(bool(other), "Share the same model geometry across print beds");
    const auto otherTransform = other->getTransform();
    drain();
    history.clear();

    const auto output = [&](const QString& name, bool temporary = true, bool sourced = true) {
        const auto path = fixture.filePath(name + ".gcode");
        write(path, "G90\nG1 X40 E2 F600\n");
        auto record = std::make_shared<SliceOutputRecord>();
        record->setArtifacts(path, temporary, {}, false);
        record->printBedId = sourced ? bedId : otherId;
        if (sourced) {
            record->sourceScope = ToolpathPreviewSourceScope::Plate;
            record->sourceModelIds = {id};
            SliceOutputRecord::SourceTransform source{id, {}};
            const auto transform = PrintBedPlacementUtil::instancePlateMatrix(*model);
            for (int row = 0; row < 4; ++row)
                for (int col = 0; col < 4; ++col)
                    source.matrix[row * 4 + col] = transform(row, col);
            record->sourceTransforms = {{source}};
        } else {
            record->sourceScope = ToolpathPreviewSourceScope::Calibration;
            record->calibrationValidity = std::make_shared<std::atomic_bool>(true);
        }
        return record;
    };
    PreparedToolpathPreview geometry;
    geometry.geometryAvailable = true;
    const auto translate = [&] { model->setPosition(model->getPosition() + Vector3{4, 0, 0}); };
    const auto orient = [&] {
        auto context = std::make_shared<ActionContext>();
        context->setActionCode("model.autoOrient");
        context->setParam("printBedId", bedId.toQString());
        ProjectControlHandler handler;
        handler.onEnter(context);
        check(!context->hasError(), context->getError());
        return context->getResult().toMap().value("changedModels").toInt();
    };

    // Throw from a listener registered before Bridge. No later Transform
    // listener can see this batch, so only the explicit action recheck can retire it.
    auto fileOutput = output("orientation-observer");
    const auto file = fileOutput->gcode.path;
    check(publishToolpathResult(fileOutput, {}, bridge->beginOutputTask()).accepted, "Publish file-only source snapshot");
    fileOutput.reset();
    drain();
    const auto before = model->getTransform();
    const auto bounds = model->modelPartBoundsAt(before.getMatrix());
    throwFor = id;
    check(orient() == 1, "Observer failure changed the outcome of orientation");
    throwFor = INVALID_DB_ID;
    check(thrown == 1 && !history.isInTransaction() && history.getNextUndoDescription() == "Auto Orient Print Plate",
          "Observer failure did not leave one installed Transform transaction");
    const auto after = model->getTransform();
    const auto afterBounds = model->modelPartBoundsAt(after.getMatrix());
    const auto center = [](float lo, float hi) { return (lo + hi) * 0.5f; };
    check(after != before && config->getActivePrintBedDBId() == otherId &&
          model->getParentPrintBedDBId() == bedId && other->getTransform() == otherTransform &&
          std::abs(afterBounds.min.z - PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).z) < 0.01f &&
          std::abs(center(bounds.min.x, bounds.max.x) - center(afterBounds.min.x, afterBounds.max.x)) < 0.01f &&
          std::abs(center(bounds.min.y, bounds.max.y) - center(afterBounds.min.y, afterBounds.max.y)) < 0.01f &&
          after.getMatrix().block<3, 3>(0, 0).determinant() < 0, "Orientation lost bounds, scale, reflection or plate identity");
    check(bridge->currentOutput() && !bridge->canExportPrintOutput("gcode") && QFile::exists(file),
          "The stale file was exposed before the GUI recheck");
    drain();
    check(!bridge->currentOutput() && !QFile::exists(file), "Directed orientation recheck did not retire the stale result");
    document->undo();
    check(model->getTransform() == before, "Undo did not restore the original Transform");
    document->redo();
    check(model->getTransform() == after, "Redo did not restore the oriented Transform");
    drain();
    const auto sliceAfter = output("orientation-no-change");
    check(publishToolpathResult(sliceAfter, {}, bridge->beginOutputTask()).accepted, "Publish a matching output");
    const auto undoId = history.getUndoTransactionSummary().id;
    const auto repeated = orient();
    if (repeated != 0)
        std::cerr << "Initial orientation matrix:\n" << after.getMatrix()
                  << "\nRepeated orientation matrix:\n" << model->getTransformMatrix()
                  << "\nDelta:\n" << model->getTransformMatrix() - after.getMatrix() << '\n';
    check(repeated == 0 && history.getUndoTransactionSummary().id == undoId, "Orientation must be a no-op on its own result");
    drain();
    check(bridge->currentOutput() == sliceAfter, "No-op orientation invalidated output");

    // Processing a queued check during the gesture cannot retire a rollback-restored result.
    {
        TransactionGuard tool("Rollback transform");
        ImmediateNotifyGuard immediate;
        translate();
        bridge->queueDocumentRecheck({id});
        drain();
        check(history.isInTransaction() && bridge->currentOutput() == sliceAfter &&
              !bridge->printOutputReady(), "An open tool transaction retired or exposed the source");
        tool.rollback();
    }
    bridge->notifyDocumentEditFinished();
    drain();
    check(bridge->currentOutput() == sliceAfter && bridge->printOutputReady(), "Rollback lost its matching output");

    // Clear and exit detach UI and settle a prepared task before stop callbacks,
    // while the captured DB graph stays registered until the tool is finished.
    SlicingHandler handler;
    for (bool exit : {false, true}) {
        const auto installed = publishToolpathResult(output(exit ? "exit-old" : "clear-old"), geometry, bridge->beginOutputTask());
        check(installed.accepted && installed.preview, "Install an old registered Preview");
        const auto previewId = installed.preview->getDBInstanceID();
        const auto material = installed.preview->getMaterial();
        check(bool(material), "Capture the Preview's owned material");
        const auto materialId = material->getDBInstanceID();
        auto pending = output(exit ? "exit-pending" : "clear-pending");
        const auto pendingPath = pending->gcode.path;
        QStringList terminal;
        auto context = std::make_shared<ActionContext>([&](const QString& event) {
            terminal << event;
            check(!bridge->currentOutput() && !bridge->currentToolpathPreview(),
                  "Candidate completion notified before detaching old Preview");
        });
        TransactionGuard tool("Tool remains open across clear");
        ToolpathHandlerTestAccess::backendFinished(handler, exit ? "exit-task" : "clear-task", std::move(pending), context);
        check(ToolpathHandlerTestAccess::waiting(handler), "Finished backend did not enter publication wait");
        bool sawStop = false;
        const auto stop = QObject::connect(bridge, &SlicingPreviewBridge::playbackStopRequested, bridge, [&] {
            sawStop = true;
            check(!bridge->currentOutput() && terminal == QStringList{"cancelled"} && history.isInTransaction(),
                  "Stop observed an old result, stale task, or closed tool transaction");
        });
        ToolpathHandlerTestAccess::action(handler, exit ? "slicing.exit" : "slicing.clearAllSliceData");
        QObject::disconnect(stop);
        check(sawStop && !QFile::exists(pendingPath) && !TaskStateNotifier::instance()->isBusy() &&
              terminal == QStringList{"cancelled"} && !bridge->currentOutput(),
              "Prepared slice did not settle instantly with clear or exit");
        check(document->getDBInstance(previewId) == installed.preview &&
              document->getDBInstance(materialId) == material && installed.preview->getVisible() &&
              !installed.preview->getPrintGCodePath().empty(), "Clear wrote into the still-open document transaction");
        bridge->clearPreview();
        if (exit) tool.rollback();
        else tool.commit(); // Empty commit, the spanning tool still emits its terminal wakeup.
        bridge->notifyDocumentEditFinished();
        drain();
        check(!document->getDBInstance(previewId) && !document->getDBInstance(materialId) &&
              installed.preview->isRetired() && !installed.preview->getVisible() &&
              installed.preview->getPreviewArtifactPath().empty() && installed.preview->getPrintGCodePath().empty() &&
              installed.preview->getPrintGCode3mfPath().empty() && terminal == QStringList{"cancelled"},
              "Deferred clear did not retire the captured Preview and material");
    }

    for (bool epoch : {false, true}) {
        auto pending = output(epoch ? "epoch-pending" : "cancel-pending");
        const auto path = pending->gcode.path;
        QStringList terminal;
        auto context = std::make_shared<ActionContext>([&](const QString& event) { terminal << event; });
        TransactionGuard tool("Wait while cancelling ready backend");
        ToolpathHandlerTestAccess::backendFinished(handler, "cancel-wait", std::move(pending), context);
        check(ToolpathHandlerTestAccess::waiting(handler), "Second task did not wait for the tool");
        if (epoch) bridge->beginOutputTask();
        else ToolpathHandlerTestAccess::cancel(handler);
        drain();
        check(history.isInTransaction() && terminal == QStringList{"cancelled"} && !QFile::exists(path) &&
              !TaskStateNotifier::instance()->isBusy(), "Cancellation or epoch invalidation waited on the document");
        tool.rollback();
        bridge->notifyDocumentEditFinished();
        drain();
        check(!bridge->currentOutput() && terminal.size() == 1, "A stale wait callback published or completed twice");
    }

    const auto installLegacy = [&](const QString& gcode, const QString& package, bool modelScope = false) {
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        check(document->attachOwnedChild(otherId, preview->getDBInstanceID(), ToolpathPreviewRelations::PrintBedPreviewsRelation),
              "Attach compatible fixture Preview");
        preview->setSourceScope(modelScope ? ToolpathPreviewSourceScope::SingleModel : ToolpathPreviewSourceScope::ImportedGCode);
        if (modelScope) preview->setSourceModelDBId(other->getDBInstanceID());
        preview->setPreviewArtifactPath("compatibility-artifact");
        preview->setPrintGCodePath(gcode.toStdString());
        preview->setPrintGCode3mfPath(package.toStdString());
        bridge->addToolpathPreview(7, "Compatibility fixture", preview);
        return preview;
    };
    for (bool legacy : {false, true}) {
        auto source = output(legacy ? "replace-legacy" : "replace-formal");
        const auto sourcePath = source->gcode.path;
        auto original = publishToolpathResult(std::move(source), geometry, bridge->beginOutputTask());
        check(original.accepted && bool(original.preview), "Install matrix-bound Preview A");
        const auto oldPreviewId = original.preview->getDBInstanceID();
        const std::weak_ptr<ToolpathPreviewDB> weakPreview = original.preview;
        const std::weak_ptr<MaterialDB> weakMaterial = original.preview->getMaterial();
        {
            TransactionGuard motion("Commit source transform before replacing Preview");
            translate();
            motion.commit();
        }
        std::shared_ptr<ToolpathPreviewDB> next;
        const auto replacementPath = fixture.filePath(legacy ? "legacy-independent.gcode" : "formal-independent.gcode");
        write(replacementPath, "G90\nG1 X41 E3 F600\n");
        if (legacy) next = installLegacy(replacementPath, {}, true);
        else {
            auto replacement = output("formal-geometry", false, false);
            next = publishToolpathResult(replacement, geometry, bridge->beginOutputTask()).preview;
        }
        check(next && bridge->currentToolpathPreview() == next && !document->getDBInstance(oldPreviewId) &&
              !QFile::exists(sourcePath), "Replacement kept stale Preview A or its file");
        drain();
        check(bridge->currentToolpathPreview() == next, "A queued source check touched B");
        check(history.getNextUndoDescription() == (legacy ? "Replace legacy toolpath preview" : "Publish toolpath preview"),
              "B did not leave the expected publication history");
        document->undo();
        check(!document->getDBInstance(oldPreviewId), "Undo publication B revived A");
        check(history.getNextUndoDescription() == "Commit source transform before replacing Preview", "Missing source transform history");
        document->undo();
        check(history.getNextUndoDescription() == "Publish toolpath preview", "Missing original A publication history");
        document->undo();
        document->redo();
        const bool restoredSame = document->getDBInstance(oldPreviewId) == original.preview;
        if (!restoredSame || original.preview->getVisible() || !original.preview->getPrintGCodePath().empty())
            std::cerr << "Replay legacy=" << legacy << " same=" << restoredSame
                      << " visible=" << original.preview->getVisible() << " print=" << original.preview->getPrintGCodePath() << '\n';
        check(document->getDBInstance(oldPreviewId) == original.preview && !original.preview->getVisible() &&
              original.preview->getPreviewArtifactPath().empty() && original.preview->getPrintGCodePath().empty() &&
              original.preview->getPrintGCode3mfPath().empty(), "Replay did not restore the same hidden, empty Preview");
        drain();
        check(!document->getDBInstance(oldPreviewId), "Replay queue left a retired Preview registered");
        bridge->addToolpathPreview(7, "Retired fixture", original.preview);
        check(bridge->currentToolpathPreview() != original.preview, "Legacy replacement adopted a retired Preview");
        if (bridge->currentToolpathPreview() != next) {
            // Undo removed B, so publish a new result via the same production API.
            next = publishToolpathResult(output(legacy ? "legacy-successor" : "formal-successor", false, false),
                geometry, bridge->beginOutputTask()).preview;
        }
        const auto nextMaterial = next->getMaterial();
        original.preview.reset();
        history.clear();
        drain();
        check(weakPreview.expired() && weakMaterial.expired() && document->getDBInstance(next->getDBInstanceID()) == next &&
              nextMaterial && document->getDBInstance(nextMaterial->getDBInstanceID()) == nextMaterial,
              "Final old Preview/material release affected the distinct successor");
    }

    auto source = output("lease-reentry");
    const auto gcode = source->gcode.path;
    const QString gcodeAlias = fixture.path() + "/./lease-reentry.gcode";
    const QString package = fixture.filePath("retiring.gcode.3mf");
    const QString packageAlias = fixture.path() + "/./retiring.gcode.3mf";
    const QString miss = fixture.filePath("unrelated.gcode");
    write(package, "fixture package");
    source->setArtifacts(gcode, true, package, true);
    const std::weak_ptr<TemporaryPrintOutput> sourceGcode = source->gcode.lease;
    const std::weak_ptr<TemporaryPrintOutput> sourcePackage = source->package.lease;
    check(publishToolpathResult(source, geometry, bridge->beginOutputTask()).accepted, "Publish the lease-bearing Preview A");
    source.reset();
    {
        TransactionGuard motion("Invalidate the lease-bearing A");
        translate();
        motion.commit();
    }
    std::shared_ptr<ToolpathPreviewDB> cPreview;
    unsigned callbacks = 0;
    const auto duringStop = QObject::connect(bridge, &SlicingPreviewBridge::playbackStopRequested, bridge, [&] {
        if (callbacks++ != 0) return;
        check(!bridge->currentOutput() && !bridge->canExportPrintOutput("gcode") && !bridge->findOutputLease(miss),
              "Retirement scope leaked old export eligibility or a non-matching path");
        cPreview = installLegacy(gcodeAlias, packageAlias);
    });
    auto bOutput = output("lease-replacement-b", true, false);
    const auto bPath = bOutput->gcode.path;
    const auto bResult = publishToolpathResult(std::move(bOutput), geometry, bridge->beginOutputTask());
    QObject::disconnect(duringStop);
    check(!bResult.accepted && !QFile::exists(bPath) && cPreview && bridge->currentToolpathPreview() == cPreview &&
          bridge->currentOutput()->gcode.lease == sourceGcode.lock() && bridge->currentOutput()->package.lease == sourcePackage.lock(),
          "Reentrant C did not keep A's canonical leases or prevent B");
    auto pinned = bridge->currentOutput();
    bridge->clearPreview();
    drain();
    check(!bridge->findOutputLease(gcodeAlias) && !bridge->findOutputLease(packageAlias) &&
          QFile::exists(gcode) && QFile::exists(package), "Old notification scope outlived cleanup or released held files");
    pinned.reset();
    check(!QFile::exists(gcode) && !QFile::exists(package), "Files outlived their final lease holder");
    // Notifications emitted late in clear may also accept C synchronously.
    for (const auto signal : {&SlicingPreviewBridge::previewPanelVisibleChanged, &SlicingPreviewBridge::isLoadingChanged,
                              &SlicingPreviewBridge::currentToolpathPreviewChanged}) {
        auto old = output("clear-reentry");
        const auto path = old->gcode.path;
        const std::weak_ptr<TemporaryPrintOutput> lease = old->gcode.lease;
        check(publishToolpathResult(std::move(old), geometry, bridge->beginOutputTask()).accepted,
              "Install the source for a reentrant clear");
        bridge->beginPreviewLoad("old-loading-artifact");
        std::shared_ptr<ToolpathPreviewDB> successor;
        bool callback = false;
        const auto connectResult = QObject::connect(bridge, signal, bridge, [&] {
            if (callback) return;
            callback = true;
            check(!bridge->currentOutput() && !bridge->previewPanelVisible() && !bridge->isLoading(),
                  "Clear signalled before detaching its panel or loading state");
            successor = installLegacy(path, {});
        });
        bridge->clearPreview();
        QObject::disconnect(connectResult);
        check(callback && bridge->currentToolpathPreview() == successor && bridge->previewPanelVisible() &&
              bridge->previewArtifactPath() == "compatibility-artifact" &&
              bridge->currentOutput()->gcode.lease == lease.lock(), "Clear overwrote fields installed by a later result");
        bridge->clearPreview();
        drain();
        check(!QFile::exists(path), "Reentrant clear retained a dead file lease");
    }

    auto old = output("import-reentry");
    const auto importPath = old->gcode.path;
    write(importPath, "G90\nM83\nG1 Z0.2 F3000\n;TYPE:Sparse infill\nG1 X10 E1 F600\nG1 X20 E1\n");
    const auto alias = fixture.path() + "/./import-reentry.gcode";
    const std::weak_ptr<TemporaryPrintOutput> importLease = old->gcode.lease;
    check(publishToolpathResult(std::move(old), geometry, bridge->beginOutputTask()).accepted, "Install import source A");
    {
        TransactionGuard motion("Invalidate A before G-code import reentry");
        translate();
        motion.commit();
    }
    GCodeImportHandler importer;
    QObject::connect(&importer, &IActionHandlerBase::requestResume, &importer, [&] { importer.onResume(); });
    QSignalSpy imported(&importer, &GCodeImportHandler::importCompleted);
    auto importAction = std::make_shared<ActionContext>();
    importAction->setActionCode("load_gcode_file");
    importAction->setParams({{"filePath", alias}, {"confirm", true}});
    bool importStarted = false;
    const auto importDuringStop = QObject::connect(bridge, &SlicingPreviewBridge::playbackStopRequested, bridge, [&] {
        if (importStarted) return;
        importStarted = true;
        importer.onEnter(importAction);
        importer.onSuspend();
    });
    const auto rejectedForImport = publishToolpathResult(output("import-replacement-b", true, false), geometry, bridge->beginOutputTask());
    QObject::disconnect(importDuringStop);
    check(importStarted && !rejectedForImport.accepted && !importAction->hasError() && QFile::exists(importPath),
          "The real G-code handler failed to keep the reentrant input alive");
    for (int attempt = 0; attempt < 200 && imported.isEmpty(); ++attempt) QTest::qWait(10);
    check(imported.count() == 1 && imported.first().at(1).toBool() && bridge->currentOutput() &&
          bridge->currentOutput()->gcode.lease == importLease.lock() && QFile::exists(importPath),
          "G-code reentry did not install file C with the source lease");
    importer.onExit();
    bridge->clearPreview();
    drain();
    check(!QFile::exists(importPath), "Imported input survived its last lease");
    const auto installed = publishToolpathResult(output("material-deletion-reentry"), geometry, bridge->beginOutputTask());
    check(installed.accepted && installed.preview && installed.preview->getMaterial(), "Install reentrant material fixture");
    const auto retiredId = installed.preview->getDBInstanceID();
    const auto materialId = installed.preview->getMaterial()->getDBInstanceID();
    std::unique_ptr<TransactionGuard> reentrantTool;
    const auto observation = document->addChangeListener([&](const auto& change) {
        if (change.changeType == ChangeType::OBJECT_DELETED && change.id == materialId)
            reentrantTool = std::make_unique<TransactionGuard>("Tool opens during material deletion");
    });
    bridge->clearPreview();
    document->removeChangeListener(observation);
    check(reentrantTool && history.isInTransaction() && !bridge->currentOutput() &&
          document->getDBInstance(retiredId) == installed.preview && !document->getDBInstance(materialId),
          "Remaining Preview cleanup ran inside a reentrant document transaction");
    reentrantTool->rollback();
    bridge->notifyDocumentEditFinished();
    drain();
    check(!document->getDBInstance(retiredId), "Reentrant tool completion did not resume Preview unregister");

    // Reject stale or malformed input at both production publication boundaries.
    const auto unrelated = output("unrelated-output", false, false);
    check(publishToolpathResult(unrelated, {}, bridge->beginOutputTask()).accepted, "Install unrelated file output");
    auto stale = output("late-candidate");
    const auto latePath = stale->gcode.path;
    const auto staleEpoch = bridge->beginOutputTask();
    {
        TransactionGuard tool("Model edit concurrent with a finished backend");
        translate();
        check(!publishToolpathResult(stale, {}, staleEpoch).accepted && history.isInTransaction(),
              "Direct publication committed an already open model edit");
        tool.commit();
    }
    const auto lateResult = publishToolpathResult(std::move(stale), {}, staleEpoch);
    check(!lateResult.accepted && bridge->acceptsPublication(staleEpoch) && bridge->currentOutput() == unrelated && !QFile::exists(latePath),
          "A late source matrix was accepted or invalidated an unrelated result");
    auto invalid = output("invalid-source-matrix");
    (*invalid->sourceTransforms)[0].matrix[0] = std::numeric_limits<double>::infinity();
    check(!publishToolpathResult(std::move(invalid), {}, staleEpoch).accepted &&
          bridge->currentOutput() == unrelated, "A non-finite source snapshot passed prepare");
    auto changedBeforeCommit = output("final-source-check");
    const auto previousTransform = model->getTransform();
    const auto finalResult = publishToolpathResult(std::move(changedBeforeCommit), geometry, staleEpoch, [&](auto stage) {
        if (stage == PreviewPublicationStage::Commit) translate();
    });
    check(!finalResult.accepted && model->getTransform() == previousTransform && bridge->currentOutput() == unrelated,
          "Final source matrix check did not roll back the candidate publication");
    bridge->clearPreview();
    drain();

    // A shared multipart mesh keeps its local transform, role and instance ownership.
    const auto primary = graph.parts.front();
    const auto read = primary->geometry()->read();
    auto copy = vtkSmartPointer<vtkPolyData>::New();
    copy->DeepCopy(&const_cast<vtkPolyData&>(read.polyData()));
    ModelGraphUtil::PartCreateInfo additionalPart;
    additionalPart.name = "Second printable part";
    additionalPart.geometry = copy;
    additionalPart.orderIndex = 1;
    additionalPart.localTransform.setPosition({7, 4, 0});
    const auto additional = ModelGraphUtil::addPart(graph.object->getDBInstanceID(), additionalPart);
    check(bool(additional), "Could not add a second printable part");
    additionalPart.name = "Support modifier";
    additionalPart.role = ModelPartRole::ParameterModifier;
    additionalPart.orderIndex = 2;
    additionalPart.localTransform.setPosition({0, 0, -50});
    const auto modifier = ModelGraphUtil::addPart(graph.object->getDBInstanceID(), additionalPart);
    check(bool(modifier), "Could not add a nonprinting part");
    info.printBedId = bedId;
    const auto second = ModelGraphUtil::createInstance(graph.object->getDBInstanceID(), info);
    check(bool(second), "Could not add a second instance to the target plate");
    model->setTransform(info.transform);
    history.clear();
    check(orient() == 2, "One orientation action did not update both instances");
    const auto committedTransform = model->getTransform();
    const auto supportZ = PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).z;
    check(committedTransform == second->getTransform() &&
          std::abs(model->modelPartBoundsAt(committedTransform.getMatrix()).min.z - supportZ) < 0.01f &&
          additional->getLocalTransform().getPosition().z == 0 &&
          modifier->getLocalTransform().getPosition().z == -50, "Multipart orientation changed local input or missed the bed");
    document->undo();
    check(model->getTransform() == info.transform && second->getTransform() == info.transform &&
          other->getTransform() == otherTransform && !history.canUndo(), "One Undo did not restore the entire plate");
    document->redo();
    check(model->getTransform() == committedTransform && second->getTransform() == committedTransform,
          "One Redo did not restore both committed placements");
    drain();

    const auto emptyBed = trans::TransDB::create<PrintBedDB>();
    emptyBed->setTemplateDBId(definition->getDBInstanceID());
    const auto tryOrient = [&](DBInstanceID target) {
        ProjectControlHandler handler;
        auto context = std::make_shared<ActionContext>();
        context->setActionCode("model.autoOrient");
        context->setParam("printBedId", target.toQString());
        handler.onEnter(context);
        return context->hasError();
    };
    const auto beforeEmpty = history.getUndoTransactionSummary().id;
    check(tryOrient(emptyBed->getDBInstanceID()) && history.getUndoTransactionSummary().id == beforeEmpty,
          "An empty plate was accepted or changed history");
    const auto flat = ModelGraphUtil::createSinglePartObject({"Flat fixture"}, std::vector<GeomTriangle>{{a,c,b}},
        info);
    check(bool(flat) && bool(flat.instance), "Could not create a valid planar mesh fixture");
    model->setTransform(info.transform);
    const auto beforeFlat = history.getUndoTransactionSummary().id;
    check(tryOrient(bedId) && model->getTransform() == info.transform && second->getTransform() == committedTransform &&
          history.getUndoTransactionSummary().id == beforeFlat, "A degenerate hull partially changed the target plate");
    drain();

    std::cout << "Orientation, source snapshots, deferred settlement, retirement replay and path leases passed\n";
}

}

int main(int argc, char** argv) {
    QQuickStyle::setStyle("SmoothUI");
    QGuiApplication app(argc, argv);
    try {
        QTemporaryDir fixture;
        if (app.arguments().contains("--preview-plates-only")) {
            checkPreviewPlates(fixture);
            return 0;
        }
        const bool highSupportFixture = app.arguments().contains("--support-plate-replay-high");
        if (highSupportFixture || app.arguments().contains("--support-plate-replay-only")) {
            if (qEnvironmentVariableIsSet("GPLATFORM_MANUAL_SUPPORT_PICK_TIMING"))
                Log::setup(argv, "PrintPlateMoveFrontSupportCheck", static_cast<int>(LogLevel::Info));
            checkManualSupportPlateReplay(highSupportFixture);
            return 0;
        }
        if (app.arguments().contains("--plate-move-front-only")) {
            checkMovePrintPlate(fixture);
            return 0;
        }
        if (app.arguments().contains("--plate-delete-compact-only")) {
            NotificationManager::initialize(app);
            checkCompactPrintPlate(fixture);
            return 0;
        }
        const bool rename = app.arguments().contains("--plate-rename-only");
        if (rename || app.arguments().contains("--plate-lock-only")) {
            checkPlateEdit(fixture, rename);
            return 0;
        }
        DBInstanceID throwFor;
        unsigned thrown = 0;
        auto* document = DocumentManager::instance();
        const auto listener = document->addChangeListener([&](const auto& change) {
            if (throwFor.isValid() && change.id == throwFor && change.propertyName == "Transform") {
                ++thrown;
                throw std::runtime_error("Stop Transform batch before later listeners");
            }
        });
        const auto removeListener = qScopeGuard([&] { document->removeChangeListener(listener); });
        if (app.arguments().contains("--orientation-only")) {
            GPlatform::DBRelations::PrintBedRelations::registerRelations();
            ToolpathPreviewRelations::registerRelations();
            checkOrientOutputLifecycle(fixture, SlicingPreviewBridge::instance(), throwFor, thrown);
            return 0;
        }
        const auto module = fixture.path() + "/GPlatform";
        QDir().mkpath(module);
        QString qmldir = "module GPlatform\n";
        for (const auto* name : {"GlobalPrintCommandBar", "MachineSelectionBar", "PrinterStatusBar",
                                "PreviewInspectionHint", "PanelSurface", "AppSurface", "AppPopup",
                                "PrintPopoverHeader"}) {
            const auto file = QString::fromLatin1(name) + ".qml";
            check(QFile::copy(QStringLiteral(PRINTER_QML_ROOT) + "/components/" + file,
                             module + '/' + file), "Copy " + file);
            qmldir += QString::fromLatin1(name) + " 1.0 " + file + '\n';
        }
        check(QFile::copy(QStringLiteral(PRINTER_QML_ROOT) + "/global/PrintWorkspaceStyle.qml",
                         module + "/PrintWorkspaceStyle.qml"), "Copy style");
        qmldir += "singleton PrintWorkspaceStyle 1.0 PrintWorkspaceStyle.qml\n";
        // The settings editor is outside the toolbar's layout and remains closed.
        write(module + "/SlicingSettingsContent.qml", R"(
import QtQuick
Item { property bool embedded: false; property int workspaceIndex: 0
 property bool materialsOnly: false; property bool scopedWorkspace: false
 property int focusedFilamentSlot: -1; property string searchText: ""
 signal closeRequested(); function focusSetting(key) {} }
)");
        qmldir += "SlicingSettingsContent 1.0 SlicingSettingsContent.qml\n";
        auto singleton = [&](const QString& name, const QString& body) {
            write(module + '/' + name + ".qml", "pragma Singleton\nimport QtQuick\nQtObject {\n" + body + "\n}");
            qmldir += "singleton " + name + " 1.0 " + name + ".qml\n";
        };
        singleton("PrinterService", R"(
 enum State { JobIdle, Printing, Paused, Pausing, Resuming, Stopping, Completed, JobError,
              TransferIdle, TransferUploading, TransferStarting, TransferUploaded, TransferUnknown,
              TransferFailed, Connecting, ConnectionError, TransferCancelled, Cancelled }
 property int jobState: 0
 property int transferState: 8
 property int connectionState: 0
 property bool connected: true
 property bool printing: jobState >= 1 && jobState <= 5
 property bool jobNoticeIsSubmission: true
 property bool jobNoticeDismissed: false
 property bool canCancelSubmission: transferState === 9
 property bool canRefreshStatus: true
 property int submissionCancellations: 0
 property int statusQueries: 0
 function cancelSubmission() { submissionCancellations++ }
 function refreshPrinterStatus() { statusQueries++ }
 property bool commandOutcomeUnknown: false
 property bool transferBusy: false
 property bool jobControllable: true
 property bool agentAvailable: true
 property bool selectedDeviceOnline: true
 property bool deviceAccessRequired: false
 property bool supportsUpload: true
 property bool supportsStart: true
 property bool supportsVendorOptions: false
 property bool supportsCancel: true
 property bool supportsPauseResume: true
 property string selectedDeviceId: "device-A"
 property string selectedDeviceName: "Printer A"
 property string selectedDeviceIp: "192.0.2.1"
 property string agentError: ""
 property string connectionError: ""
 property string jobError: ""
 property string jobFileName: "sample.gcode"
 property string submissionDisplayName: jobFileName
 property string remainingTime: "10 min"
 property real nozzleTemperature: 200
 property real targetNozzleTemperature: 210
 property real bedTemperature: 50
 property real targetBedTemperature: 60
 property real transferProgress: 0.4
 property real printProgress: 40
 property var supportedPrintFormats: ["gcode"]
)");
        singleton("SliceSettingsBridge", R"(
 property bool hasPendingReslice: false
 property int schemaRevision: 0
 property string configurationError: ""
 property var selectedMachine: ({printerModel: "Flashforge AD5X", nozzleDiameter: "0.4"})
 property var filamentSlots: [{materialType: "PLA", color: "#e04b48"}]
 property var compatibleProcessPresets: []
 property var compatibleFilamentPresets: []
 property string selectedFilamentPresetName: "PLA"
 property string selectedProcessPresetName: "0.20 mm Standard"
 property string selectedMachineModelId: ""
 property string selectedMachineVariantId: ""
 property string selectedProcessPresetId: ""
 signal machineSelectionChanged()
 signal presetSelectionChanged()
 signal settingChanged(string key, var value)
 function machineModels() { return [] }
 function buildPlateOptions() { return [] }
 function getSetting(key) { return "Textured PEI Plate" }
)");
        qmlRegisterSingletonInstance("GPlatform", 1, 0, "SlicingPreviewBridge", SlicingPreviewBridge::instance());
        const auto inputPath = fixture.filePath("sample.gcode");
        write(inputPath, "G90\nG1 X1\nG1 X2\n");
        auto preview = trans::TransDB::create<GPlatform::ToolpathPreviewDB>();
        GPlatform::ToolpathPreviewData data; data.printGCodePath = inputPath.toStdString();
        preview->setPreviewData(std::move(data));
        auto* bridge = SlicingPreviewBridge::instance();
        bridge->addToolpathPreview(17, "sample", preview);
        singleton("FilePicker", R"(
 property int nextId: 1
 property var lastRequest: ({})
 signal accepted(int requestId, var urls)
 signal rejected(int requestId)
 function saveFile(options) { lastRequest = options; return nextId++ }
)");
        singleton("TaskStateNotifier", R"(
 property bool isBusy: false
 property real currentProgress: 0.35
 property int taskCount: 1
 property string currentDescription: "Slicing model"
)");
        singleton("NotificationManager", R"(
 property int warnings: 0
 function showWarning(title, message) { warnings++ }
)");
        write(module + "/qmldir", qmldir);
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(PRINTER_TEST_IMPORTS));
        engine.addImportPath(fixture.path());
        QStringList warnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError>& errors) {
            for (const auto& error : errors) warnings.append(error.toString());
        });
        QQmlComponent component(&engine);
        const auto central = source("workspaces/slicing/centralPart.qml");
        const auto functions = central.mid(central.indexOf("    function toLocalFilePath("),
            central.indexOf("    function buildManualSupportSettingsParams(") - central.indexOf("    function toLocalFilePath("));
        const auto acceptedCallback = block(central, "    Connections {\n        target: FilePicker");
        const auto exportInvalidation = block(central, "    Connections {\n        target: SlicingPreviewBridge\n");
        const auto exportHandler = block(source("pages/3DPrintPage.qml"), "        onExportRequested: function(formatId)");
        const auto page = source("pages/3DPrintPage.qml");
        const auto cancelStart = page.indexOf("        onCancelSubmissionRequested:");
        const auto cancelEnd = page.indexOf("        onStopPrintRequested:", cancelStart);
        check(cancelStart >= 0 && cancelEnd > cancelStart, "Missing production cancellation wiring");
        const auto cancellationHandlers = page.mid(cancelStart, cancelEnd - cancelStart);
        const auto printDialog = block(page, "    ContentDialog {\n        id: sendConfirmation");
        const auto printInvalidation = block(page, "    Connections {\n        target: SlicingPreviewBridge\n");
        QString printFunctions;
        for (const auto* marker : {"function availablePrintFormat(", "function outputPath(",
                                  "function openPrintConfirmation(", "function confirmPrintSend("})
            printFunctions += block(page, marker) + '\n';
        component.setData(QString::fromUtf8(R"(
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import SmoothUI
import SmoothUI.Controls
import GPlatform
ApplicationWindow {
 id: root
 width: 1600; height: 160; visible: true
 Item {
  id: centralFragment
  anchors.fill: parent
  property int exportFileRequestId: 0
  property string exportFormatId: ""
  property string exportSourcePath: ""
  __FUNCTIONS__
  __ACCEPTED__
  __EXPORT_INVALIDATION__
 }
 property bool pendingPrintAfterConnect: false
 property var printerControlPopup: null
 property int printerControlOpens: 0
 function openPrinterControl() { printerControlOpens++ }
 __PRINT_FUNCTIONS__
 __PRINT_DIALOG__
 __PRINT_INVALIDATION__
 QtObject { id: previewPage; property var workspaceContent: centralFragment }
 function ensureWorkspacePage(name) { return previewPage }
 GlobalPrintCommandBar {
  id: bar; objectName: "bar"
  anchors.centerIn: parent
  __EXPORT_HANDLER__
  __CANCEL_HANDLERS__
  popupHost: root.contentItem
  width: Math.min(parent.width - PrintWorkspaceStyle.space16 * 2, implicitWidth)
 }
}
)").replace("__FUNCTIONS__", functions).replace("__ACCEPTED__", acceptedCallback)
            .replace("__EXPORT_INVALIDATION__", exportInvalidation).replace("__PRINT_FUNCTIONS__", printFunctions)
            .replace("__PRINT_DIALOG__", printDialog).replace("__PRINT_INVALIDATION__", printInvalidation)
            .replace("__EXPORT_HANDLER__", exportHandler).replace("__CANCEL_HANDLERS__", cancellationHandlers).toUtf8(), QUrl::fromLocalFile(fixture.path() + "/Check.qml"));
        std::unique_ptr<QObject> root(component.create());
        check(root != nullptr, component.errorString());
        auto* bar = root->findChild<QQuickItem*>("bar");
        check(bar != nullptr, "Missing bar");
        check(eval(root.get(), "Theme.controlHorizontalPadding === 12 && Theme.controlHeight === 36").toBool(),
              "Unexpected shared theme dimensions");
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferUploading");
        QTest::qWait(100);
        auto* cancelUpload = root->findChild<QObject*>("printerCancelSubmissionButton");
        check(cancelUpload && cancelUpload->property("visible").toBool(), "Uploading lacks the real Cancel button");
        check(QMetaObject::invokeMethod(cancelUpload, "clicked"), "Cannot click real upload Cancel");
        check(eval(root.get(), "PrinterService.submissionCancellations === 1").toBool(), "Bar/Page wiring did not cancel the submission");
        eval(root.get(), "PrinterService.canCancelSubmission = false");
        check(!cancelUpload->property("visible").toBool(), "Unsupported upload cancellation remained visible");
        check(QMetaObject::invokeMethod(bar, "checkStatusRequested"), "Missing real status-refresh signal");
        check(eval(root.get(), "PrinterService.statusQueries === 1").toBool(), "Bar/Page wiring did not refresh status");
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferIdle");
        // Terminal caption and title use the same physical/submission context.
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferUploaded;"
             "PrinterService.jobFileName = 'Physical B.gcode'; PrinterService.submissionDisplayName = 'Upload A.gcode';"
             "PrinterService.jobNoticeIsSubmission = false; PrinterService.jobState = PrinterService.Cancelled");
        QTest::qWait(100);
        auto* terminalTitle = root->findChild<QObject*>("printerJobTerminalTitle");
        check(terminalTitle && terminalTitle->property("text").toString() == "Print cancelled"
                  && bar->property("currentJobName").toString() == "Physical B.gcode",
              "Physical B cancellation inherited upload A's title or caption");
        eval(root.get(), "PrinterService.jobState = PrinterService.JobIdle; PrinterService.jobFileName = ''");
        check(!bar->property("terminalJobVisible").toBool(), "Stale uploaded A reopened a terminal card after B became idle");
        eval(root.get(), "PrinterService.jobState = PrinterService.Cancelled; PrinterService.transferState = PrinterService.TransferFailed;"
             "PrinterService.jobNoticeIsSubmission = true");
        QTest::qWait(100);
        terminalTitle = root->findChild<QObject*>("printerJobTerminalTitle");
        check(terminalTitle && terminalTitle->property("text").toString() == "Transfer failed"
                  && bar->property("currentJobName").toString() == "Upload A.gcode",
              "Old physical cancellation replaced a new submission failure");
        eval(root.get(), "PrinterService.transferState = PrinterService.TransferIdle;"
             "PrinterService.jobState = PrinterService.JobIdle; PrinterService.jobFileName = 'sample.gcode';"
             "PrinterService.submissionDisplayName = 'sample.gcode'");
        eval(root.get(), "PrinterService.canCancelSubmission = Qt.binding(function() { return PrinterService.transferState === PrinterService.TransferUploading; })");
        int cases = 0;
        const auto exerciseLayout = [&](int width, int state, bool disconnected, bool chinese) {
            root->setProperty("width", width);
            eval(root.get(), "bar.workspaceName = 'normal'; bar.objectCount = 0; bar.activePlatePrintableCount = 0;"
                 "PrinterService.jobState = PrinterService.JobIdle;"
                 "PrinterService.transferState = PrinterService.TransferIdle;"
                 "TaskStateNotifier.isBusy = false;");
            if (state == 1) eval(root.get(), "bar.objectCount = 3; bar.activePlatePrintableCount = 3");
            if (state == 2) eval(root.get(), "bar.workspaceName = 'slicing'");
            if (state == 3) eval(root.get(), "PrinterService.jobState = PrinterService.Printing");
            if (state == 4) eval(root.get(), "PrinterService.jobState = PrinterService.Pausing");
            if (state == 5) eval(root.get(), "PrinterService.transferState = PrinterService.TransferUploading");
            if (state == 6) eval(root.get(), "PrinterService.jobState = PrinterService.JobError");
            if (state == 7) eval(root.get(), "TaskStateNotifier.isBusy = true");
            eval(root.get(), disconnected
                 ? "PrinterService.connected = false; PrinterService.connectionState = PrinterService.ConnectionError"
                 : "PrinterService.connected = true; PrinterService.connectionState = 0");
            // SmoothUI animates control geometry when a branch changes.
            QTest::qWait(160);
            if (state == 5) {
                auto* currentCancel = root->findChild<QObject*>("printerCancelSubmissionButton");
                check(currentCancel && currentCancel->property("visible").toBool(), "Uploading layout omitted the new Cancel action");
            }
            int actions = 0;
            verifyItems(bar, bar, actions);
            if (state <= 2) {
                check(actions == (state == 2 ? 3 : 1), "Unexpected visible command-bar actions");
                const auto* parameters = root->findChild<QQuickItem*>("print.configuration.open");
                check(parameters == nullptr, "The redundant global-process command must not be created");
            }
            auto* normalPrimary = root->findChild<QQuickItem*>("printNormalPrimaryButton");
            auto* sendPrimary = root->findChild<QQuickItem*>("printerSendButton");
            if (state <= 2) {
                auto* primary = state == 2 ? sendPrimary : normalPrimary;
                check(primary && primary->isVisible(), "Missing primary workflow action");
                const auto expected = chinese
                    ? (state == 0 ? QStringLiteral("添加模型")
                       : state == 1 ? QStringLiteral("切片当前盘")
                       : disconnected ? QStringLiteral("连接后发送") : QStringLiteral("发送到打印机"))
                    : (state == 0 ? QStringLiteral("Add Model")
                       : state == 1 ? QStringLiteral("Slice Current Plate")
                       : disconnected ? QStringLiteral("Connect to Send") : QStringLiteral("Send to Printer"));
                check(primary->property("text").toString() == expected,
                      "Primary workflow text hidden or changed at width " + QString::number(width));
                check(std::abs(primary->height() - 40) <= 1
                          && primary->property("font").value<QFont>().pixelSize() == 14,
                      "Primary workflow action does not use 40 px / body typography");
            } else {
                check((!normalPrimary || !normalPrimary->isVisible())
                          && (!sendPrimary || !sendPrimary->isVisible()),
                      "Stale primary action overlays the active workflow state");
            }
            check(std::abs(bar->width() - std::min(width - 32.0, bar->implicitWidth())) <= 1,
                  "Bar does not wrap content");
            ++cases;
            if (width == 1600 && disconnected && (state == 0 || state == 2)) {
                const auto path = qEnvironmentVariable("COMMAND_BAR_SCREENSHOTS");
                if (!path.isEmpty()) {
                    QDir().mkpath(path);
                    qobject_cast<QQuickWindow*>(root.get())->grabWindow().save(
                        path + (state == 0 ? "/empty.png" : "/disconnected.png"));
                }
            }
        };
        for (int width : {2000, 1600, 1440, 1280, 1279, 1200, 1024, 800, 640}) {
            for (int state = 0; state < 8; ++state)
                for (bool disconnected : {false, true}) exerciseLayout(width, state, disconnected, false);
        }
        ChineseCommandBarTranslator chinese;
        check(app.installTranslator(&chinese), "Install Chinese workflow labels");
        engine.retranslate();
        eval(root.get(), "PrinterService.selectedDeviceName = '工艺验证打印机设备名称包含很长的中文说明';"
             "PrinterService.jobFileName = '工艺验证模型文件名称包含很长的中文说明.gcode';"
             "SliceSettingsBridge.selectedMachine = ({printerModel: '连续纤维复合材料工艺验证打印机', nozzleDiameter: '0.4'});"
             "SliceSettingsBridge.selectedProcessPresetName = '连续纤维直线填充工艺验证参数预设';"
             "TaskStateNotifier.currentDescription = '正在切片包含连续纤维轮廓与直线填充的工艺验证模型';"
             "bar.selectedFileName = '连续纤维工艺验证模型文件名称包含很长的中文说明.stl'; bar.hasSelection = true;");
        for (int width : {1200, 800, 640}) {
            for (int state = 0; state < 8; ++state)
                for (bool disconnected : {false, true}) exerciseLayout(width, state, disconnected, true);
        }
        for (const auto* count : {"12/32", "1200/3200"}) for (const int width : {1600,800,640}) {
            eval(root.get(), QStringLiteral("TaskStateNotifier.currentDescription = '正在规划纤维轮廓\\n本模型 %1 层 · 37%'").arg(count));
            exerciseLayout(width,7,false,true);
            auto* progressLabel=root->findChild<QQuickItem*>("printTaskProgressDescription");
            auto* progressDetails=root->findChild<QQuickItem*>("printTaskProgressDetails");
            check(progressLabel && progressLabel->isVisible(),"Missing task progress description");
            check(progressDetails && progressDetails->isVisible(),"Missing task progress layer counts");
            check(!progressLabel->property("truncated").toBool() && !progressDetails->property("truncated").toBool(),
                  QStringLiteral("Actual infill count/substage text was truncated: window=%1 label=%2x%3 lines=%4 text=%5")
                      .arg(width).arg(progressLabel->width()).arg(progressLabel->height())
                      .arg(progressDetails->property("lineCount").toInt()).arg(progressDetails->property("text").toString()));
            const auto position=progressDetails->mapToItem(bar,QPointF());
            check(progressLabel->mapToItem(bar,QPointF()).y()>=0 && position.y()+progressDetails->height()<=bar->height(),
                  "Two-line task progress extends beyond the command bar");
        }
        app.removeTranslator(&chinese);
        engine.retranslate();
        eval(root.get(), "bar.workspaceName = 'normal'; bar.hasMultiplePrintBeds = true;"
             "bar.objectCount = 1; bar.activePlatePrintableCount = 0; bar.activePlateName = 'Plate 2';"
             "TaskStateNotifier.isBusy = false; PrinterService.jobState = PrinterService.JobIdle;");
        auto* plateSlice = root->findChild<QQuickItem*>("printNormalPrimaryButton");
        check(plateSlice && plateSlice->property("text").toString() == "Slice Current Plate" &&
                  !plateSlice->property("enabled").toBool(), "An empty current plate offered slicing another plate");
        eval(root.get(), "bar.activePlatePrintableCount = 1");
        check(plateSlice->property("enabled").toBool(), "A populated current plate did not offer slicing");
        // A03/A04: real preview command-bar branch, production export route and save callback.
        const auto bed = trans::TransDB::create<PrintBedDB>();
        const auto sourceModel = trans::TransDB::create<ModelInstanceDB>();
        sourceModel->setParentPrintBedDBId(bed->getDBInstanceID());
        for (bool dbFailure : {false, true}) {
            const auto newInput = fixture.filePath(dbFailure ? "db-failure.gcode" : "no-preview.gcode");
            write(newInput, dbFailure ? "G90\nG1 X30 E2 F600\n" : "G90\nG1 X40 E3 F900\n");
            auto output = std::make_shared<GPlatform::SliceOutputRecord>();
            output->setArtifacts(newInput, false, {}, false);
            output->sourceScope = GPlatform::ToolpathPreviewSourceScope::Plate;
            output->printBedId = bed->getDBInstanceID();
            output->sourceModelIds = {sourceModel->getDBInstanceID()};
            output->name = "sample";
            GPlatform::PreparedToolpathPreview incompatible;
            incompatible.error = "Incompatible preview schema";
            incompatible.geometryAvailable = dbFailure;
            const auto published = GPlatform::publishToolpathResult(output, incompatible, bridge->beginOutputTask(), [=](auto stage) {
                if (dbFailure && stage == GPlatform::PreviewPublicationStage::Create) throw std::runtime_error("Injected DB creation failure");
            });
            check(published.accepted && !bridge->geometryAvailable(), "Install output-only result");
            eval(root.get(), "bar.workspaceName = 'slicing'; TaskStateNotifier.isBusy = false; PrinterService.jobState = PrinterService.JobIdle; PrinterService.transferState = PrinterService.TransferIdle;");
            QTest::qWait(100);
            auto* exportButton = root->findChild<QQuickItem*>("printOutputExportButton");
            check(exportButton && exportButton->isVisible() && exportButton->property("enabled").toBool(), "Output-only export button unreachable");
            check(QMetaObject::invokeMethod(exportButton, "clicked"), "Open export menu");
            QTest::qWait(50);
            auto* exportItem = root->findChild<QObject*>("printOutputExportGCode");
            check(exportItem && exportItem->property("enabled").toBool(), "Output-only G-code menu disabled");
            check(QMetaObject::invokeMethod(exportItem, "triggered"), "Trigger production export handler");
            check(eval(root.get(), "centralFragment.exportFileRequestId > 0 && FilePicker.lastRequest.title.length > 0").toBool(), "Production save request not reached");
            const auto destination = fixture.filePath(dbFailure ? "db-failure-export.gcode" : "output-only-export.gcode");
            const auto urls = QString::fromUtf8(QJsonDocument(QJsonArray{QUrl::fromLocalFile(destination).toString()}).toJson(QJsonDocument::Compact));
            eval(root.get(), "FilePicker.accepted(centralFragment.exportFileRequestId, " + urls + ")");
            QFile saved(destination), original(newInput);
            check(saved.open(QIODevice::ReadOnly) && original.open(QIODevice::ReadOnly) && saved.readAll() == original.readAll(), "Output-only saved incorrect bytes");
        }
        const auto previous = bridge->currentOutput();
        const auto fiberInput = fixture.filePath("fiber-calibration.gcode");
        write(fiberInput, "G90\nG1 X50 E2 F600\n");
        for (const bool preparedGeometry : {false, true}) {
            auto output = std::make_shared<GPlatform::SliceOutputRecord>();
            output->setArtifacts(fiberInput, false, {}, false);
            output->sourceScope = GPlatform::ToolpathPreviewSourceScope::Calibration;
            output->printBedId = bed->getDBInstanceID();
            output->requiresPreview = true;
            GPlatform::PreparedToolpathPreview prepared;
            prepared.geometryAvailable = preparedGeometry;
            const auto rejected = GPlatform::publishToolpathResult(output, std::move(prepared),
                bridge->beginOutputTask(), [](auto stage) {
                    if (stage == GPlatform::PreviewPublicationStage::Create)
                        throw std::runtime_error("Injected fiber preview creation failure");
                });
            check(!rejected.accepted && !rejected.error.isEmpty() && bridge->currentOutput() == previous,
                  "Fiber calibration must preserve the previous result if its preview cannot be published");
        }
        auto* exportButton = root->findChild<QQuickItem*>("printOutputExportButton");
        eval(root.get(), "SliceSettingsBridge.hasPendingReslice = true");
        QTest::qWait(30);
        check(!exportButton->property("enabled").toBool(), "Dirty output bypassed command-bar guard");
        eval(root.get(), "SliceSettingsBridge.hasPendingReslice = false");
        checkPlateOutputReplay(fixture, root.get(), bridge);
        checkOrientOutputLifecycle(fixture, bridge, throwFor, thrown);
        check(warnings.isEmpty(), warnings.join('\n'));
        std::cout << "Command bar layout: " << cases << " cases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
