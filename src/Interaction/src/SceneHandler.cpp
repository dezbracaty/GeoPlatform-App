#include "SceneHandler.hpp"
#include <AppDBTypes.hpp>
#include "InteractionRegistration.hpp"

REGISTER_INTERACTION_ACTION(
    SceneHandler, "scene.init", "scene.skybox.preset", "scene.skybox.colors")
GEOPLATFORM_ADD_MODULE_REGISTRATION(
    GeoPlatform::Interaction::moduleRegistrations,
    ActionHandlerRegistry::instance().registerFactory(
        QStringLiteral("scene.theme.set"), [] {
            return std::make_shared<SceneHandler>(nullptr, HandlerType::Background);
        }))
#include "ActionHandlerRegistry.hpp"
#include "SliceSettingsBridge.hpp"
#include <DocumentManager.hpp>
#include <SkyboxDB.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedDefinition.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <PrintBedTemplateDB.hpp>
#include <SlicingConfigDB.hpp>
#include <CameraDB.hpp>
#include <ModelGraphUtil.hpp>
#include <ModelInstanceDB.hpp>
#include <ModelPartDB.hpp>
#include <MaterialDB.hpp>
#include <LightDB.hpp>
#include <ThemeDB.hpp>
#include <SystemTypes.hpp>
#include <CameraNavigationController.hpp>
#include <STLLoader.hpp>
#include "Foundation/Log.h"
#include "TaskStateNotifier.hpp"

#include <QFileInfo>
#include <QPointer>
#include <QUuid>
#include <limits>
#include <QCoreApplication>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrent>
#include <vtkPolyData.h>

#include <cmath>

// ============================================================================
// 场景默认配置
// ============================================================================

namespace SceneDefaults {

// 默认打印机模型配置
struct PrinterModelConfig {
    QString filePath;
    QString name;
    Vector3 position;
    Vector3 color;
    float zOffset;

    // 获取默认配置
    static PrinterModelConfig getDefault() {
        PrinterModelConfig config;

        // 尝试从多个位置查找模型
        QStringList searchPaths = {
            // 1. macOS Bundle Resources（打包后可用）
            QCoreApplication::applicationDirPath() + "/../Resources/models/blackbelt_platform.STL",
            // 2. Windows 可执行文件同目录
            QCoreApplication::applicationDirPath() + "/resources/models/blackbelt_platform.STL",
            // 3. Linux 相对路径
            QCoreApplication::applicationDirPath() + "/../share/GeoPlatform/models/blackbelt_platform.STL",
            // 4. 开发时相对路径
            "resources/models/blackbelt_platform.STL",
            // 5. 用户下载目录（开发时可能存在）
            QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) + "/blackbelt_platform.STL",
        };

        for (const auto& path : searchPaths) {
            if (QFileInfo::exists(path)) {
                config.filePath = path;
                LOG_INFO("PrinterModelConfig: Found printer model at: {}", path.toStdString());
                break;
            }
        }

        if (config.filePath.isEmpty()) {
            LOG_WARN("PrinterModelConfig: No printer model found in any search path");
        }

        config.name = "BlackBelt Platform";
        config.position = Vector3(0, 0, -83);
        config.color = Vector3(0.25f, 0.26f, 0.30f);
        config.zOffset = -5.0f;
        return config;
    }
};

// 默认天空盒配置
struct SkyboxConfig {
    QString preset;
    bool useIBL;

    static SkyboxConfig getDefault() {
        SkyboxConfig config;
        config.preset = "normal";  // 专业蓝灰环境
        config.useIBL = true;
        return config;
    }
};

} // namespace SceneDefaults

SceneHandler::SceneHandler(QObject* parent, HandlerType handlerType)
    : StandardActionHandler(parent), m_handlerType(handlerType) {
    QObject::connect(SliceSettingsBridge::instance(),
                     &SliceSettingsBridge::machineSelectionChanged,
                     this,
                     &SceneHandler::syncPrintBedFromActiveMachine,
                     Qt::QueuedConnection);
}

