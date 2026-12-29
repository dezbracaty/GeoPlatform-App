#include "../include/STLLoader.hpp"
#include "Foundation/Log.h"
#include <QFileInfo>
#include <QThread>
#include <Geometry.hpp>

// VTK包含
#include <vtkSTLReader.h>
#include <vtkPolyData.h>
#include <vtkPoints.h>
#include <vtkCellArray.h>
#include <vtkSmartPointer.h>
#include <vtkCellArrayIterator.h>
#include <vtkTriangle.h>

// 工作线程类
class STLLoader::LoaderThread : public QThread {
public:
    QString filePath;
    STLLoader* loader = nullptr;

    void run() override {
        if (loader) {
            // 只负责加载数据，不发信号
            loader->m_lastLoadedData = loader->loadSTLInternal(filePath);
            loader->m_isLoading = false;
        }
    }
};

STLLoader::STLLoader(QObject* parent)
    : QObject(parent), m_thread(nullptr) {
    LOG_DEBUG("STLLoader constructor called, parent: {}", parent);

    try {
        m_thread = std::make_unique<LoaderThread>();
        m_thread->loader = this;
        LOG_DEBUG("LoaderThread created successfully");
    } catch (const std::exception& e) {
        LOG_ERROR("Failed to create LoaderThread: {}", e.what());
        throw;
    }

    // 注册类型以支持信号槽传递
    static bool typesRegistered = false;
    if (!typesRegistered) {
        qRegisterMetaType<STLData>("STLData");
        qRegisterMetaType<STLData>("STLLoader::STLData");
        typesRegistered = true;
        LOG_DEBUG("STLData types registered");
    }
}

STLLoader::~STLLoader() {
    stopLoading();
    if (m_thread && m_thread->isRunning()) {
        m_thread->quit();
        m_thread->wait(5000); // 最多等待5秒
    }
}

void STLLoader::loadSTLAsync(const QString& filePath) {
    if (m_isLoading) {
        LOG_WARN("STLLoader: Already loading a file");
        return;
    }

    m_currentFile = filePath;
    m_stopRequested = false;
    m_isLoading = true;

    // 连接线程完成信号
    disconnect(m_thread.get(), &QThread::finished, nullptr, nullptr);
    connect(m_thread.get(), &QThread::finished, this, [this]() {
        // 线程完成后，在主线程中发出信号
        if (m_lastLoadedData.isValid) {
            LOG_DEBUG("STL loading completed, emitting loadCompleted signal");
            emit loadCompleted(m_lastLoadedData);
        } else {
            LOG_DEBUG("STL loading failed, emitting loadError signal");
            emit loadError(m_lastLoadedData.errorMessage);
        }
    });

    // 在工作线程中执行加载
    m_thread->filePath = filePath;
    m_thread->start();
}

STLLoader::STLData STLLoader::loadSTLSync(const QString& filePath) {
    return loadSTLInternal(filePath);
}

vtkSmartPointer<vtkPolyData> STLLoader::loadSTLSyncPolyData(const QString& filePath) {
    return loadSTLInternalPolyData(filePath);
}

void STLLoader::stopLoading() {
    m_stopRequested = true;
}

bool STLLoader::isLoading() const {
    return m_isLoading;
}


