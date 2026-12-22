#include <ActionManager.hpp>
#include <DocumentManager.hpp>
#include <DBRelationsRegistration.hpp>
#include <EnvironmentSwitchHandler.hpp>
#include <PrintBedDB.hpp>
#include <SkyboxDB.hpp>
#include <TransactionManager.hpp>

#include <QCoreApplication>

#include <cmath>
#include <iostream>
#include <string>

namespace {

bool nearlyEqual(float left, float right) {
    return std::fabs(left - right) <= 1.0e-6f;
}

bool equalVector(const Vector3& left, const Vector3& right) {
    return nearlyEqual(left.x, right.x) &&
           nearlyEqual(left.y, right.y) &&
           nearlyEqual(left.z, right.z);
}

struct SceneAppearance {
    int skyboxPreset{0};
    bool skyboxVisible{false};
    bool imageBasedLighting{false};
    Vector3 skyColorTop;
    Vector3 skyColorBottom;
    Vector3 groundColor;
    Vector3 backgroundColor;
    std::string hdrTexturePath;
    std::string lightingTexturePath;
    std::string backgroundTexturePath;
    float lightingIntensity{0.0f};
    Vector3 gridColor;
    Vector3 boundColor;
    Vector3 bedColor;
    Vector3 bedDiffuseColor;
    float bedOpacity{0.0f};
    float bedMetallic{0.0f};
    float bedRoughness{0.0f};
};

SceneAppearance captureAppearance(
    const SkyboxDB& skybox,
    const PrintBedDB& printBed) {
    const auto material = printBed.getMaterial();
    SceneAppearance result;
    result.skyboxPreset = skybox.getPresetType();
    result.skyboxVisible = skybox.getVisible();
    result.imageBasedLighting = skybox.getUseImageBasedLighting();
    result.skyColorTop = skybox.getSkyColorTop();
    result.skyColorBottom = skybox.getSkyColorBottom();
    result.groundColor = skybox.getGroundColor();
    result.backgroundColor = skybox.getBackgroundColor();
    result.hdrTexturePath = skybox.getHdrTexturePath();
    result.lightingTexturePath = skybox.getLightingTexturePath();
    result.backgroundTexturePath = skybox.getBackgroundTexturePath();
    result.lightingIntensity = skybox.getLightingIntensity();
    result.gridColor = printBed.getGridColor();
    result.boundColor = printBed.getBoundColor();
    if (material) {
        result.bedColor = material->getColor();
        result.bedDiffuseColor = material->getDiffuseColor();
        result.bedOpacity = material->getOpacity();
        result.bedMetallic = material->getMetallic();
        result.bedRoughness = material->getRoughness();
    }
    return result;
}

bool operator==(
    const SceneAppearance& left,
    const SceneAppearance& right) {
    return left.skyboxPreset == right.skyboxPreset &&
           left.skyboxVisible == right.skyboxVisible &&
           left.imageBasedLighting == right.imageBasedLighting &&
           equalVector(left.skyColorTop, right.skyColorTop) &&
           equalVector(left.skyColorBottom, right.skyColorBottom) &&
           equalVector(left.groundColor, right.groundColor) &&
           equalVector(left.backgroundColor, right.backgroundColor) &&
           left.hdrTexturePath == right.hdrTexturePath &&
           left.lightingTexturePath == right.lightingTexturePath &&
           left.backgroundTexturePath == right.backgroundTexturePath &&
           nearlyEqual(left.lightingIntensity, right.lightingIntensity) &&
           equalVector(left.gridColor, right.gridColor) &&
           equalVector(left.boundColor, right.boundColor) &&
           equalVector(left.bedColor, right.bedColor) &&
           equalVector(left.bedDiffuseColor, right.bedDiffuseColor) &&
           nearlyEqual(left.bedOpacity, right.bedOpacity) &&
           nearlyEqual(left.bedMetallic, right.bedMetallic) &&
           nearlyEqual(left.bedRoughness, right.bedRoughness);
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    GeoPlatform::DBRelations::registerModule();

    auto* document = DocumentManager::instance();
    auto* actionManager = ActionManager::getInstance();
    auto skybox = AutoRegisterDB::create<SkyboxDB>();
    auto printBed = AutoRegisterDB::create<PrintBedDB>();
    if (!document || !actionManager || !skybox || !printBed ||
        !printBed->getMaterial()) {
        return fail("failed to create environment scene-isolation fixture");
    }

    skybox->applyPrintStudioPreset();
    skybox->setBackgroundColor(Vector3(12.0f, 34.0f, 56.0f));
    printBed->setGridColor(Vector3(0.12f, 0.34f, 0.56f));
    printBed->setBoundColor(Vector3(0.65f, 0.43f, 0.21f));
    const auto material = printBed->getMaterial();
    if (document->getOwner(material->getDBInstanceID()) !=
        printBed->getDBInstanceID()) {
        return fail("Actor material relation is invalid");
    }
    material->setColor(Vector3(0.17f, 0.29f, 0.41f));
    material->setDiffuseColor(Vector3(0.23f, 0.37f, 0.53f));
    material->setOpacity(0.87f);
    material->setMetallic(0.63f);
    material->setRoughness(0.27f);

    auto& transactions = TransactionManager::instance();
    transactions.clear();
    const SceneAppearance expected = captureAppearance(*skybox, *printBed);

    EnvironmentSwitchHandler::switchEnvironment(QStringLiteral("slicing"));
    EnvironmentSwitchHandler::switchEnvironment(QStringLiteral("preview"));
    EnvironmentSwitchHandler::switchEnvironment(QStringLiteral("normal"));

    if (actionManager->currentEnvironment() != QStringLiteral("normal")) {
        return fail("environment routing did not reach normal");
    }
    if (!(captureAppearance(*skybox, *printBed) == expected)) {
        return fail("environment routing mutated shared scene appearance DBs");
    }
    if (transactions.getUndoStackSize() != 0 ||
        transactions.getRedoStackSize() != 0) {
        return fail("environment routing polluted transaction history");
    }

    actionManager->cleanupBeforeShutdown();
    const DBInstanceID materialId = material->getDBInstanceID();
    {
        TransientUpdateGuard guard;
        if (!printBed->removeMaterial() ||
            printBed->getMaterial() ||
            document->getDBInstance(materialId)) {
            return fail("Actor MaterialDB was not explicitly removed");
        }
        document->unregisterDBInstance(printBed->getDBInstanceID());
        document->unregisterDBInstance(skybox->getDBInstanceID());
    }
    return 0;
}