ActionState SceneHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::activate(context);

    QString actionCode = context->getActionCode();
    QVariantMap params = context->getParams();

    // 根据 actionCode 执行不同的场景操作
    if (actionCode == "scene.init") {
        return initScene(params);
    } else if (actionCode == "scene.skybox.preset") {
        setSkyboxPreset(params);
    } else if (actionCode == "scene.skybox.colors") {
        setSkyboxColors(params);
    } else if (actionCode == "scene.theme.set") {
        setTheme(params);
    } else {
        LOG_WARN("SceneHandler: Unknown action code: {}", actionCode.toStdString());
    }

    return ActionState::FinishedAndExit;
}

void SceneHandler::setTheme(const QVariantMap& params) {
    const auto dark = params.constFind(QStringLiteral("dark"));
    if (dark == params.cend() || dark->metaType().id() != QMetaType::Bool) {
        m_context->setError(ActionErrorCode::InvalidParams,
                            QStringLiteral("scene.theme.set requires a boolean dark parameter"));
        return;
    }

    const auto themes = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::THEME_DB);
    if (themes.size() != 1) {
        m_context->setError(ActionErrorCode::SystemUnavailable,
                            QStringLiteral("The application ThemeDB is unavailable"));
        return;
    }
    const auto theme = std::dynamic_pointer_cast<ThemeDB>(themes.front());
    if (!theme) {
        m_context->setError(ActionErrorCode::ContractValidation,
                            QStringLiteral("The application ThemeDB has an invalid type"));
        return;
    }
    theme->setTheme(dark->toBool() ? ThemeDB::Mode::Dark : ThemeDB::Mode::Light);
}

// === 场景初始化 ===

ActionState SceneHandler::initScene(const QVariantMap& params) {
    QVariantMap bedParams = params.value("printBed").toMap();
    for (const auto* key : {"width", "height", "printHeight"}) {
        if (!bedParams.contains(key)) bedParams.insert(key, 200.0);
    }
    const auto positive = [&bedParams](const char* key, double fallback) {
        bool ok = false;
        const double value = bedParams.value(key, fallback).toDouble(&ok);
        return ok && std::isfinite(value) && value > 0 && value <= std::numeric_limits<float>::max();
    };
    if (!positive("width", 200) || !positive("height", 200) ||
        !positive("printHeight", 200) || !positive("thickness", .08)) {
        m_context->setError(ActionErrorCode::InvalidParams, tr("Invalid printable volume"));
        return ActionState::FinishedAndExit;
    }
    for (const auto* coordinate : {"x", "y", "z"}) {
        bool ok = false;
        const double value = bedParams.value(coordinate, 0).toDouble(&ok);
        if (!ok || !std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
            m_context->setError(ActionErrorCode::InvalidParams, tr("Invalid print origin"));
            return ActionState::FinishedAndExit;
        }
    }
    const auto area = bedParams.value("printableArea").toList();
    if (bedParams.contains("printableArea")) {
        if (area.size() < 3) {
            m_context->setError(ActionErrorCode::InvalidParams, tr("Invalid printable polygon"));
            return ActionState::FinishedAndExit;
        }
        double twiceArea = 0;
        for (qsizetype index = 0; index < area.size(); ++index) {
            const auto& point = area[index];
            const auto coordinates = point.toMap();
            for (const auto* axis : {"x", "y"}) {
                bool ok = false;
                const double value = coordinates.value(axis).toDouble(&ok);
                if (!ok || !std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
                    m_context->setError(ActionErrorCode::InvalidParams, tr("Invalid printable polygon coordinate"));
                    return ActionState::FinishedAndExit;
                }
            }
            const auto next = area[(index + 1) % area.size()].toMap();
            twiceArea += coordinates.value("x").toDouble() * next.value("y").toDouble()
                - coordinates.value("y").toDouble() * next.value("x").toDouble();
        }
        if (!std::isfinite(twiceArea) || std::abs(twiceArea) < 1e-6) {
            m_context->setError(ActionErrorCode::InvalidParams, tr("Printable polygon has no area"));
            return ActionState::FinishedAndExit;
        }
    }
    auto* document = DocumentManager::instance();
    if (!document || (DocumentManager::instance()->transactionDocument().transactionState() != GeoPlatform::Document::TransactionState::Idle)) {
        m_context->setError(ActionErrorCode::SystemUnavailable,
                            tr("Scene initialization requires an idle document"));
        return ActionState::FinishedAndExit;
    }
    auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("Initialize print scene");
    if (!transaction) throw std::runtime_error("Document is unavailable for this edit");
    try {
        auto sky = params.value("skybox").toMap();
        if (!sky.contains("preset")) sky.insert("preset", "print-studio");
        const bool skyReady = !params.value("enableSkybox", true).toBool() || createSkybox(sky);
        const bool bedReady = createPrintBed(bedParams);
        const bool lightsReady = createDefaultLights();
        const auto beds = document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB);
        const auto bed = beds.size() == 1 ? std::dynamic_pointer_cast<PrintBedDB>(beds.front()) : nullptr;
        const auto definition = bed ? bed->getTemplateDB() : nullptr;
        const auto expected = PrintBedDefinition::fromMachine(bedParams);
        const bool matches = definition && PrintBedDefinition::read(*definition) == expected;
        const bool cameraReady = !document->getDBInstancesByType(AppDBTypes::CAMERA_DB).empty();
        if (!skyReady || !bedReady || !lightsReady || !matches || !cameraReady) {
            transaction->rollback();
            m_context->setError(ActionErrorCode::Internal,
                                tr("Print scene initialization is incomplete or does not match the machine"));
            return ActionState::FinishedAndExit;
        }
        transaction->commit();
        m_context->setResult(QVariantMap{{"sceneReady", true},
            {"printBedId", QString::number(bed->getDBInstanceID().getValue())},
            {"machineModelId", bedParams.value("modelId")},
            {"machineVariantId", bedParams.value("variantId")},
            {"skyboxReady", skyReady}, {"lightsReady", lightsReady}});
        LOG_INFO("SceneHandler::initScene - Scene initialized successfully");
    } catch (...) {
        transaction->rollback();
        throw;
    }
    // Core scene readiness is available immediately; explicitly requested
    // printer scenery belongs to the invocation until its publication.
    const auto printer = params.value("printerModel").toMap();
    if (params.value("enablePrinterModel", printer.value("enabled", false)).toBool() &&
        !printer.value("filePath").toString().isEmpty()) {
        if (createPrinterModel(printer)) {
            reportInvocationState(m_context, "running");
            return ActionState::Pending;
        }
        m_context->setError(ActionErrorCode::Internal, "Could not start loading printer scenery");
    }
    return ActionState::FinishedAndExit;
}

