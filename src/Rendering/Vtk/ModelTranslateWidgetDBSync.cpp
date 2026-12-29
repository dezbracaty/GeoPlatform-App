#include "ModelTranslateWidgetDBSync.hpp"
#include <AppDBTypes.hpp>

#include "OrcaGizmoSizing.hpp"
#include "VtkDBSyncFactory.hpp"
#include "Foundation/Log.h"
#include <ModelTranslateWidgetDB.hpp>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <array>

namespace {

constexpr int kAxisCount = 3;
namespace Sizing = GeoPlatform::Rendering::OrcaGizmoSizing;

Color axisColor(const ModelTranslateWidgetDB& widgetDB, int axis)
{
    switch (axis) {
        case 0: return widgetDB.getXAxisColor();
        case 1: return widgetDB.getYAxisColor();
        case 2: return widgetDB.getZAxisColor();
        default: return Color(1.0f, 1.0f, 1.0f);
    }
}

Vector3 axisDirection(int axis)
{
    switch (axis) {
        case 0: return Vector3(1.0f, 0.0f, 0.0f);
        case 1: return Vector3(0.0f, 1.0f, 0.0f);
        case 2: return Vector3(0.0f, 0.0f, 1.0f);
        default: return Vector3(0.0f, 0.0f, 1.0f);
    }
}

Vector3 axisBoundsEnd(const Vector3& center, const Vector3& maximum, int axis)
{
    switch (axis) {
        case 0: return {maximum.x, center.y, center.z};
        case 1: return {center.x, maximum.y, center.z};
        default: return {center.x, center.y, maximum.z};
    }
}

} // namespace

void ModelTranslateWidgetDBSync::createWidget()
{
    LOG_DEBUG("ModelTranslateWidgetDBSync::createWidget - Creating Orca-style move gizmo");

    auto widgetDB = documentDB<ModelTranslateWidgetDB>(m_id);
    if (!widgetDB) {
        LOG_ERROR("ModelTranslateWidgetDBSync::createWidget - Failed to get ModelTranslateWidgetDB");
        return;
    }

    createAllAxes(widgetDB);
    updateVisualProperties();
    updateComponentPositions(widgetDB);
    updateTransformAndAddToRenderer(widgetDB);
    buildActorPartMapping();

    LOG_DEBUG("ModelTranslateWidgetDBSync::createWidget - Orca-style move gizmo created");
}

void ModelTranslateWidgetDBSync::createAllAxes(std::shared_ptr<const ModelTranslateWidgetDB> widgetDB)
{
    (void)widgetDB;

    for (int axis = 0; axis < kAxisCount; ++axis) {
        createConnectionGeometry(axis);
        createGrabberGeometry(axis);

        if (m_connectionActors[axis]) {
            m_widgetProps.push_back(m_connectionActors[axis]);
        }
        if (m_grabberActors[axis]) {
            m_widgetProps.push_back(m_grabberActors[axis]);
        }
    }
}

void ModelTranslateWidgetDBSync::createConnectionGeometry(int axis)
{
    m_connectionSources[axis] = vtkSmartPointer<vtkLineSource>::New();
    m_connectionMappers[axis] = vtkSmartPointer<vtkPolyDataMapper>::New();
    m_connectionMappers[axis]->SetInputConnection(m_connectionSources[axis]->GetOutputPort());

    m_connectionActors[axis] = vtkSmartPointer<vtkActor>::New();
    m_connectionActors[axis]->SetMapper(m_connectionMappers[axis]);
    m_connectionActors[axis]->PickableOff();
    m_connectionActors[axis]->SetUseBounds(false);
}

void ModelTranslateWidgetDBSync::createGrabberGeometry(int axis)
{
    const Vector3 direction = axisDirection(axis);

    m_grabberSources[axis] = vtkSmartPointer<vtkConeSource>::New();
    m_grabberSources[axis]->SetDirection(direction.x, direction.y, direction.z);
    m_grabberSources[axis]->SetResolution(Sizing::coneResolution);

    m_grabberMappers[axis] = vtkSmartPointer<vtkPolyDataMapper>::New();
    m_grabberMappers[axis]->SetInputConnection(m_grabberSources[axis]->GetOutputPort());

    m_grabberActors[axis] = vtkSmartPointer<vtkActor>::New();
    m_grabberActors[axis]->SetMapper(m_grabberMappers[axis]);
    m_grabberActors[axis]->SetUseBounds(false);
}

