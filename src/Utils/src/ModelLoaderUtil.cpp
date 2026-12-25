#include "ModelLoaderUtil.hpp"
#include "Foundation/Log.h"

// VTK 头文件
#include <vtkSmartPointer.h>
#include <vtkSTLReader.h>
#include <vtkOBJReader.h>
#include <vtkGLTFReader.h>
#include <vtkPLYReader.h>
#include <vtk3DSImporter.h>
#include <vtkOBJImporter.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkCellArray.h>
#include <vtkTriangle.h>
#include <vtkFloatArray.h>
#include <vtkPointData.h>
#include <vtkCellData.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkActorCollection.h>
#include <vtkNew.h>
#include <vtkMultiBlockDataSet.h>
#include <vtkCompositeDataIterator.h>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkErrorCode.h>
#include <vtksys/SystemTools.hxx>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryFile>
#include <QtEndian>
#include <limits>

namespace {

constexpr auto kIridescenceExtension = "KHR_materials_iridescence";

bool validateSTLIntegrity(const QString& path, QString& error) {
    // Use the reader's text/binary classification; a binary header may start
    // with "solid". VTK intentionally ignores bad binary facet counts and
    // silently reads until EOF, so enforce the file contract before Update()
    // can publish partial geometry or allocate from an untrusted count.
    if (vtksys::SystemTools::DetectFileType(path.toStdString().c_str()) ==
        vtksys::SystemTools::FileTypeText) {
        return true;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("Unable to read STL file: %1").arg(file.errorString());
        return false;
    }
    const auto header = file.read(84);
    if (header.size() != 84) {
        error = QStringLiteral("Binary STL header is incomplete");
        return false;
    }
    const auto count = qFromLittleEndian<quint32>(header.constData() + 80);
    const quint64 expectedSize = quint64{84} + quint64{50} * count;
    if (expectedSize != static_cast<quint64>(file.size())) {
        error = QStringLiteral(
            "Binary STL has an invalid triangle count or incomplete records "
            "(%1 faces require %2 bytes; file contains %3 bytes)")
            .arg(count).arg(expectedSize).arg(file.size());
        return false;
    }
    return true;
}

bool arrayContainsString(const QJsonArray& values, const QString& target) {
    for (const QJsonValue& value : values) {
        if (value.isString() && value.toString() == target) {
            return true;
        }
    }
    return false;
}

QJsonValue removeExtensionRecursively(const QJsonValue& value,
                                      const QString& extensionName) {
    if (value.isArray()) {
        QJsonArray result;
        const QJsonArray source = value.toArray();
        for (const QJsonValue& entry : source) {
            if (entry.isString() && entry.toString() == extensionName) {
                continue;
            }
            result.append(removeExtensionRecursively(entry, extensionName));
        }
        return result;
    }

    if (value.isObject()) {
        QJsonObject result;
        const QJsonObject source = value.toObject();
        for (auto it = source.constBegin(); it != source.constEnd(); ++it) {
            if (it.key() == extensionName) {
                continue;
            }
            result.insert(it.key(),
                          removeExtensionRecursively(it.value(), extensionName));
        }
        return result;
    }

    return value;
}

bool sanitizeRequiredIridescence(const QByteArray& jsonBytes,
                                 QByteArray& sanitizedJson,
                                 QString& errorMessage) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        errorMessage = QStringLiteral("Invalid glTF JSON: %1").arg(parseError.errorString());
        return false;
    }

    const QJsonObject root = document.object();
    const QString extensionName = QString::fromLatin1(kIridescenceExtension);
    if (!arrayContainsString(root.value(QStringLiteral("extensionsRequired")).toArray(),
                             extensionName)) {
        return false;
    }

    const QJsonValue sanitized = removeExtensionRecursively(root, extensionName);
    sanitizedJson = QJsonDocument(sanitized.toObject()).toJson(QJsonDocument::Compact);
    return true;
}