bool SceneHandler::createSkybox(const QVariantMap& params) {
    // 幂等性检查：如果已存在 SkyboxDB，直接返回成功
    if (hasObjectOfType(AppDBTypes::SKYBOX_DB.getValue())) {
        LOG_DEBUG("SceneHandler::createSkybox - Skybox already exists, skipping creation");
        return DocumentManager::instance()->getDBInstancesByType(AppDBTypes::SKYBOX_DB).size() == 1;
    }

    auto& document = DocumentManager::instance()->transactionDocument();
    const bool needsEdit = document.transactionState() != GeoPlatform::Document::TransactionState::Editing;
    auto transaction = needsEdit ? document.beginTransaction("Create Skybox") : std::nullopt;
    if (needsEdit && !transaction) return false;

    auto skyboxDB = trans::TransDB::create<SkyboxDB>();
    if (!skyboxDB) {
        LOG_ERROR("SceneHandler::createSkybox - Failed to create SkyboxDB");
        return false;
    }

    // 应用预设
    QString preset = params.value("preset", "normal").toString();
    if (preset == "print-studio") {
        skyboxDB->applyPrintStudioPreset();
    } else if (preset == "studio") {
        skyboxDB->applyStudioPreset();
    } else if (preset == "minimal") {
        skyboxDB->applyMinimalPreset();
    } else if (preset == "editing") {
        skyboxDB->applyEditingEnvironment();
    } else if (preset == "technical") {
        skyboxDB->applyTechnicalEnvironment();
    } else {
        // 默认使用 Normal 环境（专业蓝灰）
        skyboxDB->applyNormalEnvironment();
    }

    // IBL 设置
    bool useIBL = params.value("useIBL", true).toBool();
    skyboxDB->setUseImageBasedLighting(useIBL);

    // 自定义颜色（如果提供）
    if (params.contains("skyColorTop")) {
        QVariantMap colorMap = params.value("skyColorTop").toMap();
        skyboxDB->setSkyColorTop(Vector3(
            colorMap.value("r", 200).toFloat(),
            colorMap.value("g", 210).toFloat(),
            colorMap.value("b", 220).toFloat()
        ));
    }
    if (params.contains("skyColorBottom")) {
        QVariantMap colorMap = params.value("skyColorBottom").toMap();
        skyboxDB->setSkyColorBottom(Vector3(
            colorMap.value("r", 235).toFloat(),
            colorMap.value("g", 238).toFloat(),
            colorMap.value("b", 242).toFloat()
        ));
    }
    if (params.contains("groundColor")) {
        QVariantMap colorMap = params.value("groundColor").toMap();
        skyboxDB->setGroundColor(Vector3(
            colorMap.value("r", 180).toFloat(),
            colorMap.value("g", 175).toFloat(),
            colorMap.value("b", 170).toFloat()
        ));
    }

    LOG_INFO("SceneHandler::createSkybox - Created SkyboxDB with preset '{}', IBL={}",
             preset.toStdString(), useIBL);
    if (transaction) transaction->commit();
    return true;
}

