#include "PickExecutor.hpp"
#include "DBRenderAdapter.hpp"
#include "IDBSync.hpp"
#include "Foundation/Log.h"
#include <vtkCellPicker.h>
#include <vtkHardwareSelector.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkOpenGLState.h>
#include <vtkSelection.h>
#include <vtkSelectionNode.h>
#include <vtkDataObject.h>
#include <vtkInformation.h>
#include <vtkIdTypeArray.h>
#include <vtkRenderer.h>
#include <vtkActor.h>
#include <vtkProp.h>
#include <vtkActorCollection.h>
#include <vtkMapper.h>
#include <vtkDataSet.h>
#include <vtkPolyData.h>
#include <vtkPolyDataAlgorithm.h>
#include <vtkStaticCellLocator.h>
#include <vtkCell.h>
#include <vtkPoints.h>
#include <vtkRenderWindow.h>
#include <vtkRendererCollection.h>
#include <algorithm>
#include <unordered_set>

PickExecutor::PickExecutor() {
    // 创建Picker实例
    m_cellPicker = vtkSmartPointer<vtkCellPicker>::New();
    m_hardwareSelector = vtkSmartPointer<vtkHardwareSelector>::New();

    // VTK tolerance is a fraction of the render-window diagonal. Primitive and
    // surface queries require a narrow radius so nearby geometry is not
    // reported as a hit.
    constexpr double precisePickTolerance = 0.0005;
    m_cellPicker->SetTolerance(precisePickTolerance);
}

PickExecutor::~PickExecutor() = default;

void PickExecutor::setRenderWindow(vtkRenderWindow* renderWindow) {
    m_renderWindow = renderWindow;
}

void PickExecutor::clearLocatorCache() {
    m_cellLocatorCache.clear();
    if (m_cellPicker) {
        m_cellPicker->RemoveAllLocators();
    }
}

void PickExecutor::pruneLocatorCache(const std::vector<RendererPickContext>& contexts) {
    std::unordered_set<vtkDataSet*> activeDataSets;

    for (const auto& context : contexts) {
        if (!context.renderer) {
            continue;
        }

        vtkActorCollection* actors = context.renderer->GetActors();
        if (!actors) {
            continue;
        }

        actors->InitTraversal();
        while (vtkActor* actor = actors->GetNextActor()) {
            vtkMapper* mapper = actor->GetMapper();
            vtkDataSet* dataSet = mapper ? mapper->GetInput() : nullptr;
            if (dataSet) {
                activeDataSets.insert(dataSet);
            }
        }
    }

    for (auto it = m_cellLocatorCache.begin(); it != m_cellLocatorCache.end();) {
        if (!activeDataSets.contains(it->first)) {
            it = m_cellLocatorCache.erase(it);
        } else {
            ++it;
        }
    }
}

