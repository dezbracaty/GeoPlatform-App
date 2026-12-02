#include "SceneHandler.hpp"
#include "InteractionRegistration.hpp"

REGISTER_INTERACTION_ACTION(
    SceneHandler, "scene.init", "scene.skybox.preset", "scene.skybox.colors")
GPLATFORM_ADD_MODULE_REGISTRATION(
    GPlatform::Interaction::moduleRegistrations,
    ActionHandlerRegistry::instance().registerFactory(
        QStringLiteral("scene.theme.set"), [] {
            return std::make_shared<SceneHandler>(nullptr, HandlerType::Background);
        }))
#include "ActionHandlerRegistry.hpp"
#include "SliceSettingsBridge.hpp"
#include <DocumentManager.hpp>
#include <TransactionManager.hpp>
#include <SkyboxDB.hpp>
#include <PrintBedDB.hpp>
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
            QCoreApplication::applicationDirPath() + "/../share/GPlatform/models/blackbelt_platform.STL",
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

namespace {
Polygon2 printableAreaFromParams(const QVariantMap& params,
                                 float x, float y, float width, float height) {
    Polygon2 area;
    const QVariantList points = params.value("printableArea").toList();
    area.reserve(static_cast<std::size_t>(points.size()));
    for (const QVariant& pointValue : points) {
        const QVariantMap point = pointValue.toMap();
        if (!point.contains("x") || !point.contains("y")) {
            continue;
        }
        area.emplace_back(point.value("x").toFloat(), point.value("y").toFloat());
    }
    if (area.size() < 3) {
        area = {Vector2(x, y), Vector2(x + width, y),
                Vector2(x + width, y + height), Vector2(x, y + height)};
    }
    return area;
}

bool sameFloat(float left, float right) {
    return std::abs(left - right) <= 0.001f;
}

PrintBedToolRegions toolOnlyRegionsFromParams(const QVariantMap& params) {
    PrintBedToolRegions regions;
    const auto tools = params.value("toolOnlyRegions").toList();
    if (tools.size() != qsizetype(regions.size())) return regions;

    const auto readRing = [](const QVariant& value) {
        Polygon2 ring;
        const auto points = value.toList();
        if (points.size() < 3) return ring;
        ring.reserve(static_cast<std::size_t>(points.size()));
        for (const auto& value : points) {
            const auto point = value.toMap();
            bool xOk = false, yOk = false;
            const auto x = point.value("x").toFloat(&xOk);
            const auto y = point.value("y").toFloat(&yOk);
            if (!xOk || !yOk || !std::isfinite(x) || !std::isfinite(y))
                return Polygon2{};
            ring.emplace_back(x, y);
        }
        return ring;
    };
    for (std::size_t tool = 0; tool < regions.size(); ++tool) {
        for (const auto& value : tools[tool].toList()) {
            const auto fields = value.toMap();
            auto outline = readRing(fields.value("outline"));
            if (outline.empty()) return {};
            auto& region = regions[tool].emplace_back();
            region.push_back(std::move(outline));
            for (const auto& hole : fields.value("holes").toList()) {
                auto ring = readRing(hole);
                if (ring.empty()) return {};
                region.push_back(std::move(ring));
            }
        }
    }
    return regions;
}

std::shared_ptr<PrintBedTemplateDB> findPrintBedTemplate(
    DocumentManager* document,
    const std::string& modelId,
    const std::string& variantId) {
    if (!document || (modelId.empty() && variantId.empty())) {
        return {};
    }
    for (const auto& object :
         document->getDBInstancesByType(TypeID::PRINT_BED_TEMPLATE_DB)) {
        const auto candidate =
            std::dynamic_pointer_cast<PrintBedTemplateDB>(object);
        if (candidate && candidate->getModelId() == modelId &&
            candidate->getVariantId() == variantId) {
            return candidate;
        }
    }
    return {};
}

void configurePrintBedTemplate(
    const std::shared_ptr<PrintBedTemplateDB>& definition,
    const QVariantMap& params,
    const PrintBedToolRegions& toolOnlyRegions,
    const Vector3& origin,
    float width,
    float height,
    float thickness,
    float printHeight) {
    if (!definition) return;

    definition->setModelId(
        params.value("modelId").toString().toStdString());
    definition->setVariantId(
        params.value("variantId").toString().toStdString());
    definition->setVendor(
        params.value("bedVendor").toString().toStdString());
    definition->setPrinterModel(
        params.value("printerModel").toString().toStdString());
    definition->setWidth(width);
    definition->setHeight(height);
    definition->setThickness(thickness);
    definition->setPrintHeight(printHeight);
    definition->setOrigin(origin);
    definition->setPrintableArea(
        printableAreaFromParams(params, origin.x, origin.y, width, height));
    definition->setToolOnlyRegions(toolOnlyRegions);
    definition->setBedModelPath(
        params.value("bedModelPath").toString().toStdString());
    definition->setBedTexturePath(
        params.value("bedTexturePath").toString().toStdString());
    definition->setMaxTemperature(
        params.value("maxTemperature", 100.0).toFloat());
    definition->setHeated(params.value("heated", true).toBool());
}
} // namespace