bool SceneHandler::createPrintBed(const QVariantMap& params) {
    const auto establishActiveBed = [] {
        auto* document = DocumentManager::instance();
        const auto beds = PrintBedPlacementUtil::physicalOrder(*document);
        const auto first = beds.empty() ? DBInstanceID{} : beds.front()->getDBInstanceID();
        for (const auto& value : document->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB)) {
            const auto config = std::dynamic_pointer_cast<GeoPlatform::SlicingConfigDB>(value);
            if (config && !document->getDB<PrintBedDB>(config->getActivePrintBedDBId()))
                config->setActivePrintBedDBId(first);
        }
    };
    // 幂等性检查：如果已存在 PrintBedDB，直接返回成功
    if (hasObjectOfType(AppDBTypes::PRINT_BED_DB.getValue())) {
        establishActiveBed();
        LOG_DEBUG("SceneHandler::createPrintBed - PrintBed already exists, skipping creation");
        return true;
    }


    auto* document = DocumentManager::instance();
    const auto definition = PrintBedDefinition::fromMachine(params);
    if (!document || !definition.valid()) {
        LOG_ERROR("SceneHandler::createPrintBed - Invalid printable volume");
        return false;
    }
    auto printBedTemplate = PrintBedDefinition::findTemplate(*document, definition.modelId, definition.variantId);
    if (!printBedTemplate) printBedTemplate = trans::TransDB::create<PrintBedTemplateDB>();
    auto printBed = trans::TransDB::create<PrintBedDB>();
    if (!printBed || !printBedTemplate) {
        LOG_ERROR("SceneHandler::createPrintBed - Failed to create print bed or template");
        return false;
    }
    definition.apply(*printBedTemplate);
    printBed->setTemplateDBId(printBedTemplate->getDBInstanceID());
    // Machine-space geometry already includes the printable-area origin.
    printBed->setPosition(Vector3(0.0f, 0.0f, 0.0f));

    // 设置显示属性
    bool showGrid = params.value("showGrid", true).toBool();
    bool showBounds = params.value("showBounds", false).toBool();
    float gridSpacing = params.value("gridSpacing", 10.0).toFloat();
    float opacity = params.value("opacity", 1.0).toFloat();

    printBed->setShowGrid(showGrid);
    printBed->setGridSpacing(gridSpacing);
    printBed->setShowBounds(showBounds);

    // 设置 Material 的 Opacity
    if (auto material = printBed->getMaterial()) {
        material->setOpacity(opacity);
    }

    // 相机自动适应
    if (auto cameraDB = CameraNavigationController::currentCamera()) {
        CameraNavigationController::fitScene(cameraDB);
    }

    LOG_INFO("SceneHandler::createPrintBed - Created PrintBedDB {}x{}x{}mm at ({},{},{}), printer='{}', profileSource='libslicer'",
             definition.width, definition.height, definition.thickness, definition.origin.x,
             definition.origin.y, definition.origin.z, definition.printerModel);
    establishActiveBed();
    return true;
}