bool createCompatibleGltf(const QString& sourcePath,
                          QTemporaryFile& temporaryFile,
                          QString& errorMessage) {
    QFile sourceFile(sourcePath);
    if (!sourceFile.open(QIODevice::ReadOnly)) {
        errorMessage = QStringLiteral("Unable to read glTF compatibility metadata");
        return false;
    }

    QByteArray sanitizedJson;
    if (!sanitizeRequiredIridescence(sourceFile.readAll(),
                                     sanitizedJson,
                                     errorMessage)) {
        return false;
    }

    const QString sourceDirectory = QFileInfo(sourcePath).absolutePath();
    temporaryFile.setFileTemplate(
        sourceDirectory + QStringLiteral("/.geoplatform-gltf-XXXXXX.gltf"));
    if (!temporaryFile.open()) {
        errorMessage = QStringLiteral(
            "Unable to create a compatible glTF beside its external resources");
        return false;
    }
    if (temporaryFile.write(sanitizedJson) != sanitizedJson.size() ||
        !temporaryFile.flush()) {
        errorMessage = QStringLiteral("Unable to write temporary compatible glTF");
        return false;
    }
    temporaryFile.close();
    return true;
}

} // namespace

bool ModelLoaderUtil::isFormatSupported(const QString& filePath) {
    QFileInfo fileInfo(filePath);
    QString suffix = fileInfo.suffix().toLower();

    QStringList supportedSuffixes = {
        "stl", "obj", "gltf", "ply", "3ds", "dae", "fbx"
    };

    return supportedSuffixes.contains(suffix);
}

