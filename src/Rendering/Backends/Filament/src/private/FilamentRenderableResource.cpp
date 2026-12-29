#include "FilamentRenderableResource.hpp"
#include "FilamentSpace.hpp"

#include <backend/BufferDescriptor.h>
#include <filament/Box.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/RenderableManager.h>
#include <filament/Scene.h>
#include <filament/TransformManager.h>
#include <filament/VertexBuffer.h>
#include <utils/EntityManager.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <utility>

namespace GeoPlatform::Rendering {
namespace {

template <typename T>
void releaseVector(void*, std::size_t, void* user) {
    delete static_cast<std::vector<T>*>(user);
}

filament::RenderableManager::PrimitiveType primitiveType(
    FilamentPrimitiveTopology topology) {
    using PrimitiveType = filament::RenderableManager::PrimitiveType;
    switch (topology) {
    case FilamentPrimitiveTopology::Triangles: return PrimitiveType::TRIANGLES;
    case FilamentPrimitiveTopology::Lines: return PrimitiveType::LINES;
    case FilamentPrimitiveTopology::Points: return PrimitiveType::POINTS;
    }
    return PrimitiveType::TRIANGLES;
}

} // namespace

FilamentRenderableResource::FilamentRenderableResource(
    filament::Engine& engine,
    filament::Scene& scene,
    FilamentMaterialLibrary& materials)
    : m_engine(engine), m_scene(scene), m_materialLibrary(materials) {
}

FilamentRenderableResource::~FilamentRenderableResource() {
    reset();
}

bool FilamentRenderableResource::rebuild(
    FilamentGeometry geometry,
    const std::vector<FilamentMaterialDescriptor>& materials,
    const Transform::Matrix4& transform) {
    if (!geometry.valid || geometry.vertices.empty() ||
        geometry.indices.empty() || geometry.primitives.empty() ||
        geometry.primitives.size() != materials.size()) {
        return false;
    }
    const auto vertexCount =
        static_cast<std::uint32_t>(geometry.vertices.size());
    const auto indexCount =
        static_cast<std::uint32_t>(geometry.indices.size());
    for (const auto& primitive : geometry.primitives) {
        if (primitive.indexCount == 0 || primitive.indexOffset > indexCount ||
            primitive.indexCount > indexCount - primitive.indexOffset) {
            return false;
        }
    }

    filament::math::float3 minimum{std::numeric_limits<float>::max()};
    filament::math::float3 maximum{std::numeric_limits<float>::lowest()};
    for (const auto& vertex : geometry.vertices) {
        minimum = {
            std::min(minimum.x, vertex.position.x),
            std::min(minimum.y, vertex.position.y),
            std::min(minimum.z, vertex.position.z)};
        maximum = {
            std::max(maximum.x, vertex.position.x),
            std::max(maximum.y, vertex.position.y),
            std::max(maximum.z, vertex.position.z)};
    }

    auto* vertexStorage =
        new std::vector<FilamentVertex>(std::move(geometry.vertices));
    auto* indexStorage =
        new std::vector<std::uint32_t>(std::move(geometry.indices));
    auto* vertices = filament::VertexBuffer::Builder()
        .vertexCount(vertexCount)
        .bufferCount(1)
        .attribute(
            filament::VertexAttribute::POSITION, 0,
            filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(FilamentVertex, position), sizeof(FilamentVertex))
        .attribute(
            filament::VertexAttribute::TANGENTS, 0,
            filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(FilamentVertex, tangentFrame), sizeof(FilamentVertex))
        .attribute(
            filament::VertexAttribute::UV0, 0,
            filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(FilamentVertex, uv), sizeof(FilamentVertex))
        .build(m_engine);
    auto* indices = filament::IndexBuffer::Builder()
        .indexCount(indexCount)
        .bufferType(filament::IndexBuffer::IndexType::UINT)
        .build(m_engine);
    if (!vertices || !indices) {
        delete vertexStorage;
        delete indexStorage;
        if (vertices) m_engine.destroy(vertices);
        if (indices) m_engine.destroy(indices);
        return false;
    }
    vertices->setBufferAt(
        m_engine, 0,
        filament::VertexBuffer::BufferDescriptor(
            vertexStorage->data(),
            vertexStorage->size() * sizeof(FilamentVertex),
            releaseVector<FilamentVertex>, vertexStorage));
    indices->setBuffer(
        m_engine,
        filament::IndexBuffer::BufferDescriptor(
            indexStorage->data(),
            indexStorage->size() * sizeof(std::uint32_t),
            releaseVector<std::uint32_t>, indexStorage));

    std::vector<FilamentMaterialLibrary::Binding> bindings(materials.size());
    for (std::size_t index = 0; index < materials.size(); ++index) {
        if (!m_materialLibrary.createBinding(materials[index], bindings[index])) {
            for (auto& binding : bindings) {
                m_materialLibrary.destroyBinding(binding);
            }
            m_engine.destroy(indices);
            m_engine.destroy(vertices);
            return false;
        }
    }

    const utils::Entity entity = utils::EntityManager::get().create();
    const auto center = (minimum + maximum) * 0.5f;
    const auto halfExtent = (maximum - minimum) * 0.5f;
    filament::RenderableManager::Builder builder(geometry.primitives.size());
    builder.boundingBox({center, halfExtent})
        .culling(false)
        .castShadows(true)
        .receiveShadows(true);
    for (std::size_t index = 0; index < geometry.primitives.size(); ++index) {
        const auto& primitive = geometry.primitives[index];
        builder.material(index, bindings[index].instance)
            .geometry(
                index, primitiveType(primitive.topology),
                vertices, indices, primitive.indexOffset,
                primitive.indexCount);
    }
    if (builder.build(m_engine, entity) !=
        filament::RenderableManager::Builder::Result::Success) {
        utils::EntityManager::get().destroy(entity);
        for (auto& binding : bindings) {
            m_materialLibrary.destroyBinding(binding);
        }
        m_engine.destroy(indices);
        m_engine.destroy(vertices);
        return false;
    }

    reset();
    m_entity = entity;
    m_vertices = vertices;
    m_indices = indices;
    m_materials = std::move(bindings);
    m_materialLabels.reserve(geometry.primitives.size());
    m_texturePaths.reserve(materials.size());
    for (std::size_t index = 0; index < geometry.primitives.size(); ++index) {
        m_materialLabels.push_back(geometry.primitives[index].label);
        m_texturePaths.push_back(materials[index].texturePath);
    }
    m_scene.addEntity(entity);
    m_visible = true;
    return updateTransform(transform);
}

bool FilamentRenderableResource::updateTransform(
    const Transform::Matrix4& transform) {
    if (!m_entity) return false;
    auto& transforms = m_engine.getTransformManager();
    const auto instance = transforms.getInstance(m_entity);
    if (!instance) return false;
    transforms.setTransform(instance, toFilamentTransform(transform));
    return true;
}

bool FilamentRenderableResource::updateMaterials(
    const std::vector<FilamentMaterialDescriptor>& materials) {
    if (!m_entity || materials.size() != m_materials.size()) return false;
    bool compatible = materials.size() == m_texturePaths.size();
    for (std::size_t index = 0; compatible && index < materials.size(); ++index) {
        compatible =
            FilamentMaterialLibrary::programKind(materials[index]) ==
                m_materials[index].kind &&
            materials[index].texturePath == m_texturePaths[index];
    }
    if (compatible) {
        for (std::size_t index = 0; index < materials.size(); ++index) {
            if (!m_materialLibrary.updateBinding(
                    m_materials[index], materials[index])) {
                return false;
            }
        }
        return true;
    }

    std::vector<FilamentMaterialLibrary::Binding> replacements(materials.size());
    for (std::size_t index = 0; index < materials.size(); ++index) {
        if (!m_materialLibrary.createBinding(materials[index], replacements[index])) {
            for (auto& binding : replacements) {
                m_materialLibrary.destroyBinding(binding);
            }
            return false;
        }
    }
    auto& manager = m_engine.getRenderableManager();
    const auto instance = manager.getInstance(m_entity);
    if (!instance) {
        for (auto& binding : replacements) {
            m_materialLibrary.destroyBinding(binding);
        }
        return false;
    }
    for (std::size_t index = 0; index < replacements.size(); ++index) {
        manager.setMaterialInstanceAt(
            instance, index, replacements[index].instance);
    }
    for (auto& binding : m_materials) {
        m_materialLibrary.destroyBinding(binding);
    }
    m_materials = std::move(replacements);
    m_texturePaths.clear();
    for (const auto& material : materials) {
        m_texturePaths.push_back(material.texturePath);
    }
    return true;
}

bool FilamentRenderableResource::setVisible(bool visible) {
    if (!m_entity || m_visible == visible) return false;
    if (visible) m_scene.addEntity(m_entity);
    else m_scene.remove(m_entity);
    m_visible = visible;
    return true;
}

bool FilamentRenderableResource::reset() noexcept {
    m_visible = false;
    if (!m_entity && !m_vertices && !m_indices && m_materials.empty()) {
        return false;
    }
    if (m_entity) {
        m_scene.remove(m_entity);
        m_engine.destroy(m_entity);
        utils::EntityManager::get().destroy(m_entity);
        m_entity = {};
    }
    if (m_indices) m_engine.destroy(m_indices);
    if (m_vertices) m_engine.destroy(m_vertices);
    m_indices = nullptr;
    m_vertices = nullptr;
    for (auto& binding : m_materials) {
        m_materialLibrary.destroyBinding(binding);
    }
    m_materials.clear();
    m_materialLabels.clear();
    m_texturePaths.clear();
    return true;
}

bool FilamentRenderableResource::valid() const noexcept {
    return static_cast<bool>(m_entity);
}

std::uint32_t FilamentRenderableResource::entityId() const noexcept {
    return m_entity ? m_entity.getId() : 0;
}

const std::vector<std::uint32_t>&
FilamentRenderableResource::materialLabels() const noexcept {
    return m_materialLabels;
}

} // namespace GeoPlatform::Rendering