SceneHandler::SceneHandler(QObject* parent, HandlerType handlerType)
    : StandardActionHandler(parent), m_handlerType(handlerType) {
    QObject::connect(SliceSettingsBridge::instance(),
                     &SliceSettingsBridge::machineSelectionChanged,
                     this,
                     &SceneHandler::syncPrintBedFromActiveMachine,
                     Qt::QueuedConnection);
}

void SceneHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::onEnter(context);

    QString actionCode = context->getActionCode();
    QVariantMap params = context->getParams();

    // 根据 actionCode 执行不同的场景操作
    if (actionCode == "scene.init") {
        initScene(params);
    } else if (actionCode == "scene.skybox.preset") {
        setSkyboxPreset(params);
    } else if (actionCode == "scene.skybox.colors") {
        setSkyboxColors(params);
    } else if (actionCode == "scene.theme.set") {
        setTheme(params);
    } else {
        LOG_WARN("SceneHandler: Unknown action code: {}", actionCode.toStdString());
    }

    // 场景操作是同步的，立即调用 onExit 清理 Handler 状态
    onExit();
}

void SceneHandler::setTheme(const QVariantMap& params) {
    const auto dark = params.constFind(QStringLiteral("dark"));
    if (dark == params.cend() || dark->metaType().id() != QMetaType::Bool) {
        m_context->setError(ActionErrorCode::InvalidParams,
                            QStringLiteral("scene.theme.set requires a boolean dark parameter"));
        return;
    }

    const auto themes = DocumentManager::instance()->getDBInstancesByType(TypeID::THEME_DB);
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

void SceneHandler::initScene(const QVariantMap& params) {
    const QVariantMap bedParams = params.value("printBed").toMap();
    const auto positive = [&bedParams](const char* key, double fallback) {
        bool ok = false;
        const double value = bedParams.value(key, fallback).toDouble(&ok);
        return ok && std::isfinite(value) && value > 0 && value <= std::numeric_limits<float>::max();
    };
    if (!positive("width", 200) || !positive("height", 200) ||
        !positive("printHeight", 200) || !positive("thickness", .08)) {
        m_context->setError(ActionErrorCode::InvalidParams, tr("Invalid printable volume"));
        return;
    }
    for (const auto* coordinate : {"x", "y", "z"}) {
        bool ok = false;
        const double value = bedParams.value(coordinate, 0).toDouble(&ok);
        if (!ok || !std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
            m_context->setError(ActionErrorCode::InvalidParams, tr("Invalid print origin"));
            return;
        }
    }
    const auto area = bedParams.value("printableArea").toList();
    if (bedParams.contains("printableArea")) {
        if (area.size() < 3) {
            m_context->setError(ActionErrorCode::InvalidParams, tr("Invalid printable polygon"));
            return;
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
                    return;
                }
            }
            const auto next = area[(index + 1) % area.size()].toMap();
            twiceArea += coordinates.value("x").toDouble() * next.value("y").toDouble()
                - coordinates.value("y").toDouble() * next.value("x").toDouble();
        }
        if (!std::isfinite(twiceArea) || std::abs(twiceArea) < 1e-6) {
            m_context->setError(ActionErrorCode::InvalidParams, tr("Printable polygon has no area"));
            return;
        }
    }
    auto* document = DocumentManager::instance();
    if (!document || TransactionManager::instance().isInTransaction()) {
        m_context->setError(ActionErrorCode::SystemUnavailable,
                            tr("Scene initialization requires an idle document"));
        return;
    }
    TransactionGuard transaction("Initialize print scene");
    try {
        auto sky = params.value("skybox").toMap();
        if (!sky.contains("preset")) sky.insert("preset", "print-studio");
        const bool skyReady = !params.value("enableSkybox", true).toBool() || createSkybox(sky);
        const bool bedReady = createPrintBed(bedParams);
        const bool lightsReady = createDefaultLights();
        const auto beds = document->getDBInstancesByType(TypeID::PRINT_BED_DB);
        const auto bed = beds.size() == 1 ? std::dynamic_pointer_cast<PrintBedDB>(beds.front()) : nullptr;
        const auto definition = bed ? bed->getTemplateDB() : nullptr;
        const bool matches = definition &&
            definition->getModelId() == bedParams.value("modelId").toString().toStdString() &&
            definition->getVariantId() == bedParams.value("variantId").toString().toStdString() &&
            sameFloat(bed->getWidth(), bedParams.value("width", 200).toFloat()) &&
            sameFloat(bed->getHeight(), bedParams.value("height", 200).toFloat()) &&
            sameFloat(bed->getPrintHeight(), bedParams.value("printHeight", 200).toFloat()) &&
            sameFloat(definition->getThickness(), bedParams.value("thickness", .08).toFloat()) &&
            bed->getOrigin() == Vector3(bedParams.value("x", 0).toFloat(),
                bedParams.value("y", 0).toFloat(), bedParams.value("z", 0).toFloat()) &&
            bed->getPrintableArea() == printableAreaFromParams(bedParams,
                bedParams.value("x", 0).toFloat(), bedParams.value("y", 0).toFloat(),
                bedParams.value("width", 200).toFloat(), bedParams.value("height", 200).toFloat());
        const bool cameraReady = !document->getDBInstancesByType(TypeID::CAMERA_DB).empty();
        if (!skyReady || !bedReady || !lightsReady || !matches || !cameraReady) {
            transaction.rollback();
            m_context->setError(ActionErrorCode::Internal,
                                tr("Print scene initialization is incomplete or does not match the machine"));
            return;
        }
        transaction.commit();
        m_context->setResult(QVariantMap{{"sceneReady", true},
            {"printBedId", QString::number(bed->getDBInstanceID().getValue())},
            {"machineModelId", bedParams.value("modelId")},
            {"machineVariantId", bedParams.value("variantId")},
            {"skyboxReady", skyReady}, {"lightsReady", lightsReady}});
        LOG_INFO("SceneHandler::initScene - Scene initialized successfully");
    } catch (...) {
        transaction.rollback();
        throw;
    }
    // Optional STL scenery is independent from the core print scene contract.
    const auto printer = params.value("printerModel").toMap();
    if (params.value("enablePrinterModel", printer.value("enabled", false)).toBool() &&
        !printer.value("filePath").toString().isEmpty()) createPrinterModel(printer);
}

