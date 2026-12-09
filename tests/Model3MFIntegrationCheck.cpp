#include "ApplicationModuleRegistration.hpp"
#include "ActionManager.hpp"
#include "ActionHandlerRegistry.hpp"
#include "DocumentManager.hpp"
#include "MenuData.hpp"
#include "MenuGroup.hpp"
#include "MenuItem.hpp"
#include "MaterialDB.hpp"
#include "ManualSupportDB.hpp"
#include "ManualSupportRelations.hpp"
#include "ModelGeometryDB.hpp"
#include "ModelGraphUtil.hpp"
#include "ModelInstanceDB.hpp"
#include "ModelObjectDB.hpp"
#include "ModelPartDB.hpp"
#include "ModelSurfaceColorDB.hpp"
#include "FiberMaskDB.hpp"
#include "ModelFileController.hpp"
#include "QuickActionController.hpp"
#include "SelectionBridge.hpp"
#include "PrintBedDB.hpp"
#include "PrintBedTemplateDB.hpp"
#include "PrintBedPlacementUtil.hpp"
#include "SceneHandler.hpp"
#include "SliceSettingsBridge.hpp"
#include "SliceSessionBuilder.hpp"
#include "SlicingBackend.hpp"
#include "SlicingConfigDB.hpp"
#include "TaskStateNotifier.hpp"
#include "TransactionManager.hpp"
#include "TransDBSerialization.hpp"
#include "NotificationManager.h"
#include "SlicingPreviewBridge.hpp"
#include "ToolpathResultPublication.hpp"
#include "AppInfo.h"
#include "SettingsHelper.h"
#include "LocalModelLibraryService.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QColor>
#include <QQmlEngine>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include "SlicerSelectionTestFile.hpp"
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <QXmlStreamReader>
#include <vtkCellArray.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <miniz.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <functional>
#include <optional>
#include <map>
#include <string>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
bool waitForMachinePreparation(SliceSettingsBridge& bridge) {
    return QTest::qWaitFor([&] { return !bridge.machinePreparationPending(); }, 15000);
}
bool selectMachineAndWait(SliceSettingsBridge& bridge, const QString& model, const QString& variant,
                          const QString& bedType = {}, const QString& preset = {}) {
    return bridge.selectMachine(model, variant, bedType, preset) && waitForMachinePreparation(bridge) &&
        bridge.selectedMachineModelId() == model && bridge.selectedMachineVariantId() == variant &&
        (preset.isEmpty() || bridge.selectedMachine().value("printerPresetId").toString() == preset);
}
QByteArray bytes(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot read controlled 3MF fixture");
    return file.readAll();
}
template<class T> std::vector<std::shared_ptr<T>> objects(TypeID type) {
    std::vector<std::shared_ptr<T>> result;
    for (const auto& value : DocumentManager::instance()->getDBInstancesByType(type))
        if (auto object = std::dynamic_pointer_cast<T>(value)) result.push_back(object);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a->getDBInstanceID().getValue() < b->getDBInstanceID().getValue();
    });
    return result;
}
DBInstanceID configurationActivePlate() {
    const auto configs=objects<GPlatform::SlicingConfigDB>(TypeID::SLICING_CONFIG_DB);
    require(configs.size()==1,"Expected one live slicing configuration");
    return configs.front()->getActivePrintBedDBId();
}
QString importAndWait(const QString& filename, const QString& intent,
                      const QString& action = "file.import") {
    const auto path = QFileInfo(filename).isAbsolute() ? filename : QStringLiteral(THREE_MF_FIXTURES) + '/' + filename;
    const auto source = bytes(path);
    auto* actions = ActionManager::getInstance();
    QStringList warnings;
    const auto warningConnection = QObject::connect(NotificationManager::instance(),
        &NotificationManager::warningOccurred, actions,
        [&](const QString&, const QString& message) { warnings.push_back(message); });
    const auto disconnectWarning = qScopeGuard([&] { QObject::disconnect(warningConnection); });
    int completions=0;
    const auto connection=QObject::connect(actions, &ActionManager::actionCompleted,
        actions, [&](const QString& action, bool) {
            // This observes cleanup, not success. The independently checked
            // published graph below owns the business success assertion.
            if (action=="ProjectImportHandler") ++completions;
        });
    const auto disconnect=qScopeGuard([&]{QObject::disconnect(connection);});
    QVariantMap params{{"filePath",path},{"confirmReplace",true},
        {"requestId",QUuid::createUuid().toString(QUuid::WithoutBraces)}};
    if (!intent.isEmpty()) params.insert("intent",intent);
    auto* library = LocalModelLibraryService::instance();
    const auto libraryId = action == "model.library.import" ? library->registerSessionModel(path) : QString{};
    const auto unregister = qScopeGuard([&] { if (!libraryId.isEmpty()) library->unregisterSessionModel(libraryId); });
    if (action == "model.library.import") {
        require(!libraryId.isEmpty(), "Cannot register the controlled library model");
        params.remove("filePath");
        params.insert("libraryItemId",libraryId);
    }
    const auto receipt=actions->invokeActionWithReceipt(action, params);
    require(receipt.value("accepted").toBool() && receipt.value("success").toBool(),
            "Common file.import rejected controlled 3MF input");
    if (!action.startsWith("project.")) {
        const auto routed=receipt.value("result").toMap();
        require(routed.value("importAction").toString()=="project.import" && routed.value("importAccepted").toBool(),
                "3MF did not route to the real ProjectImportHandler");
    }
    require(QTest::qWaitFor([&]{return completions==1 && !TaskStateNotifier::instance()->isBusy();},20000),
            "Concrete 3MF task did not complete exactly once and release its busy state");
    require(source == bytes(path), "Application import modified its controlled input");
    DocumentManager::instance()->flushPendingChanges();
    return warnings.join('\n');
}

// Independent controlled XML: four vertices and four triangle indices. Orca
// centers each resource mesh at (5,5,5); the Part transform retains that offset.
const std::array<Vector3, 4> vertices{{{-5,-5,-5},{5,-5,-5},{-5,5,-5},{-5,-5,5}}};
const std::array<std::array<vtkIdType, 3>, 4> faces{{{{0,2,1}},{{0,1,3}},{{0,3,2}},{{1,2,3}}}};
void checkMesh(const std::shared_ptr<ModelPartDB>& part) {
    auto* document = DocumentManager::instance();
    const auto geometry = part->geometry();
    require(geometry && document->getOwner(geometry->getDBInstanceID()) == part->getDBInstanceID(),
            "Part geometry is absent or not owned by the Part");
    const auto read = geometry->read();
    require(bool(read), "Imported geometry has no immutable VTK version");
    auto& data = const_cast<vtkPolyData&>(read.polyData());
    require(data.GetNumberOfPoints() == 4 && data.GetNumberOfCells() == 4,
            "Controlled tetrahedron mesh has the wrong vertex/triangle count");
    for (vtkIdType i=0; i<4; ++i) {
        double p[3]; data.GetPoint(i,p);
        require(std::abs(p[0]-vertices[i].x)<1e-5 && std::abs(p[1]-vertices[i].y)<1e-5 && std::abs(p[2]-vertices[i].z)<1e-5,
                "Imported VTK vertex differs from the independent centered tetrahedron");
    }
    data.GetPolys()->InitTraversal();
    for (const auto& expected : faces) {
        vtkIdType count=0; const vtkIdType* ids=nullptr;
        require(data.GetPolys()->GetNextCell(count,ids) && count==3 &&
                std::equal(expected.begin(),expected.end(),ids), "Imported VTK triangle order/content differs from source XML");
    }
    const auto material = part->getMaterial();
    require(material && document->getOwner(material->getDBInstanceID()) == part->getDBInstanceID(),
            "Part material ownership was not restored");
}
void checkForeignInstances() {
    auto* document = DocumentManager::instance();
    const auto models = objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB);
    const auto instances = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    if (models.size()!=2 || instances.size()!=2 || models[0]->parts().size()!=1 || models[1]->parts().size()!=1) {
        throw std::runtime_error("Foreign-instance graph count mismatch: objects="+std::to_string(models.size())+
            " instances="+std::to_string(instances.size())+" parts="+
            std::to_string(models.empty()?0:models[0]->parts().size()));
    }
    // Unlike native Orca archives, this vendor-neutral XML has no Application
    // metadata. Original bbs_3mf.cpp splits such multi-instance resources into
    // separate objects before constructing volumes (the native foreign rule).
    const std::array<std::shared_ptr<ModelPartDB>,2> parts{{models[0]->parts().front(),models[1]->parts().front()}};
    for (int i=0;i<2;++i) {
        checkMesh(parts[i]);
        require(instances[i]->object()==models[i] &&
                document->getOwner(instances[i]->getDBInstanceID())==models[i]->getDBInstanceID() &&
                document->getOwner(parts[i]->getDBInstanceID())==models[i]->getDBInstanceID(),
                "Foreign source instance has the wrong independent object owner");
    }
    require(parts[0]->geometry()!=parts[1]->geometry(),
            "Foreign multi-instance import did not preserve Orca's independent geometry copies");
    require(instances[0]->getPrintable() && !instances[1]->getPrintable(),
            "Source printable=false was lost");
    const auto a=instances[0]->getTransformMatrix(), b=instances[1]->getTransformMatrix();
    auto identity=Transform::Matrix4::Identity().eval();
    require(a.block<3,3>(0,0).isApprox(identity.block<3,3>(0,0),1e-5f) &&
            b.block<3,3>(0,0).isApprox((Eigen::Vector3f(-1,1,1).asDiagonal()).toDenseMatrix(),1e-5f),
            "Source mirrored instance transform was lost");
    require(std::abs((b(0,3)-a(0,3))-((60-5)-(20+5)))<1e-4 && std::abs(b(1,3)-a(1,3))<1e-4 && std::abs(b(2,3)-a(2,3))<1e-4,
            "Geometry append changed relative source instance placement");
    // Single-volume Orca centering moves source center (5,5,5) into each
    // instance: source centers are (25,35,5) and (55,35,5), 30mm apart.
    // Verify every corresponding source point after one common append offset,
    // rather than confusing source origin distance40 with center distance30.
    const Eigen::Vector4f first=a*parts[0]->getLocalTransform().getMatrix()*Eigen::Vector4f(-5,-5,-5,1);
    const Eigen::Vector3f offset=first.head<3>()-Eigen::Vector3f(20,30,0);
    require(std::abs(offset.z())<1e-4, "Geometry append moved the model above or below its source bed");
    for (int instance=0;instance<2;++instance) for (const auto& v:vertices) {
        const Eigen::Vector4f world=instances[instance]->getTransformMatrix()*parts[instance]->getLocalTransform().getMatrix()*
            Eigen::Vector4f(v.x,v.y,v.z,1);
        const Eigen::Vector3f source(instance==0 ? v.x+5+20 : -(v.x+5)+60,v.y+5+30,v.z+5);
        require((world.head<3>()-source-offset).norm()<1e-4,
                "Shared imported vertices do not preserve source mirror/relative placement");
    }
    std::cout << "foreign shared resource: native object split, exact geometry, mirror, printable flag and ownership verified\n";
}

std::vector<std::shared_ptr<ModelPartDB>> checkFivePartGraph(const std::shared_ptr<ModelObjectDB>& model) {
    auto* document=DocumentManager::instance();
    auto parts=model->parts();
    std::sort(parts.begin(),parts.end(),[](const auto& a,const auto& b){return a->getOrderIndex()<b->getOrderIndex();});
    require(parts.size()==5,"Complete source graph lost a role");
    // Native Orca sorts support blockers before enforcers; source resource5 is
    // therefore Part3, source resource4 Part4. No SDK DTO is used as an oracle.
    const std::array<int,5> roles{{0,3,4,2,1}};
    const std::array<Vector3,5> translations{{{5,5,5},{2,2,2},{3,3,2},{2,4,1},{4,2,1}}};
    for (std::size_t i=0;i<parts.size();++i) {
        const auto& part=parts[i];
        require(part->getRole()==roles[i] && part->getOrderIndex()==int(i) &&
                document->getOwner(part->getDBInstanceID())==model->getDBInstanceID(),
                "Project role/order/part ownership differs from source XML");
        auto expected=Transform::Matrix4::Identity().eval();
        const float scale=i==0?1.f:.2f;
        expected(0,0)=expected(1,1)=expected(2,2)=scale;
        expected(0,3)=translations[i].x; expected(1,3)=translations[i].y; expected(2,3)=translations[i].z;
        require(part->getLocalTransform().getMatrix().isApprox(expected,1e-5f),
                "Part local transform differs from independently transformed source vertices");
        checkMesh(part);
    }
    require(parts[0]->surfaceColors() && document->getOwner(parts[0]->surfaceColors()->getDBInstanceID())==parts[0]->getDBInstanceID(),
            "Material painting was detached from its source Part");
    return parts;
}

