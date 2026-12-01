#include "CadAssemblyDB.hpp"

#include <DocumentManager.hpp>
#include <ModelPartDB.hpp>
#include <TransactionManager.hpp>
#include <QCryptographicHash>
#include <vtkCellArray.h>
#include <vtkPolyData.h>

#include <algorithm>
#include <atomic>
#include <set>

namespace {
const trans::Prop& versionProperty() {
    static const trans::Prop prop(typeid(CadAssemblyDB), "CadVersion");
    return prop;
}
}

std::string CadAssemblyDB::Binding::keyFor(const std::string& occurrenceId, std::size_t solidIndex) {
    return solidIndex ? occurrenceId + "/solid/" + std::to_string(solidIndex) : occurrenceId;
}

const CadAssemblyDB::Definition* CadAssemblyDB::Version::definitionFor(const Binding& binding) const {
    if (binding.workingDefinition) return binding.workingDefinition.get();
    if (!occurrences || !definitions) return nullptr;
    const auto occurrence = std::find_if(occurrences->begin(), occurrences->end(),
        [&](const auto& item) { return item.id == binding.occurrenceId; });
    if (occurrence == occurrences->end()) return nullptr;
    const auto definition = std::find_if(definitions->begin(), definitions->end(),
        [&](const auto& item) { return item.productDefinition == occurrence->productDefinition; });
    if (definition == definitions->end()) return nullptr;
    if (!binding.solidIndex) return &*definition;
    return binding.solidIndex <= definition->solids.size()
        ? &definition->solids[binding.solidIndex - 1] : nullptr;
}

CadAssemblyDB::VersionPtr CadAssemblyDB::read() const {
    return std::atomic_load(&m_version);
}

void CadAssemblyDB::publish(VersionPtr version) {
    if (TransactionManager::instance().isInTransaction()) {
        TransactionManager::instance().recordPropertyChange(
            shared_from_this(), versionProperty(), std::any(read()), std::any(version));
    }
    apply(std::move(version));
}

void CadAssemblyDB::apply(VersionPtr version) {
    std::atomic_store(&m_version, std::move(version));
    notifyChange(ChangeType::PROPERTY_CHANGED, "CadVersion");
}

std::any CadAssemblyDB::getPropertyImpl(const trans::Prop& prop) const {
    if (prop.nameView() == "CadVersion") return read();
    return AutoRegisterDB::getPropertyImpl(prop);
}

void CadAssemblyDB::setPropertyImpl(const trans::Prop& prop, const std::any& value) {
    if (prop.nameView() == "CadVersion") {
        apply(std::any_cast<VersionPtr>(value));
        return;
    }
    AutoRegisterDB::setPropertyImpl(prop, value);
}

std::shared_ptr<CadAssemblyDB> CadAssemblyDB::forObject(DBInstanceID objectId) {
    auto* document = DocumentManager::instance();
    const auto children = document->getOwnedChildren(objectId, kOwnerRelation);
    return children.empty() ? nullptr : document->getDB<CadAssemblyDB>(children.front());
}

void CadAssemblyDB::invalidatePart(DBInstanceID partId) {
    const auto current = read();
    if (!current) return;
    auto next = std::make_shared<Version>(*current);
    const auto found = std::find_if(next->bindings.begin(), next->bindings.end(),
        [partId](const Binding& binding) { return binding.valid && binding.partId == partId; });
    if (found == next->bindings.end()) return;
    found->valid = false;
    found->partId = DBInstanceID{};
    found->geometryId = DBInstanceID{};
    publish(std::move(next));
}

QByteArray CadAssemblyDB::fingerprint(const ModelGeometryDB::ReadHandle& geometry) {
    if (!geometry) return {};
    auto& data = const_cast<vtkPolyData&>(geometry.polyData());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto append = [&hash](const auto& value) {
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(&value), sizeof(value)));
    };
    const auto points = data.GetNumberOfPoints();
    append(points);
    for (vtkIdType i = 0; i < points; ++i) {
        double xyz[3];
        data.GetPoint(i, xyz);
        append(xyz);
    }
    const auto cells = data.GetNumberOfPolys();
    append(cells);
    vtkIdType size;
    const vtkIdType* ids;
    for (vtkIdType offset = 0; offset < cells; ++offset) {
        data.GetPolys()->GetCellAtId(offset, size, ids);
        append(size);
        for (vtkIdType i = 0; i < size; ++i) append(ids[i]);
    }
    return hash.result();
}

std::shared_ptr<AutoRegisterDB> CadAssemblyDB::clone() const {
    const auto current = read();
    if (!current) return {};
    auto copy = trans::TransDB::create<CadAssemblyDB>();
    auto next = std::make_shared<Version>(*current);
    next->assemblyUuid = QUuid::createUuid();
    for (auto& binding : next->bindings) {
        binding.partUuid = QUuid::createUuid();
        binding.partId = DBInstanceID{};
        binding.geometryId = DBInstanceID{};
    }
    copy->publish(std::move(next));
    return copy;
}

std::vector<DBRelationRef> CadAssemblyDB::reportRelations() const {
    std::vector<DBRelationRef> result;
    if (const auto version = read()) {
        for (const auto& leaf : version->bindings)
            if (leaf.valid && leaf.partId.isValid())
                result.push_back({leaf.key(), leaf.partId});
    }
    return result;
}

bool CadAssemblyDB::replaceRelations(
    const std::vector<DBRelationReplacement>& replacements) {
    const auto current = read();
    if (!current) return false;
    auto* document = DocumentManager::instance();
    const auto owner = document->getOwner(getDBInstanceID());
    if (!owner.isValid()) return false;
    auto next = std::make_shared<Version>(*current);
    std::set<std::string> leaves;
    std::set<decltype(DBInstanceID{}.getValue())> parts;
    for (const auto& replacement : replacements) {
        const auto leaf = std::find_if(next->bindings.begin(), next->bindings.end(),
            [&](const Binding& binding) {
                return binding.key() == replacement.relationName;
            });
        const auto part = document->getDB<ModelPartDB>(replacement.newTargetId);
        const auto geometry = part ? part->geometry() : nullptr;
        if (leaf == next->bindings.end() || !leaf->valid ||
            !replacement.oldTargetId.isValid() ||
            replacement.oldTargetId == replacement.newTargetId ||
            !geometry || document->getOwner(replacement.newTargetId) != owner ||
            document->getOwner(geometry->getDBInstanceID()) != replacement.newTargetId ||
            !leaves.insert(replacement.relationName).second ||
            !parts.insert(replacement.newTargetId.getValue()).second)
            return false;
        leaf->partId = replacement.newTargetId;
        leaf->geometryId = geometry->getDBInstanceID();
    }
    if (std::any_of(next->bindings.begin(), next->bindings.end(),
        [&](const Binding& leaf) { return leaf.valid && !leaves.count(leaf.key()); }))
        return false;
    publish(std::move(next));
    return true;
}
