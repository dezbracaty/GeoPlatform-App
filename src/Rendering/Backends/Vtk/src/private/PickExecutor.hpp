#pragma once

#include <QPoint>
#include <QSize>
#include <vtkSmartPointer.h>
#include <RenderPickTypes.hpp>
#include <vector>
#include <unordered_map>
#include <vtkStaticCellLocator.h>

// VTK前向声明
class vtkCellPicker;
class vtkHardwareSelector;
class vtkRenderer;
class vtkRenderWindow;
class vtkSelection;
class vtkDataSet;
class vtkProp;
class DBRenderAdapter;

struct VtkPickResult {
    bool valid{false};
    bool hasValidProp{false};
    QPoint screenPos;
    Vector3 worldPosition;
    int cellId{-1};
    int pointId{-1};
    bool hasCellTriangle{false};
    Vector3 cellV0;
    Vector3 cellV1;
    Vector3 cellV2;
    DBInstanceID dbId{INVALID_DB_ID};
    DBInstanceID partId{INVALID_DB_ID};
    vtkSmartPointer<vtkProp> pickedProp;
    bool isWidget{false};
    int widgetPartId{-1};
};

/**
 * @brief Pick执行器 - 封装所有Pick相关的VTK对象和逻辑
 *
 * 注意：VTK Picker不是线程安全的，必须在RenderThread内部创建和使用
 */
class PickExecutor {
private:
    // VTK Pickers（每个RenderThread一份）
    vtkSmartPointer<vtkCellPicker> m_cellPicker;        // 精确选择 - 用于面片高亮和细节编辑
    vtkSmartPointer<vtkHardwareSelector> m_hardwareSelector; // 快速选择 - GPU加速，用于对象选择和Widget操作

    // 渲染窗口引用（硬件选择器需要）
    vtkRenderWindow* m_renderWindow = nullptr;

    struct LocatorEntry {
        vtkSmartPointer<vtkStaticCellLocator> locator;
        vtkMTimeType dataSetMTime = 0;
    };
    std::unordered_map<vtkDataSet*, LocatorEntry> m_cellLocatorCache;

public:
    /**
     * @brief Renderer Pick 上下文
     * 包含renderer信息和优先级，用于多renderer Pick
     */
    struct RendererPickContext {
        vtkRenderer* renderer = nullptr;
        bool isOverlay = false;     // 是否是overlay层
        int layer = 0;              // renderer层级
        double priority = 1.0;      // pick优先级（UI层优先级更高）
    };

    PickExecutor();
    ~PickExecutor();

    // 初始化Pickers
    void initializePickers();

    // 🎯 统一的Pick执行入口 - 支持单个或多个渲染器
    VtkPickResult execute(const std::vector<RendererPickContext>& contexts,
                       const QSize& windowSize,
                       const QPoint& screenPosition,
                       GeoPlatform::Rendering::PickDetail detail,
                       DBRenderAdapter* adapter);

    // 设置渲染窗口（硬件选择器需要）
    void setRenderWindow(vtkRenderWindow* renderWindow);

    // Render-thread only. Releases cached datasets and locator structures.
    void clearLocatorCache();

private:
    void pruneLocatorCache(const std::vector<RendererPickContext>& contexts);

    // 🔧 核心Pick逻辑 - 在单个渲染器上执行pick
    VtkPickResult executePickOnRenderer(vtkRenderer* renderer,
                                     const QSize& size,
                                     const QPoint& screenPosition,
                                     GeoPlatform::Rendering::PickDetail detail,
                                     DBRenderAdapter* adapter);

    // 🎪 具体Picker调用方法
    VtkPickResult callCellPicker(vtkRenderer* renderer, double x, double y,
                              const QPoint& screenPosition,
                              DBRenderAdapter* adapter);
    VtkPickResult callHardwarePicker(vtkRenderer* renderer, const QSize& size,
                                  const QPoint& screenPosition,
                                  DBRenderAdapter* adapter);

    // 📏 辅助方法
    bool isPointInViewport(vtkRenderer* renderer, double x, double y, const QSize& windowSize) const;
    void populateCellTriangle(VtkPickResult& result);
};
