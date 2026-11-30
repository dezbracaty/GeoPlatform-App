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
    };
    struct Version {
        QUuid assemblyUuid;
        std::shared_ptr<const Source> source;
        std::shared_ptr<const std::vector<Definition>> definitions;
        std::shared_ptr<const std::vector<Occurrence>> occurrences;
        std::vector<Binding> bindings;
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