void SceneHandler::syncPrintBedFromActiveMachine() {
    auto* document = DocumentManager::instance();
    if (!document || document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB).empty()) {
        // scene.init owns initial creation; a configuration selection may be
        // resolved before the workspace renderer exists.
        return;
    }
    syncPrintBed(SliceSettingsBridge::instance()->selectedMachine(), true);
}

bool SceneHandler::syncPrintBed(const QVariantMap& params, bool fitCamera) {
    auto* document = DocumentManager::instance();
    if (!document) {
        return false;
    }
    const auto printBeds = document->getDBInstancesByType(AppDBTypes::PRINT_BED_DB);
    if (printBeds.empty()) {
        return createPrintBed(params);
    }
    // Startup and configuration restoration still project the machine onto
    // the existing beds. The printer-switch commit already applies this data.
    bool geometryChanged = false;
    for (const auto& object : printBeds) {
        const auto bed = std::dynamic_pointer_cast<PrintBedDB>(object);
        if (!bed) return false;
        const auto desired = PrintBedDefinition::fromMachine(params, bed->getThickness());
        if (!desired.valid()) {
            LOG_ERROR("SceneHandler::syncPrintBed - Invalid machine volume");
            return false;
        }
        const auto current = bed->getTemplateDB();
        if (current && PrintBedDefinition::read(*current) == desired) continue;
        geometryChanged |= !current || !PrintBedDefinition::read(*current).sameGeometry(desired);

        DerivedUpdateGuard derivedUpdate;
        auto definition = current;
        if (!definition || definition->getModelId() != desired.modelId ||
            definition->getVariantId() != desired.variantId)
            definition = PrintBedDefinition::findTemplate(*document, desired.modelId, desired.variantId);
        if (!definition) definition = trans::TransDB::create<PrintBedTemplateDB>();
        if (!definition) return false;
        desired.apply(*definition);
        if (bed->getTemplateDBId() != definition->getDBInstanceID())
            bed->setTemplateDBId(definition->getDBInstanceID());
    }
    if (geometryChanged && fitCamera) {
        if (auto camera = CameraNavigationController::currentCamera())
            CameraNavigationController::fitScene(camera);
    }
    return true;
}