// 🎯 统一的Pick执行入口 - 支持单个或多个渲染器
VtkPickResult PickExecutor::execute(const std::vector<RendererPickContext>& contexts,
                                 const QSize& windowSize,
                                 const QPoint& screenPosition,
                                 GeoPlatform::Rendering::PickDetail detail,
                                 DBRenderAdapter* adapter) {
    VtkPickResult result;
    result.valid = false;
    result.screenPos = screenPosition;

    if (contexts.empty()) {
        clearLocatorCache();
        return result;
    }

    if (detail != GeoPlatform::Rendering::PickDetail::Object) {
        pruneLocatorCache(contexts);
    }

    LOG_DEBUG("🎯 Pick executing at ({}, {}), checking {} renderers",
              screenPosition.x(), screenPosition.y(), contexts.size());

    // 📊 按优先级排序渲染器（高优先级先Pick）
    std::vector<RendererPickContext> sortedContexts = contexts;
    std::sort(sortedContexts.begin(), sortedContexts.end(),
              [](const RendererPickContext& a, const RendererPickContext& b) {
                  return a.priority > b.priority;  // 降序排序
              });

    // 🔄 依次尝试每个渲染器
    for (const auto& context : sortedContexts) {
        if (!context.renderer) {
            continue;
        }

        // 📐 VTK坐标转换
        const double x = screenPosition.x();
        const double y = windowSize.height() - screenPosition.y() - 1;

        // 📍 检查鼠标是否在渲染器的viewport内
        if (!isPointInViewport(context.renderer, x, y, windowSize)) {
            LOG_DEBUG("Point ({}, {}) not in renderer viewport, skipping", x, y);
            continue;
        }

        LOG_DEBUG("🔍 Checking renderer layer {} (overlay: {})",
                  context.layer, context.isOverlay);

        // 在此渲染器中执行Pick核心逻辑
        result = executePickOnRenderer(
            context.renderer, windowSize, screenPosition, detail, adapter);

        if (result.valid && result.hasValidProp) {
            // ✅ 找到有效结果，记录并返回
            LOG_DEBUG("✅ Pick success on renderer layer {}: dbId={}",
                     context.layer, result.dbId.getValue());
            return result;
        }
    }

    // ❌ 所有渲染器都没有找到有效结果
    LOG_DEBUG("❌ Pick failed on all {} renderers", contexts.size());
    result.valid = false;
    result.hasValidProp = false;
    return result;
}

// 核心Pick逻辑 - 在单个渲染器上执行pick
VtkPickResult PickExecutor::executePickOnRenderer(vtkRenderer* renderer,
                                               const QSize& size,
                                               const QPoint& screenPosition,
                                               GeoPlatform::Rendering::PickDetail detail,
                                               DBRenderAdapter* adapter) {
    VtkPickResult result;
    result.valid = false;
    result.screenPos = screenPosition;

    if (!renderer) {
        return result;
    }

    // 确保OpenGL上下文当前（Pick操作必需）
    vtkRenderWindow* renderWindow = renderer->GetRenderWindow();
    if (renderWindow) {
        renderWindow->MakeCurrent();
    }

    // 📐 VTK坐标转换
    const double x = screenPosition.x();
    const double y = size.height() - screenPosition.y() - 1;

    LOG_DEBUG("executePickOnRenderer: pick at ({}, {}) with detail {}",
              x, y, static_cast<int>(detail));

    if (detail == GeoPlatform::Rendering::PickDetail::Object) {
        return callHardwarePicker(renderer, size, screenPosition, adapter);
    }
    result = callCellPicker(renderer, x, y, screenPosition, adapter);
    if (detail == GeoPlatform::Rendering::PickDetail::Primitive) {
        populateCellTriangle(result);
    }
    return result;
}

// 具体Picker调用方法

