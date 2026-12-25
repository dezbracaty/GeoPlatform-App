#include "IDBSync.hpp"
#include "renderThread.hpp"
#include "DBRenderAdapter.hpp"
#include <QThread>
#include <utility>

void IDBSync::dispatchRenderCommand(RenderCommand command) const {
    if (m_renderThread) m_renderThread->dispatchCommand(std::move(command));
}
void IDBSync::dispatchRenderCommandSync(RenderCommand command) const {
    if (m_renderThread) m_renderThread->dispatchCommandSync(std::move(command));
}
bool IDBSync::isOnRenderThread() const {
    return m_renderThread && QThread::currentThread() == m_renderThread.get();
}
DBInstanceID IDBSync::windowId() const {
    return m_renderThread ? m_renderThread->windowId() : DBInstanceID{};
}
GeoPlatform::Rendering::RendererRole IDBSync::rendererRole() const {
    return m_renderThread ? m_renderThread->rendererRole() : GeoPlatform::Rendering::RendererRole::None;
}
vtkSmartPointer<vtkRenderer> IDBSync::rendererForLayer(RenderLayer layer) const {
    return m_renderThread ? m_renderThread->getRendererForLayer(layer) : nullptr;
}
std::shared_ptr<IDBSync> IDBSync::findDBSync(const DBInstanceID& id) const {
    const auto adapter = m_renderThread ? m_renderThread->getDBRenderAdapter() : nullptr;
    return adapter ? adapter->getDBSync(id) : nullptr;
}