void checkProject(bool unassigned) {
    auto* document = DocumentManager::instance();
    const auto models=objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB);
    const auto instances=objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    const auto beds=objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    require(models.size()==1 && beds.size()==2 && instances.size()==(unassigned?3u:2u),
            "Project replacement has the wrong object/plate/instance count");
    const auto model=models.front();
    require(objects<ModelPartDB>(TypeID::MODEL_PART_DB).size()==5 && objects<ModelGeometryDB>(TypeID::MODEL_GEOMETRY_DB).size()==5,
            "Project replacement retained a previous graph");
    const auto parts=checkFivePartGraph(model);
    const auto semantics=QJsonDocument::fromJson(QByteArray::fromStdString(model->getProjectSemantics())).object();
    require(semantics.value("settings").toObject().value("wall_loops").toString()=="2" &&
            semantics.value("layer_height_profile").toArray()==QJsonDocument::fromJson("[0,0.2,5,0.1,10,0.2]").array() &&
            semantics.value("layer_ranges").toArray()==QJsonDocument::fromJson(
                "[{\"minimum_z\":1,\"maximum_z\":3,\"settings\":{\"layer_height\":\"0.12\",\"wall_loops\":\"4\"}}]").array() &&
            semantics.value("brim_points").toArray()==QJsonDocument::fromJson(
                "[{\"x\":0,\"y\":0,\"z\":0,\"head_front_radius\":1}]").array(),
            "Object-level process overrides or adaptive layer data were dropped");
    for (std::size_t i=0;i<beds.size();++i) {
        const auto definition=beds[i]->getTemplateDB();
        require(definition && definition->getWidth()==180 && definition->getHeight()==180 && definition->getPrintHeight()==180,
                "Imported project did not restore its independent machine definition");
        require(instances[i]->object()==model && document->getOwner(instances[i]->getDBInstanceID())==model->getDBInstanceID() &&
                instances[i]->getParentPrintBedDBId()==beds[i]->getDBInstanceID(), "Imported instance has the wrong owning object or print plate");
        const auto matrix=PrintBedPlacementUtil::instancePlateMatrix(*instances[i]);
        auto expected=Transform::Matrix4::Identity().eval(); expected(0,3)=20; expected(1,3)=30;
        require(matrix.isApprox(expected,1e-4f), "Project plate-local placement differs from source XML");
        const auto instanceParts=instances[i]->parts();
        require(instanceParts.size()==parts.size(),"Project instance lost a shared part");
        for (const auto& part : parts) {
            const auto found=std::find(instanceParts.begin(),instanceParts.end(),part);
            require(found!=instanceParts.end() && (*found)->geometry()==part->geometry(),
                    "Native project instances duplicated their shared Part/geometry resources");
        }
    }
    if (unassigned) {
        const auto& last=instances.back();
        require(last->object()==model && document->getOwner(last->getDBInstanceID())==model->getDBInstanceID() &&
                !last->getParentPrintBedDBId().isValid(), "Out-of-plate instance was assigned to a source plate or lost its object owner");
        const auto matrix=last->getTransformMatrix();
        require(std::abs(matrix(0,3)-9000)<1e-4 && std::abs(matrix(1,3)-9000)<1e-4,
                "Unassigned source instance was moved into a print plate");
        // Use the same public capture/build boundary as SlicingHandler. It
        // accepts explicit plate targets and rejects any unassigned instance;
        // this does not replace the Handler's private target-collection logic.
        for (std::size_t plate=0;plate<beds.size();++plate) {
            require(ActionManager::getInstance()->triggerAction("plate.activate",
                    {{"printBedId",QString::number(beds[plate]->getDBInstanceID().getValue())}}),
                    "Cannot activate imported print plate for slice-input validation");
            require(configurationActivePlate()==beds[plate]->getDBInstanceID(),
                    "Plate activation did not reach the real slicing configuration");
            SliceSessionBuilder::Request request;
            request.modelIds={instances[plate]->getDBInstanceID()};
            const auto captured=SliceSessionBuilder::capture(request);
            if (!captured) throw std::runtime_error("Assigned plate capture failed: "+captured.error);
            const auto built=SliceSessionBuilder::build(*captured.request);
            if (!built) throw std::runtime_error("Assigned plate build failed: "+built.error);
            const auto& session=*built.session;
            require(session.sources.size()==1 &&
                    session.sources.front().modelId==std::uint64_t(instances[plate]->getDBInstanceID().getValue()) &&
                    session.request.objects.size()==1 && session.request.objects.front().volumes.size()==5,
                    "Plate slice input contains a different instance or an unexpected mesh object");
            const auto& input=session.request.objects.front();
            require(std::abs(input.transform[3]-20)<1e-4 && std::abs(input.transform[7]-30)<1e-4 &&
                    std::abs(input.transform[11])<1e-4,
                    "Plate slice input retained scene placement or included the unassigned 9000mm instance");
            request.modelIds.push_back(last->getDBInstanceID());
            const auto contaminated=SliceSessionBuilder::capture(request);
            require(!contaminated && contaminated.error.find("assigned print bed")!=std::string::npos,
                    "Unassigned instance was admitted into a valid plate slice input");
        }
        SliceSessionBuilder::Request unassignedRequest;
        unassignedRequest.modelIds={last->getDBInstanceID()};
        const auto rejected=SliceSessionBuilder::capture(unassignedRequest);
        require(!rejected && rejected.error.find("assigned print bed")!=std::string::npos,
                "Unassigned instance alone produced an eligible slicing request");
        std::cout<<"slice-input exclusion: both assigned plates contain only their own source; unassigned input is rejected\n";
    }
    std::cout << (unassigned?"unassigned":"complete") << " project: mesh, five local transforms/roles, shared ownership and plate mapping verified\n";
}
using GraphState=std::map<qlonglong,trans::SerializedState>;
void checkGeometryAnnotationLifetime() {
    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    const auto model = objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).front();
    const auto parts = checkFivePartGraph(model);
    const auto part = parts.front();
    const auto colors = part->surfaceColors();
    require(!part->getSurfaceAnnotations().empty() && !colors->getSurfaceColorData().empty() &&
            part->getAnnotationsTopologyFingerprint() == colors->getTopologyFingerprint() &&
            part->getAnnotationsSourceTriangleCount() == 4 && colors->getSourceTriangleCount() == 4,
            "Expected real imported annotations and material painting");
    const auto partState = trans::serializeState(*part);
    const auto colorState = trans::serializeState(*colors);
    const auto semantics = part->getProjectSemantics();
    const auto original = part->geometry()->read();
    const auto copyMesh = [&] {
        auto copy = vtkSmartPointer<vtkPolyData>::New();
        copy->DeepCopy(const_cast<vtkPolyData*>(&original.polyData()));
        return copy;
    };
    const auto annotationsRestored = [&] {
        require(trans::serializeState(*part) == partState && trans::serializeState(*colors) == colorState,
                "Identical mesh or undo changed valid imported annotations");
        checkMesh(part);
    };
    history.clear();
    require(ModelGraphUtil::replacePartGeometry(part->getDBInstanceID(), copyMesh()), "Identical mesh replacement failed");
    document->flushPendingChanges();
    annotationsRestored();
    for (bool reorderTriangles : {false, true}) {
        auto changed = copyMesh();
        if (reorderTriangles) {
            auto cells = vtkSmartPointer<vtkCellArray>::New();
            for (const auto index : {1, 0, 2, 3}) cells->InsertNextCell(3, faces[index].data());
            changed->SetPolys(cells);
        } else {
            double point[3]; changed->GetPoint(0, point);
            point[0] += .25; changed->GetPoints()->SetPoint(0, point);
        }
        history.clear();
        require(ModelGraphUtil::replacePartGeometry(part->getDBInstanceID(), changed), "Changed mesh replacement failed");
        const auto annotationsCleared = [&] {
            require(part->getSurfaceAnnotations().empty() && part->getAnnotationsTopologyFingerprint().empty() &&
                    part->getAnnotationsSourceTriangleCount() == 0 && colors->getSurfaceColorData().empty() &&
                    colors->getTopologyFingerprint().empty() && colors->getSourceTriangleCount() == 0,
                    "Changed triangle geometry retained stale annotations");
            require(part->getProjectSemantics() == semantics, "Mesh replacement lost parameter settings");
        };
        annotationsCleared();
        require(history.getUndoStackSize() == 1 && history.undo(), "Mesh and annotations were not one edit");
        document->flushPendingChanges(); annotationsRestored();
        require(history.redo(), "Cannot redo mesh and annotation replacement");
        document->flushPendingChanges(); annotationsCleared();
        require(history.undo(), "Cannot restore original mesh after redo");
        document->flushPendingChanges(); annotationsRestored();
    }
    history.clear();
    std::cout << "geometry editing: identical meshes preserve imported painting; changed vertices/triangle order invalidate and undo/redo together\n";
}

GraphState graphState(const std::shared_ptr<ModelObjectDB>& model) {
    GraphState state;
    const auto add=[&](const auto& value) {
        require(bool(value),"Graph snapshot contains a missing object");
        state.emplace(value->getDBInstanceID().getValue(),trans::serializeState(*value));
    };
    add(model);
    for (const auto& part:model->parts()) {
        add(part); add(part->geometry()); add(part->getMaterial());
        if (const auto colors=part->surfaceColors()) add(colors);
    }
    for (const auto& instance:model->instances()) add(instance);
    return state;
}
void checkComplexAppendHistory() {
    auto* document=DocumentManager::instance();
    auto* actions=ActionManager::getInstance();
    const auto original=objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).front();
    const auto originalState=graphState(original);
    const auto originalUnchanged=[&] {
        for (const auto& [id,bytes]:originalState) {
            const auto current=document->getDBInstance(DBInstanceID(id));
            require(current && trans::serializeState(*current)==bytes,"Appending/undoing changed the pre-existing model graph");
        }
        checkFivePartGraph(original);
    };
    importAndWait("complete-project.3mf","geometry");
    const auto models=objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB);
    require(models.size()==2 && objects<ModelPartDB>(TypeID::MODEL_PART_DB).size()==10 &&
            objects<ModelGeometryDB>(TypeID::MODEL_GEOMETRY_DB).size()==10 &&
            objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB).size()==4,
            "Complex append did not create exactly one five-part/two-instance graph");
    const auto added=models.back();
    require(added!=original,"Complex append reused the pre-existing object");
    checkFivePartGraph(added); originalUnchanged();
    const auto addedState=graphState(added);
    std::map<qlonglong,Transform::Matrix4> poses;
    const auto addedInstances=added->instances();
    require(addedInstances.size()==2,"Complex appended object lost an instance");
    const auto activeBed=configurationActivePlate();
    for (const auto& instance:addedInstances) {
        require(instance->object()==added && document->getOwner(instance->getDBInstanceID())==added->getDBInstanceID() &&
                instance->getParentPrintBedDBId()==activeBed,"Appended instance has wrong object/bed ownership");
        poses.emplace(instance->getDBInstanceID().getValue(),instance->getTransformMatrix());
    }
    const auto a=addedInstances[0]->getTransformMatrix(), b=addedInstances[1]->getTransformMatrix();
    require(std::abs(std::abs(b(0,3)-a(0,3))-216)<1e-4 && std::abs(b(1,3)-a(1,3))<1e-4,
            "Complex geometry append changed the source instance separation");
    require(actions->triggerAction("edit.undo"),"Cannot undo complex geometry append");
    for (const auto& [id,bytes]:addedState)
        require(!document->getDBInstance(DBInstanceID(id)),"Undo left a node from the appended complex graph");
    originalUnchanged(); checkProject(false);
    require(actions->triggerAction("edit.redo"),"Cannot redo complex geometry append");
    const auto restored=document->getDB<ModelObjectDB>(added->getDBInstanceID());
    require(bool(restored),"Redo did not restore the appended object");
    checkFivePartGraph(restored); originalUnchanged();
    for (const auto& [id,bytes]:addedState) {
        const auto current=document->getDBInstance(DBInstanceID(id));
        require(current && trans::serializeState(*current)==bytes,"Redo changed an appended object property");
    }
    for (const auto& [id,matrix]:poses) {
        const auto instance=document->getDB<ModelInstanceDB>(DBInstanceID(id));
        require(instance && instance->getTransformMatrix().isApprox(matrix,1e-5f) && instance->object()==restored &&
                document->getOwner(instance->getDBInstanceID())==restored->getDBInstanceID() &&
                instance->getParentPrintBedDBId()==activeBed,"Redo did not restore complex instance placement/ownership");
    }
    require(objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).size()==2 &&
            objects<ModelPartDB>(TypeID::MODEL_PART_DB).size()==10 &&
            objects<ModelGeometryDB>(TypeID::MODEL_GEOMETRY_DB).size()==10 &&
            objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB).size()==4,"Redo restored an incomplete or duplicate complex graph");
    std::cout<<"complex append undo/redo: five roles, exact mesh/local matrices, every owned node and original graph preserved\n";
}

}
void checkPreviewPlacement() {
    using namespace GPlatform;
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create preview fixture directory");
    const auto path = directory.filePath("plate-local.gcode");
    const QByteArray source = "G90\nM83\nG1 Z0.2 F3000\n;TYPE:Sparse infill\nG1 X20 Y30 E1 F600\nG1 X30 Y30 E1\n";
    { QFile file(path); require(file.open(QIODevice::WriteOnly) && file.write(source) == source.size(),
                              "Cannot write preview fixture"); }
    auto library = libslicer::Library::open();
    const auto prepared = prepareImportedToolpath(path, [&](const std::string& input) {
        return library->load_gcode_preview({input});
    });
    require(prepared.geometryAvailable, "Preview fixture has no drawable geometry");
    const auto beds = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    require(beds.size() == 2 && std::abs(beds[1]->getPosition().x - 216) < 1e-4,
            "Preview check requires the actual imported second plate");
    const auto instances = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    auto* bridge = SlicingPreviewBridge::instance();
    for (const auto& bed : beds) {
        const auto bedId = bed->getDBInstanceID();
        std::vector<DBInstanceID> plateSources;
        for (const auto& instance : instances)
            if (instance->getParentPrintBedDBId() == bedId && instance->getPrintable())
                plateSources.push_back(instance->getDBInstanceID());
        require(!plateSources.empty(), "Preview fixture requires a printable source on each plate");
        for (const auto scope : {ToolpathPreviewSourceScope::Plate, ToolpathPreviewSourceScope::SingleModel,
                                ToolpathPreviewSourceScope::ImportedGCode, ToolpathPreviewSourceScope::Calibration}) {
            auto output = std::make_shared<SliceOutputRecord>();
            output->setArtifacts(path, false, {}, false, bridge->currentOutput());
            output->name = "Plate preview"; output->sourceScope = scope;
            output->printBedId = bedId;
            if (scope == ToolpathPreviewSourceScope::Plate) {
                output->sourceModelIds = plateSources;
            } else if (scope == ToolpathPreviewSourceScope::SingleModel) {
                output->sourceModelId = plateSources.front();
                output->sourceModelIds = {output->sourceModelId};
            }
            const auto result = publishToolpathResult(output, prepared, bridge->beginOutputTask());
            require(result.accepted && result.preview &&
                    result.preview->getTransformMatrix().isApprox(bed->getTransformMatrix(), 1e-5f),
                    "Plate-local toolpath preview does not have its print bed display transform");
            require(bytes(path) == source, "Preview display positioning changed the G-code coordinates");
            require(DocumentManager::instance()->getOwner(result.preview->getDBInstanceID()) == bed->getDBInstanceID(),
                    "Preview was assigned to a different print bed");
            bridge->clearPreview();
        }
    }
    std::cout << "preview placement: both imported plates/all source scopes; G-code bytes unchanged\n";
}