VtkPickResult PickExecutor::callCellPicker(vtkRenderer* renderer, double x, double y,
                                        const QPoint& screenPosition,
                                        DBRenderAdapter* adapter) {
    VtkPickResult result;
    result.valid = false;
    result.screenPos = screenPosition;

    if (!m_cellPicker || !renderer) {
        return result;
    }

    LOG_DEBUG("callCellPicker: picking at ({}, {})", x, y);

    // CellPicker 被调用
    LOG_DEBUG("callCellPicker() executed");

    // Build one static locator per mapper dataset and reuse it until the
    // dataset changes. vtkCellPicker matches locators by dataset identity.
    m_cellPicker->RemoveAllLocators();
    vtkActorCollection* actors = renderer->GetActors();
    if (actors) {
        actors->InitTraversal();
        while (vtkActor* actor = actors->GetNextActor()) {
            vtkMapper* mapper = actor->GetMapper();
            vtkDataSet* dataSet = mapper ? mapper->GetInput() : nullptr;
            if (!dataSet || dataSet->GetNumberOfCells() == 0) {
                continue;
            }

            auto& entry = m_cellLocatorCache[dataSet];
            const vtkMTimeType currentMTime = dataSet->GetMTime();
            if (!entry.locator || entry.dataSetMTime != currentMTime) {
                entry.locator = vtkSmartPointer<vtkStaticCellLocator>::New();
                entry.locator->SetDataSet(dataSet);
                entry.locator->BuildLocator();
                entry.dataSetMTime = dataSet->GetMTime();
            }
            m_cellPicker->AddLocator(entry.locator);
        }
    }

    // 执行CellPicker
    const bool pickSuccess = (m_cellPicker->Pick(x, y, 0, renderer) != 0);

    // 显示 Pick 结果
    vtkIdType cellId = m_cellPicker->GetCellId();
    LOG_DEBUG("CellPicker result: pickSuccess={}, cellId={}", pickSuccess, cellId);

    if (pickSuccess) {
        result.valid = true;
        vtkSmartPointer<vtkProp> pickedProp = m_cellPicker->GetViewProp();
        result.pickedProp = pickedProp;
        result.hasValidProp = (pickedProp != nullptr);
        result.cellId = m_cellPicker->GetCellId();
        result.pointId = m_cellPicker->GetPointId();

        // 获取世界坐标
        double* pos = m_cellPicker->GetPickPosition();
        if (pos) {
            result.worldPosition = Vector3(pos[0], pos[1], pos[2]);
        }

        // 🔍 通过DBRenderAdapter获取DB信息
        if (adapter && pickedProp) {
            result.dbId = adapter->getDBIdForProp(pickedProp);

            auto dbSync = adapter->getDBSync(result.dbId);
            if (dbSync) {
                result.partId = dbSync->partIdForProp(pickedProp);
                result.isWidget = dbSync->isWidget();
                if (result.isWidget) {
                    auto targetActor = vtkActor::SafeDownCast(pickedProp);
                    result.widgetPartId = dbSync->identifyWidgetPart(targetActor);
                }
            }
        }

        LOG_DEBUG("✅ CellPicker success: cellId={}, pointId={}, worldPos=({},{},{})",
                  result.cellId, result.pointId,
                  result.worldPosition.x, result.worldPosition.y, result.worldPosition.z);

        // CellPicker 成功执行
        LOG_DEBUG("CellPicker success: cellId={}", result.cellId);
    }

    return result;
}


VtkPickResult PickExecutor::callHardwarePicker(vtkRenderer* renderer,
                                            const QSize& size,
                                            const QPoint& screenPosition,
                                            DBRenderAdapter* adapter) {
    VtkPickResult result;
    result.valid = false;
    result.screenPos = screenPosition;

    if (!renderer || !m_hardwareSelector || !m_renderWindow) {
        LOG_WARN("Hardware picker not properly initialized");
        return result;
    }

    // 设置硬件选择器的渲染器
    m_hardwareSelector->SetRenderer(renderer);

    // VTK Pick坐标转换：对Y坐标进行反转
    const double x = screenPosition.x();
    const double y = size.height() - screenPosition.y() - 1;

    // 设置选择区域（单点）
    m_hardwareSelector->SetArea(x, y, x, y);
    m_hardwareSelector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);

    // 获取vtkGenericOpenGLRenderWindow
    auto genericWindow = vtkGenericOpenGLRenderWindow::SafeDownCast(m_renderWindow);
    if (!genericWindow) {
        LOG_WARN("Not a vtkGenericOpenGLRenderWindow, hardware selector may not work properly");
        return result;
    }

    // 根据文档的优化方案，不需要再次Render()
    // 因为主渲染已经在renderNext中完成，我们只需要执行选择
    auto ostate = genericWindow->GetState();
    ostate->Reset();
    ostate->Push();

    // 设置准备状态但不调用Render()（避免二次渲染）
    genericWindow->SetReadyForRendering(true);

    // 执行硬件选择
    auto selection = m_hardwareSelector->Select();

    // 恢复状态
    genericWindow->SetReadyForRendering(false);
    ostate->Pop();

    // 解析选择结果
    if (selection && selection->GetNumberOfNodes() > 0) {
        result.valid = true;

        auto node = selection->GetNode(0);
        if (node) {
            // 获取选中的Actor
            auto prop = node->GetProperties()->Get(vtkSelectionNode::PROP());
            vtkSmartPointer<vtkProp> pickedProp = vtkProp::SafeDownCast(prop);
            result.pickedProp = pickedProp;
            result.hasValidProp = (pickedProp != nullptr);

            // 获取Cell ID
            auto selectionList = node->GetSelectionList();
            if (selectionList) {
                auto idArray = vtkIdTypeArray::SafeDownCast(selectionList);
                if (idArray && idArray->GetNumberOfTuples() > 0) {
                    result.cellId = idArray->GetValue(0);
                }
            }

            // 🔍 通过DBRenderAdapter获取DB信息
            if (adapter && pickedProp) {
                result.dbId = adapter->getDBIdForProp(pickedProp);

                auto dbSync = adapter->getDBSync(result.dbId);
                if (dbSync) {
                    result.partId = dbSync->partIdForProp(pickedProp);
                    result.isWidget = dbSync->isWidget();
                    if (result.isWidget) {
                        auto targetActor = vtkActor::SafeDownCast(pickedProp);
                        result.widgetPartId = dbSync->identifyWidgetPart(targetActor);
                    }
                }
            }

            LOG_DEBUG("✅ HardwarePicker success: cellId={}, dbId={}",
                      result.cellId, result.dbId.getValue());
        }
    }

    return result;
}