QString ModelLoaderUtil::getFormatType(const QString& filePath) {
    QFileInfo fileInfo(filePath);
    return fileInfo.suffix().toLower();
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::loadModel(const QString& filePath, float scale) {
    LoadResult result;

    if (!checkFileReadable(filePath, result)) {
        return result;
    }

    QString format = getFormatType(filePath);
    LOG_INFO("Loading model file: {} (format: {})", filePath.toStdString(), format.toStdString());

    if (format == "stl") {
        result = loadSTL(filePath, scale);
    } else if (format == "obj") {
        result = loadOBJ(filePath, scale);
    } else if (format == "gltf") {
        result = loadGLTF(filePath, scale);
    } else if (format == "ply") {
        result = loadPLY(filePath, scale);
    } else if (format == "3ds") {
        result = load3DS(filePath, scale);
    } else if (format == "dae") {
        result = loadDAE(filePath, scale);
    } else if (format == "fbx") {
        result = loadFBX(filePath, scale);
    } else {
        result.success = false;
        result.errorMessage = QString("Unsupported file format: %1").arg(format);
        LOG_ERROR("Unsupported file format: {}", format.toStdString());
    }

    return result;
}

bool ModelLoaderUtil::checkFileReadable(const QString& filePath, LoadResult& result) {
    QFileInfo fileInfo(filePath);

    if (!fileInfo.exists()) {
        result.success = false;
        result.errorMessage = QString("File does not exist: %1").arg(filePath);
        LOG_ERROR("File does not exist: {}", filePath.toStdString());
        return false;
    }

    if (!fileInfo.isFile()) {
        result.success = false;
        result.errorMessage = QString("Path is not a file: %1").arg(filePath);
        LOG_ERROR("Path is not a file: {}", filePath.toStdString());
        return false;
    }

    if (!fileInfo.isReadable()) {
        result.success = false;
        result.errorMessage = QString("File is not readable: %1").arg(filePath);
        LOG_ERROR("File is not readable: {}", filePath.toStdString());
        return false;
    }

    return true;
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::loadSTL(const QString& filePath, float scale) {
    LoadResult result;

    if (!validateSTLIntegrity(filePath, result.errorMessage)) {
        LOG_ERROR("Invalid STL '{}': {}", filePath.toStdString(), result.errorMessage.toStdString());
        return result;
    }

    vtkSmartPointer<vtkSTLReader> reader = vtkSmartPointer<vtkSTLReader>::New();
    bool readFailed = false;
    vtkNew<vtkCallbackCommand> readError;
    readError->SetClientData(&readFailed);
    readError->SetCallback([](vtkObject*, unsigned long, void* clientData, void*) {
        *static_cast<bool*>(clientData) = true;
    });
    reader->AddObserver(vtkCommand::ErrorEvent, readError);
    reader->SetFileName(filePath.toStdString().c_str());
    reader->Update();
    if (readFailed || reader->GetErrorCode() != vtkErrorCode::NoError) {
        result.errorMessage = QStringLiteral("Failed to read STL geometry");
        LOG_ERROR("Failed to read STL geometry: {}", filePath.toStdString());
        return result;
    }

    vtkPolyData* polyData = reader->GetOutput();
    if (!polyData || polyData->GetNumberOfPoints() == 0 || polyData->GetNumberOfPolys() == 0) {
        result.success = false;
        result.errorMessage = "STL file contains no geometry";
        LOG_ERROR("STL file contains no geometry: {}", filePath.toStdString());
        return result;
    }

    result.triangles = convertPolyDataToTriangles(polyData, scale);
    calculateBounds(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    // 中心化模型数据
    centerModelData(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    result.success = true;
    result.modelName = QFileInfo(filePath).baseName();
    result.vertexCount = polyData->GetNumberOfPoints();
    result.faceCount = polyData->GetNumberOfCells();
    result.hasNormals = true; // STL always has normals

    LOG_INFO("Successfully loaded STL: {} vertices, {} faces", result.vertexCount, result.faceCount);

    return result;
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::loadOBJ(const QString& filePath, float scale) {
    LoadResult result;

    vtkSmartPointer<vtkOBJReader> reader = vtkSmartPointer<vtkOBJReader>::New();
    reader->SetFileName(filePath.toStdString().c_str());
    reader->Update();

    vtkPolyData* polyData = reader->GetOutput();
    if (!polyData || polyData->GetNumberOfPoints() == 0) {
        result.success = false;
        result.errorMessage = "OBJ file contains no geometry";
        LOG_ERROR("OBJ file contains no geometry: {}", filePath.toStdString());
        return result;
    }

    result.triangles = convertPolyDataToTriangles(polyData, scale);
    calculateBounds(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    // 中心化模型数据
    centerModelData(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    result.success = true;
    result.modelName = QFileInfo(filePath).baseName();
    result.vertexCount = polyData->GetNumberOfPoints();
    result.faceCount = polyData->GetNumberOfCells();
    result.hasNormals = polyData->GetPointData()->GetNormals() != nullptr;
    result.hasTexCoords = polyData->GetPointData()->GetTCoords() != nullptr;

    LOG_INFO("Successfully loaded OBJ: {} vertices, {} faces", result.vertexCount, result.faceCount);

    return result;
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::loadGLTF(const QString& filePath, float scale) {
    LoadResult result;

    QTemporaryFile compatibleFile;
    QString readerFilePath = filePath;
    QString compatibilityError;
    const bool compatibilityApplied = createCompatibleGltf(
        filePath, compatibleFile, compatibilityError);
    if (compatibilityApplied) {
        readerFilePath = compatibleFile.fileName();
        LOG_WARN("GLTF compatibility fallback: '{}' requires unsupported {}, "
                 "loading geometry with the iridescence material extension removed",
                 filePath.toStdString(), kIridescenceExtension);
    } else if (!compatibilityError.isEmpty()) {
        result.success = false;
        result.errorMessage = compatibilityError;
        LOG_ERROR("GLTF compatibility preparation failed for '{}': {}",
                  filePath.toStdString(), compatibilityError.toStdString());
        return result;
    }

    vtkSmartPointer<vtkGLTFReader> reader = vtkSmartPointer<vtkGLTFReader>::New();
    reader->SetFileName(readerFilePath.toStdString().c_str());
    reader->Update();

    // GLTF reader 返回 vtkMultiBlockDataSet
    vtkMultiBlockDataSet* mbds = reader->GetOutput();
    if (!mbds) {
        result.success = false;
        result.errorMessage = compatibilityApplied
            ? "Failed to read GLTF geometry after applying material compatibility fallback"
            : "Failed to read GLTF file";
        LOG_ERROR("Failed to read GLTF file: {}", filePath.toStdString());
        return result;
    }

    // 收集所有的三角形
    std::vector<GeomTriangle> allTriangles;
    size_t totalVertices = 0;
    size_t totalFaces = 0;

    // 遍历所有的块
    vtkCompositeDataIterator* iter = mbds->NewIterator();
    for (iter->InitTraversal(); !iter->IsDoneWithTraversal(); iter->GoToNextItem()) {
        vtkPolyData* polyData = vtkPolyData::SafeDownCast(iter->GetCurrentDataObject());
        if (polyData && polyData->GetNumberOfPoints() > 0) {
            constexpr float kMetersToMillimeters = 1000.0f;
            std::vector<GeomTriangle> triangles = convertPolyDataToTriangles(
                polyData, scale * kMetersToMillimeters);
            for (auto& triangle : triangles) {
                const auto toProjectSpace = [](const Vector3& point) {
                    return Vector3(point.x, -point.z, point.y);
                };
                const Color color = triangle.color;
                triangle = GeomTriangle(
                    toProjectSpace(triangle.vertex1),
                    toProjectSpace(triangle.vertex2),
                    toProjectSpace(triangle.vertex3));
                triangle.color = color;
            }
            allTriangles.insert(allTriangles.end(), triangles.begin(), triangles.end());
            totalVertices += polyData->GetNumberOfPoints();
            totalFaces += polyData->GetNumberOfCells();

            if (!result.hasNormals && polyData->GetPointData()->GetNormals() != nullptr) {
                result.hasNormals = true;
            }
            if (!result.hasTexCoords && polyData->GetPointData()->GetTCoords() != nullptr) {
                result.hasTexCoords = true;
            }
            if (!result.hasColors && polyData->GetPointData()->GetScalars("Colors") != nullptr) {
                result.hasColors = true;
            }
        }
    }
    iter->Delete();

    if (allTriangles.empty()) {
        result.success = false;
        result.errorMessage = compatibilityApplied
            ? "GLTF file contains no geometry after applying material compatibility fallback"
            : "GLTF file contains no geometry";
        LOG_ERROR("GLTF file contains no geometry: {}", filePath.toStdString());
        return result;
    }

    result.triangles = allTriangles;
    calculateBounds(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    // 中心化模型数据
    centerModelData(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    result.success = true;
    result.modelName = QFileInfo(filePath).baseName();
    result.vertexCount = totalVertices;
    result.faceCount = totalFaces;

    LOG_INFO("Successfully loaded GLTF: {} vertices, {} faces", result.vertexCount, result.faceCount);
    if (compatibilityApplied) {
        LOG_INFO("GLTF imported with base material fallback; unsupported {} was ignored",
                 kIridescenceExtension);
    }

    return result;
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::loadPLY(const QString& filePath, float scale) {
    LoadResult result;

    vtkSmartPointer<vtkPLYReader> reader = vtkSmartPointer<vtkPLYReader>::New();
    reader->SetFileName(filePath.toStdString().c_str());
    reader->Update();

    vtkPolyData* polyData = reader->GetOutput();
    if (!polyData || polyData->GetNumberOfPoints() == 0) {
        result.success = false;
        result.errorMessage = "PLY file contains no geometry";
        LOG_ERROR("PLY file contains no geometry: {}", filePath.toStdString());
        return result;
    }

    result.triangles = convertPolyDataToTriangles(polyData, scale);
    calculateBounds(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    // 中心化模型数据
    centerModelData(result.triangles, result.boundingBoxMin, result.boundingBoxMax, result.center);

    result.success = true;
    result.modelName = QFileInfo(filePath).baseName();
    result.vertexCount = polyData->GetNumberOfPoints();
    result.faceCount = polyData->GetNumberOfCells();
    result.hasNormals = polyData->GetPointData()->GetNormals() != nullptr;

    LOG_INFO("Successfully loaded PLY: {} vertices, {} faces", result.vertexCount, result.faceCount);

    return result;
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::load3DS(const QString& filePath, float scale) {
    LoadResult result;

    // 3DS files are imported as complete scenes, not just geometry
    // For now, we'll mark this as not yet implemented since it requires more complex scene extraction
    result.success = false;
    result.errorMessage = "3DS format requires scene importer implementation";
    LOG_WARN("3DS format importer not fully implemented yet: {}", filePath.toStdString());

    // TODO: Implement proper 3DS import using vtk3DSImporter
    // This would involve:
    // 1. Create vtk3DSImporter
    // 2. Import the scene
    // 3. Extract actors from the scene
    // 4. Convert actor geometry to PolyData
    // 5. Convert PolyData to triangles

    return result;
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::loadDAE(const QString& filePath, float scale) {
    LoadResult result;
    // Collada (DAE) 格式在 VTK 中可能需要额外的支持
    result.success = false;
    result.errorMessage = "DAE format support not implemented yet";
    LOG_WARN("DAE format support not implemented yet: {}", filePath.toStdString());
    return result;
}

ModelLoaderUtil::LoadResult ModelLoaderUtil::loadFBX(const QString& filePath, float scale) {
    LoadResult result;
    // FBX 格式通常需要 Autodesk FBX SDK
    result.success = false;
    result.errorMessage = "FBX format support not implemented yet";
    LOG_WARN("FBX format support not implemented yet: {}", filePath.toStdString());
    return result;
}

std::vector<GeomTriangle> ModelLoaderUtil::convertPolyDataToTriangles(vtkPolyData* polyData, float scale) {
    std::vector<GeomTriangle> triangles;

    if (!polyData) {
        return triangles;
    }

    vtkPoints* points = polyData->GetPoints();
    vtkCellArray* polys = polyData->GetPolys();

    if (!points || !polys) {
        return triangles;
    }

    // 获取法线数据（如果有）
    vtkDataArray* normals = polyData->GetPointData()->GetNormals();

    // 遍历所有的多边形
    polys->InitTraversal();
    vtkNew<vtkIdList> cellIds;

    while (polys->GetNextCell(cellIds)) {
        if (cellIds->GetNumberOfIds() == 3) {
            // 三角形 - 获取三个顶点
            double p1[3], p2[3], p3[3];
            points->GetPoint(cellIds->GetId(0), p1);
            points->GetPoint(cellIds->GetId(1), p2);
            points->GetPoint(cellIds->GetId(2), p3);

            // 创建三角形，构造函数会自动计算法线
            GeomTriangle tri(
                Vector3(p1[0] * scale, p1[1] * scale, p1[2] * scale),
                Vector3(p2[0] * scale, p2[1] * scale, p2[2] * scale),
                Vector3(p3[0] * scale, p3[1] * scale, p3[2] * scale)
            );

            triangles.push_back(tri);
        } else if (cellIds->GetNumberOfIds() > 3) {
            // 多边形，需要三角化
            // 简单的扇形三角化
            vtkIdType firstId = cellIds->GetId(0);
            double firstPoint[3];
            points->GetPoint(firstId, firstPoint);
            Vector3 v0(firstPoint[0] * scale, firstPoint[1] * scale, firstPoint[2] * scale);

            for (vtkIdType i = 1; i < cellIds->GetNumberOfIds() - 1; ++i) {
                // 第二个顶点
                vtkIdType id2 = cellIds->GetId(i);
                double p2[3];
                points->GetPoint(id2, p2);
                Vector3 v1(p2[0] * scale, p2[1] * scale, p2[2] * scale);

                // 第三个顶点
                vtkIdType id3 = cellIds->GetId(i + 1);
                double p3[3];
                points->GetPoint(id3, p3);
                Vector3 v2(p3[0] * scale, p3[1] * scale, p3[2] * scale);

                // 创建三角形，构造函数会自动计算法线
                GeomTriangle tri(v0, v1, v2);
                triangles.push_back(tri);
            }
        }
    }

    return triangles;
}

void ModelLoaderUtil::calculateBounds(const std::vector<GeomTriangle>& triangles,
                                     Vector3& minBounds, Vector3& maxBounds, Vector3& center) {
    if (triangles.empty()) {
        minBounds = Vector3(0, 0, 0);
        maxBounds = Vector3(0, 0, 0);
        center = Vector3(0, 0, 0);
        return;
    }

    minBounds = Vector3(std::numeric_limits<float>::max(),
                       std::numeric_limits<float>::max(),
                       std::numeric_limits<float>::max());
    maxBounds = Vector3(std::numeric_limits<float>::lowest(),
                       std::numeric_limits<float>::lowest(),
                       std::numeric_limits<float>::lowest());

    for (const auto& tri : triangles) {
        // 处理三个顶点
        const Vector3* vertices[3] = {&tri.vertex1, &tri.vertex2, &tri.vertex3};
        for (int i = 0; i < 3; ++i) {
            const Vector3& v = *vertices[i];
            minBounds.x = std::min(minBounds.x, v.x);
            minBounds.y = std::min(minBounds.y, v.y);
            minBounds.z = std::min(minBounds.z, v.z);
            maxBounds.x = std::max(maxBounds.x, v.x);
            maxBounds.y = std::max(maxBounds.y, v.y);
            maxBounds.z = std::max(maxBounds.z, v.z);
        }
    }

    center = (minBounds + maxBounds) * 0.5f;
}

void ModelLoaderUtil::centerModelData(std::vector<GeomTriangle>& triangles,
                                     Vector3& minBounds, Vector3& maxBounds, Vector3& center) {
    if (triangles.empty()) {
        return;
    }

    // 计算当前几何中心
    Vector3 geometricCenter = center;

    LOG_INFO("[CENTERING] 原始几何中心: ({:.6f}, {:.6f}, {:.6f})",
             geometricCenter.x, geometricCenter.y, geometricCenter.z);
    LOG_INFO("[CENTERING] 原始包围盒: min({:.6f}, {:.6f}, {:.6f}) max({:.6f}, {:.6f}, {:.6f})",
             minBounds.x, minBounds.y, minBounds.z, maxBounds.x, maxBounds.y, maxBounds.z);

    // 计算平移向量，将几何中心移动到原点
    Vector3 translation = Vector3(-geometricCenter.x, -geometricCenter.y, -geometricCenter.z);

    // 对所有三角形顶点应用平移
    for (auto& tri : triangles) {
        tri.vertex1 = tri.vertex1 + translation;
        tri.vertex2 = tri.vertex2 + translation;
        tri.vertex3 = tri.vertex3 + translation;
    }

    // 更新包围盒
    minBounds = minBounds + translation;
    maxBounds = maxBounds + translation;
    center = Vector3(0.0f, 0.0f, 0.0f);  // 中心化后的几何中心在原点

    LOG_INFO("[CENTERING] 中心化后几何中心: ({:.6f}, {:.6f}, {:.6f})",
             center.x, center.y, center.z);
    LOG_INFO("[CENTERING] 中心化后包围盒: min({:.6f}, {:.6f}, {:.6f}) max({:.6f}, {:.6f}, {:.6f})",
             minBounds.x, minBounds.y, minBounds.z, maxBounds.x, maxBounds.y, maxBounds.z);
}
