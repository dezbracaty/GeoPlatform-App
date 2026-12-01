#pragma once

#include <AutoRegisterDB.hpp>
#include <ModelGeometryDB.hpp>

#include <QByteArray>
#include <QStringList>
#include <QUuid>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class TopoDS_Shape;

class CadAssemblyDB final : public AutoRegisterDB {
public:
    static constexpr const char* kOwnerRelation = "model.object.cadAssembly";
    using Matrix = Eigen::Matrix4d;

    struct MeshSettings {
        static constexpr double minLinearDeflectionMm = 0.001;
        static constexpr double maxLinearDeflectionMm = 0.100;
        static constexpr double minAngularDeflectionRad = 0.01;
        static constexpr double maxAngularDeflectionRad = 1.00;
        double linearDeflectionMm{0.003};
        double angularDeflectionRad{0.50};
        bool splitCompound{};

        bool isValid() const {
            return linearDeflectionMm >= minLinearDeflectionMm &&
                linearDeflectionMm <= maxLinearDeflectionMm &&
                angularDeflectionRad >= minAngularDeflectionRad &&
                angularDeflectionRad <= maxAngularDeflectionRad;
        }
    };

    struct Source {
        QByteArray bytes;
        QByteArray sha256;
        QStringList lengthUnits;
        int readerVersion{1};
    };
    struct Point {
        int sourceVertex{};
        std::array<double, 3> localMm{};
        int topologyVertex{}; // Index in TopExp::MapShapes(localShape, TopAbs_VERTEX).
    };
    struct Definition {
        // Together with the source hash, the ProductDefinition entity is the ID.
        int productDefinition{};
        std::string name;
        bool assembly{};
        std::shared_ptr<const TopoDS_Shape> localShape;
        std::vector<Point> points;
        QUuid workingDefinitionId;
        // A split leaf keeps its original source definition and occurrence.
        // Solid definitions use the same local frame and their own topology.
        std::vector<Definition> solids;
        std::vector<int> sourceSolidEntities;
    };
    struct Occurrence {
        std::string id;
        std::optional<std::string> parentId;
        int productDefinition{};
        std::string name;
        Matrix localToParent{Matrix::Identity()};
        int sourceRoot{};
        std::vector<int> sourceUsagePath;
    };
    struct Binding {
        std::string occurrenceId;
        QUuid partUuid;
        DBInstanceID partId;
        DBInstanceID geometryId;
        Matrix definitionToPart{Matrix::Identity()};
        QByteArray meshFingerprint;
        bool valid{};
        std::shared_ptr<const Definition> workingDefinition;
        std::size_t solidIndex{}; // One-based in the source definition, zero for the whole leaf.

        static std::string keyFor(const std::string& occurrenceId, std::size_t solidIndex);
        std::string key() const { return keyFor(occurrenceId, solidIndex); }
    };
    struct Version {
        QUuid assemblyUuid;
        std::shared_ptr<const Source> source;
        std::shared_ptr<const std::vector<Definition>> definitions;
        std::shared_ptr<const std::vector<Occurrence>> occurrences;
        std::vector<Binding> bindings;
        MeshSettings meshSettings;
        const Definition* definitionFor(const Binding& binding) const;
    };
    using VersionPtr = std::shared_ptr<const Version>;

    TypeID getTypeID() const override { return TypeID::CAD_ASSEMBLY_DB; }
    bool needsVTKSync() const override { return false; }
    VersionPtr read() const;
    void publish(VersionPtr version);
    void invalidatePart(DBInstanceID partId);
    static std::shared_ptr<CadAssemblyDB> forObject(DBInstanceID objectId);
    static QByteArray fingerprint(const ModelGeometryDB::ReadHandle& geometry);

    std::shared_ptr<AutoRegisterDB> clone() const override;
    std::vector<DBRelationRef> reportRelations() const override;
    bool replaceRelations(const std::vector<DBRelationReplacement>&) override;

protected:
    std::any getPropertyImpl(const trans::Prop& prop) const override;
    void setPropertyImpl(const trans::Prop& prop, const std::any& value) override;

private:
    void apply(VersionPtr version);
    VersionPtr m_version;
};
