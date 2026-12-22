#include "RenderObjectDBSync.hpp"

#include "Foundation/Log.h"

#include <ActorDB.hpp>
#include <Transform.hpp>
#include <array>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkMatrix4x4.h>
#include <vtkProp.h>
#include <vtkProp3D.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkTransform.h>

namespace {

using TransformMatrix = std::array<double, 16>;

TransformMatrix captureTransformMatrix(const Transform& transform) {
    TransformMatrix values{};
    const auto& matrix = transform.getMatrix();
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            values[static_cast<std::size_t>(row * 4 + column)] = matrix(row, column);
        }
    }
    return values;
}

void applyTransformMatrix(vtkProp* root, const TransformMatrix& values) {
    auto* root3D = vtkProp3D::SafeDownCast(root);
    if (!root3D) {
        return;
    }

    auto vtkMatrix = vtkSmartPointer<vtkMatrix4x4>::New();
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            vtkMatrix->SetElement(
                row,
                column,
                values[static_cast<std::size_t>(row * 4 + column)]);
        }
    }
    auto vtkTransformObject = vtkSmartPointer<vtkTransform>::New();
    vtkTransformObject->SetMatrix(vtkMatrix);
    root3D->SetUserTransform(vtkTransformObject);
}

} // namespace

void RenderObjectDBSync::initialize(
    const DBInstanceID& id,
    vtkSmartPointer<vtkRenderer> renderer,
    std::shared_ptr<RenderThread> renderThread) {
    m_id = id;
    m_vtkRenderer = renderer;
    m_renderThread = std::move(renderThread);

    const std::uint64_t token = m_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_active.store(true, std::memory_order_release);
    if (!m_renderThread) {
        LOG_ERROR("RenderObjectDBSync::initialize - render thread missing for ID: {}", id.toString());
        return;
    }

    auto self = shared_from_this();
    dispatchRenderCommand([self, id, token](vtkGenericOpenGLRenderWindow*, vtkObject*) {
        if (!self->isGenerationActive(token)) {
            return;
        }
        self->createRenderObjects();
        auto root = self->rootProp();
        if (!root || !self->m_vtkRenderer) {
            LOG_ERROR("RenderObjectDBSync::initialize - root prop or renderer missing for ID: {}", id.toString());
            self->releaseRenderObjects();
            return;
        }

        self->m_vtkRenderer->AddViewProp(root);
        if (const auto db = self->documentDB<ActorDB>(id)) {
            root->SetVisibility(db->getVisible() ? 1 : 0);
            root->SetPickable(db->isPickable() ? 1 : 0);
            applyTransformMatrix(root, captureTransformMatrix(db->getTransform()));
        }
        self->onRenderObjectsCreated();
        LOG_DEBUG("RenderObjectDBSync::initialize - root prop added for ID: {}", id.toString());
    });
}

void RenderObjectDBSync::syncTransformFromDB() {
    if (!m_renderThread || !isActive()) {
        return;
    }
    const auto db = documentDB<ActorDB>(m_id);
    if (!db) {
        LOG_ERROR("RenderObjectDBSync::syncTransformFromDB - missing ActorDB for ID: {}", m_id.toString());
        return;
    }

    const TransformMatrix matrix = captureTransformMatrix(db->getTransform());
    const auto token = generation();
    auto self = shared_from_this();
    dispatchRenderCommand([self, token, matrix](auto*, auto*) {
        if (!self->isGenerationActive(token)) {
            return;
        }
        applyTransformMatrix(self->rootProp(), matrix);
    });
}

void RenderObjectDBSync::cleanup(const DBInstanceID& id) {
    if (!m_active.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    m_generation.fetch_add(1, std::memory_order_acq_rel);

    if (!m_renderThread) {
        releaseRenderObjects();
        return;
    }

    auto self = shared_from_this();
    dispatchRenderCommand([self, id](vtkGenericOpenGLRenderWindow* renderWindow, vtkObject*) {
        auto root = self->rootProp();
        bool wasRegistered = false;
        bool removed = true;
        if (root) {
            wasRegistered = self->m_vtkRenderer && self->m_vtkRenderer->HasViewProp(root);
            if (renderWindow) {
                root->ReleaseGraphicsResources(renderWindow);
            }
            if (self->m_vtkRenderer) {
                self->m_vtkRenderer->RemoveViewProp(root);
                removed = !self->m_vtkRenderer->HasViewProp(root);
            }
        }
        self->releaseRenderObjects();
        LOG_INFO("RenderObjectDBSync::cleanup - ID={} wasRegistered={} removed={} resourcesReleased={}",
                 id.toString(), wasRegistered, removed, renderWindow != nullptr);
    });
}

void RenderObjectDBSync::setVisible(bool visible) {
    if (!m_renderThread || !isActive()) {
        return;
    }
    const auto token = generation();
    auto self = shared_from_this();
    dispatchRenderCommand([self, token, visible](auto*, auto*) {
        if (!self->isGenerationActive(token)) {
            return;
        }
        if (auto root = self->rootProp()) {
            root->SetVisibility(visible ? 1 : 0);
        }
    });
}

vtkSmartPointer<vtkObject> RenderObjectDBSync::getPrimaryVTKObject() const {
    return rootProp();
}

vtkSmartPointer<vtkProp> RenderObjectDBSync::getVTKProp() const {
    return rootProp();
}

bool RenderObjectDBSync::ownsProp(vtkSmartPointer<vtkProp> prop) const {
    if (!prop) {
        return false;
    }
    const auto root = rootProp();
    return root == prop || ownsChildProp(prop);
}