void checkPrinterPlateLayout() {
    auto* document = DocumentManager::instance();
    auto& settings = *SliceSettingsBridge::instance();
    auto& backend = GPlatform::SlicingBackend::instance();
    auto* actions = ActionManager::getInstance();
    auto* preview = SlicingPreviewBridge::instance();
    const QString large = "CFSYS Alpha500 Printer";
    const QString small = "Flashforge AD5X";
    importAndWait("complete-project.3mf", "project");
    QString response = "discard";
    const auto decision = QObject::connect(&settings, &SliceSettingsBridge::printerSwitchDecisionRequested, &settings,
        [&](const QVariantMap&) { settings.resolvePrinterSwitch(response); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(decision); });
    require(selectMachineAndWait(settings, large, "0.4"), "Select the large printer");
    const auto source = PrintBedPlacementUtil::physicalOrder(*document).front();
    require(actions->invokeActionWithReceipt("plate.add", {{"printBedId", source->getDBInstanceID().toQString()}})
                .value("success").toBool(), "Add a third physical plate");
    const auto beds = PrintBedPlacementUtil::physicalOrder(*document);
    require(beds.size() == 3 && beds.front()->getWidth() > 220, "Requires three large plates");
    const auto anchor = PrintBedPlacementUtil::sceneOffset(*source);
    const auto active = beds.back()->getDBInstanceID();
    const auto cube = actions->invokeActionWithReceipt("geometry.create.cube",
        {{"size", 20}, {"printBedId", active.toQString()},
         {"position", QVariantMap{{"x", beds.back()->getPosition().x + 350}, {"y", 180}, {"z", 10}}}});
    require(cube.value("success").toBool() && configurationActivePlate() == active,
            "Create the out-of-bounds regression model on active plate 3");
    const auto models = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    const auto modelOn = [&](DBInstanceID bed) {
        const auto model = std::find_if(models.begin(), models.end(), [&](const auto& entry) {
            return entry->getParentPrintBedDBId() == bed;
        });
        require(model != models.end(), "Missing model for plate layout check");
        return *model;
    };
    const auto supportOwner = modelOn(beds[1]->getDBInstanceID());
    const auto support = trans::TransDB::create<ManualSupportDB>();
    require(document->attachOwnedChild(supportOwner->getDBInstanceID(), support->getDBInstanceID(),
        ManualSupportRelations::ManualSupportRelation), "Create an attached manual support");
    support->setPosition(supportOwner->getPosition() + Vector3(3, 2, 1));
    const auto relative = support->getPosition() - PrintBedPlacementUtil::sceneOffset(*beds[1]);
    std::vector<Transform::Matrix4> locals;
    std::vector<DBInstanceID> owners;
    for (const auto& model : models) {
        locals.push_back(PrintBedPlacementUtil::instancePlateMatrix(*model));
        owners.push_back(model->getParentPrintBedDBId());
    }
    const std::vector<std::string> names{"First", "Middle", "Active"};
    for (std::size_t i = 0; i < beds.size(); ++i) beds[i]->setPlateName(names[i]);

    const auto sameLocal = [](const Vector3& a, const Vector3& b) {
        const auto delta = a - b;
        return std::abs(delta.x) < 0.002f && std::abs(delta.y) < 0.002f && std::abs(delta.z) < 0.002f;
    };
    const auto checkLayout = [&](float width) {
        require(PrintBedPlacementUtil::physicalOrder(*document) == beds &&
                PrintBedPlacementUtil::sceneOffset(*source) == anchor && configurationActivePlate() == active,
                "Printer switch changed bed IDs, active selection, order or the first display offset");
        for (std::size_t i = 0; i < beds.size(); ++i) {
            const auto expectedX = anchor.x + i * (width + PrintBedPlacementUtil::defaultGap(width));
            require(std::abs(beds[i]->getPosition().x - expectedX) < 0.002 &&
                    beds[i]->getWidth() == width && beds[i]->getPlateName() == names[i],
                    "Printer was published with the wrong plate width, offset or name");
        }
        for (std::size_t i = 0; i < models.size(); ++i) {
            require(models[i]->getParentPrintBedDBId() == owners[i] &&
                    (PrintBedPlacementUtil::instancePlateMatrix(*models[i]) - locals[i]).cwiseAbs().maxCoeff() < 0.002,
                    "Switch changed a plate-local model matrix");
        }
        require(sameLocal(support->getPosition() - PrintBedPlacementUtil::sceneOffset(*beds[1]), relative),
                "Switch did not preserve the manual support placement");
    };

    const float largeWidth = beds.front()->getWidth();
    settings.setSetting("layer_height", 0.17);
    const auto revisionBeforeCancel = backend.configurationRevision();
    response = "cancel";
    require(settings.selectMachine(small, "0.4") && waitForMachinePreparation(settings) &&
            settings.selectedMachineModelId() == large && backend.configurationRevision() == revisionBeforeCancel,
            "Cancelling modified the selected machine or configuration revision");
    checkLayout(largeWidth);
    response = "discard";

    QTemporaryDir directory;
    require(directory.isValid(), "Create printer-switch G-code fixture directory");
    const auto path = directory.filePath("old-printer.gcode");
    const QByteArray gcode = "G90\nG1 X20 Y30 E1 F600\n";
    { QFile file(path); require(file.open(QIODevice::WriteOnly) && file.write(gcode) == gcode.size(),
                              "Write old printer G-code fixture"); }
    const auto model = modelOn(active);
    auto output = std::make_shared<GPlatform::SliceOutputRecord>();
    output->setArtifacts(path, false, {}, false);
    output->sourceScope = GPlatform::ToolpathPreviewSourceScope::Plate;
    output->printBedId = active;
    output->sourceModelIds = {model->getDBInstanceID()};
    const auto configurations = objects<GPlatform::SlicingConfigDB>(TypeID::SLICING_CONFIG_DB);
    require(configurations.size() == 1, "Requires the active printer projection");
    output->profileRevision = configurations.front()->getActiveRevision();
    const auto publication = publishToolpathResult(output, {}, preview->beginOutputTask());
    if (!publication.accepted) throw std::runtime_error(publication.error.toStdString());
    require(preview->canExportPrintOutput("gcode"), "Old printer output was not exportable before switch");

    int publications = 0;
    const auto observe = QObject::connect(&settings, &SliceSettingsBridge::machineSelectionChanged, &settings, [&] {
        if (settings.selectedMachineModelId() != small) return;
        checkLayout(220.0f);
        ++publications;
    });
    require(selectMachineAndWait(settings, small, "0.4") && publications == 1, "Switch to smaller printer");
    QObject::disconnect(observe);
    require(beds.back()->getCollisionMask() & PrintBedDB::CollisionRight,
            "Out-of-bounds model was not marked on the small plate");
    require(!preview->canExportPrintOutput("gcode") &&
            QTest::qWaitFor([&] { return preview->plateResults().value(active.toQString()) == "expired"; }),
            "Old printer output remained exportable");

    require(selectMachineAndWait(settings, large, "0.4"), "Switch back to the large printer");
    checkLayout(largeWidth);
    require(!(beds.back()->getCollisionMask() & PrintBedDB::CollisionRight),
            "Restored width did not re-evaluate the collision warning");

    const auto previousTemplate = beds[1]->getTemplateDBId();
    beds[1]->setTemplateDBId(DBInstanceID{});
    const auto revisionBeforeFailure = backend.configurationRevision();
    QSignalSpy rejected(&settings, &SliceSettingsBridge::settingRejected);
    require(settings.selectMachine(small, "0.4") && waitForMachinePreparation(settings) &&
            !rejected.isEmpty() && backend.configurationRevision() == revisionBeforeFailure &&
            settings.selectedMachineModelId() == large, "A rejected projection partially changed the printer");
    require(!beds[1]->getTemplateDBId().isValid(), "A failed operation modified its own preexisting input");
    beds[1]->setTemplateDBId(previousTemplate);
    checkLayout(largeWidth);
    std::cout << "Printer layout: large/small/large, atomic publication, cancel/rejection, manual support and stale export\n";
}

void checkPlateMaterialSynchronization() {
    importAndWait("complete-project.3mf", "project");
    auto* bridge = SliceSettingsBridge::instance();
    const auto decision = QObject::connect(bridge, &SliceSettingsBridge::printerSwitchDecisionRequested, bridge,
        [bridge](const QVariantMap&) { bridge->resolvePrinterSwitch("discard"); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(decision); });
    const auto beds = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    require(beds.size() == 2, "Material regression requires both imported plates");
    std::vector<QJsonObject> expected;
    for (const auto& bed : beds) {
        auto semantics = QJsonDocument::fromJson(QByteArray::fromStdString(bed->getProjectSemantics())).object();
        auto settings = semantics["settings"].toObject();
        settings["sparse_infill_density"] = "23%";
        semantics["settings"] = settings;
        expected.push_back(semantics);
        settings["filament_map"] = "1";
        settings["filament_map_mode"] = "Auto For Flush";
        semantics["settings"] = settings;
        bed->setProjectSemantics(QJsonDocument(semantics).toJson(QJsonDocument::Compact).toStdString());
    }
    std::vector<std::string> partSemantics;
    const auto parts = objects<ModelPartDB>(TypeID::MODEL_PART_DB);
    for (const auto& part : parts) partSemantics.push_back(part->getProjectSemantics());
    bool publicationObserved = false, bindingsPublished = false, platesPublished = false, partsPreserved = false;
    // Observe publication synchronously, before any queued platform-geometry
    // update can repair missing material synchronization during the async wait.
    const auto publication = QObject::connect(bridge, &SliceSettingsBridge::machineSelectionChanged, bridge, [&] {
        if (publicationObserved || bridge->selectedMachineModelId() != "P3") return;
        publicationObserved = true;
        const auto snapshot = GPlatform::SlicingBackend::instance().configSnapshot();
        bindingsPublished = snapshot && snapshot->value("filament_map") == std::optional<std::string>("1,2,3,4,5,6");
        platesPublished = true;
        for (size_t i = 0; i < beds.size(); ++i)
            platesPublished = platesPublished &&
                QJsonDocument::fromJson(QByteArray::fromStdString(beds[i]->getProjectSemantics())).object() == expected[i];
        partsPreserved = true;
        for (size_t i = 0; i < parts.size(); ++i)
            partsPreserved = partsPreserved && parts[i]->getProjectSemantics() == partSemantics[i];
    }, Qt::DirectConnection);
    const auto disconnectPublication = qScopeGuard([&] { QObject::disconnect(publication); });
    require(selectMachineAndWait(*bridge, "P3", "0.4"), "Cannot switch imported project to P3");
    require(publicationObserved && bindingsPublished, "P3 did not publish its six physical material bindings");
    require(platesPublished, "Not all plate mappings were synchronized, or unrelated semantics changed");
    require(partsPreserved, "Machine switch changed part/modifier settings");
    QObject::disconnect(publication);
    auto illegal = expected.front();
    auto illegalSettings = illegal["settings"].toObject();
    illegalSettings["filament_map"] = "7,2,3,4,5,6";
    illegalSettings["filament_map_mode"] = "Manual";
    illegal["settings"] = illegalSettings;
    const auto illegalPayload = QJsonDocument(illegal).toJson(QJsonDocument::Compact).toStdString();
    beds.front()->setProjectSemantics(illegalPayload);
    require(bridge->selectProcessPreset(bridge->selectedProcessPresetId()), "Cannot refresh current process preset");
    require(beds.front()->getProjectSemantics() == illegalPayload,
            "Unchanged material domain silently repaired an explicit illegal plate mapping");
    require(parts.size() >= 2 && parts.front()->object(), "Slot cleanup requires an object with parts");
    const auto owner = parts.front()->object();
    {
        TransactionGuard edit("Set test material bindings");
        owner->setDefaultFilamentSlot(6);
        parts.front()->setDefaultFilamentSlot(6);
        parts.front()->setFilamentBindingMode(int(ModelFilamentBindingMode::ExplicitSlot));
        parts.back()->setDefaultFilamentSlot(1);
        parts.back()->setFilamentBindingMode(int(ModelFilamentBindingMode::ExplicitSlot));
        edit.commit();
    }
    auto& history = TransactionManager::instance();
    const auto undoCount = history.getUndoStackSize();
    require(bridge->setFilamentColor(0, QColor("#33aa55")), "Cannot set P3's remembered color");
    auto sequencePlate = expected.front();
    auto sequenceSettings = sequencePlate["settings"].toObject();
    sequenceSettings["first_layer_print_sequence"] = "2,1,3,4,5,6";
    sequenceSettings["filament_map"] = "1,1,1,1,1,1";
    sequenceSettings["filament_map_mode"] = "Manual";
    sequencePlate["settings"] = sequenceSettings;
    beds.front()->setProjectSemantics(QJsonDocument(sequencePlate).toJson(QJsonDocument::Compact).toStdString());
    auto incompleteSequencePlate = expected.back();
    auto incompleteSequenceSettings = incompleteSequencePlate["settings"].toObject();
    incompleteSequenceSettings["first_layer_print_sequence"] = "6,5";
    incompleteSequencePlate["settings"] = incompleteSequenceSettings;
    beds.back()->setProjectSemantics(QJsonDocument(incompleteSequencePlate).toJson(QJsonDocument::Compact).toStdString());

    // AD5X is single-extruder multi-material. Orca only prunes the model's
    // slot assignments on a tool count change to a non-SEMM machine.
    require(selectMachineAndWait(*bridge, "Flashforge Adventurer 5M Pro", "0.4"), "Cannot switch to the single-tool fixture");
    require(bridge->selectedMachineModelId() == "Flashforge Adventurer 5M Pro",
            "The single-tool switch did not complete");
    require(owner->getDefaultFilamentSlot() == 1 &&
            parts.front()->getFilamentBindingMode() == int(ModelFilamentBindingMode::InheritObject) &&
            parts.back()->getFilamentBindingMode() == int(ModelFilamentBindingMode::ExplicitSlot) &&
            parts.back()->getDefaultFilamentSlot() == 1, "Switch must clear only expired slot assignments");
    require(history.getUndoStackSize() == undoCount, "Printer switch changed document undo history");
    const auto singleToolPlate = QJsonDocument::fromJson(QByteArray::fromStdString(beds.front()->getProjectSemantics()))
        .object()["settings"].toObject();
    require(singleToolPlate["first_layer_print_sequence"].toString() == "1",
            "Printer switch did not remove expired slots from the first layer print order");
    const auto secondPlate = QJsonDocument::fromJson(QByteArray::fromStdString(beds.back()->getProjectSemantics()))
        .object()["settings"].toObject();
    require(secondPlate["first_layer_print_sequence"] == QJsonValue(QStringLiteral("")),
            "Printer switch invented a first-layer slot after pruning an incomplete print order");
    require(!singleToolPlate.contains("filament_map") &&
            singleToolPlate["filament_map_mode"].toString() == "Auto For Flush",
            "Printer switch did not reset a valid manual map for a single tool");
    const auto singleTool = GPlatform::SlicingBackend::instance().activeConfigView();
    const auto savedColor = QColor("#33aa55");
    const auto isSavedColor = [&](const libslicer::FilamentSlotInfo& slot) {
        return slot.color.red == savedColor.red() && slot.color.green == savedColor.green() &&
            slot.color.blue == savedColor.blue();
    };
    require(singleTool && !singleTool->filament_slots.empty() && !isSavedColor(singleTool->filament_slots.front()),
            "Switch copied P3's color onto the other printer");
    require(selectMachineAndWait(*bridge, "P3", "0.4"), "Cannot restore remembered P3 configuration");
    const auto p3 = GPlatform::SlicingBackend::instance().activeConfigView();
    require(p3 && !p3->filament_slots.empty() && isSavedColor(p3->filament_slots.front()),
            "Returning to P3 did not restore its color");
    require(selectMachineAndWait(*bridge, "Flashforge AD5X", "0.4"), "Cannot return to ordinary machine");
    for (const auto& bed : beds) {
        auto semantics = QJsonDocument::fromJson(QByteArray::fromStdString(bed->getProjectSemantics())).object();
        auto settings = semantics["settings"].toObject();
        settings["filament_map"] = "1";
        settings["filament_map_mode"] = "Manual";
        semantics["settings"] = settings;
        bed->setProjectSemantics(QJsonDocument(semantics).toJson(QJsonDocument::Compact).toStdString());
    }
    for (const auto count : {4, 2}) {
        require(bridge->setFilamentSlotCount(count), "Cannot resize ordinary material slots");
        for (const auto& bed : beds) {
            const auto settings = QJsonDocument::fromJson(QByteArray::fromStdString(bed->getProjectSemantics())).object()["settings"].toObject();
            require(settings["filament_map"].toString() == (count == 4 ? "1,1,1,1" : "1,1") &&
                    settings["filament_map_mode"].toString() == "Manual" && settings["sparse_infill_density"].toString() == "23%",
                    "Slot resize failed to preserve and resize both manual plate mappings");
        }
    }
    owner->setDefaultFilamentSlot(2);
    parts.front()->setDefaultFilamentSlot(2);
    parts.front()->setFilamentBindingMode(int(ModelFilamentBindingMode::ExplicitSlot));
    require(selectMachineAndWait(*bridge, "CFSYS Alpha500 Printer", "0.4") &&
            bridge->selectedMachineModelId() == "CFSYS Alpha500 Printer",
            "Cannot switch the two-slot thermoplastic palette to Alpha500");
    require(owner->getDefaultFilamentSlot() == 2 &&
            parts.front()->getFilamentBindingMode() == int(ModelFilamentBindingMode::ExplicitSlot) &&
            parts.front()->getDefaultFilamentSlot() == 2 &&
            parts.back()->getFilamentBindingMode() == int(ModelFilamentBindingMode::ExplicitSlot) &&
            parts.back()->getDefaultFilamentSlot() == 1,
            "Switching printers changed an in-range model binding");
    std::cout << "all imported plates: synchronous P3 bindings, add/remove slots and local semantics preserved\n";
}

