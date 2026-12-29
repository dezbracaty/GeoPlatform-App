#include "WidgetDBSync.hpp"
#include <WidgetDB.hpp>
#include "Foundation/Log.h"
#include <vtkGenericOpenGLRenderWindow.h>

void WidgetDBSync::initialize(
    const DBInstanceID& id,
    vtkSmartPointer<vtkRenderer> renderer,
    std::shared_ptr<RenderThread> renderThread) {

    m_id = id;
    m_vtkRenderer = renderer;  // 由 DBRenderAdapter 根据层级提供正确的渲染器
    m_renderThread = renderThread;

    // 在渲染线程中创建Widget
    if (m_renderThread) {
        LOG_DEBUG("WidgetDBSync::initialize - Starting initialization for ID: {}", id.toString());

        auto self = shared_from_this();
        dispatchRenderCommand([self, id](vtkGenericOpenGLRenderWindow*, auto*) {
            LOG_DEBUG("WidgetDBSync::initialize - Creating widget for ID: {}", id.toString());

            // 调用纯虚函数让子类创建具体的Widget
            self->createWidget();

            LOG_DEBUG("WidgetDBSync::initialize - Widget initialized for ID: {}", id.toString());
        });
    }
}

void WidgetDBSync::cleanup(const DBInstanceID& id) {
    LOG_DEBUG("WidgetDBSync::cleanup - Starting cleanup for widget ID: {}", id.toString());

    if (m_renderThread) {
        // 使用 shared_from_this() 确保对象在lambda执行期间保持存活
        auto self = shared_from_this();
        dispatchRenderCommand([self, id](vtkGenericOpenGLRenderWindow*, auto*) {
            LOG_DEBUG("WidgetDBSync::cleanup - Executing cleanup in render thread for widget ID: {}", id.toString());

            // 清理所有Widget Props
            int propCount = static_cast<int>(self->m_widgetProps.size());
            for (auto& prop : self->m_widgetProps) {
                if (prop && self->m_vtkRenderer) {
                    self->m_vtkRenderer->RemoveViewProp(prop);
                }
            }
            self->m_widgetProps.clear();
            LOG_DEBUG("WidgetDBSync::cleanup - Removed {} widget props", propCount);
        });
    }
}

void WidgetDBSync::updateWidgetTransform() {
    // 子类可以重写此方法来处理Widget特有的变换
    // 例如设置viewport、position等
}

void WidgetDBSync::applyWidgetContext() {
    // 根据渲染上下文调整Widget显示
    const auto& context = getRenderingContext();

    // 根据渲染模式调整Widget显示
    switch (context.getMode()) {
        case RenderingMode::WIREFRAME:
            // 线框模式下Widget可能需要调整显示
            break;
        case RenderingMode::STANDARD:
            // 实体模式下的标准显示
            break;
        case RenderingMode::SIMPLIFIED:
            // 简化模式下可能隐藏某些Widget
            break;
        default:
            // 默认标准显示
            break;
    }
}

void WidgetDBSync::updateVisibilityInternal(const std::string& prop) {
    auto widgetDB = documentDB<WidgetDB>(m_id);
    if (widgetDB) {
        setVisible(widgetDB->getVisible());
    }
}

void WidgetDBSync::applyHoveredPart() {
    const auto widgetDB = documentDB<WidgetDB>(m_id);
    if (!widgetDB) {
        return;
    }

    const int target = widgetDB->getHoveredPart();
    if (target == m_highlightedPart) {
        return;
    }

    if (m_renderThread) {
        const int previous = m_highlightedPart;
        auto self = shared_from_this();
        dispatchRenderCommand([self, previous, target](auto*, auto*) {
            if (previous >= 0) {
                self->clearPartHighlight(previous);
            }
            if (target >= 0) {
                self->highlightPart(target, VisualStyle::createHover());
            }
        });
    }
    m_highlightedPart = target;
}