void ModelTranslateWidgetDBSync::updateVisualProperties()
{
    auto widgetDB = documentDB<ModelTranslateWidgetDB>(m_id);
    if (!widgetDB) {
        return;
    }

    for (int axis = 0; axis < kAxisCount; ++axis) {
        const Color color = axisColor(*widgetDB, axis);

        if (m_connectionActors[axis]) {
            auto property = m_connectionActors[axis]->GetProperty();
            property->SetColor(color.r, color.g, color.b);
            property->SetOpacity(1.0);
            property->SetLineWidth(1.5);
            property->LightingOff();
        }

        if (m_grabberActors[axis]) {
            auto property = m_grabberActors[axis]->GetProperty();
            property->SetColor(color.r, color.g, color.b);
            property->SetOpacity(1.0);
            property->LightingOff();
            property->SetAmbient(1.0);
            property->SetDiffuse(0.0);
            property->SetSpecular(0.0);
        }
    }
}

void ModelTranslateWidgetDBSync::updateComponentPositions(std::shared_ptr<const ModelTranslateWidgetDB> widgetDB)
{
    if (!widgetDB) {
        return;
    }

    updateAxisPositions(widgetDB);
}

void ModelTranslateWidgetDBSync::updateAxisPositions(std::shared_ptr<const ModelTranslateWidgetDB> widgetDB)
{
    if (!widgetDB) {
        return;
    }

    const Vector3 center = widgetDB->getWidgetCenter();
    const Vector3 maximum = widgetDB->getModelBoundsMax();
    const auto window = documentDB<WindowDB>(windowId());

    for (int axis = 0; axis < kAxisCount; ++axis) {
        const Vector3 direction = axisDirection(axis);
        const Vector3 edge = axisBoundsEnd(center, maximum, axis);
        const double worldPerPixel = Sizing::worldPerLogicalPixel(m_vtkRenderer, window.get(), edge);
        if (worldPerPixel <= 0.0) continue;
        const Vector3 base = edge + direction * static_cast<float>(Sizing::moveGap * worldPerPixel);
        const double height = Sizing::moveConeHeight * worldPerPixel;
        const Vector3 midpoint = base + direction * static_cast<float>(height / 2.0);

        if (m_connectionSources[axis]) {
            m_connectionSources[axis]->SetPoint1(center.x, center.y, center.z);
            m_connectionSources[axis]->SetPoint2(base.x, base.y, base.z);
        }
        if (m_grabberSources[axis]) {
            m_grabberSources[axis]->SetHeight(height);
            m_grabberSources[axis]->SetRadius(Sizing::coneRadius * worldPerPixel);
            m_grabberSources[axis]->SetCenter(midpoint.x, midpoint.y, midpoint.z);
        }
    }
}

void ModelTranslateWidgetDBSync::synchronizeView()
{
    updateAxisPositions(documentDB<ModelTranslateWidgetDB>(m_id));
}

void ModelTranslateWidgetDBSync::cleanup(const DBInstanceID& id)
{
    LOG_DEBUG("ModelTranslateWidgetDBSync::cleanup - Cleaning up widget resources for ID: {}", id.getValue());

    if (m_renderThread) {
        auto self = std::dynamic_pointer_cast<ModelTranslateWidgetDBSync>(shared_from_this());
        if (!self) {
            return;
        }

        dispatchRenderCommand([self](auto*, auto*) {
            auto renderer = self->m_vtkRenderer;
            if (!renderer) {
                return;
            }

            for (int axis = 0; axis < kAxisCount; ++axis) {
                if (self->m_connectionActors[axis]) {
                    renderer->RemoveActor(self->m_connectionActors[axis]);
                    self->m_connectionActors[axis] = nullptr;
                }
                if (self->m_grabberActors[axis]) {
                    renderer->RemoveActor(self->m_grabberActors[axis]);
                    self->m_grabberActors[axis] = nullptr;
                }
            }
        });
    }

    WidgetDBSync::cleanup(id);
}

void ModelTranslateWidgetDBSync::buildActorPartMapping()
{
    m_actorToPartMap.clear();

    for (int axis = 0; axis < kAxisCount; ++axis) {
        if (m_grabberActors[axis]) {
            m_actorToPartMap[m_grabberActors[axis].GetPointer()] = axis + 1;
        }
    }
}