STLLoader::STLData STLLoader::loadSTLInternal(const QString& filePath) {
    STLData data;
    data.fileName = QFileInfo(filePath).fileName();

    // 检查文件是否存在
    if (!QFileInfo::exists(filePath)) {
        data.errorMessage = QString("File does not exist: %1").arg(filePath);
        data.isValid = false;
        return data;
    }

    // 创建VTK STL读取器
    auto reader = vtkSmartPointer<vtkSTLReader>::New();
    reader->SetFileName(filePath.toLocal8Bit().constData());

    // 执行读取 - VTK会自动处理ASCII和二进制STL格式
    reader->Update();

    // 检查是否需要停止
    if (m_stopRequested) {
        data.errorMessage = "Loading cancelled";
        data.isValid = false;
        return data;
    }

    // 获取polydata
    vtkPolyData* polyData = reader->GetOutput();
    if (!polyData || !polyData->GetNumberOfCells()) {
        data.errorMessage = "Failed to read STL file or file is empty";
        data.isValid = false;
        return data;
    }

    // 获取点和三角形
    vtkPoints* points = polyData->GetPoints();
    vtkCellArray* polys = polyData->GetPolys();

    data.vertexCount = points->GetNumberOfPoints();
    data.triangleCount = polys->GetNumberOfCells();

    // 使用VTK的边界框
    double bounds[6];
    polyData->GetBounds(bounds);
    data.boundingBoxMin = Vector3(bounds[0], bounds[2], bounds[4]);
    data.boundingBoxMax = Vector3(bounds[1], bounds[3], bounds[5]);

    // 转换为GeomTriangle格式
    data.triangles.reserve(data.triangleCount);

    // 遍历所有三角形
    auto cellIter = polys->NewIterator();
    vtkIdType npts;
    const vtkIdType* pts;

    for (cellIter->GoToFirstCell(); !cellIter->IsDoneWithTraversal(); cellIter->GoToNextCell()) {
        // 检查是否需要停止
        if (m_stopRequested) {
            data.errorMessage = "Loading cancelled";
            data.isValid = false;
            return data;
        }

        cellIter->GetCurrentCell(npts, pts);

        if (npts != 3)
            continue; // 跳过非三角形

        GeomTriangle triangle;

        // 获取三个顶点
        double p1[3], p2[3], p3[3];
        points->GetPoint(pts[0], p1);
        points->GetPoint(pts[1], p2);
        points->GetPoint(pts[2], p3);

        triangle.vertex1 = Vector3(p1[0], p1[1], p1[2]);
        triangle.vertex2 = Vector3(p2[0], p2[1], p2[2]);
        triangle.vertex3 = Vector3(p3[0], p3[1], p3[2]);

        // 使用VTK计算法向量
        double normal[3];
        vtkTriangle::ComputeNormal(p1, p2, p3, normal);
        triangle.normal = Vector3(normal[0], normal[1], normal[2]);

        data.triangles.push_back(triangle);
    }

    data.isValid = true;

    LOG_DEBUG("STL loaded successfully: {} triangles, {} vertices",
              data.triangleCount, data.vertexCount);

    return data;
}

vtkSmartPointer<vtkPolyData> STLLoader::loadSTLInternalPolyData(const QString& filePath) {
    // 检查文件是否存在
    if (!QFileInfo::exists(filePath)) {
        LOG_ERROR("File does not exist: {}", filePath.toStdString());
        return nullptr;
    }

    auto startTime = std::chrono::high_resolution_clock::now();

    // 创建VTK STL读取器
    auto reader = vtkSmartPointer<vtkSTLReader>::New();
    reader->SetFileName(filePath.toLocal8Bit().constData());

    // 执行读取 - VTK会自动处理ASCII和二进制STL格式
    reader->Update();

    // 检查是否需要停止
    if (m_stopRequested) {
        LOG_WARN("Loading cancelled: {}", filePath.toStdString());
        return nullptr;
    }

    // 获取polydata
    vtkPolyData* polyData = reader->GetOutput();
    if (!polyData || !polyData->GetNumberOfCells()) {
        LOG_ERROR("Failed to read STL file or file is empty: {}", filePath.toStdString());
        return nullptr;
    }

    auto loadTime = std::chrono::high_resolution_clock::now();
    auto loadDuration = std::chrono::duration_cast<std::chrono::milliseconds>(loadTime - startTime).count();

    LOG_INFO("STL loaded in {}ms: {} vertices, {} triangles",
             loadDuration,
             polyData->GetNumberOfPoints(),
             polyData->GetNumberOfCells());

    vtkSmartPointer<vtkPolyData> result = polyData;
    return result;
}
