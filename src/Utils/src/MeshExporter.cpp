#include "../include/MeshExporter.hpp"
#include "Foundation/Log.h"

// VTK headers
#include <vtkSTLWriter.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkPoints.h>
#include <vtkCellArray.h>
#include <vtkTriangle.h>

namespace GeoPlatform {

bool MeshExporter::exportToSTL(vtkPolyData* polyData, const std::string& filePath, bool binary) {
    if (!polyData) {
        LOG_ERROR("MeshExporter::exportToSTL - polyData is null");
        return false;
    }

    // 创建 STL 写入器
    auto writer = vtkSmartPointer<vtkSTLWriter>::New();
    writer->SetFileName(filePath.c_str());
    writer->SetInputData(polyData);
    writer->SetFileType(binary ? VTK_BINARY : VTK_ASCII);

    // 执行写入
    int result = writer->Write();

    if (result == 1) {
        vtkIdType numPolys = polyData->GetNumberOfPolys();
        LOG_INFO("MeshExporter::exportToSTL - Exported {} triangles to {} (binary={})",
                 numPolys, filePath, binary);
        return true;
    } else {
        LOG_ERROR("MeshExporter::exportToSTL - Failed to write STL file: {}", filePath);
        return false;
    }
}

} // namespace GeoPlatform