bool SceneHandler::createSkybox(const QVariantMap& params) {
    // 幂等性检查：如果已存在 SkyboxDB，直接返回成功
    if (hasObjectOfType(static_cast<int>(TypeID::SKYBOX_DB))) {
        LOG_DEBUG("SceneHandler::createSkybox - Skybox already exists, skipping creation");
        return DocumentManager::instance()->getDBInstancesByType(TypeID::SKYBOX_DB).size() == 1;
    }

    std::unique_ptr<TransactionGuard> transaction;
    if (!TransactionManager::instance().isInTransaction())
        transaction = std::make_unique<TransactionGuard>("Create Skybox");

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
    return true;
}

bool SceneHandler::createPrintBed(const QVariantMap& params) {
    const auto establishActiveBed = [] {
        auto* document = DocumentManager::instance();
        const auto beds = document->getDBInstancesByType(TypeID::PRINT_BED_DB);
        DBInstanceID first;
        for (const auto& bed : beds)
            if (!first.isValid() || bed->getDBInstanceID().getValue()<first.getValue()) first = bed->getDBInstanceID();
        for (const auto& value : document->getDBInstancesByType(TypeID::SLICING_CONFIG_DB)) {
            const auto config = std::dynamic_pointer_cast<GPlatform::SlicingConfigDB>(value);
            if (config && !document->getDB<PrintBedDB>(config->getActivePrintBedDBId()))
                config->setActivePrintBedDBId(first);
        }
    };
    // 幂等性检查：如果已存在 PrintBedDB，直接返回成功
    if (hasObjectOfType(static_cast<int>(TypeID::PRINT_BED_DB))) {
        establishActiveBed();
        LOG_DEBUG("SceneHandler::createPrintBed - PrintBed already exists, skipping creation");
        return true;
    }


    const std::string modelId =
        params.value("modelId").toString().toStdString();
    const std::string variantId =
        params.value("variantId").toString().toStdString();
    auto printBedTemplate = findPrintBedTemplate(
        DocumentManager::instance(), modelId, variantId);
    if (!printBedTemplate) {
        printBedTemplate = trans::TransDB::create<PrintBedTemplateDB>();
    }
    if (!printBedTemplate) {
        LOG_ERROR("SceneHandler::createPrintBed - Failed to create PrintBedTemplateDB");
        return false;
    }

    auto printBed = trans::TransDB::create<PrintBedDB>();
    if (!printBed) {
        LOG_ERROR("SceneHandler::createPrintBed - Failed to create PrintBedDB");
        return false;
    }
    printBed->setTemplateDBId(printBedTemplate->getDBInstanceID());

    // libslicer exposes x/y as the printable area's lower-left origin.
    float x = params.value("x", 0.0).toFloat();
    float y = params.value("y", 0.0).toFloat();
    float z = params.value("z", 0.0).toFloat();
    Vector3 origin(x, y, z);
    // PrintBed geometry is authored in the machine coordinate system. Keep the
    // generic Actor transform at identity or a non-zero printable-area origin
    // would be applied twice by ActorDBSync.
    printBed->setPosition(Vector3(0.0f, 0.0f, 0.0f));

    const QString printerModel = params.value("printerModel").toString();

    // 这些值由 libslicer 对当前机型 preset 解析后传入。200 mm 仅用于库初始化失败时
    // 保持场景仍可操作，不代表任何具体打印机配置。
    float width = params.value("width", 200.0).toFloat();
    float height = params.value("height", 200.0).toFloat();
    float thickness = params.value("thickness", 0.08).toFloat();
    if (width <= 0.0f || height <= 0.0f) {
        LOG_ERROR("SceneHandler::createPrintBed - Invalid printable area {}x{} from machine selection",
                  width, height);
        return false;
    }

    const float printHeight = params.value("printHeight", 200.0).toFloat();
    configurePrintBedTemplate(printBedTemplate, params, toolOnlyRegionsFromParams(params),
                              origin, width, height, thickness, printHeight);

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
             width, height, thickness, origin.x, origin.y, origin.z,
             printerModel.toStdString());
    establishActiveBed();
    return true;
}

