#pragma once

#include <ModelGraphUtil.hpp>
#include <QString>
#include <atomic>

// Detached OCCT output. Reading never creates document objects.
struct StepModelReadResult {
    struct Part {
        ModelGraphUtil::PartCreateInfo model;
        std::optional<Vector3> color;
    };
    std::vector<Part> parts;
    Vector3 minimum;
    Vector3 maximum;
    QString error;
    std::size_t vertexCount{0};
    std::size_t faceCount{0};
    std::size_t unmeshedDefinitionFaces{0};
    std::size_t recoveredDefinitionFaces{0};
    std::size_t skippedPartOccurrences{0};

    bool geometryComplete() const {
        return error.isEmpty() && !parts.empty() &&
            unmeshedDefinitionFaces == 0 && skippedPartOccurrences == 0;
    }
};

StepModelReadResult readStepModel(const QString& path, const std::atomic_bool& cancelled);
