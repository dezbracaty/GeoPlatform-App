#include <GlbDB.hpp>
#include <AppDBTypes.hpp>
#include <GlbDBImporter.hpp>
#include <DocumentManager.hpp>
#include <ModelPreviewService.h>
#include <ModelLoaderUtil.hpp>
#include <SystemTypes.hpp>
#include <transdb.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QtEndian>

#include <cmath>
#include <cstring>
#include <iostream>

namespace {

void appendU32(QByteArray& bytes, quint32 value) {
    const quint32 littleEndian = qToLittleEndian(value);
    bytes.append(
        reinterpret_cast<const char*>(&littleEndian), sizeof(littleEndian));
}

QByteArray triangleGlb() {
    QJsonObject root{
        {"asset", QJsonObject{{"version", "2.0"}, {"generator", "GlbDBImportCheck"}}},
        {"buffers", QJsonArray{QJsonObject{{"byteLength", 36}}}},
        {"bufferViews", QJsonArray{QJsonObject{
             {"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}, {"target", 34962}}}},
        {"accessors", QJsonArray{QJsonObject{
             {"bufferView", 0}, {"componentType", 5126}, {"count", 3},
             {"type", "VEC3"},
             {"min", QJsonArray{0.0, 0.0, 0.0}},
             {"max", QJsonArray{1.0, 1.0, 0.0}}}}},
        {"meshes", QJsonArray{QJsonObject{{"primitives", QJsonArray{
             QJsonObject{{"attributes", QJsonObject{{"POSITION", 0}}}}}}}}},
        {"nodes", QJsonArray{QJsonObject{{"mesh", 0}}}},
        {"scenes", QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}}},
        {"scene", 0}};

    QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    while (json.size() % 4 != 0) json.append(' ');

    QByteArray binary;
    QDataStream stream(&binary, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    stream << 0.0f << 0.0f << 0.0f
           << 1.0f << 0.0f << 0.0f
           << 0.0f << 1.0f << 0.0f;
    while (binary.size() % 4 != 0) binary.append('\0');

    QByteArray glb;
    appendU32(glb, 0x46546C67);
    appendU32(glb, 2);
    appendU32(glb, static_cast<quint32>(
        12 + 8 + json.size() + 8 + binary.size()));
    appendU32(glb, static_cast<quint32>(json.size()));
    appendU32(glb, 0x4E4F534A);
    glb.append(json);
    appendU32(glb, static_cast<quint32>(binary.size()));
    appendU32(glb, 0x004E4942);
    glb.append(binary);
    return glb;
}

bool near(float lhs, float rhs) {
    return std::abs(lhs - rhs) < 0.01f;
}

int fail(const char* message) {
    std::cerr << message << '\n';
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication application(argc, argv);
    if (ModelLoaderUtil::isFormatSupported(QStringLiteral("asset.glb")) ||
        ModelLoaderUtil::supportedFormats().contains(
            QStringLiteral("*.glb"), Qt::CaseInsensitive)) {
        return fail("Generic ModelLoaderUtil must not own the GLB import path");
    }

    const QByteArray source = triangleGlb();
    QTemporaryFile file;
    file.setFileTemplate(QDir::temp().filePath(QStringLiteral("geoplatform-glb-db-XXXXXX.glb")));
    if (!file.open() || file.write(source) != source.size() || !file.flush()) {
        return fail("Unable to create GLB test fixture");
    }

    auto result = GlbDBImporter{}.importFile(file.fileName().toStdString());
    if (!result.success || !result.asset ||
        result.printableTriangles.size() != 1 || result.vertexCount != 3 ||
        result.faceCount != 1) {
        return fail("DB importer did not produce the expected GLB asset");
    }
    const auto& bytes = result.asset->bytes();
    const std::size_t sourceByteCount = bytes.size();
    if (bytes.size() != static_cast<std::size_t>(source.size()) ||
        std::memcmp(bytes.data(), source.constData(), bytes.size()) != 0) {
        return fail("GlbAssetData did not retain the exact source bytes");
    }
    if (!near(result.boundingBoxMin.x, -500.0f) ||
        !near(result.boundingBoxMax.x, 500.0f) ||
        !near(result.boundingBoxMin.z, -500.0f) ||
        !near(result.boundingBoxMax.z, 500.0f)) {
        return fail("DB importer did not normalize GLB geometry to mm/Z-up");
    }

    auto db = trans::TransDB::create<GlbDB>();
    db->setSourceFile(file.fileName().toStdString());
    db->setFileFormat("glb");
    if (!db->replaceImportedAsset(std::move(result)) ||
        db->getTypeID() != AppDBTypes::GLB_DB || db->printableTriangles().size() != 1 ||
        isPrintableModelType(db->getTypeID())) {
        return fail("GlbDB did not remain a transient asset presentation");
    }
    const auto snapshot = db->acquireAssetSnapshot();
    if (!snapshot || !*snapshot || snapshot->revision != 1 ||
        snapshot->asset->bytes().size() != sourceByteCount) {
        return fail("GlbDB did not publish an immutable asset snapshot");
    }

    file.close();
    auto* previewService = ModelPreviewService::getInstance();
    previewService->invalidatePreview(file.fileName());
    qlonglong temporaryId = 0;
    bool temporaryReady = false;
    bool temporaryInvisible = false;
    bool temporaryReleased = false;
    bool temporaryAbsentAfterRelease = false;
    QString previewUrl;
    QString previewError;
    QEventLoop previewLoop;
    QObject::connect(
        previewService, &ModelPreviewService::temporaryPreviewDBReady,
        &previewLoop,
        [&](const QString& path, qlonglong id) {
            if (path != file.fileName()) return;
            temporaryId = id;
            temporaryReady = id < 0;
            const auto object = DocumentManager::instance()->getDBInstance(
                DBInstanceID(static_cast<DBInstanceID::ValueType>(id)));
            const auto previewDb = std::dynamic_pointer_cast<GlbDB>(object);
            temporaryInvisible = previewDb && previewDb->isTempDB() &&
                !previewDb->getVisible() && !previewDb->isPickable();
        });
    QObject::connect(
        previewService, &ModelPreviewService::temporaryPreviewDBReleased,
        &previewLoop,
        [&](const QString& path, qlonglong id) {
            if (path != file.fileName() || id != temporaryId) return;
            temporaryReleased = true;
            temporaryAbsentAfterRelease =
                !DocumentManager::instance()->getDBInstance(
                    DBInstanceID(static_cast<DBInstanceID::ValueType>(id)));
        });
    QObject::connect(
        previewService, &ModelPreviewService::previewReady, &previewLoop,
        [&](const QString& path, const QString& url) {
            if (path != file.fileName()) return;
            previewUrl = url;
            previewLoop.quit();
        });
    QObject::connect(
        previewService, &ModelPreviewService::previewFailed, &previewLoop,
        [&](const QString& path, const QString& error) {
            if (path != file.fileName()) return;
            previewError = error;
            previewLoop.quit();
        });
    QTimer::singleShot(20000, &previewLoop, &QEventLoop::quit);
    if (!previewService->requestPreview(file.fileName()).isEmpty()) {
        return fail("Uncached GLB preview unexpectedly returned synchronously");
    }
    previewLoop.exec();
    const QImage preview(QUrl(previewUrl).toLocalFile());
    if (!previewError.isEmpty() || previewUrl.isEmpty() ||
        preview.size() != QSize(512, 512)) {
        return fail("GLB preview generation did not produce a 512x512 image");
    }
    if (!temporaryReady || !temporaryInvisible || !temporaryReleased ||
        !temporaryAbsentAfterRelease ||
        previewService->temporaryPreviewDBCount() != 0) {
        return fail("GLB preview temporary DB lifecycle contract failed");
    }
    if (previewService->requestPreview(file.fileName()) != previewUrl) {
        return fail("Second GLB preview request did not hit the cache");
    }
    previewService->invalidatePreview(file.fileName());
    return 0;
}