bool SceneHandler::createPrinterModel(const QVariantMap& params) {
    // 获取文件路径
    QString filePath = params.value("filePath").toString();
    if (filePath.isEmpty()) {
        LOG_WARN("SceneHandler::createPrinterModel - No filePath provided, skipping printer model creation");
        return false;
    }

    // 检查文件是否存在
    QFileInfo fileInfo(filePath);
    if (!fileInfo.exists()) {
        LOG_ERROR("SceneHandler::createPrinterModel - File not found: {}", filePath.toStdString());
        return false;
    }

    // 提取参数（在主线程中提取，避免异步访问 QVariantMap）
    QString modelName = params.value("name", fileInfo.baseName()).toString();
    Vector3 position = extractVector3(params, "position", Vector3(0, 0, 0));
    Vector3 color = extractVector3(params, "color", Vector3(0.25f, 0.26f, 0.30f));
    float zOffset = params.value("zOffset", -5.0f).toFloat();

    LOG_INFO("SceneHandler::createPrinterModel - Starting async load from: {}", filePath.toStdString());

    // 注册任务到 TaskStateNotifier
    QString taskId = TaskStateNotifier::instance()->beginTask(
        QStringLiteral("printer_model_load_%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)),
        tr("Loading the printer model..."));

    // 使用 QtConcurrent 在后台线程加载 STL
    const auto context = m_context;
    const QPointer<SceneHandler> handler(this);
    (void)QtConcurrent::run([filePath, modelName, position, color, zOffset, taskId, handler, context]() {
        LOG_INFO("SceneHandler::createPrinterModel - Loading STL in background thread");

        // 进度更新辅助函数（跨线程安全）
        auto updateProgress = [](const QString& tid, float progress) {
            QMetaObject::invokeMethod(qApp, [tid, progress]() {
                TaskStateNotifier::instance()->updateProgress(tid, progress);
            });
        };

        // 10% - 开始加载
        updateProgress(taskId, 0.1f);

        // 后台线程：加载 STL 数据
        STLLoader loader;
        vtkSmartPointer<vtkPolyData> polyData;
        try { polyData = loader.loadSTLSyncPolyData(filePath); }
        catch (const std::exception& error) { LOG_ERROR("Printer scenery load failed: {}", error.what()); }

        if (!polyData || polyData->GetNumberOfCells() <= 0) {
            LOG_ERROR("SceneHandler::createPrinterModel - Failed to load model: {}", filePath.toStdString());
            // 返回主线程清理任务
            QMetaObject::invokeMethod(qApp, [taskId, handler, context]() {
                TaskStateNotifier::instance()->endTask(taskId);
                if (!handler || context->invocationFinished()) return;
                context->setError(ActionErrorCode::Internal, "Failed to load printer scenery");
                handler->completeInvocation(context, CompletionDisposition::Exit);
            });
            return;
        }

        // 40% - STL 文件读取完成
        updateProgress(taskId, 0.4f);

        LOG_INFO("SceneHandler::createPrinterModel - Model loaded: {} vertices, {} triangles",
                 polyData->GetNumberOfPoints(), polyData->GetNumberOfCells());

        // Return to the main thread to publish the non-printable printer model.
        QMetaObject::invokeMethod(
            qApp,
            [polyData = std::move(polyData), modelName, filePath, position, color, zOffset, taskId, handler, context]() mutable {
            if (!handler || context->invocationFinished()) {
                TaskStateNotifier::instance()->endTask(taskId);
                return;
            }
            // 50% - begin publishing the model graph
            TaskStateNotifier::instance()->updateProgress(taskId, 0.5f);

            auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("Create Printer Model");
            if (!guard) throw std::runtime_error("Document is unavailable for this edit");
            try {
                ModelGraphUtil::InstanceCreateInfo instanceInfo;
                instanceInfo.printable = false;
                auto graph = ModelGraphUtil::createSinglePartObject(
                    {modelName.toStdString(), filePath.toStdString(), "stl", false},
                    polyData, instanceInfo);
                if (!graph || !graph.instance || graph.parts.empty()) {
                    LOG_ERROR("SceneHandler::createPrinterModel - Failed to create model graph: {}",
                              graph.error);
                    guard->rollback();
                    TaskStateNotifier::instance()->endTask(taskId);
                    context->setError(ActionErrorCode::Internal, QString::fromStdString(graph.error));
                    handler->completeInvocation(context, CompletionDisposition::Exit);
                    return;
                }
                const auto& model = graph.instance;
                const auto& part = graph.parts.front();

                // 60% - 网格数据设置完成
                TaskStateNotifier::instance()->updateProgress(taskId, 0.6f);

                // 设置位置
                Vector3 finalPosition = position;
                Vector3 boundingBoxMin = model->localBounds().min;
                float minZ = boundingBoxMin.z;
                if (minZ < 0) {
                    finalPosition.z += -minZ;
                }
                finalPosition.z += zOffset;

                Transform transform = model->getTransform();
                transform.setPosition(finalPosition);
                model->setTransform(transform);

                // 70% - 基本属性设置完成
                TaskStateNotifier::instance()->updateProgress(taskId, 0.7f);

                // 设置为不可选择
                model->setPickable(false);
                model->setDragable(false);

                // 设置材质
                auto material = part->getMaterial();
                if (material) {
                    material->setDiffuseColor(color);
                    material->setColor(color);
                    material->setRenderingMode(static_cast<int>(MaterialDB::RenderingMode::PBR));
                    material->setMetallic(0.85f);
                    material->setRoughness(0.35f);
                    material->setDiffuse(0.8f);
                }

                // 80% - 材质设置完成
                TaskStateNotifier::instance()->updateProgress(taskId, 0.8f);

                LOG_INFO("SceneHandler::createPrinterModel - Created printer model '{}' at ({:.2f},{:.2f},{:.2f})",
                         modelName.toStdString(), finalPosition.x, finalPosition.y, finalPosition.z);

                // 相机看向原点 (0, 0, 0)
                if (auto cameraDB = CameraNavigationController::currentCamera()) {
                    // 设置轨道中心为原点（相机围绕原点旋转）
                    cameraDB->setOrbitCenter(Vector3(0, 0, 0));
                    // 设置目标点为原点
                    cameraDB->setTarget(Vector3(0, 0, 0));
                    // 智能适应场景
                    CameraNavigationController::fitScene(cameraDB);
                    LOG_INFO("SceneHandler::createPrinterModel - Camera focused on origin (0, 0, 0)");
                }

                // 95% - 相机调整完成
                TaskStateNotifier::instance()->updateProgress(taskId, 0.95f);

                guard->commit();
                auto result = context->getResult().toMap();
                result.insert("printerModelId", model->getDBInstanceID().toQString());
                context->setResult(result);
            } catch (const std::exception& error) {
                guard->rollback();
                context->setError(ActionErrorCode::Internal, QString::fromUtf8(error.what()));
            }
            TaskStateNotifier::instance()->endTask(taskId);
            handler->completeInvocation(context, CompletionDisposition::Exit);
        });
    });

    // 异步加载已启动，返回 true
    return true;
}

bool SceneHandler::createDefaultLights() {
    // 幂等性检查：如果已存在灯光，跳过创建
    if (hasObjectOfType(AppDBTypes::LIGHT_DB.getValue())) {
        LOG_DEBUG("SceneHandler::createDefaultLights - Checking existing startup lights");
        bool top = false, front = false;
        for (const auto& object : DocumentManager::instance()->getDBInstancesByType(AppDBTypes::LIGHT_DB)) {
            const auto light = std::dynamic_pointer_cast<LightDB>(object);
            if (!light || !light->isSceneLight() || !light->getEnabled() || !std::isfinite(light->getIntensity()) ||
                light->getIntensity() <= 0) continue;
            top |= light->getName() == "Orca Top Light";
            front |= light->getName() == "Orca Front Light";
        }
        return top && front;
    }


    // The shared overhead key stays neutral and points more steeply down
    // so the print studio reads as lit from above in both renderers.
    auto keyLight = trans::TransDB::create<LightDB>();
    if (!keyLight) {
        LOG_ERROR("SceneHandler::createDefaultLights - Failed to create key light");
        return false;
    }
    keyLight->setName("Orca Top Light");
    keyLight->setLightTypeEnum(LightType::SCENE_LIGHT);
    keyLight->setColor(Vector3(1.0f, 1.0f, 1.0f));
    keyLight->setIntensity(1.10f);
    keyLight->setPosition(Vector3(-68.0f, 68.0f, 245.0f));
    keyLight->setFocalPoint(Vector3(0.0f, 0.0f, 0.0f)); // 指向原点
    keyLight->setEnabled(true);

    // LIGHT_FRONT_DIR=(0.699, 0.140, 0.699), diffuse=0.18
    auto fillLight = trans::TransDB::create<LightDB>();
    if (!fillLight) {
        LOG_ERROR("SceneHandler::createDefaultLights - Failed to create fill light");
        return false;
    }
    fillLight->setName("Orca Front Light");
    fillLight->setLightTypeEnum(LightType::SCENE_LIGHT);
    fillLight->setColor(Vector3(1.0f, 1.0f, 1.0f));
    fillLight->setIntensity(0.36f);
    fillLight->setPosition(Vector3(160.0f, 32.0f, 160.0f));
    fillLight->setFocalPoint(Vector3(0.0f, 0.0f, 0.0f));
    fillLight->setEnabled(true);

    LOG_INFO("SceneHandler::createDefaultLights - Created Orca-style top/front lights");
    return true;
}

// === 天空盒操作 ===

void SceneHandler::setSkyboxPreset(const QVariantMap& params) {
    auto docManager = DocumentManager::instance();
    if (!docManager) {
        m_context->setError(ActionErrorCode::SystemUnavailable, "DocumentManager not available");
        LOG_ERROR("SceneHandler::setSkyboxPreset - DocumentManager not available");
        return;
    }

    auto skyboxes = docManager->getDBInstancesByType(AppDBTypes::SKYBOX_DB);
    if (skyboxes.empty()) {
        if (!createSkybox(params)) m_context->setError(ActionErrorCode::Internal, "Could not create skybox");
        return;
    }

    auto skyboxDB = std::dynamic_pointer_cast<SkyboxDB>(skyboxes.front());
    if (!skyboxDB) {
        m_context->setError(ActionErrorCode::TargetNotFound, "Invalid skybox");
        LOG_ERROR("SceneHandler::setSkyboxPreset - Invalid SkyboxDB");
        return;
    }

    QString preset = params.value("preset", "normal").toString();

    auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("Set Skybox Preset");
    if (!guard) throw std::runtime_error("Document is unavailable for this edit");

    if (preset == "print-studio") {
        skyboxDB->applyPrintStudioPreset();
    } else if (preset == "studio") {
        skyboxDB->applyStudioPreset();
    } else if (preset == "minimal") {
        skyboxDB->applyMinimalPreset();
    } else if (preset == "editing") {
        skyboxDB->applyEditingEnvironment();
    } else if (preset == "technical") {
        skyboxDB->applyTechnicalEnvironment();
    } else {
        // 默认使用 Normal 环境（专业蓝灰）
        skyboxDB->applyNormalEnvironment();
    }

    guard->commit();
    LOG_INFO("SceneHandler::setSkyboxPreset - Applied preset '{}'", preset.toStdString());
}

void SceneHandler::setSkyboxColors(const QVariantMap& params) {
    auto docManager = DocumentManager::instance();
    if (!docManager) {
        m_context->setError(ActionErrorCode::SystemUnavailable, "DocumentManager not available");
        LOG_ERROR("SceneHandler::setSkyboxColors - DocumentManager not available");
        return;
    }

    auto skyboxes = docManager->getDBInstancesByType(AppDBTypes::SKYBOX_DB);
    if (skyboxes.empty()) {
        m_context->setError(ActionErrorCode::TargetNotFound, "No skybox found");
        LOG_WARN("SceneHandler::setSkyboxColors - No SkyboxDB found");
        return;
    }

    auto skyboxDB = std::dynamic_pointer_cast<SkyboxDB>(skyboxes.front());
    if (!skyboxDB) {
        m_context->setError(ActionErrorCode::TargetNotFound, "Invalid skybox");
        LOG_ERROR("SceneHandler::setSkyboxColors - Invalid SkyboxDB");
        return;
    }

    auto guard = DocumentManager::instance()->transactionDocument().beginTransaction("Set Skybox Colors");
    if (!guard) throw std::runtime_error("Document is unavailable for this edit");

    if (params.contains("skyColorTop")) {
        Vector3 color = extractVector3(params, "skyColorTop", Vector3(200, 210, 220));
        skyboxDB->setSkyColorTop(color);
    }
    if (params.contains("skyColorBottom")) {
        Vector3 color = extractVector3(params, "skyColorBottom", Vector3(235, 238, 242));
        skyboxDB->setSkyColorBottom(color);
    }
    if (params.contains("groundColor")) {
        Vector3 color = extractVector3(params, "groundColor", Vector3(180, 175, 170));
        skyboxDB->setGroundColor(color);
    }

    guard->commit();
    LOG_INFO("SceneHandler::setSkyboxColors - Colors updated");
}

// === 辅助方法 ===

bool SceneHandler::hasObjectOfType(int typeId) const {
    auto docManager = DocumentManager::instance();
    if (!docManager) {
        return false;
    }

    auto objects = docManager->getDBInstancesByType(trans::TypeID{static_cast<std::uint32_t>(typeId)});
    return !objects.empty();
}

Vector3 SceneHandler::extractVector3(const QVariantMap& params, const QString& key, const Vector3& defaultValue) {
    if (!params.contains(key)) {
        return defaultValue;
    }

    QVariant value = params.value(key);

    // 支持 QVariantMap 格式
    if (value.canConvert<QVariantMap>()) {
        QVariantMap map = value.toMap();

        // 支持 x/y/z 格式（用于 position 等）
        if (map.contains("x") || map.contains("y") || map.contains("z")) {
            return Vector3(
                map.value("x", defaultValue.x).toFloat(),
                map.value("y", defaultValue.y).toFloat(),
                map.value("z", defaultValue.z).toFloat()
            );
        }

        // 支持 r/g/b 格式（用于 color 等）
        return Vector3(
            map.value("r", defaultValue.x).toFloat(),
            map.value("g", defaultValue.y).toFloat(),
            map.value("b", defaultValue.z).toFloat()
        );
    }

    return defaultValue;
}