void SceneHandler::syncPrintBedFromActiveMachine() {
    auto* document = DocumentManager::instance();
    if (!document || document->getDBInstancesByType(TypeID::PRINT_BED_DB).empty()) {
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
    const auto printBeds = document->getDBInstancesByType(TypeID::PRINT_BED_DB);
    if (printBeds.empty()) {
        return createPrintBed(params);
    }
    // All real plates share the selected machine definition. Preserve each
    // plate's display transform and project-local printing semantics.
    const auto toolOnlyRegions = toolOnlyRegionsFromParams(params);
    const auto syncOne = [&](const std::shared_ptr<AutoRegisterDB>& bedObject) -> bool {
        auto printBed = std::dynamic_pointer_cast<PrintBedDB>(bedObject);
        if (!printBed) {
            LOG_ERROR("SceneHandler::syncPrintBed - Existing print bed has an invalid type");
            return false;
        }

        const float x = params.value("x", 0.0).toFloat();
        const float y = params.value("y", 0.0).toFloat();
        const float z = params.value("z", 0.0).toFloat();
        const float width = params.value("width").toFloat();
        const float height = params.value("height").toFloat();
        const float printHeight = params.value("printHeight").toFloat();
        const float thickness = params.value("thickness", printBed->getThickness()).toFloat();
        if (width <= 0.0f || height <= 0.0f || printHeight <= 0.0f) {
            LOG_ERROR("SceneHandler::syncPrintBed - Invalid machine volume {}x{}x{}",
                      width, height, printHeight);
            return false;
        }

        const Vector3 origin(x, y, z);
        const Polygon2 printableArea = printableAreaFromParams(params, x, y, width, height);
        const std::string bedVendor = params.value("bedVendor").toString().toStdString();
        const std::string printerModel = params.value("printerModel").toString().toStdString();
        const std::string bedModelPath = params.value("bedModelPath").toString().toStdString();
        const std::string bedTexturePath = params.value("bedTexturePath").toString().toStdString();
        const std::string modelId = params.value("modelId").toString().toStdString();
        const std::string variantId = params.value("variantId").toString().toStdString();
        const auto currentTemplate = printBed->getTemplateDB();
        const bool identityChanged = !currentTemplate ||
            currentTemplate->getModelId() != modelId ||
            currentTemplate->getVariantId() != variantId;

        const bool geometryChanged = !sameFloat(printBed->getWidth(), width) ||
            !sameFloat(printBed->getHeight(), height) ||
            !sameFloat(printBed->getThickness(), thickness) ||
            !sameFloat(printBed->getPrintHeight(), printHeight) ||
            printBed->getOrigin() != origin || printBed->getPrintableArea() != printableArea;
        const bool visualChanged = printBed->getBedVendor() != bedVendor ||
            printBed->getBedPrinterModel() != printerModel ||
            printBed->getBedModelPath() != bedModelPath ||
            printBed->getBedTexturePath() != bedTexturePath ||
            (currentTemplate && !(currentTemplate->getToolOnlyRegions() == toolOnlyRegions));

        if (!identityChanged && !geometryChanged && !visualChanged) {
            return true;
        }

        // The platform is a projection of the active slicing configuration, not
        // an independently undoable document edit.
        DerivedUpdateGuard derivedUpdate;
        auto printBedTemplate = currentTemplate;
        if (identityChanged) {
            printBedTemplate = findPrintBedTemplate(document, modelId, variantId);
        }
        if (!printBedTemplate) {
            printBedTemplate = trans::TransDB::create<PrintBedTemplateDB>();
            if (!printBedTemplate) {
                LOG_ERROR("SceneHandler::syncPrintBed - Failed to create PrintBedTemplateDB");
                return false;
            }
        }
        configurePrintBedTemplate(printBedTemplate, params, toolOnlyRegions,
                                  origin, width, height, thickness, printHeight);
        if (printBed->getTemplateDBId() != printBedTemplate->getDBInstanceID()) {
            printBed->setTemplateDBId(printBedTemplate->getDBInstanceID());
        }
        if (geometryChanged && fitCamera) {
            if (auto cameraDB = CameraNavigationController::currentCamera()) {
                CameraNavigationController::fitScene(cameraDB);
            }
        }

        LOG_INFO("SceneHandler::syncPrintBed - Synced machine '{}' platform {}x{}x{} at origin ({},{},{}) resourcesChanged={}",
                 printerModel, width, height, printHeight, x, y, z, visualChanged);
        return true;
    };
    for (const auto& bed : printBeds) if (!syncOne(bed)) return false;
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
        "printer_model_load",
        QString("正在加载打印机模型..."));

    // 使用 QtConcurrent 在后台线程加载 STL
    (void)QtConcurrent::run([filePath, modelName, position, color, zOffset, taskId]() {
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
        auto polyData = loader.loadSTLSyncPolyData(filePath);

        if (!polyData || polyData->GetNumberOfCells() <= 0) {
            LOG_ERROR("SceneHandler::createPrinterModel - Failed to load model: {}", filePath.toStdString());
            // 返回主线程清理任务
            QMetaObject::invokeMethod(qApp, [taskId]() {
                TaskStateNotifier::instance()->endTask(taskId);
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
            [polyData = std::move(polyData), modelName, filePath, position, color, zOffset, taskId]() mutable {
            // 50% - begin publishing the model graph
            TaskStateNotifier::instance()->updateProgress(taskId, 0.5f);

            TransactionGuard guard("Create Printer Model");
            ModelGraphUtil::InstanceCreateInfo instanceInfo;
            instanceInfo.printable = false;
            auto graph = ModelGraphUtil::createSinglePartObject(
                {modelName.toStdString(), filePath.toStdString(), "stl", false},
                polyData, instanceInfo);
            if (!graph || !graph.instance || graph.parts.empty()) {
                LOG_ERROR("SceneHandler::createPrinterModel - Failed to create model graph: {}",
                          graph.error);
                TaskStateNotifier::instance()->endTask(taskId);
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

            // 结束任务
            TaskStateNotifier::instance()->endTask(taskId);
        });
    });

    // 异步加载已启动，返回 true
    return true;
}

bool SceneHandler::createDefaultLights() {
    // 幂等性检查：如果已存在灯光，跳过创建
    if (hasObjectOfType(static_cast<int>(TypeID::LIGHT_DB))) {
        LOG_DEBUG("SceneHandler::createDefaultLights - Checking existing startup lights");
        bool top = false, front = false;
        for (const auto& object : DocumentManager::instance()->getDBInstancesByType(TypeID::LIGHT_DB)) {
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
        LOG_ERROR("SceneHandler::setSkyboxPreset - DocumentManager not available");
        return;
    }

    auto skyboxes = docManager->getDBInstancesByType(TypeID::SKYBOX_DB);
    if (skyboxes.empty()) {
        createSkybox(params);
        return;
    }

    auto skyboxDB = std::dynamic_pointer_cast<SkyboxDB>(skyboxes.front());
    if (!skyboxDB) {
        LOG_ERROR("SceneHandler::setSkyboxPreset - Invalid SkyboxDB");
        return;
    }

    QString preset = params.value("preset", "normal").toString();

    TransactionGuard guard("Set Skybox Preset");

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

    LOG_INFO("SceneHandler::setSkyboxPreset - Applied preset '{}'", preset.toStdString());
}

void SceneHandler::setSkyboxColors(const QVariantMap& params) {
    auto docManager = DocumentManager::instance();
    if (!docManager) {
        LOG_ERROR("SceneHandler::setSkyboxColors - DocumentManager not available");
        return;
    }

    auto skyboxes = docManager->getDBInstancesByType(TypeID::SKYBOX_DB);
    if (skyboxes.empty()) {
        LOG_WARN("SceneHandler::setSkyboxColors - No SkyboxDB found");
        return;
    }

    auto skyboxDB = std::dynamic_pointer_cast<SkyboxDB>(skyboxes.front());
    if (!skyboxDB) {
        LOG_ERROR("SceneHandler::setSkyboxColors - Invalid SkyboxDB");
        return;
    }

    TransactionGuard guard("Set Skybox Colors");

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

    LOG_INFO("SceneHandler::setSkyboxColors - Colors updated");
}

// === 辅助方法 ===

bool SceneHandler::hasObjectOfType(int typeId) const {
    auto docManager = DocumentManager::instance();
    if (!docManager) {
        return false;
    }

    auto objects = docManager->getDBInstancesByType(static_cast<TypeID>(typeId));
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