void PickExecutor::populateCellTriangle(VtkPickResult& result) {
    result.hasCellTriangle = false;
    if (!result.valid || result.cellId < 0 || !result.pickedProp) {
        return;
    }

    auto* actor = vtkActor::SafeDownCast(result.pickedProp);
    if (!actor || !actor->GetMapper()) {
        return;
    }

    auto* mapper = actor->GetMapper();
    vtkSmartPointer<vtkPolyData> polyData;
    if (auto* algorithm = vtkPolyDataAlgorithm::SafeDownCast(mapper->GetInputAlgorithm())) {
        algorithm->Update();
        polyData = algorithm->GetOutput();
    } else {
        polyData = vtkPolyData::SafeDownCast(mapper->GetInput());
    }

    if (!polyData || result.cellId >= polyData->GetNumberOfCells()) {
        return;
    }

    vtkCell* cell = polyData->GetCell(result.cellId);
    vtkPoints* points = polyData->GetPoints();
    if (!cell || !points || cell->GetNumberOfPoints() != 3) {
        return;
    }

    double p0[3];
    double p1[3];
    double p2[3];
    points->GetPoint(cell->GetPointId(0), p0);
    points->GetPoint(cell->GetPointId(1), p1);
    points->GetPoint(cell->GetPointId(2), p2);
    result.cellV0 = Vector3(p0[0], p0[1], p0[2]);
    result.cellV1 = Vector3(p1[0], p1[1], p1[2]);
    result.cellV2 = Vector3(p2[0], p2[1], p2[2]);
    result.hasCellTriangle = true;
}



bool PickExecutor::isPointInViewport(vtkRenderer* renderer, double x, double y,
                                   const QSize& windowSize) const {
    if (!renderer) {
        return false;
    }

    // 获取渲染器的viewport (归一化坐标 0-1)
    double viewport[4];
    renderer->GetViewport(viewport);

    // 转换为像素坐标
    int xmin = static_cast<int>(viewport[0] * windowSize.width());
    int xmax = static_cast<int>(viewport[2] * windowSize.width());
    int ymin = static_cast<int>(viewport[1] * windowSize.height());
    int ymax = static_cast<int>(viewport[3] * windowSize.height());

    // 检查点是否在viewport内
    bool inViewport = (x >= xmin && x <= xmax && y >= ymin && y <= ymax);

    if (inViewport) {
        LOG_DEBUG("Point ({}, {}) is within viewport [{}, {}, {}, {}]",
                  x, y, xmin, ymin, xmax, ymax);
    }

    return inViewport;
}