int ModelTranslateWidgetDBSync::identifyWidgetPart(vtkSmartPointer<vtkActor> actor) const
{
    auto it = m_actorToPartMap.find(actor.GetPointer());
    if (it != m_actorToPartMap.end()) {
        return it->second;
    }
    return NONE;
}

bool ModelTranslateWidgetDBSync::ownsProp(vtkSmartPointer<vtkProp> prop) const
{
    auto actor = vtkActor::SafeDownCast(prop);
    if (!actor) {
        return false;
    }

    return m_actorToPartMap.find(actor) != m_actorToPartMap.end();
}

vtkActor* ModelTranslateWidgetDBSync::getActorForPart(int partId) const
{
    for (const auto& [actor, mappedPart] : m_actorToPartMap) {
        if (mappedPart == partId) {
            return actor;
        }
    }
    return nullptr;
}

bool ModelTranslateWidgetDBSync::highlightPart(int partId, const VisualStyle& style)
{
    vtkActor* actor = getActorForPart(partId);
    if (!actor) {
        return false;
    }

    if (m_originalPartProperties.find(partId) == m_originalPartProperties.end()) {
        m_originalPartProperties[partId] = vtkSmartPointer<vtkProperty>::New();
        m_originalPartProperties[partId]->DeepCopy(actor->GetProperty());
    }

    auto property = actor->GetProperty();
    if (style.color.has_value()) {
        const auto& color = style.color.value();
        property->SetColor(color.x, color.y, color.z);
    } else {
        property->SetColor(1.0, 1.0, 1.0);
    }
    if (style.opacity.has_value() && style.opacity.value() >= 0) {
        property->SetOpacity(style.opacity.value());
    }

    return true;
}

bool ModelTranslateWidgetDBSync::clearPartHighlight(int partId)
{
    vtkActor* actor = getActorForPart(partId);
    if (!actor) {
        return false;
    }

    auto it = m_originalPartProperties.find(partId);
    if (it != m_originalPartProperties.end()) {
        actor->GetProperty()->DeepCopy(it->second);
        m_originalPartProperties.erase(it);
        return true;
    }

    return false;
}

void ModelTranslateWidgetDBSync::onWidgetPropertyChanged(const std::string& propertyName)
{
    auto widgetDB = documentDB<ModelTranslateWidgetDB>(m_id);
    if (!widgetDB) {
        return;
    }

    if (propertyName == "Geometry") {
        updateAxisPositions(widgetDB);
    } else if (propertyName.find("Color") != std::string::npos) {
        updateVisualProperties();
    } else if (propertyName.find("Show") != std::string::npos) {
        updateVisibility();
    }
}

void ModelTranslateWidgetDBSync::updateVisibility()
{
    auto widgetDB = documentDB<ModelTranslateWidgetDB>(m_id);
    if (!widgetDB) {
        return;
    }

    const std::array<bool, kAxisCount> visible{
        widgetDB->getShowXArrow(),
        widgetDB->getShowYArrow(),
        widgetDB->getShowZArrow()
    };

    for (int axis = 0; axis < kAxisCount; ++axis) {
        if (m_connectionActors[axis]) {
            m_connectionActors[axis]->SetVisibility(visible[axis]);
        }
        if (m_grabberActors[axis]) {
            m_grabberActors[axis]->SetVisibility(visible[axis]);
        }
    }
}

void ModelTranslateWidgetDBSync::applyWidgetContext()
{
}

void ModelTranslateWidgetDBSync::updateTransformAndAddToRenderer(std::shared_ptr<const ModelTranslateWidgetDB> widgetDB)
{
    (void)widgetDB;

    if (!m_vtkRenderer || m_actorsAddedToRenderer) {
        return;
    }

    for (int axis = 0; axis < kAxisCount; ++axis) {
        if (m_connectionActors[axis]) {
            m_vtkRenderer->AddActor(m_connectionActors[axis]);
        }
        if (m_grabberActors[axis]) {
            m_vtkRenderer->AddActor(m_grabberActors[axis]);
        }
    }

    m_actorsAddedToRenderer = true;
}

REGISTER_VTK_DBSYNC(AppDBTypes::MODEL_TRANSLATE_WIDGET_DB, ModelTranslateWidgetDBSync,
                        GeoPlatform::Rendering::RendererRoleSets::Prepare)