void checkPrinterSwitchSaveAndCancel() {
    auto* bridge = SliceSettingsBridge::instance();
    auto& backend = GPlatform::SlicingBackend::instance();
    require(selectMachineAndWait(*bridge, "P3", "0.4") && bridge->selectedMachineModelId() == "P3",
            "Cannot activate P3 for the save/cancel check");
    require(bridge->selectProcessPreset("0.20mm Standard @P3"), "Cannot select the save/cancel process baseline");
    bridge->setSetting("printable_height", 180);
    bridge->setSetting("initial_layer_line_width", QStringLiteral("165%"));
    const auto before = backend.configSnapshot();
    const auto revision = backend.configurationRevision();
    const auto undoCount = TransactionManager::instance().getUndoStackSize();
    require(before && before->value("printable_height") == "180" &&
            before->value("initial_layer_line_width") == "165%", "Cannot edit the source presets");

    QStringList prompts;
    const auto connection = QObject::connect(bridge, &SliceSettingsBridge::printerSwitchDecisionRequested, bridge,
        [&](const QVariantMap& preset) { prompts.push_back(preset.value("name").toString()); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    require(bridge->selectMachine("Flashforge Adventurer 5M Pro", "0.4") && waitForMachinePreparation(*bridge) && prompts.size() == 1,
            "Printer switch did not ask about the edited machine");
    const QString savedName = QStringLiteral("Acceptance P3 saved before cancel");
    bridge->resolvePrinterSwitch("save", savedName);
    require(prompts.size() == 2, "Saving did not advance to the edited process preset");
    const auto printerPresets = backend.printerPresets("P3", "0.4");
    require(std::any_of(printerPresets.begin(), printerPresets.end(),
                [&](const auto& preset) { return preset.id == savedName.toStdString(); }),
            "The saved preset was not available on disk before the switch");
    bridge->resolvePrinterSwitch("cancel");
    const auto after = backend.configSnapshot();
    const auto active = backend.activeConfigView();
    require(bridge->selectedMachineModelId() == "P3" && backend.configurationRevision() > revision &&
            active && active->selection.printer_preset_id == savedName.toStdString() &&
            after && after->value("printable_height") == "180" &&
            after->value("initial_layer_line_width") == "165%" &&
            TransactionManager::instance().getUndoStackSize() == undoCount,
            "Cancelling did not retain the saved printer and unsaved process on the source");

    auto savedSelections = readSlicerSelectionTestFile();
    auto savedPrinters = savedSelections.value("printers").toObject();
    savedPrinters.remove("P3");
    savedSelections["printers"] = savedPrinters;
    require(writeSlicerSelectionTestFile(savedSelections), "Cannot clear remembered P3 settings");
    require(bridge->selectMachine("P3", "0.4", {}, "P3 0.4 nozzle") && waitForMachinePreparation(*bridge) && prompts.size() == 3,
            "Switching to a compatible P3 preset did not ask about the edited process");
    bridge->resolvePrinterSwitch("cancel");
    const auto compatible = backend.activeConfigView();
    const auto compatibleConfig = backend.configSnapshot();
    require(compatible && compatible->selection.printer_preset_id == "P3 0.4 nozzle" &&
            compatibleConfig && compatibleConfig->value("initial_layer_line_width") == "165%",
            "Switching to a compatible printer with no memory lost the edited process");

    bridge->setSetting("printable_height", 190);
    require(bridge->selectMachine("P3", "0.4", {}, savedName) && waitForMachinePreparation(*bridge) && prompts.size() == 4,
            "Switching to the overwrite target did not ask about the edited printer");
    const auto status = bridge->printerSwitchPresetNameStatus(savedName);
    require(status.value("valid").toBool() && !status.value("message").toString().isEmpty(),
            "The existing writable target did not show the overwrite warning");
    bridge->resolvePrinterSwitch("save", savedName);
    require(prompts.size() == 5 && prompts.last() == "0.20mm Standard @P3",
            "Saving over the target skipped the edited process prompt");
    const auto savedRevision = backend.configurationRevision();
    bridge->resolvePrinterSwitch("discard");
    const auto overwritten = backend.activeConfigView();
    require(overwritten && overwritten->selection.printer_preset_id == savedName.toStdString() &&
            overwritten->revision > savedRevision,
            "The switch did not finish after the remaining decision");
}

void checkPrinterSwitchProcessSelectionMemory(SliceSettingsBridge& bridge) {
    const QString standard = QStringLiteral("0.20mm Standard @P3");
    const QString switchSave = QStringLiteral("Acceptance P3 switch save");
    const QString directSave = QStringLiteral("Acceptance P3 direct save");
    const QString alpha = QStringLiteral("CFSYS Alpha500 Printer");
    const auto rememberedProcess = [] {
        return readSlicerSelectionTestFile().value("printers").toObject().value("P3").toObject()
            .value("0.4").toObject().value("P3 0.4 nozzle").toObject().value("process").toString();
    };
    require(selectMachineAndWait(bridge, "P3", "0.4") && bridge.selectProcessPreset(standard),
            "Cannot select the standard P3 process");
    bridge.setSetting("initial_layer_line_width", QStringLiteral("165%"));
    QStringList prompts;
    const auto connection = QObject::connect(&bridge, &SliceSettingsBridge::printerSwitchDecisionRequested, &bridge,
        [&](const QVariantMap& preset) { prompts.push_back(preset.value("name").toString()); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    require(bridge.selectMachine(alpha, "0.4") && waitForMachinePreparation(bridge) && prompts == QStringList{standard},
            "Switching to Alpha500 did not ask about the edited P3 process");
    bridge.resolvePrinterSwitch("save", switchSave);
    require(bridge.selectedMachineModelId() == alpha && rememberedProcess() == standard,
            "Saving in the switch dialog overwrote the source printer's remembered process");
    require(selectMachineAndWait(bridge, "P3", "0.4") && bridge.selectedProcessPresetId() == standard &&
                bridge.getSetting("initial_layer_line_width").toString() == "0.45",
            "Returning to P3 did not restore the standard process and its original width");
    require(bridge.selectProcessPreset(switchSave) && bridge.getSetting("initial_layer_line_width").toString() == "165%",
            "The new process did not retain the width saved from the switch dialog");

    bridge.setSetting("initial_layer_line_width", QStringLiteral("170%"));
    require(bridge.savePreset("process", -1, bridge.configurationRevisionToken(), true, directSave,
                false, false).value("valid").toBool(),
            "Cannot explicitly save a new process on P3");
    require(selectMachineAndWait(bridge, alpha, "0.4") && selectMachineAndWait(bridge, "P3", "0.4") &&
                prompts == QStringList{standard} && rememberedProcess() == directSave &&
                bridge.selectedProcessPresetId() == directSave &&
                bridge.getSetting("initial_layer_line_width").toString() == "170%",
            "Clean switching did not remember the process saved explicitly on P3");

    require(bridge.selectProcessPreset(standard), "Cannot restore the standard P3 process");
    bridge.setSetting("initial_layer_line_width", QStringLiteral("160%"));
    const int materialSlot = 1;
    const QString flowKey = QStringLiteral("filament_flow_ratio");
    const auto filamentFlow = [&] {
        return bridge.filamentSlotSettings(materialSlot).value(flowKey).toMap().value("value").toDouble();
    };
    const auto flow = filamentFlow();
    require(flow > 0 && bridge.saveFilamentSlotSettings(materialSlot, bridge.configurationRevisionToken(),
                {{flowKey, flow + .01}}).isEmpty(), "Cannot edit the source filament for the cancellation check");
    prompts.clear();
    require(bridge.selectMachine(alpha, "0.4") && waitForMachinePreparation(bridge) && prompts == QStringList{standard},
            "The process was not the first printer-switch decision");
    const QString savedBeforeCancel = QStringLiteral("Acceptance P3 process saved before cancellation");
    bridge.resolvePrinterSwitch("save", savedBeforeCancel);
    require(prompts.size() == 2 && rememberedProcess() == standard,
            "The source process was remembered before the remaining filament decision");
    bridge.resolvePrinterSwitch("cancel");
    require(bridge.selectedMachineModelId() == "P3", "Cancelling the filament decision did not stay on P3");
    require(bridge.selectedProcessPresetId() == savedBeforeCancel && rememberedProcess() == savedBeforeCancel &&
                bridge.getSetting("initial_layer_line_width").toString() == "160%",
            "Cancelling did not retain the saved process as the active and remembered P3 selection");
    require(std::abs(filamentFlow() - flow - .01) < 1e-7, "Cancelling discarded the unsaved source filament edit");
}

const auto projectCollisionName = QStringLiteral("0.20mm Standard @MyKlipper(111.3mf)");

QString projectCollisionFile(const QString& configDirectory) {
    return configDirectory + QStringLiteral("/user/CFSYS/process/") + projectCollisionName + ".json";
}

void writeUserPresetFixtures(const QString& configDirectory) {
    const auto processDirectory = configDirectory + QStringLiteral("/user/P3/process");
    require(QDir().mkpath(processDirectory + QStringLiteral("/base")), "Cannot create user preset fixture directory");
    const auto write = [](const QString& path, const QJsonObject& fields) {
        QFile file(path);
        const auto json = QJsonDocument(fields).toJson();
        require(file.open(QIODevice::WriteOnly) && file.write(json) == json.size(), "Cannot write user preset fixture");
    };
    write(processDirectory + QStringLiteral("/base/Acceptance root.json"),
          {{"name", "Acceptance root"}, {"from", "User"}, {"version", "2.0.0.5"},
           {"inherits", ""}, {"print_settings_id", "Acceptance root"}, {"layer_height", "0.2"},
           {"initial_layer_line_width", "0.5"}, {"compatible_printers", QJsonArray{"P3 0.4 nozzle"}}});
    write(processDirectory + QStringLiteral("/Acceptance child.json"),
          {{"name", "Acceptance child"}, {"from", "User"}, {"version", "2.0.0.5"},
           {"inherits", "Acceptance root"}, {"print_settings_id", "Acceptance child"}});
    const auto collisionPath = projectCollisionFile(configDirectory);
    require(QDir().mkpath(QFileInfo(collisionPath).path()), "Cannot create CFSYS preset fixture directory");
    write(collisionPath, {{"name", projectCollisionName}, {"from", "User"}, {"version", "2.0.0.5"},
           {"inherits", "CCF&CIRON @CFSYS"}, {"print_settings_id", projectCollisionName},
           {"initial_layer_line_width", "0.62"}});
}

void checkSavedRootUpdatesChildPreset(SliceSettingsBridge& bridge) {
    auto& backend = GPlatform::SlicingBackend::instance();
    require(selectMachineAndWait(bridge, "P3", "0.4") && bridge.selectProcessPreset("Acceptance child"),
            "Cannot select the original inherited user preset");
    const auto original = backend.configSnapshot();
    require(original && original->value("initial_layer_line_width") == "0.5",
            "Child did not load its original inherited value");
    require(bridge.selectProcessPreset("Acceptance root"), "Cannot select the user root preset");
    bridge.setSetting("initial_layer_line_width", QStringLiteral("165%"));

    QStringList prompts;
    const auto connection = QObject::connect(&bridge, &SliceSettingsBridge::printerSwitchDecisionRequested, &bridge,
        [&](const QVariantMap& preset) { prompts.push_back(preset.value("name").toString()); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    require(bridge.selectMachine("Flashforge AD5X", "0.4") && waitForMachinePreparation(bridge) && prompts == QStringList{"Acceptance root"},
            "Printer switch did not ask about the edited user root");
    bridge.resolvePrinterSwitch("save");
    require(bridge.selectedMachineModelId() == "Flashforge AD5X", "Saving the user root did not complete the switch");
    require(selectMachineAndWait(bridge, "P3", "0.4") && bridge.selectProcessPreset("Acceptance child"),
            "Cannot reselect the child preset in the same session");
    const auto refreshed = backend.configSnapshot();
    require(refreshed && refreshed->value("initial_layer_line_width") == "165%",
            "Cached child retained the original value after saving its root");
    require(selectMachineAndWait(bridge, "Flashforge AD5X", "0.4") && bridge.selectedMachineModelId() == "Flashforge AD5X",
            "Cannot return to the integration fixture printer");
}

void checkProjectPresetSaveAndReselect(SliceSettingsBridge& bridge) {
    auto& backend = GPlatform::SlicingBackend::instance();
    const auto path = QStringLiteral(PRINTER_SWITCH_PROJECT);
    const auto originalFile = bytes(path);
    const auto collisionPath = projectCollisionFile(qEnvironmentVariable("GPLATFORM_SLICER_CONFIG_DIR"));
    const auto originalUserPreset = bytes(collisionPath);
    importAndWait(path, "project");
    const auto source = backend.activeConfigView();
    const auto config = backend.configSnapshot();
    require(source && config && config->value("initial_layer_line_width") == "180%",
            "The original MyKlipper project was not opened with its project process");
    const auto& selection = source->selection;
    const auto model = QString::fromStdString(selection.machine_model_id);
    const auto variant = QString::fromStdString(selection.machine_variant_id);
    const auto printer = QString::fromStdString(selection.printer_preset_id);
    const auto process = QString::fromStdString(selection.process_preset_id);
    require(process == "0.20mm Standard @MyKlipper-1(111.3mf)",
            "Orca did not allocate a separate name for the conflicting project process at import");
    bridge.setSetting("initial_layer_line_width", QStringLiteral("165%"));
    QVariantMap prompt;
    const auto connection = QObject::connect(&bridge, &SliceSettingsBridge::printerSwitchDecisionRequested, &bridge,
        [&](const QVariantMap& preset) { prompt = preset; });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    require(bridge.selectMachine("CFSYS Alpha500 Printer", "0.4") && waitForMachinePreparation(bridge) &&
            prompt.value("name").toString() == process && !prompt.value("saveAs").toBool(),
            "An existing project preset should be saved under its current name");
    bridge.resolvePrinterSwitch("save");
    require(bridge.selectedMachineModelId() == "CFSYS Alpha500 Printer",
            "Saving the MyKlipper project preset did not complete the switch");
    require(bridge.selectProcessPreset(projectCollisionName), "The installed process is unavailable on Alpha500");
    const auto installed = backend.configSnapshot();
    require(installed && installed->value("initial_layer_line_width") == "0.62",
            "The installed process picked up the project edit");
    bool projectPrinterOffered = false;
    for (const auto& option : bridge.machineModels()) {
        const auto machine = option.toMap();
        if (machine.value("id").toString() != model) continue;
        for (const auto& item : machine.value("variants").toList()) {
            const auto nozzle = item.toMap();
            if (nozzle.value("id").toString() == variant && nozzle.value("printerPresetId").toString() == printer)
                projectPrinterOffered = true;
        }
    }
    require(projectPrinterOffered && selectMachineAndWait(bridge, model, variant, {}, printer) &&
            bridge.selectedMachineModelId() == model, "Cannot reselect the saved project printer");
    const auto projectMachine = backend.activeProjectMachine();
    require(projectMachine && projectMachine->project_local, "The reselected printer lost its project scope");
    require(bridge.selectedProcessPresetId() == process || bridge.selectProcessPreset(process),
            "The saved process is unavailable after reselecting its project printer");
    const auto saved = backend.configSnapshot();
    require(saved && saved->value("initial_layer_line_width") == "165%" && bytes(path) == originalFile &&
            bytes(collisionPath) == originalUserPreset,
            "The saved project process lost its edit or changed either source file");
    importAndWait(path, "project");
    const auto reopened = backend.configSnapshot();
    require(reopened && reopened->value("initial_layer_line_width") == "180%",
            "Reopening the original 3MF retained the previous project's saved process");
}

void checkP3PaletteSources() {
    auto* bridge = SliceSettingsBridge::instance();
    auto& backend = GPlatform::SlicingBackend::instance();
    const auto discard = QObject::connect(bridge, &SliceSettingsBridge::printerSwitchDecisionRequested,
        bridge, [bridge](const QVariantMap&) { bridge->resolvePrinterSwitch("discard"); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(discard); });
    const auto palette = [&] {
        const auto config = backend.configSnapshot();
        return config ? QString::fromStdString(config->value("filament_colour").value_or("")).toUpper() : QString{};
    };
    const QString defaults = "#F28E2B;#4E79A7;#59A14F;#B07AA1;#EDC948;#E15759";
    const QString custom = "#102030FF;#102030FF;#102030FF;#102030FF;#102030FF;#102030FF";
    const auto rememberedPalette = [](const QString& model, const QString& preset) {
        return readSlicerSelectionTestFile().value("printers").toObject().value(model).toObject()
            .value("0.4").toObject().value(preset).toObject().value("settings").toObject().value("filament_colour");
    };
    const auto selectOther = [&] {
        require(selectMachineAndWait(*bridge, "Flashforge AD5X", "0.4") &&
                bridge->selectedMachineModelId() == "Flashforge AD5X", "Cannot switch from P3");
    };
    const auto selectP3 = [&] {
        require(selectMachineAndWait(*bridge, "P3", "0.4") && bridge->selectedMachineModelId() == "P3",
                "Cannot switch to P3");
    };
    selectOther();
    auto memory = readSlicerSelectionTestFile();
    auto printers = memory.value("printers").toObject();
    printers.remove("P3");
    memory["printers"] = printers;
    require(writeSlicerSelectionTestFile(memory), "Cannot clear P3 preference fixture");
    selectP3();
    require(palette() == defaults, "P3 defaults did not use the six physical tool colors");
    for (int slot = 0; slot < 6; ++slot)
        require(bridge->setFilamentColor(slot, QColor("#102030")), "Cannot set a personal P3 color");
    require(palette() == custom, qPrintable("Personal P3 editing produced " + palette()));
    require(rememberedPalette("P3", "P3 0.4 nozzle").toString().toUpper() == custom,
            qPrintable("Personal P3 color was not saved: " +
                       rememberedPalette("P3", "P3 0.4 nozzle").toString()));
    selectOther();
    selectP3();
    require(palette() == custom, qPrintable("P3 overwrote a remembered same-color palette: " + palette()));
    importAndWait("../imported/p3-short-ring/4444444-p3-56mm.3mf", "project");
    require(palette() == "#FFFFFF;#80FF80;#0080FF;#FFAD5B;#737373;#FFFFFF",
            "Opening a P3 project replaced the project's colors with preset colors");
    require(bridge->setFilamentColor(0, QColor("#335577")), "Cannot change the opened project's first color");
    selectOther();
    selectP3();
    require(palette() == custom, "The opened project's colors overwrote the preset palette");

    selectOther();
    const QString ad5xPreset = "Flashforge AD5X 0.4 nozzle";
    const auto ad5xColors = rememberedPalette("Flashforge AD5X", ad5xPreset);
    require(ad5xColors.isString(), "The AD5X preset has no remembered palette");
    const auto ad5xSlots = bridge->filamentSlots().size();
    importAndWait("../imported/printer-preset-switch/111.3mf", "geometry");
    require(bridge->filamentSlots().size() > ad5xSlots, "Geometry import did not exercise palette expansion");
    selectP3();
    require(rememberedPalette("Flashforge AD5X", ad5xPreset) == ad5xColors,
            "Geometry import wrote its expanded palette into the printer preset");

    const auto restoreStartup = [] {
        auto future = SliceSettingsBridge::prepareStartupConfiguration();
        future.waitForFinished();
        return future.result();
    };
    memory = readSlicerSelectionTestFile();
    memory["active"] = QJsonObject{{"model", "P3"}, {"variant", "0.4"}, {"machine", "Deleted P3 preset"}};
    require(writeSlicerSelectionTestFile(memory), "Cannot seed deleted P3 preset");
    const auto restored = restoreStartup();
    require(restored && restored.view.selection.printer_preset_id == "P3 0.4 nozzle" && palette() == custom,
            "Startup wrote a deleted P3 preset's colors into the system preset");

    selectOther();
    require(bridge->setFilamentColor(0, QColor("#123456")), "Cannot save an AD5X color");
    memory = readSlicerSelectionTestFile();
    memory["active"] = QJsonObject{{"model", "Removed printer"}, {"variant", "0.4"}, {"machine", "Removed preset"}};
    require(writeSlicerSelectionTestFile(memory), "Cannot seed removed printer");
    const auto fallback = restoreStartup();
    require(fallback && fallback.view.selection.machine_model_id == "Flashforge AD5X" &&
            palette().startsWith("#123456"), "Startup ignored the fallback printer's own colors");
    std::cout << "P3 colors: defaults, personal memory, import isolation and startup fallback\n";
}

void checkContextFileMenus() {
    // User-facing context contract: file commands target the clicked context
    // directly; object menus must not expose scene/project replacement actions.
    const std::map<QString,QSet<QString>> expected{
        {"NoSelection", {"model.export.plate.stl.choose", "model.export.plate.3mf.choose"}},
        {"SingleModel", {"model.export.selection.stl.choose", "model.export.selection.3mf.choose"}},
        {"MultipleModels", {"model.export.selection.stl.choose", "model.export.selection.stlIndividual.choose", "model.export.selection.3mf.choose"}},
        {"ModelPart", {"model.export.owner.stl.choose", "model.export.owner.3mf.choose"}}
    };
    for (const auto& [context, exports] : expected) {
        const auto* group=MenuData::getInstance()->getGroup(context,"normal");
        require(group,"Missing model context menu");
        QSet<QString> actual;int imports=0;
        std::function<void(TMenuItem*,int)> inspect=[&](TMenuItem* item,int depth) {
            const auto action=item->actionCode();
            require(action!="project.open.choose","Open Project belongs to the top File menu");
            if(action=="model.import.choose") {
                require(context=="NoSelection" && depth==1,"Import must only appear directly in the blank-area menu");
                ++imports;
            }
            if(action.startsWith("model.export.")) {
                require(depth==1 && !item->isMenu() && item->getItems().empty(),"Context export requires a direct command, not nested menus");
                require(!actual.contains(action),"Duplicate context export command");actual.insert(action);
            }
            for(auto* child:item->getItems())inspect(child,depth+1);
        };
        for(auto* item:group->items())inspect(item,1);
        require(actual==exports,"Context exports target the wrong selection/plate/owner or omit a format");
        require(imports==(context=="NoSelection"?1:0),"Incorrect import entry for the current context");
    }
}

QVariantMap runExport(const QString& action, const QVariantMap& params,
                      const std::function<void()>& afterCapture = {}) {
    auto* actions=ActionManager::getInstance();
    QVariantMap terminal;QString id;bool cleaned=false;
    const auto cleanupConnection=QObject::connect(actions,&ActionManager::actionCompleted,actions,[&](const QString& completed,bool){if(completed=="ModelFileExportHandler")cleaned=true;});
    const auto cleanupDisconnect=qScopeGuard([&]{QObject::disconnect(cleanupConnection);});
    const auto connection=QObject::connect(actions,&ActionManager::invocationCompleted,actions,[&](const QString& completed,const QVariantMap& outcome){if(completed==id)terminal=outcome;});
    const auto disconnect=qScopeGuard([&]{QObject::disconnect(connection);});
    const auto receipt=actions->invokeActionByAI(action,params);id=receipt.value("invocationId").toString();
    require(receipt.value("accepted").toBool() && receipt.value("success").toBool(),qPrintable(action+": "+receipt.value("error").toString()));
    if (afterCapture) afterCapture();
    require(QTest::qWaitFor([&]{return cleaned && !terminal.empty() && !TaskStateNotifier::instance()->isBusy();},20000),"Export action did not reach its terminal outcome");
    return terminal;
}

void rewritePlateFixture(const QString& destination, const std::function<void(QByteArray&)>& edit) {
    const auto source = bytes(QStringLiteral(THREE_MF_FIXTURES) + "/complete-project.3mf");
    mz_zip_archive reader{};
    require(mz_zip_reader_init_mem(&reader, source.constData(), source.size(), 0), "Open native fixture ZIP");
    const auto endRead = qScopeGuard([&] { mz_zip_reader_end(&reader); });
    mz_zip_archive writer{};
    require(mz_zip_writer_init_file(&writer, QFile::encodeName(destination).constData(), 0), "Create legacy ZIP");
    const auto endWrite = qScopeGuard([&] { mz_zip_writer_end(&writer); });
    bool edited = false;
    for (mz_uint index = 0; index < mz_zip_reader_get_num_files(&reader); ++index) {
        mz_zip_archive_file_stat entry{};
        require(mz_zip_reader_file_stat(&reader, index, &entry), "Read native fixture ZIP entry");
        if (QByteArray(entry.m_filename) != "Metadata/model_settings.config") {
            require(mz_zip_writer_add_from_zip_reader(&writer, &reader, index), "Copy native fixture ZIP entry");
            continue;
        }
        size_t size = 0;
        auto* data = mz_zip_reader_extract_to_heap(&reader, index, &size, 0);
        require(data, "Extract native fixture plate metadata");
        const auto freeData = qScopeGuard([&] { mz_free(data); });
        QByteArray xml(static_cast<const char*>(data), qsizetype(size));
        edit(xml);
        require(mz_zip_writer_add_mem(&writer, entry.m_filename, xml.constData(), xml.size(), 0), "Write independent plate metadata");
        edited = true;
    }
    require(edited && mz_zip_writer_finalize_archive(&writer), "Finalize edited 3MF fixture");
}

void copyLegacyLockFixture(const QString& destination) {
    rewritePlateFixture(destination, [](QByteArray& xml) {
        const QByteArray lock = "<metadata key=\"locked\" value=\"false\"/>";
        require(xml.count(lock) == 2, "Expected two native lock fields");
        xml.replace(lock, "");
    });
}

void checkPlateLock3MF() {
    QTemporaryDir directory;
    require(directory.isValid(), "Create plate-lock 3MF fixture directory");
    const auto legacy = directory.filePath("legacy.3mf");
    copyLegacyLockFixture(legacy);
    importAndWait(legacy, "project");
    const auto beds = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    const auto models = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    require(beds.size() == 2 && models.size() == 2 && !beds[0]->getLocked() && !beds[1]->getLocked(),
            "Native project without lock fields did not open with both plates unlocked");
    auto* actions = ActionManager::getInstance();
    const auto activate = [&](const auto& bed) {
        require(actions->invokeActionWithReceipt("plate.activate", {{"printBedId", bed->getDBInstanceID().toQString()}})
                    .value("success").toBool() && configurationActivePlate() == bed->getDBInstanceID(), "Activate 3MF fixture plate");
    };
    const auto toggle = [&](const auto& bed) {
        require(actions->invokeActionWithReceipt("plate.toggle_lock", {{"printBedId", bed->getDBInstanceID().toQString()}})
                    .value("success").toBool() && bed->getLocked(), "Lock 3MF fixture plate");
    };
    activate(beds[0]);
    toggle(beds[1]);
    require(actions->invokeActionWithReceipt("plate.add", {{"printBedId", beds[1]->getDBInstanceID().toQString()}})
                .value("success").toBool(), "Add empty plate from the locked source");
    const auto all = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    require(all.size() == 3 && !all.back()->getLocked(), "Adding from a locked source created a locked plate");
    toggle(all.back());
    activate(beds[0]);
    auto& backend = GPlatform::SlicingBackend::instance();
    const auto inspect = [&](const QString& name, std::initializer_list<bool> expected) {
        const auto result = backend.readProject({directory.filePath(name).toStdString(), libslicer::ProjectReadMode::Project});
        require(result && result.scene && result.scene->plates.size() == expected.size(), "Native 3MF plate count changed");
        require(std::equal(expected.begin(), expected.end(), result.scene->plates.begin(),
            [](bool lock, const auto& plate) { return lock == plate.locked; }), "Native 3MF lock bits did not match real plate order");
    };
    const auto save = directory.filePath("locked.3mf");
    require(runExport("project.save", {{"filePath", save}}).value("success").toBool(), "Save mixed lock states");
    inspect("locked.3mf", {false,true,true});
    const auto secondId = models[1]->getDBInstanceID().toQString();
    require(runExport("model.export", {{"filePath", directory.filePath("plate.3mf")}, {"format", "3mf"},
        {"scope","plate"}, {"printBedId",beds[1]->getDBInstanceID().toQString()}, {"modelIds",QVariantList{secondId}}})
        .value("success").toBool(), "Export the locked non-active plate");
    inspect("plate.3mf", {true});
    SelectionBridge::instance()->setSelectedObjects({models[1]->getDBInstanceID()});
    require(runExport("model.export", {{"filePath", directory.filePath("selection.3mf")}, {"format", "3mf"}, {"scope","selection"}})
        .value("success").toBool(), "Export selection on another locked plate");
    inspect("selection.3mf", {true});
    importAndWait(save, "project");
    const auto reopened = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    require(reopened.size() == 3 && !reopened[0]->getLocked() && reopened[1]->getLocked() && reopened[2]->getLocked(),
            "Project open did not restore per-plate lock flags including the empty plate");
    const auto reopenedModels = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    require(reopenedModels.size() == 2 && std::none_of(reopenedModels.begin(), reopenedModels.end(), [&](const auto& model) {
        return model->getParentPrintBedDBId() == reopened[2]->getDBInstanceID(); }), "Locked empty plate gained a model");
    for (const auto& bed : {reopened[0], reopened[1]}) {
        activate(bed);
        const bool original = bed->getLocked();
        const auto modelCount = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB).size();
        importAndWait(directory.filePath(original ? "selection.3mf" : "plate.3mf"), "geometry");
        const auto appended = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
        require(appended.size() == modelCount + 1 && appended.back()->getParentPrintBedDBId() == bed->getDBInstanceID() &&
                bed->getLocked() == original, "Geometry import changed its existing target plate or lock state");
    }
    std::cout << "Native 3MF lock bits passed for legacy, mixed project, empty plate, single plate, selection and geometry import\n";
}

void checkPlateName3MF() {
    QTemporaryDir directory;
    require(directory.isValid(), "Create isolated 3MF name fixtures");
    auto& backend = GPlatform::SlicingBackend::instance();
    auto* actions = ActionManager::getInstance();
    const auto read = [&](const QString& path, bool configured = true) {
        const auto result = backend.readProject({path.toStdString(), libslicer::ProjectReadMode::Project});
        require(result && result.scene && !result.scene->plates.empty() && result.load_config == configured,
                "SDK did not accept the expected 3MF configuration mode");
        return result.scene;
    };
    const auto names = [&] {
        std::vector<std::string> result;
        for (const auto& bed : objects<PrintBedDB>(TypeID::PRINT_BED_DB)) result.push_back(bed->getPlateName());
        return result;
    };
    const auto nativeNames = [&](const QString& path) {
        const auto archive = bytes(path);
        mz_zip_archive zip{};
        require(mz_zip_reader_init_mem(&zip, archive.constData(), archive.size(), 0), "Read saved 3MF ZIP");
        const auto close = qScopeGuard([&] { mz_zip_reader_end(&zip); });
        size_t size = 0;
        auto* member = mz_zip_reader_extract_file_to_heap(&zip, "Metadata/model_settings.config", &size, 0);
        require(member, "Read saved native name metadata");
        const auto release = qScopeGuard([&] { mz_free(member); });
        QXmlStreamReader reader(QByteArray(static_cast<const char*>(member), qsizetype(size)));
        std::vector<std::string> result;
        while (!reader.atEnd()) {
            if (reader.readNext() == QXmlStreamReader::StartElement && reader.name() == u"metadata" &&
                reader.attributes().value(u"key") == u"plater_name")
                result.push_back(reader.attributes().value(u"value").toString().toStdString());
        }
        require(!reader.hasError(), "Native export did not produce valid XML");
        return result;
    };
    const auto legacy = directory.filePath("absent-and-empty.3mf");
    rewritePlateFixture(legacy, [](QByteArray& xml) {
        xml.replace("<metadata key=\"plater_name\" value=\"Independent Plate 1\"/>", "");
        xml.replace("value=\"Independent Plate 2\"", "value=\"\"");
    });
    auto dto = read(legacy);
    require(dto->plates.size() == 2 && dto->plates[0].name == "Plate 1" && dto->plates[1].name == "Plate 2",
            "SDK did not synthesize both missing and empty plate names");
    importAndWait(legacy, "project");
    require(names() == std::vector<std::string>{"", ""}, "App persisted synthesized names for empty and missing fields");

    const auto withoutRows = directory.filePath("no-plate-record.3mf");
    rewritePlateFixture(withoutRows, [](QByteArray& xml) {
        const auto first = xml.indexOf("<plate>");
        const auto end = xml.lastIndexOf("</plate>");
        require(first >= 0 && end > first, "Find complete native rows in input");
        xml.remove(first, end + 8 - first);
    });
    dto = read(withoutRows);
    require(dto->plates.front().name == "Plate 1", "SDK did not synthesize a name with no corresponding native row");
    importAndWait(withoutRows, "project");
    require(names() == std::vector<std::string>(dto->plates.size()), "Missing rows became storage names");

    const auto input = directory.filePath("literal-and-duplicate.3mf");
    const std::string literal = " <b>盘名</b> &amp; &lt; & &gt; \" ";
    const std::string sdkName = " <b>盘名</b> & < & > \" ";
    rewritePlateFixture(input, [](QByteArray& xml) {
        xml.replace("<metadata key=\"plater_id\" value=\"1\"/>",
                    "<metadata key=\"plater_id\" value=\"2\"/><metadata key=\"plater_id\" value=\"1\"/>");
        xml.replace("value=\"Independent Plate 1\"/>",
                    "value=\"ignored earlier name\"/><metadata key=\"plater_name\" value=\" &lt;b&gt;盘名&lt;/b&gt; &amp;amp; &amp;lt; &amp; &amp;gt; &quot; \"/>");
        xml.replace("value=\"Independent Plate 2\"", "value=\"Plate 2\"");
        xml.replace("</config>", "<plate><metadata key=\"plater_id\" value=\"1\"/>"
                    "<metadata key=\"plater_name\" value=\"duplicate final row\"/></plate></config>");
    });
    require(nativeNames(input) == std::vector<std::string>{"ignored earlier name", literal, "Plate 2", "duplicate final row"},
            "Independent native metadata does not match the test inputs");
    dto = read(input);
    require(dto->plates.size() == 2 && dto->plates[0].name == sdkName && dto->plates[1].name == "Plate 2",
            "SDK did not use last fields, first row or its entity conversion");
    importAndWait(input, "project");
    require(names() == std::vector<std::string>{literal, "Plate 2"}, "App did not restore literal name or explicit synthetic-shaped name");

    const auto parseFailure = directory.filePath("native-accepted-xml-limit.3mf");
    const QByteArray expanded(4200, 'x');
    rewritePlateFixture(parseFailure, [&](QByteArray& xml) {
        xml.replace("<config>", "<!DOCTYPE config [<!ENTITY longname \"" + expanded + "\">]><config>");
        xml.replace("value=\"Independent Plate 1\"", "value=\"&longname;&amp;amp;\"");
    });
    dto = read(parseFailure);
    const auto acceptedName = expanded.toStdString() + '&';
    require(dto->plates.front().name == acceptedName, "SDK did not accept the test entity and normalize its value");
    importAndWait(parseFailure, "project");
    require(names().front() == acceptedName, "Failed native side read did not preserve SDK value");

    importAndWait(input, "project");
    const auto beds = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    const auto models = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    const auto objectLike = "Object_" + beds[1]->getDBInstanceID().toString();
    const auto rename = [&](const auto& bed, const std::string& name) {
        return actions->invokeActionWithReceipt("plate.rename", {{"printBedId", bed->getDBInstanceID().toQString()},
            {"name", QString::fromStdString(name)}}).value("success").toBool();
    };
    require(models.size() == 2 && rename(beds[1], objectLike), "Could not set explicit internal-shaped plate name");
    require(actions->invokeActionWithReceipt("plate.toggle_lock", {{"printBedId", beds[1]->getDBInstanceID().toQString()}})
                .value("success").toBool(), "Lock non-active named plate");
    require(actions->invokeActionWithReceipt("plate.add", {{"printBedId", beds[1]->getDBInstanceID().toQString()}})
                .value("success").toBool(), "Add empty plate from named source");
    require(names() == std::vector<std::string>{literal, objectLike, ""}, "New plate inherited a custom name");
    const auto project = directory.filePath("saved.3mf");
    require(runExport("project.save", {{"filePath", project}}).value("success").toBool(), "Save names in complete project");
    require(nativeNames(project) == std::vector<std::string>{literal, objectLike, ""}, "Project writer altered raw plate names");
    const auto single = directory.filePath("single.3mf");
    require(runExport("model.export", {{"filePath", single}, {"format", "3mf"}, {"scope", "plate"},
        {"printBedId", beds[1]->getDBInstanceID().toQString()}, {"modelIds", QVariantList{models[1]->getDBInstanceID().toQString()}}})
        .value("success").toBool() && nativeNames(single) == std::vector<std::string>{objectLike}, "Single export lost name");
    const auto selection = directory.filePath("selection.3mf");
    SelectionBridge::instance()->setSelectedObjects({models.front()->getDBInstanceID()});
    require(runExport("model.export", {{"filePath", selection}, {"format", "3mf"}, {"scope", "selection"}})
        .value("success").toBool() && nativeNames(selection) == std::vector<std::string>{literal}, "Selection export lost literal name");

    importAndWait(project, "project");
    require(names() == std::vector<std::string>{literal, objectLike, ""}, "Saved project changed names on reopen");
    const auto reopened = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    const auto reopenedModels = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    require(reopened.size() == 3 && configurationActivePlate() == reopened[0]->getDBInstanceID(),
            "Reopen did not select the baseline first plate");
    require(!reopened[0]->getLocked() && reopened[1]->getLocked() && !reopened[2]->getLocked(),
            "Reopened names interfered with lock restoration");
    require(reopened[0]->getTemplateDB() && reopened[0]->getTemplateDBId() == reopened[1]->getTemplateDBId() &&
            reopened[1]->getTemplateDBId() == reopened[2]->getTemplateDBId(), "Reopen changed the shared template");
    // Native rebuild may allocate instances in a different order from their plate IDs.
    const auto onPlate = [&](std::size_t index) {
        return std::count_if(reopenedModels.begin(), reopenedModels.end(), [&](const auto& model) {
            return model->getParentPrintBedDBId() == reopened[index]->getDBInstanceID();
        });
    };
    require(reopenedModels.size() == 2 && onPlate(0) == 1 && onPlate(1) == 1 && onPlate(2) == 0,
            "Reopen assigned models to the wrong named plates");
    importAndWait(single, "geometry");
    require(names() == std::vector<std::string>{literal, objectLike, ""}, "Geometry append changed a target plate name");
    const auto neutral = QStringLiteral(THREE_MF_FIXTURES) + "/tetrahedron.3mf";
    read(neutral, false);
    importAndWait(neutral, "project");
    require(names() == std::vector<std::string>{""}, "Non-configuration project opened with synthetic custom name");
    std::cout << "Native metadata, SDK DTO and App names matched through compatibility, export, save, reopen and geometry import\n";
}

QJsonObject nativeSliceConfiguration(const QString& path) {
    mz_zip_archive zip{};
    require(mz_zip_reader_init_file(&zip, QFile::encodeName(path).constData(), 0), "Open generated G-code 3MF");
    const auto close = qScopeGuard([&] { mz_zip_reader_end(&zip); });
    std::size_t uncompressed = 0;
    auto* contents = mz_zip_reader_extract_file_to_heap(&zip, "Metadata/project_settings.config", &uncompressed, 0);
    require(contents, "Find generated package project settings");
    const auto freeContents = qScopeGuard([&] { mz_free(contents); });
    const auto json = QJsonDocument::fromJson(QByteArray(static_cast<const char*>(contents), qsizetype(uncompressed)));
    require(json.isObject(), "Read generated package project settings");
    return json.object();
}

void checkMovedPlateTowerSettings() {
    QTemporaryDir directory;
    require(directory.isValid(), "Create move-plate archive directory");
    importAndWait("complete-project-two-filaments.3mf", "project");
    const auto beds = PrintBedPlacementUtil::physicalOrder(*DocumentManager::instance());
    require(beds.size() == 2, "Expected two native source rows");
    const auto models = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    auto& backend = GPlatform::SlicingBackend::instance();
    require(bool(backend.applyConfigPatch({{"wipe_tower_x", "41,68"}, {"wipe_tower_y", "73"},
        {"wipe_tower_position_mode", "auto,manual"}})), "Install independent and short global tower rows");
    const auto setup = [](const auto& bed, libslicer::ProjectSettings settings, const std::string& marker) {
        auto plate = libslicer::decode_project_plate_semantics(bed->getProjectSemantics());
        plate.settings = std::move(settings);
        plate.custom_gcode_mode = 1;
        plate.custom_gcodes = {{0.8, 4, 0, "", marker}};
        bed->setProjectSemantics(libslicer::encode_project_plate_semantics(plate));
    };
    beds[0]->setPlateName("Source row zero");
    beds[1]->setPlateName("Source row one");
    setup(beds[0], {{"wipe_tower_x", "46"}}, ";ROW_ZERO");
    setup(beds[1], {{"wipe_tower_y", "82"}, {"wipe_tower_position_mode", "auto"}}, ";ROW_ONE");
    const auto original = backend.configSnapshot()->values();
    const auto originalSemantics = beds[1]->getProjectSemantics();
    auto* actions = ActionManager::getInstance();
    const auto move = [&](const auto& bed) {
        require(actions->invokeActionWithReceipt("plate.move_to_front", {{"printBedId", bed->getDBInstanceID().toQString()}})
                    .value("result").toMap().value("moved").toBool(), "Move native source plate");
    };
    move(beds[1]);
    const auto checkRequest = [&](DBInstanceID model, int index, const std::string& x, const std::string& y,
                                   const std::string& mode, const std::string& marker) {
        SliceSessionBuilder::Request request;
        request.modelIds = {model};
        const auto result = SliceSessionBuilder::build(request);
        if (!result) throw std::runtime_error(result.error);
        const auto& capture = result.session->request;
        const auto plate = libslicer::decode_project_plate_semantics(capture.project_semantics);
        const auto expected = [index](const std::string& value) {
            return index == 0 ? value : value + "," + value;
        };
        require(plate.native_plate_index == index && plate.settings.empty() &&
                plate.custom_gcodes.size() == 1 && plate.custom_gcodes.front().extra == marker &&
                capture.config.value("wipe_tower_x") == expected(x) &&
                capture.config.value("wipe_tower_y") == expected(y) &&
                capture.config.value("wipe_tower_position_mode") == expected(mode),
                "Slice capture did not fold the effective tower row and preserve native custom G-code");
    };
    const auto modelOn = [](const auto& instances, const auto& bed) {
        const auto model = std::find_if(instances.begin(), instances.end(), [&](const auto& instance) {
            return instance->getParentPrintBedDBId() == bed->getDBInstanceID();
        });
        require(model != instances.end(), "Missing model on fixture plate");
        return (*model)->getDBInstanceID();
    };
    const auto zeroModel = modelOn(models, beds[0]);
    const auto oneModel = modelOn(models, beds[1]);
    checkRequest(oneModel, 0, "68", "82", "auto", ";ROW_ONE");
    checkRequest(zeroModel, 1, "46", "73", "manual", ";ROW_ZERO");
    require(actions->invokeActionWithReceipt("plate.add", {{"printBedId", beds[0]->getDBInstanceID().toQString()}})
                .value("success").toBool(), "Add empty archive plate");
    const auto save = directory.filePath("moved.3mf");
    require(runExport("project.save", {{"filePath", save}}).value("success").toBool(), "Save moved project");
    const auto saved = backend.readProject({save.toStdString(), libslicer::ProjectReadMode::Project});
    require(saved && saved.scene && saved.scene->plates.size() == 3 &&
            saved.scene->plates[0].name == "Source row one" && saved.scene->plates[1].name == "Source row zero",
            "Native archive plate order, names or empty plate changed");
    const auto config = saved.configuration.snapshot();
    require(config.value("wipe_tower_x") == "68,46,41" && config.value("wipe_tower_y") == "82,73,73" &&
            config.value("wipe_tower_position_mode") == "auto,manual,auto", "Native saved tower rows changed");

    const auto subset = directory.filePath("single.3mf");
    require(runExport("model.export", {{"filePath", subset}, {"format", "3mf"}, {"scope", "selection"},
        {"modelIds", QVariantList{zeroModel.toQString()}}}).value("success").toBool(), "Export moved plate subset");
    const auto selected = backend.readProject({subset.toStdString(), libslicer::ProjectReadMode::Project});
    require(selected && selected.scene && selected.scene->plates.size() == 1 &&
            selected.configuration.snapshot().value("wipe_tower_x") == "46" &&
            selected.configuration.snapshot().value("wipe_tower_position_mode") == "manual",
            "Subset archive did not project source values into row zero");
    require(backend.configSnapshot()->values() == original && beds[1]->getProjectSemantics() == originalSemantics,
            "Saving or slicing rewrote source settings");

    importAndWait(save, "project");
    const auto reopened = PrintBedPlacementUtil::physicalOrder(*DocumentManager::instance());
    const auto restored = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    checkRequest(modelOn(restored, reopened[0]), 0, "68", "82", "auto", ";ROW_ONE");
    checkRequest(modelOn(restored, reopened[1]), 1, "46", "73", "manual", ";ROW_ZERO");
    const auto sliceNative = [&](const auto& bed, int index, const QString& marker) {
        SliceSessionBuilder::Request request;
        auto* document = DocumentManager::instance();
        const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
        for (int slot = 1; slot <= 2; ++slot) {
            const auto receipt = actions->invokeActionWithReceipt("geometry.create.cube",
                {{"printBedId", bed->getDBInstanceID().toQString()}, {"size", 10},
                 {"x", offset.x + 30 + 50 * slot}, {"y", offset.y + 130}, {"z", offset.z + 5}});
            const auto id = DBInstanceID(receipt.value("result").toMap().value("modelId").toULongLong());
            const auto model = document->getDB<ModelInstanceDB>(id);
            require(receipt.value("success").toBool() && model && model->parts().size() == 1,
                "Create native two-material slice fixture");
            const auto part = model->parts().front();
            part->setDefaultFilamentSlot(slot);
            part->setFilamentBindingMode(int(ModelFilamentBindingMode::ExplicitSlot));
            request.modelIds.push_back(id);
        }
        const auto prepared = SliceSessionBuilder::build(request);
        if (!prepared) throw std::runtime_error(prepared.error);
        auto native = prepared.session->request;
        const auto gcode = directory.filePath(QString("row-%1.gcode").arg(index));
        const auto package = directory.filePath(QString("row-%1.gcode.3mf").arg(index));
        native.output_gcode_path = gcode.toStdString();
        native.output_gcode_3mf_path = package.toStdString();
        const auto result = backend.slice(native);
        if (!result.success) {
            std::string why;
            for (const auto& diagnostic : result.diagnostics) why += diagnostic.code + ": " + diagnostic.message + "\n";
            throw std::runtime_error(why);
        }
        require(result.summary.layer_count > 0 && QFileInfo(package).size() > 0 &&
                bytes(gcode).contains(marker.toUtf8()), "Real slice package lost layers or native per-plate custom G-code");
        const auto settings = nativeSliceConfiguration(package);
        const auto x = settings.value("wipe_tower_x").toArray();
        const auto y = settings.value("wipe_tower_y").toArray();
        const auto modes = settings.value("wipe_tower_position_mode").toArray();
        require(x.size() == 1 && y.size() == 1 && modes.size() == 1, "Native G-code package retained multiple source rows");
        if (index == 0)
            require(modes[0].toString() == "auto" && (x[0].toString() != "68" || y[0].toString() != "82"),
                "Native automatic tower position was not calculated");
        else
            require(modes[0].toString() == "manual" && x[0].toString() == "46" && y[0].toString() == "73",
                "Nonfirst native slice lost the explicit manual tower position");
        std::cout << "Native slice row " << index << " layers=" << result.summary.layer_count
                  << " tower=" << x[0].toString().toStdString() << "," << y[0].toString().toStdString()
                  << " " << modes[0].toString().toStdString() << "\n";
    };
    sliceNative(reopened[0], 0, ";ROW_ONE");
    sliceNative(reopened[1], 1, ";ROW_ZERO");
    move(reopened[1]);
    checkRequest(modelOn(restored, reopened[1]), 0, "46", "73", "manual", ";ROW_ZERO");
    std::cout << "Moved native archive, subset, reopen, second move, tower rows and slice capture passed\n";
}

void checkCompactedPlateTowerSettings() {
    QTemporaryDir directory;
    require(directory.isValid(), "Create compacted project archive directory");
    importAndWait("complete-project-two-filaments.3mf", "project");
    auto* document = DocumentManager::instance();
    auto* actions = ActionManager::getInstance();
    auto& backend = GPlatform::SlicingBackend::instance();
    const auto beds = PrintBedPlacementUtil::physicalOrder(*document);
    require(beds.size() == 2, "Expected two native source plates");
    const auto& left = beds[0];
    const auto& right = beds[1];
    left->setPlateName("Left source");
    right->setPlateName("Right source");
    right->setLocked(true);
    require(bool(backend.applyConfigPatch({{"wipe_tower_x", "41,117,68"},
        {"wipe_tower_y", "73,142,82"}, {"wipe_tower_position_mode", "auto,manual,manual"}})),
        "Install distinguishable native tower rows");
    const auto sourceSettings = backend.configSnapshot()->values();
    auto rightSemantics = libslicer::decode_project_plate_semantics(right->getProjectSemantics());
    rightSemantics.native_plate_index = 2;
    rightSemantics.custom_gcode_mode = 1;
    rightSemantics.custom_gcodes = {{0.8, 4, 0, "", ";COMPACTED_RIGHT_SOURCE"}};
    right->setProjectSemantics(libslicer::encode_project_plate_semantics(rightSemantics));
    const auto pickModel = [](DBInstanceID bedId) {
        const auto models = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
        const auto found = std::find_if(models.begin(), models.end(), [&](const auto& model) {
            return model->getParentPrintBedDBId() == bedId;
        });
        require(found != models.end(), "Missing model on compacted fixture plate");
        return *found;
    };
    const auto leftModel = pickModel(left->getDBInstanceID());
    const auto rightModel = pickModel(right->getDBInstanceID());
    const auto leftLocal = PrintBedPlacementUtil::instancePlateMatrix(*leftModel);
    const auto rightLocal = PrintBedPlacementUtil::instancePlateMatrix(*rightModel);
    const auto originalRight = right->getPosition();
    const auto added = actions->invokeActionWithReceipt("plate.add",
        {{"printBedId", right->getDBInstanceID().toQString()}});
    const auto emptyId = DBInstanceID(added.value("result").toMap().value("printBedId").toString().toULongLong());
    const auto empty = document->getDB<PrintBedDB>(emptyId);
    require(added.value("success").toBool() && bool(empty), "Add empty native fixture plate");
    // Give the empty fixture its own native row between the two model-bearing plates.
    rightModel->setPosition(rightModel->getPosition() + (empty->getPosition() - originalRight));
    right->setPosition(empty->getPosition());
    empty->setPosition(originalRight);
    empty->setPlateName("Deleted middle");
    libslicer::ProjectPlate middleSemantics;
    middleSemantics.native_plate_index = 1;
    empty->setProjectSemantics(libslicer::encode_project_plate_semantics(middleSemantics));
    require(PrintBedPlacementUtil::physicalOrder(*document) == std::vector{left,empty,right},
        "Archive fixture does not have a deletable middle plate");
    require(actions->invokeActionWithReceipt("plate.delete", {{"printBedId", emptyId.toQString()}})
        .value("success").toBool(), "Delete middle native fixture plate");
    require(PrintBedPlacementUtil::physicalOrder(*document) == std::vector{left,right} &&
            right->getPosition() == originalRight &&
            PrintBedPlacementUtil::instancePlateMatrix(*rightModel).isApprox(rightLocal, 1e-5f),
        "Native source plate did not compact with its local model intact");

    const auto path = directory.filePath("compacted.3mf");
    require(runExport("project.save", {{"filePath", path}}).value("success").toBool(),
        "Write compacted native project");
    const auto saved = backend.readProject({path.toStdString(), libslicer::ProjectReadMode::Project});
    require(saved && saved.scene && saved.scene->plates.size() == 2 &&
        saved.scene->plates[0].name == "Left source" && saved.scene->plates[1].name == "Right source" &&
        saved.scene->plates[1].locked && saved.scene->plates[1].native_plate_index == 1,
        "Native archive lost surviving order, names, lock or plate number");
    const auto savedConfig = saved.configuration.snapshot();
    require(savedConfig.value("wipe_tower_x") == "41,68" && savedConfig.value("wipe_tower_y") == "73,82" &&
        savedConfig.value("wipe_tower_position_mode") == "auto,manual" &&
        backend.configSnapshot()->values() == sourceSettings,
        "Project archive remapped the wrong native tower row or changed the live configuration");

    importAndWait(path, "project");
    const auto reopened = PrintBedPlacementUtil::physicalOrder(*document);
    require(reopened.size() == 2 && reopened[0]->getPlateName() == "Left source" &&
        reopened[1]->getPlateName() == "Right source" && reopened[1]->getLocked() &&
        PrintBedPlacementUtil::instancePlateMatrix(*pickModel(reopened[0]->getDBInstanceID())).isApprox(leftLocal, 1e-5f) &&
        PrintBedPlacementUtil::instancePlateMatrix(*pickModel(reopened[1]->getDBInstanceID())).isApprox(rightLocal, 1e-5f),
        "Reopening changed the surviving project plate/model assignment");

    SliceSessionBuilder::Request request;
    const auto offset = PrintBedPlacementUtil::sceneOffset(*reopened[1]);
    const auto sourceId = reopened[1]->getDBInstanceID();
    reopened[1]->setLocked(false); // Add a controlled two-material slice input after checking the restored lock.
    for (int slot = 1; slot <= 2; ++slot) {
        const auto receipt = actions->invokeActionWithReceipt("geometry.create.cube",
            {{"printBedId", sourceId.toQString()}, {"size", 10}, {"x", offset.x + 30 + 50 * slot},
             {"y", offset.y + 130}, {"z", offset.z + 5}});
        const auto id = DBInstanceID(receipt.value("result").toMap().value("modelId").toULongLong());
        const auto model = document->getDB<ModelInstanceDB>(id);
        require(receipt.value("success").toBool() && model && model->parts().size() == 1,
            "Create two-material input on reopened compacted plate");
        const auto part = model->parts().front();
        part->setDefaultFilamentSlot(slot);
        part->setFilamentBindingMode(int(ModelFilamentBindingMode::ExplicitSlot));
        request.modelIds.push_back(id);
    }
    const auto prepared = SliceSessionBuilder::build(request);
    if (!prepared) throw std::runtime_error(prepared.error);
    auto native = prepared.session->request;
    const auto plate = libslicer::decode_project_plate_semantics(native.project_semantics);
    require(plate.native_plate_index == 1 && native.config.value("wipe_tower_x") == "68,68" &&
        native.config.value("wipe_tower_y") == "82,82" &&
        native.config.value("wipe_tower_position_mode") == "manual,manual",
        "Reopened slice did not use the new plate number and the original tower settings");
    const auto gcode = directory.filePath("compacted.gcode");
    const auto package = directory.filePath("compacted.gcode.3mf");
    native.output_gcode_path = gcode.toStdString();
    native.output_gcode_3mf_path = package.toStdString();
    const auto sliced = backend.slice(native);
    if (!sliced.success) {
        std::string reason;
        for (const auto& diagnostic : sliced.diagnostics) reason += diagnostic.code + ": " + diagnostic.message + "\n";
        throw std::runtime_error(reason);
    }
    require(sliced.summary.layer_count > 0 && QFileInfo(package).size() > 0 &&
        bytes(gcode).contains(";COMPACTED_RIGHT_SOURCE"), "Re-slice lost the original plate's custom G-code");
    const auto settings = nativeSliceConfiguration(package);
    require(settings.value("wipe_tower_x").toArray() == QJsonArray{"68"} &&
        settings.value("wipe_tower_y").toArray() == QJsonArray{"82"} &&
        settings.value("wipe_tower_position_mode").toArray() == QJsonArray{"manual"},
        "Compacted package contains incorrect tower settings");
    std::cout << "Compacted native 3MF saved and reopened; source row 1 re-sliced "
              << sliced.summary.layer_count << " layers with manual tower (68,82)\n";
}

void checkAlpha500ToolArea() {
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create Alpha500 tool area fixture directory");
    importAndWait("complete-project.3mf", "project");
    SceneHandler scene;
    auto* bridge = SliceSettingsBridge::instance();
    auto& backend = GPlatform::SlicingBackend::instance();
    const auto decision = QObject::connect(bridge, &SliceSettingsBridge::printerSwitchDecisionRequested,
        bridge, [bridge](const QVariantMap&) { bridge->resolvePrinterSwitch("discard"); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(decision); });
    require(selectMachineAndWait(*bridge, "CFSYS Alpha500 Printer", "0.4") &&
            bridge->selectProcessPreset("0.20mm Standard @CFSYS"),
            "Cannot select the Alpha500 0.4 thermoplastic fixture");
    require(bool(backend.applyConfigPatch({{"enable_prime_tower", "0"}, {"brim_type", "no_brim"},
            {"generate_reinforced_infills", "0"}, {"generate_reinforced_perimeters", "0"}})),
            "Cannot set up the ordinary T0 fixture");

    const auto beds = PrintBedPlacementUtil::physicalOrder(*DocumentManager::instance());
    require(beds.size() == 2, "Expected two Alpha500 plates");
    const auto& bed = beds[1];
    const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
    require(std::abs(offset.x) > 1. || std::abs(offset.y) > 1., "Expected a nonzero source plate origin");
    require(QTest::qWaitFor([&] {
        const auto bedTemplate = bed->getTemplateDB();
        if (!bedTemplate) return false;
        const auto regions = bedTemplate->getToolOnlyRegions();
        return !regions[0].empty() && !regions[1].empty();
    }, 5000),
            "Both Alpha500 tool regions must reach the second plate");
    auto* actions = ActionManager::getInstance();
    const auto slice = [&](int localX, const QString& filename) {
        const auto receipt = actions->invokeActionWithReceipt("geometry.create.cube",
            {{"printBedId", bed->getDBInstanceID().toQString()}, {"size", 8},
             {"x", offset.x + localX}, {"y", offset.y + 175}, {"z", offset.z + 4}});
        const auto id = DBInstanceID(receipt.value("result").toMap().value("modelId").toULongLong());
        require(receipt.value("success").toBool() && id.isValid(), "Cannot add the Alpha500 test cube");
        SliceSessionBuilder::Request request;
        request.modelIds = {id};
        const auto prepared = SliceSessionBuilder::build(request);
        if (!prepared) throw std::runtime_error(prepared.error);
        auto native = prepared.session->request;
        native.output_gcode_path = filename.toStdString();
        return backend.slice(native);
    };
    const auto good = directory.filePath("right.gcode");
    const auto success = slice(414, good);
    if (!success.success) {
        std::string diagnostics;
        for (const auto& entry : success.diagnostics) diagnostics += entry.message + '\n';
        throw std::runtime_error(diagnostics);
    }
    const auto previous = bytes(good);
    require(previous.contains("TOOL_BINDING filament=0 physical=0") &&
            previous.contains("CENTER=414,175"), "T0 right strip lost its tool or plate-local coordinates");
    const auto rejected = slice(13, good);
    require(!rejected.success && std::any_of(rejected.diagnostics.begin(), rejected.diagnostics.end(), [](const auto& entry) {
        return entry.message.find("T0 deposition is outside the configured printable area") != std::string::npos;
    }), "T0 must reject the other nozzle's exclusive strip on the second plate");
    require(bytes(good) == previous && !QFileInfo::exists(good + ".tmp"),
            "Failed tool-area validation replaced the previous G-code or left a temporary file");
}

void checkModelFileExport() {
    checkContextFileMenus();
    const auto* toolbar=MenuData::getInstance()->getGroup("PrepareFileToolbar", "normal");
    require(toolbar && toolbar->items().size()==4,"Prepare file toolbar must come from its JSON group");
    const auto toolbarItems=toolbar->items();
    const QStringList toolbarActions{"model.import.choose", "model.export.selection.stl.choose", "file.save", "project.open.choose"};
    for(int i=0;i<toolbarItems.size();++i)
        require(toolbarItems[i]->actionCode()==toolbarActions[i],"Prepare file toolbar action/order changed");
    require(toolbarItems[0]->enabled() && !toolbarItems[1]->enabled() && !toolbarItems[2]->enabled() && toolbarItems[3]->enabled(),
            "Late-loaded toolbar capabilities must match an empty document");
    importAndWait("complete-project.3mf","project");
    auto* document=DocumentManager::instance();
    auto instances=objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    require(instances.size()==2,"Export fixture must contain two shared instances on two plates");
    const auto originalMatrix=PrintBedPlacementUtil::instancePlateMatrix(*instances[1]);
    instances[0]->setPrintable(false);
    instances[0]->setDisplayName("First authored instance");instances[1]->setDisplayName("Second authored instance");
    auto mask=trans::TransDB::create<FiberMaskDB>();
    require(document->attachOwnedChild(instances[0]->getDBInstanceID(),mask->getDBInstanceID(),FiberMaskDB::kOwnerRelation),"Cannot attach export fixture mask");
    mask->setDisplayName("Editable region");mask->setDimensions(Vector3(4,4,6));mask->setEnabled(false);
    mask->setParameterOverridesJson("{\"fiber_contour_include_holes\":\"1\"}");
    mask->setOrder(0);
    QTemporaryDir directory;require(directory.isValid(),"Cannot create export test directory");
    const auto savePath=directory.filePath("editable.3mf");
    const auto oldPath=ModelFileController::instance()->projectFile();
    const auto sourcePosition=instances[0]->getPosition();
    auto saved=runExport("project.save",{{"filePath",savePath}},[&] { instances[0]->setPosition(sourcePosition+Vector3(13,0,0)); });
    require(saved.value("success").toBool(),qPrintable(saved.value("error").toString()));
    require(QFileInfo(savePath).size()>0 && ModelFileController::instance()->projectFile()!=oldPath,"Successful project save did not publish its path");
    auto snapshot=GPlatform::SlicingBackend::instance().configSnapshot();require(bool(snapshot),"No saved configuration");
    const auto candidate=GPlatform::SlicingBackend::instance().readProject({savePath.toStdString(),libslicer::ProjectReadMode::Project});
    for(const auto& d:candidate.diagnostics)std::cout<<d.code<<": "<<d.message<<'\n';
    require(bool(candidate) && candidate.scene,"Application wrote an unreadable 3MF");
    const auto& restored=candidate.scene->objects;
    require(restored.size()==1 && restored[0].parts.size()==5 && restored[0].instances.size()==2,"Project save lost shared objects, parts or instances");
    require(candidate.scene->plates.size()==2,"Project save lost a print plate");
    const auto findInstance=[&](const std::string& name)->const libslicer::ProjectInstance& {
        const auto found=std::find_if(restored[0].instances.begin(),restored[0].instances.end(),[&](const auto& i){return i.name==name;});
        require(found!=restored[0].instances.end(),"Named instance was lost during export");return *found;
    };
    const auto& first=findInstance("First authored instance");const auto& second=findInstance("Second authored instance");
    require(!first.printable && second.printable,"Project save lost printable state");
    require(std::abs(first.transform[3]-originalMatrix(0,3))<1e-4 && std::abs(instances[0]->getPosition().x-sourcePosition.x-13)<1e-4,
        "Export did not retain its captured placement independently of later document edits");
    instances[0]->setPosition(sourcePosition);
    require(first.fiber_masks.size()==1 && first.fiber_masks[0].name=="Editable region","Project save lost mask editing state");
    for(int r=0;r<4;++r)for(int c=0;c<4;++c)require(std::abs(second.transform[r*4+c]-originalMatrix(r,c))<1e-4,"Project save changed plate-local placement");
    require(!restored[0].parts[0].material_facets.roots.empty(),"Project save lost painted facets");
    require(candidate.configuration.snapshot().value("filament_colour")==snapshot->value("filament_colour"),"Project save changed material palette");
    const auto selectedId=instances[1]->getDBInstanceID();
    auto* menu=QuickActionController::getInstance();menu->initialize();
    SelectionBridge::instance()->setSelectedObjects({instances[0]->getDBInstanceID(),selectedId});
    require(menu->getCurrentContext()=="MultipleModels","Multiple model file context was not selected");
    const auto parts=instances[1]->parts();
    const auto modifier=std::find_if(parts.begin(),parts.end(),[](const auto& p){return p->getRole()==int(ModelPartRole::ParameterModifier);});
    require(modifier!=parts.end() && SelectionBridge::instance()->setSelectedModifier(selectedId,(*modifier)->getDBInstanceID()),"Cannot select the export modifier fixture");
    require(menu->getCurrentContext()=="ModelPart" && !ModelFileController::instance()->canExportSelection() &&
        ModelFileController::instance()->exportTargets("owner")==QVariantList{QString::number(selectedId.getValue())},"Modifier export silently targeted a selection or the entire scene");
    auto owner=runExport("model.export",{{"filePath",directory.filePath("owner.3mf")},{"format","3mf"},{"scope","owner"}});
    require(owner.value("success").toBool(),"Explicit owning-model export failed");
    SelectionBridge::instance()->setSelectedObjects({selectedId});
    require(menu->getCurrentContext()=="SingleModel","Single model export context was not selected");
    require(toolbarItems[1]->enabled() && toolbarItems[2]->enabled(),"Selected project did not enable the prepare file actions");
    MenuData::getInstance()->setCurrentEnvironment("slicing");
    SelectionBridge::instance()->setSelectedObjects({});
    require(!toolbarItems[1]->enabled() && toolbarItems[2]->enabled(),"Retained prepare toolbar did not follow selection in another environment");
    SelectionBridge::instance()->setSelectedObjects({selectedId});
    require(toolbarItems[1]->enabled(),"Retained prepare toolbar did not re-enable selection export");
    MenuData::getInstance()->setCurrentEnvironment("normal");
    require(MenuData::getInstance()->getGroup("PrepareFileToolbar", "normal")->items()==toolbarItems,
            "Capability and environment updates replaced prepare toolbar items");
    auto exported=runExport("model.export",{{"filePath",directory.filePath("selected.stl")},{"format","stl"},{"scope","selection"}});
    require(exported.value("success").toBool() && QFileInfo(directory.filePath("selected.stl")).size()>84,"Selected STL export failed");
    require(ModelFileController::instance()->projectFile().endsWith("editable.3mf"),"STL export replaced the editable project path");
    SelectionBridge::instance()->setSelectedObjects({instances[0]->getDBInstanceID(),selectedId});
    exported=runExport("model.export",{{"filePath",directory.path()},{"format","stl"},{"scope","selection"},{"individualFiles",true}});
    require(exported.value("success").toBool() && exported.value("result").toMap().value("files").toList().size()==2,"Individual STL export did not write two selected instances");
    exported=runExport("model.export",{{"filePath",directory.filePath("plate.3mf")},{"format","3mf"},{"scope","plate"}});
    require(exported.value("success").toBool(),"Current-plate 3MF export failed");
    auto plate=GPlatform::SlicingBackend::instance().readProject({directory.filePath("plate.3mf").toStdString(),libslicer::ProjectReadMode::Project});
    require(plate && plate.scene && plate.scene->plates.size()==1 && plate.scene->objects.front().instances.size()==1,"Current-plate export included other plates");
    const auto savedBytes=bytes(savePath);
    saved=runExport("project.save",{{"filePath",directory.filePath("missing/failed.3mf")}});
    require(!saved.value("success").toBool() && bytes(savePath)==savedBytes && ModelFileController::instance()->projectFile().endsWith("editable.3mf"),"Failed save changed the previous file or project path");
    importAndWait(savePath,"project");
    instances=objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    auto masks=objects<FiberMaskDB>(TypeID::FIBER_MASK_DB);
    require(instances.size()==2 && masks.size()==1 && masks[0]->getDisplayName()=="Editable region" && !masks[0]->getEnabled(),"Application reimport lost authored region state");
    importAndWait("complete-project-unassigned.3mf","project");
    saved=runExport("project.save",{{"filePath",directory.filePath("unassigned.3mf")}});
    require(saved.value("success").toBool(),"Saving an unassigned model failed");
    const auto unassigned=GPlatform::SlicingBackend::instance().readProject({directory.filePath("unassigned.3mf").toStdString(),libslicer::ProjectReadMode::Project});
    require(unassigned && unassigned.scene && unassigned.scene->objects.front().instances.size()==3 &&
        std::count_if(unassigned.scene->objects.front().instances.begin(),unassigned.scene->objects.front().instances.end(),[](const auto& i){return i.plate_id.empty();})==1,
        "Saving changed or lost an unassigned instance");
    std::cout<<"Model exports: editable roundtrip, shared graph, all part roles, painting, masks, two plates, selected and individual STL, failed-save isolation\n";
}

void checkConfigurationNotifications() {
    auto* bridge = SliceSettingsBridge::instance();
    const auto decision = QObject::connect(bridge, &SliceSettingsBridge::printerSwitchDecisionRequested,
        bridge, [bridge](const QVariantMap&) { bridge->resolvePrinterSwitch("discard"); });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(decision); });
    require(selectMachineAndWait(*bridge, "P3", "0.4"),
            "Cannot activate P3 for configuration notifications");
    const auto active = GPlatform::SlicingBackend::instance().activeConfigView();
    require(active && active->selection.machine_model_id == "P3", "Backend did not activate P3");
    const auto before = bridge->filamentSlots();
    require(before.size() == 6, "Material notification fixture requires six slots");
    const auto machine = bridge->selectedMachine();
    const QString target = before[4].toMap().value("presetId").toString() == "CFSYS CCF"
        ? "CFSYS PLA" : "CFSYS CCF";
    QSignalSpy machineChanges(bridge, &SliceSettingsBridge::machineSelectionChanged);
    QSignalSpy filamentChanges(bridge, &SliceSettingsBridge::filamentSlotsChanged);
    require(bridge->selectFilamentPresetForSlot(4, target), "Cannot change the non-first material slot");
    const auto after = bridge->filamentSlots();
    require(after.size() == 6 && after[4].toMap().value("presetId").toString() == target,
            "Material preset did not reach the selected non-first slot");
    const auto configs = objects<GPlatform::SlicingConfigDB>(TypeID::SLICING_CONFIG_DB);
    require(configs.size() == 1 && configs.front()->getFilaments().size() == 6 &&
            configs.front()->getFilaments()[4].presetId == target.toStdString(),
            "Material preset did not reach the real six-slot configuration DB");
    require(bridge->selectedMachine() == machine, "Material selection changed the machine metadata");
    require(machineChanges.isEmpty(), "Material selection incorrectly notified a machine change");
    require(!filamentChanges.isEmpty(), "Material selection omitted its material notification");
    require(selectMachineAndWait(*bridge, "Flashforge AD5X", "0.4") && !machineChanges.isEmpty(),
            "Actual machine switch omitted its notification");
    importAndWait("complete-project.3mf", "project");
    const auto projectMachine = bridge->selectedMachine();
    machineChanges.clear();
    importAndWait("complete-project.3mf", "project");
    require(bridge->selectedMachine() == projectMachine && !machineChanges.isEmpty(),
            "Same-machine complete project restore omitted its machine notification");
}

int main(int argc,char** argv) {
    qputenv("QT_QPA_PLATFORM","offscreen");
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc,argv);
    app.setOrganizationName("GPlatformTests");
    app.setApplicationName("3MF-"+QUuid::createUuid().toString(QUuid::Id128));
    QTemporaryDir settings;
    int status=0;
    try {
        require(settings.isValid(),"Cannot create isolated 3MF integration settings");
        qputenv("GPLATFORM_SLICER_CONFIG_DIR", settings.path().toUtf8());
        writeUserPresetFixtures(settings.path());
        SettingsHelper::getInstance()->init(argv);
        registerApplicationModules();
        // Cover a controller that exists before the application menu extension loads.
        if (app.arguments().contains("--model-file-export")) ModelFileController::instance();
        MenuData::getInstance()->loadMenusFromFile(QStringLiteral(THREE_MF_MENUS));
        QQmlEngine engine;
        auto* configuration=SliceSettingsBridge::instance();
        require(selectMachineAndWait(*configuration, "Flashforge AD5X","0.4"),"Cannot activate the initial real slicer configuration");
        if (app.arguments().contains("--plate-lock-only")) {
            checkPlateLock3MF();
            return 0;
        }
        if (app.arguments().contains("--plate-name-only")) {
            checkPlateName3MF();
            return 0;
        }
        if (app.arguments().contains("--plate-move-front-only")) {
            checkMovedPlateTowerSettings();
            return 0;
        }
        if (app.arguments().contains("--plate-delete-compact-only")) {
            checkCompactedPlateTowerSettings();
            return 0;
        }
        if (app.arguments().contains("--printer-plate-layout")) {
            checkPrinterPlateLayout();
            return 0;
        }
        if (app.arguments().contains("--alpha500-tool-area")) {
            checkAlpha500ToolArea();
            return 0;
        }
        if (!app.arguments().contains("--model-file-export")) checkSavedRootUpdatesChildPreset(*configuration);
        auto definition=trans::TransDB::create<PrintBedTemplateDB>();
        auto bed=trans::TransDB::create<PrintBedDB>();
        bed->setTemplateDBId(definition->getDBInstanceID());
        if (app.arguments().contains("--model-file-export")) checkModelFileExport();
        else {
        // With no UI host, an omitted intent must request a decision and leave
        // the document intact; aliases must never silently append geometry.
        const auto initialRevision = GPlatform::SlicingBackend::instance().configurationRevision();
        for (const auto* action : {"file.import", "import_model", "model.library.import"}) {
            const auto warnings = importAndWait("shared-instances.3mf",{},action);
            require(warnings.contains("Confirm the import options to continue."),
                    "An interactive 3MF alias silently chose an import mode");
            require(objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).empty() &&
                    objects<PrintBedDB>(TypeID::PRINT_BED_DB).size()==1 &&
                    GPlatform::SlicingBackend::instance().configurationRevision()==initialRevision,
                    "An undecided import modified the document or configuration");
        }
        importAndWait("shared-instances.3mf","geometry","model.library.import"); checkForeignInstances();
        require(ActionManager::getInstance()->triggerAction("edit.undo"),"Cannot undo shared 3MF append");
        require(objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB).empty() && objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).empty(),
                "Undo left an imported shared model graph");
        require(ActionManager::getInstance()->triggerAction("edit.redo"),"Cannot redo shared 3MF append"); checkForeignInstances();
        importAndWait("complete-project.3mf","project","model.library.import"); checkProject(false);
        checkGeometryAnnotationLifetime();
        configuration->setSetting("layer_height",0.16);
        const auto edited=GPlatform::SlicingBackend::instance().configSnapshot();
        require(edited && edited->value("layer_height")==std::optional<std::string>("0.16"),
                "Normal settings Bridge did not edit the effective backend layer height");
        checkComplexAppendHistory();
        importAndWait("complete-project-unassigned.3mf","project"); checkProject(true);
        const auto reopened=GPlatform::SlicingBackend::instance().configSnapshot();
        require(reopened && reopened->value("layer_height")==std::optional<std::string>("0.2"),
                "Project replacement retained the previous backend layer-height edit");
        checkPreviewPlacement();
        AppInfo::getInstance()->setLocale("zh_CN");
        AppInfo::getInstance()->initializeTranslations();
        const auto warnings = importAndWait("complete-project-unknown.3mf", "project");
        require(warnings.contains(QString::fromUtf8("项不支持的设置")) &&
                warnings.contains(QString::fromUtf8("修改过的 G-code 或自定义打印机／耗材预设")) &&
                !warnings.contains("project.preset_gcode_warning"),
                "Unknown-setting summary hid the custom preset warning or showed a protocol code");
        checkPlateMaterialSynchronization();
        importAndWait("complete-project.3mf",{},"project.open"); checkProject(false);
        const auto beforeAppend = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB).size();
        importAndWait("shared-instances.3mf","geometry","project.open");
        require(objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB).size()==beforeAppend+2,
                "Explicit geometry intent on project.open replaced the document");
        importAndWait("complete-project.3mf", "project");
        checkPrinterSwitchSaveAndCancel();
        checkPrinterSwitchProcessSelectionMemory(*configuration);
        checkProjectPresetSaveAndReselect(*configuration);
        checkP3PaletteSources();
        checkConfigurationNotifications();
        }
    } catch (const std::exception& error) {std::cerr<<error.what()<<'\n'; status=1;}
    ActionManager::getInstance()->cleanupBeforeShutdown();
    ActionHandlerRegistry::instance().clearCache();
    return status;
}
