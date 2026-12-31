#include "TestModelGraphFixture.hpp"
#include <AppDBTypes.hpp>
#include <QTest>
#include <ImmediateNotifyGuard.hpp>
#include <NotificationManager.h>
#include <ToolpathResultPublication.hpp>
#include <SlicingPreviewBridge.hpp>
#include <SliceSettingsBridge.hpp>
#include <ApplicationHelper.h>
#include <DBRelationsRegistration.hpp>
#include <DocumentManager.hpp>
#include <PrintBedDB.hpp>
#include <SlicingConfigDB.hpp>
#include <ToolpathPreviewRelations.hpp>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QSettings>
#include <QFile>
#include <QTimer>
#include <QSignalSpy>
#include <iostream>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace GeoPlatform;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void write(const QString& path, const QByteArray& bytes) {
    QFile file(path); require(file.open(QIODevice::WriteOnly), "write fixture");
    require(file.write(bytes) == bytes.size(), "write fixture bytes");
}
QByteArray read(const QString& path) {
    QFile file(path); require(file.open(QIODevice::ReadOnly), "read published output"); return file.readAll();
}
const QByteArray code = "G90\nM83\nG1 Z0.2 F3000\n;TYPE:Sparse infill\nG1 X10 Y0 E1 F600\nG1 X20 Y0 E1\n";
}
void checkToolpathHandlerCompletion();
void checkToolpathHandlerShutdown(QGuiApplication& app, bool importAtExit, bool helperExit);

namespace {
void checkToolpathResults(QGuiApplication& app) {
    auto library = libslicer::Library::open();
    auto* bridge = SlicingPreviewBridge::instance();
    auto bed = trans::TransDB::create<PrintBedDB>();
    const auto source = createTestModelGraph();
    source.instance->setParentPrintBedDBId(bed->getDBInstanceID());
    QTemporaryDir dir;
    const auto external = dir.filePath("external.gcode"); write(external, code);
    const auto load = [&](const std::string& path) { return library->load_gcode_preview({path}); };
    const auto prepared = prepareImportedToolpath(external, load);
    require(prepared.geometryAvailable && prepared.error.isEmpty(), "plain plastic preview");
    const auto record = [&](const QString& path, bool owned, ToolpathPreviewSourceScope scope = ToolpathPreviewSourceScope::Plate) {
        auto output = std::make_shared<SliceOutputRecord>();
        output->setArtifacts(path, owned, {}, false, bridge->currentOutput());
        output->name = QStringLiteral("Lifecycle"); output->sourceScope = scope;
        output->printBedId = bed->getDBInstanceID(); output->displayModelId = 17;
        if (scope == ToolpathPreviewSourceScope::SingleModel || scope == ToolpathPreviewSourceScope::Plate)
            output->sourceModelIds = {source.instance->getDBInstanceID()};
        if (scope == ToolpathPreviewSourceScope::SingleModel) {
            output->sourceModelId = source.instance->getDBInstanceID();
            output->displayModelId = int(output->sourceModelId.getValue());
        }
        return output;
    };
    // Exercise the real publication/default-name path, without renaming its DB or artifact.
    struct NamingCase { ToolpathPreviewSourceScope scope; QString title; QString expected; };
    for (const auto& item : {
            NamingCase{ToolpathPreviewSourceScope::ImportedGCode, "part.v2.gcode", "part.v2.gcode"},
            NamingCase{ToolpathPreviewSourceScope::ImportedGCode, "part.gcode.3mf", "part.gcode"},
            NamingCase{ToolpathPreviewSourceScope::SingleModel, "part.v2", "part.v2.gcode"},
            NamingCase{ToolpathPreviewSourceScope::SingleModel, "part.gcode", "part.gcode.gcode"},
            NamingCase{ToolpathPreviewSourceScope::Plate, "part.v2 and 1 more", "part.v2 and 1 more.gcode"},
            NamingCase{ToolpathPreviewSourceScope::Plate, QString::fromUtf8("中文 版本.v2"), QString::fromUtf8("中文 版本.v2.gcode")}}) {
        auto output = record(external, false, item.scope); output->name = item.title;
        auto accepted = publishToolpathResult(output, prepared, bridge->beginOutputTask());
        require(accepted.accepted, "filename fixture publication failed");
        require(bridge->defaultPrintOutputFileName("gcode") == item.expected, "print filename changed the captured title");
        require(bridge->defaultPrintOutputFileName("gcode-3mf") == item.expected + ".3mf", "compound print suffix duplicated");
        require(read(external) == code, "naming changed source G-code bytes");
        bridge->clearPreview(); DocumentManager::instance()->transactionDocument().clearHistory();
    }
    {
        auto legacy = trans::TransDB::create<ToolpathPreviewDB>();
        auto data = prepared.data; data.printGCodePath = external.toStdString();
        legacy->setPreviewData(std::move(data));
        legacy->setSourceScope(ToolpathPreviewSourceScope::SingleModel);
        legacy->setSourceModelDBId(source.instance->getDBInstanceID());
        require(DocumentManager::instance()->attachOwnedChild(bed->getDBInstanceID(),
            legacy->getDBInstanceID(), ToolpathPreviewRelations::PrintBedPreviewsRelation), "legacy fixture ownership");
        bridge->addToolpathPreview(17, "foo.v2.stl", legacy);
        require(bridge->currentToolpathPreview() == legacy && bridge->defaultPrintOutputFileName("gcode") == "foo.v2.gcode",
                "legacy raw model name did not strip its known suffix exactly once");
        bridge->clearPreview(); DocumentManager::instance()->transactionDocument().clearHistory();
    }
    for (const auto scalar : {DBInstanceID{}, bed->getDBInstanceID()}) {
        auto legacy = trans::TransDB::create<ToolpathPreviewDB>();
        auto data = prepared.data; data.printGCodePath = external.toStdString();
        legacy->setPreviewData(std::move(data));
        legacy->setSourceScope(ToolpathPreviewSourceScope::SingleModel);
        legacy->setSourceModelDBIds({source.instance->getDBInstanceID()});
        legacy->setSourceModelDBId(scalar);
        require(DocumentManager::instance()->attachOwnedChild(bed->getDBInstanceID(), legacy->getDBInstanceID(),
            ToolpathPreviewRelations::PrintBedPreviewsRelation), "legacy vector fixture ownership");
        bridge->addToolpathPreview(int(source.instance->getDBInstanceID().getValue()), "legacy vector", legacy);
        require(bridge->currentToolpathPreview() == legacy && bridge->canResliceCurrentModel() &&
            bridge->currentOutput()->sourceModelId == source.instance->getDBInstanceID() &&
            legacy->getSourceModelDBId() == source.instance->getDBInstanceID(), "legacy vector did not normalize scalar provenance");
        bridge->clearPreview(); DocumentManager::instance()->transactionDocument().clearHistory();
    }
    auto* document = DocumentManager::instance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    auto* settingsForPublication = SliceSettingsBridge::instance();
    const auto configs = document->getDBInstancesByType(AppDBTypes::SLICING_CONFIG_DB);
    const auto config = configs.empty() ? SlicingConfigDB::createDefault()
        : std::dynamic_pointer_cast<SlicingConfigDB>(configs.front());
    const auto makeLegacy = [&](const QString& path) {
        auto preview = trans::TransDB::create<ToolpathPreviewDB>();
        preview->setSourceScope(ToolpathPreviewSourceScope::SingleModel);
        preview->setSourceModelDBId(source.instance->getDBInstanceID());
        preview->setPrintGCodePath(path.toStdString());
        require(document->attachOwnedChild(bed->getDBInstanceID(), preview->getDBInstanceID(),
            ToolpathPreviewRelations::PrintBedPreviewsRelation), "attach legacy publication fixture");
        return preview;
    };
    for (const bool moveSource : {true, false}) {
        auto candidate = makeLegacy(external);
        const auto epoch = bridge->publicationEpoch();
        const auto initialTransform = source.instance->getTransform();
        const auto initialRevision = config->getActiveRevision();
        const auto before = transactions.getUndoStackSize();
        bool ran = false;
        const auto listener = transactions.addTransactionCommittedListener([&](const auto& event) {
            if (event.summary.description != "Replace legacy toolpath preview") return;
            auto edit = transactions.beginTransaction("Change inputs in commit callback").value();
            if (moveSource) source.instance->setPosition(source.instance->getPosition() + Vector3{2, 0, 0});
            else config->setActiveRevision(initialRevision + 1);
            edit.commit();
            ran = true;
        });
        bridge->addToolpathPreview(17, "Obsolete legacy result", candidate);
        transactions.removeTransactionCommittedListener(listener);
        require(ran && bridge->publicationEpoch() == epoch && !bridge->currentOutput() &&
                document->getDBInstance(candidate->getDBInstanceID()) == candidate &&
                transactions.getUndoStackSize() == before + 2 && QFile::exists(external),
                "legacy replacement installed a stale same-epoch result or lost the committed records");
        source.instance->setTransform(initialTransform);
        config->setActiveRevision(initialRevision);
        document->unregisterDBInstance(candidate->getDBInstanceID());
        transactions.clearHistory();
    }
    {
        const auto unavailable = dir.filePath("not-readable.gcode");
        auto candidate = makeLegacy(unavailable);
        bridge->addToolpathPreview(17, "Unreadable legacy result", candidate);
        require(bridge->currentToolpathPreview() == candidate && !bridge->printOutputReady(),
                "legacy replacement changed the initially unreadable path contract");
        bridge->clearPreview();
        transactions.clearHistory();
    }
    for (const bool keepEditing : {false, true}) {
        const auto output = record(external, false);
        output->profileRevision = config->getActiveRevision();
        output->localProcessRevision = settingsForPublication->localProcessRevision();
        const auto originalSemantics = source.part->getProjectSemantics();
        const auto epoch = bridge->beginOutputTask();
        std::shared_ptr<ToolpathPreviewDB> candidate;
        const auto observeCreation = document->addChangeListener([&](const auto& event) {
            if (event.changeType == ChangeType::OBJECT_CREATED && event.dbType == AppDBTypes::TOOLPATH_PREVIEW_DB)
                candidate = document->getDB<ToolpathPreviewDB>(event.id);
        });
        std::optional<TransactionGuard> next;
        const auto listener = transactions.addTransactionCommittedListener([&](const auto& event) {
            if (event.summary.description != "Publish toolpath preview") return;
            next.emplace(transactions.beginTransaction("Change only local process").value());
            {
                ImmediateNotifyGuard immediate;
                source.part->setProjectSemantics(originalSemantics + " ");
            }
            if (!keepEditing) next->commit();
        });
        const auto result = publishToolpathResult(output, prepared, epoch);
        transactions.removeTransactionCommittedListener(listener);
        document->removeChangeListener(observeCreation);
        require(next && next->isActive() == keepEditing && settingsForPublication->localProcessRevision() != *output->localProcessRevision &&
                config->getActiveRevision() == output->profileRevision && bridge->publicationEpoch() == epoch &&
                !result.accepted && !bridge->currentOutput() && candidate && candidate->isRetired() &&
                document->getDBInstance(candidate->getDBInstanceID()) == candidate &&
                transactions.getUndoTransactionSummary(keepEditing ? 0 : 1).description == "Publish toolpath preview" &&
                QFile::exists(external),
                "formal publication installed a superseded local process or cleaned inside the next edit");
        if (keepEditing) next->rollback();
        else {
            TransientUpdateGuard transient;
            source.part->setProjectSemantics(originalSemantics);
        }
        for (int i = 0; i < 3; ++i) QCoreApplication::processEvents();
        require(!document->getDBInstance(candidate->getDBInstanceID()) && QFile::exists(external),
                "retired candidate did not clean up after settlement");
        transactions.clearHistory();
    }
    const auto installImportedA = [&] {
        auto a = publishToolpathResult(record(external, false, ToolpathPreviewSourceScope::ImportedGCode), prepared, bridge->beginOutputTask());
        require(a.accepted && a.preview && a.preview->getMaterial(), "install rollback fixture A");
        return a.preview;
    };
    // C2: imported A's deletion and material cascade must be in B's transaction.
    {
        auto a = installImportedA(); const auto aId = a->getDBInstanceID();
        const auto aMaterialId = a->getMaterial()->getDBInstanceID();
        const auto bPath = dir.filePath("undo-b.gcode"); write(bPath, code + "; B\n");
        bool recordedA = false, recordedMaterial = false;
        const auto listener = transactions.addTransactionCommittedListener([&](const auto& transaction) {
            for (const auto& change : transaction.changes) {
                if (change.type != GeoPlatform::Document::TransactionChangeType::OBJECT_DELETED) continue;
                recordedA |= change.instanceId.getValue() == aId.getValue();
                recordedMaterial |= change.instanceId.getValue() == aMaterialId.getValue();
            }
        });
        auto b = publishToolpathResult(record(bPath, false, ToolpathPreviewSourceScope::ImportedGCode),
            prepareImportedToolpath(bPath, load), bridge->beginOutputTask());
        transactions.removeTransactionCommittedListener(listener);
        require(b.accepted && recordedA && recordedMaterial && !document->getDBInstance(aId), "old preview deletion escaped replacement transaction");
        const auto bId = b.preview->getDBInstanceID(); const auto bMaterialId = b.preview->getMaterial()->getDBInstanceID();
        require(transactions.undo() && document->getDBInstance(aId) && document->getDBInstance(aMaterialId) &&
            document->getOwner(aId) == bed->getDBInstanceID() && document->getOwner(aMaterialId) == aId &&
            !document->getDBInstance(bId) && !document->getDBInstance(bMaterialId), "replacement undo did not restore A and its ownership");
        require(transactions.redo() && !document->getDBInstance(aId) && !document->getDBInstance(aMaterialId) &&
            document->getDBInstance(bId) && document->getDBInstance(bMaterialId) &&
            document->getOwner(bId) == bed->getDBInstanceID() && document->getOwner(bMaterialId) == bId,
            "replacement redo did not restore B and its ownership");
        require(bridge->exportCurrentPrintOutputAs("gcode", dir.filePath("undo-b-export.gcode")) &&
            read(dir.filePath("undo-b-export.gcode")) == code + "; B\n" && QFile::exists(external) && QFile::exists(bPath), "replacement changed external bytes");
        bridge->clearPreview(); transactions.clearHistory();
    }
    const auto assertA = [&](const auto& a, const auto& oldOutput, DBInstanceID materialId) {
        require(bridge->currentOutput() == oldOutput && bridge->currentToolpathPreview() == a &&
            document->getDBInstance(a->getDBInstanceID()) && document->getDBInstance(materialId) &&
            document->getOwner(a->getDBInstanceID()) == bed->getDBInstanceID() &&
            document->getOwner(materialId) == a->getDBInstanceID() && QFile::exists(external), "rollback lost A, material, ownership or output");
    };
    for (auto stage : {PreviewPublicationStage::Create, PreviewPublicationStage::Register, PreviewPublicationStage::Attach,
                       PreviewPublicationStage::Commit, PreviewPublicationStage::RemovePrevious, PreviewPublicationStage::AfterRemovePrevious}) {
        auto a = installImportedA(); const auto oldOutput = bridge->currentOutput();
        const auto materialId = a->getMaterial()->getDBInstanceID();
        const auto previews = document->getDBInstancesByType(AppDBTypes::TOOLPATH_PREVIEW_DB).size();
        const auto materials = document->getDBInstancesByType(AppDBTypes::MATERIAL_DB).size();
        const auto undoCount = transactions.getUndoStackSize();
        QSignalSpy outputChanged(bridge, &SlicingPreviewBridge::printOutputPathChanged);
        const auto failure = publishToolpathResult(record(external, false, ToolpathPreviewSourceScope::ImportedGCode), prepared,
            bridge->beginOutputTask(), [=](auto at) { if (at == stage) throw std::runtime_error("Injected C2 import failure"); });
        require(!failure.accepted && !failure.error.isEmpty() && outputChanged.isEmpty(), "failed import emitted accepted output");
        assertA(a, oldOutput, materialId);
        require(document->getDBInstancesByType(AppDBTypes::TOOLPATH_PREVIEW_DB).size() == previews &&
            document->getDBInstancesByType(AppDBTypes::MATERIAL_DB).size() == materials &&
            transactions.getUndoStackSize() == undoCount, "rollback leaked candidate DB/material/history");
    }
    // Candidate failures may downgrade a slice only after restoring A completely.
    for (auto stage : {PreviewPublicationStage::Create, PreviewPublicationStage::Register, PreviewPublicationStage::Attach, PreviewPublicationStage::Commit}) {
        auto a = installImportedA(); const auto oldOutput = bridge->currentOutput();
        const auto materialId = a->getMaterial()->getDBInstanceID();
        bool injected = false, checkedRollback = false;
        const auto path = dir.filePath(QString("c2-downgrade-%1.gcode").arg(int(stage))); write(path, code);
        auto sliced = record(path, true);
        auto downgraded = publishToolpathResult(sliced, prepared, bridge->beginOutputTask(), [&](auto at) {
            if (injected && at == PreviewPublicationStage::RemovePrevious) { assertA(a, oldOutput, materialId); checkedRollback = true; }
            if (!injected && at == stage) { injected = true; throw std::runtime_error("Injected candidate failure"); }
        });
        require(downgraded.accepted && checkedRollback && !bridge->geometryAvailable() &&
            !document->getDBInstance(a->getDBInstanceID()) && !document->getDBInstance(materialId) &&
            read(bridge->printOutputPath()) == code, "slice fallback did not replace restored A");
        sliced.reset(); bridge->clearPreview(); require(!QFile::exists(path), "downgraded slice lease leaked");
    }
    // Retirement failures, cancellation after deletion, and a failing fallback retain A.
    for (int fault = 0; fault < 5; ++fault) {
        auto a = installImportedA(); const auto oldOutput = bridge->currentOutput();
        const auto materialId = a->getMaterial()->getDBInstanceID();
        const auto path = dir.filePath(QString("c2-rejected-%1.gcode").arg(fault)); write(path, code);
        auto sliced = record(path, true); int creations = 0;
        const auto failed = publishToolpathResult(sliced, prepared, bridge->beginOutputTask(), [&](auto at) {
            if (at == PreviewPublicationStage::Create) { ++creations; if (fault == 3) throw std::runtime_error("Candidate failed"); }
            if ((fault == 0 || fault == 3) && at == PreviewPublicationStage::RemovePrevious) throw std::runtime_error("Retirement failed");
            if (at == PreviewPublicationStage::AfterRemovePrevious) {
                if (fault == 1) throw std::runtime_error("Failure after retirement");
                if (fault == 2) bridge->beginOutputTask();
                if (fault == 4) QFile::remove(path);
            }
        });
        require(!failed.accepted && creations == 1, "failed retirement/cancel retried or accepted output");
        assertA(a, oldOutput, materialId);
        sliced.reset(); require(!QFile::exists(path), "rejected pending output leaked");
    }
    // Both legacy void APIs must retain A on failure; complete must not lie
    // about success or perform a second post-commit state installation.
    {
        auto a = installImportedA(); const auto oldOutput = bridge->currentOutput();
        const auto materialId = a->getMaterial()->getDBInstanceID();
        const auto makeLegacy = [&] {
            auto preview = trans::TransDB::create<ToolpathPreviewDB>();
            auto data = prepared.data; data.printGCodePath = external.toStdString();
            preview->setPreviewData(std::move(data)); return preview;
        };
        auto candidate = makeLegacy();
        QSignalSpy finished(bridge, &SlicingPreviewBridge::previewLoadFinished);
        QSignalSpy outputChanged(bridge, &SlicingPreviewBridge::printOutputPathChanged);
        const auto cancelOnDeletion = [&](DBInstanceID id) {
            return document->addChangeListener([&, id](const auto& change) {
                if (change.id == id && change.changeType == ChangeType::OBJECT_DELETED) bridge->beginOutputTask();
            });
        };
        auto listener = cancelOnDeletion(a->getDBInstanceID());
        bridge->completePreviewLoad("candidate-artifact", external, 71, "legacy", candidate);
        document->removeChangeListener(listener);
        require(finished.count() == 1 && !finished.at(0).at(0).toBool() && outputChanged.isEmpty(), "legacy complete reported false success");
        assertA(a, oldOutput, materialId);
        finished.clear();
        bridge->completePreviewLoad("accepted-artifact", external, 71, "legacy", candidate);
        require(finished.count() == 1 && finished.at(0).at(0).toBool() && outputChanged.count() == 1 &&
            bridge->currentModelId() == 71 && bridge->currentToolpathPreview() == candidate &&
            !document->getDBInstance(a->getDBInstanceID()), "legacy complete did not install exactly once");
        const auto acceptedOutput = bridge->currentOutput(); const auto candidateMaterialId = candidate->getMaterial()->getDBInstanceID();
        auto declined = makeLegacy(); finished.clear(); outputChanged.clear();
        listener = cancelOnDeletion(candidate->getDBInstanceID());
        bridge->addToolpathPreview(72, "declined", declined);
        document->removeChangeListener(listener);
        require(finished.isEmpty() && outputChanged.isEmpty() && bridge->currentOutput() == acceptedOutput &&
            document->getDBInstance(candidate->getDBInstanceID()) && document->getDBInstance(candidateMaterialId), "legacy add failure changed active output");
        document->unregisterDBInstance(declined->getDBInstanceID());
        bridge->clearPreview(); transactions.clearHistory();
    }
    // A01/A10: source-copy failure never deletes valid plastic geometry/output.
    GCodeCaptureIO noCopy; noCopy.create = [] { return std::shared_ptr<QTemporaryFile>(); };
    const auto native = load(external.toStdString()); require(native.success, "SDK preview");
    auto withoutSource = prepareToolpathPreview(*native.preview, captureToolpathSource(external, {}, noCopy));
    require(withoutSource.geometryAvailable && withoutSource.error.isEmpty() && !withoutSource.sourceError.isEmpty(), "snapshot affected geometry");
    auto published = publishToolpathResult(record(external, false), withoutSource, bridge->beginOutputTask());
    require(published.accepted && bridge->geometryAvailable() && QFile::exists(external), "snapshot affected output publication");
    require(bridge->gcodeLines()->rowCount() == 0 && !bridge->gcodeLines()->status().isEmpty(), "unavailable source panel");
    // A07/A08: type-specific fallback and no retry for actual source errors.
    for (int fault = 0; fault < 4; ++fault) {
        GCodeCaptureIO io;
        if (fault == 0) io.create = noCopy.create;
        if (fault == 1) io.write = [](auto&, auto&) -> qint64 { return -1; };
        if (fault == 2) io.flush = [](auto&) { return false; };
        if (fault == 3) io.maxIndexedLines = 1;
        int loads = 0;
        auto fallback = prepareImportedToolpath(external, [&](const std::string& path) {
            ++loads; require(path == external.toStdString(), "fallback did not use original"); return load(path);
        }, {}, io);
        require(loads == 1 && fallback.geometryAvailable && !fallback.sourceError.isEmpty(), "copy/index fallback failed");
    }
    for (int fault = 0; fault < 5; ++fault) {
        int loads = 0;
        GCodeCaptureIO io;
        if (fault == 1) io.read = [](auto&, auto) -> std::optional<QByteArray> { return std::nullopt; };
        if (fault == 2) io.write = [&](QTemporaryFile& file, const QByteArray& bytes) {
            const auto n = file.write(bytes); write(external, code + "changed\n"); return n;
        };
        if (fault == 4) io.read = [](auto&, auto) -> std::optional<QByteArray> { throw std::runtime_error("Internal capture error"); };
        const auto result = prepareImportedToolpath(fault == 0 ? external + ".missing" : external,
            [&](const std::string& path) { ++loads; return load(path); }, [&] { return fault == 3; }, io);
        require(loads == 0 && !result.geometryAvailable && (!result.error.isEmpty() || result.cancelled), "input error was retried");
        write(external, code);
    }
    {
#ifdef Q_OS_WIN
        const auto handle = CreateFileW(reinterpret_cast<LPCWSTR>(external.utf16()), GENERIC_READ,
            0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        require(handle != INVALID_HANDLE_VALUE, "lock source against reading");
        const std::unique_ptr<void, decltype(&CloseHandle)> sourceLock(handle, &CloseHandle);
#else
        const auto permissions = QFile::permissions(external);
        require(QFile::setPermissions(external, {}), "make source unreadable");
#endif
        int loads = 0;
        const auto unreadable = prepareImportedToolpath(external, [&](const std::string& path) { ++loads; return load(path); });
#ifndef Q_OS_WIN
        require(QFile::setPermissions(external, permissions), "restore source permissions");
#endif
        require(loads == 0 && !unreadable.geometryAvailable && !unreadable.error.isEmpty(), "source-open error was retried");
    }
    auto changed = prepareImportedToolpath(external, [&](const std::string& path) {
        auto loaded = load(path); write(external, code + "changed\n"); return loaded;
    }, {}, noCopy);
    require(!changed.geometryAvailable && !changed.error.isEmpty(), "mutable fallback accepted changed input");
    write(external, code);
    auto rejected = prepareImportedToolpath(external, [](const std::string&) { return libslicer::GCodePreviewResult{}; });
    require(!rejected.geometryAvailable && !rejected.error.isEmpty(), "SDK rejection ignored");
    auto badImportSchema = prepareImportedToolpath(external, [&](const std::string&) {
        auto loaded = native; auto preview = std::make_shared<libslicer::ToolpathPreview>(*native.preview);
        ++preview->schema_version; loaded.preview = preview; return loaded;
    });
    require(!badImportSchema.geometryAvailable && !badImportSchema.error.isEmpty(), "import accepted incompatible SDK schema");
    // A03/A12: a valid output remains exportable with no compatible preview.
    auto incompatible = *native.preview; ++incompatible.schema_version;
    auto noGeometry = prepareToolpathPreview(incompatible, captureToolpathSource(external));
    require(!noGeometry.geometryAvailable && !noGeometry.error.isEmpty() && noGeometry.data.segments.empty(), "schema guard bypassed");
    auto generated = dir.filePath("generated.gcode"); write(generated, code);
    auto generatedRecord = record(generated, true);
    generatedRecord->package.path = generated + ".missing.3mf";
    published = publishToolpathResult(generatedRecord, noGeometry, bridge->beginOutputTask());
    generatedRecord.reset();
    require(published.accepted && !bridge->geometryAvailable() && bridge->printOutputReady(), "no-preview slice discarded");
    require(!bridge->previewStatusMessage().isEmpty() && !bridge->printPackageExportAvailable(), "no-preview/package status");
    const auto exported = dir.filePath("export.gcode");
    require(bridge->exportCurrentPrintOutputAs("gcode", exported) && read(exported) == code, "no-preview export bytes");
    const auto current = bridge->currentOutput();
    auto invalidOutput = record(generated + ".missing", true);
    require(!publishToolpathResult(invalidOutput, prepared, bridge->beginOutputTask()).accepted && bridge->currentOutput() == current,
        "missing primary replaced valid output");
    // A04/A13: identical DB operation failures have different slice/import semantics.
    for (auto stage : {PreviewPublicationStage::Create, PreviewPublicationStage::Register,
                       PreviewPublicationStage::Attach, PreviewPublicationStage::Commit}) {
        const auto fault = [stage](auto at) { if (stage == at) throw std::runtime_error("Injected DB publication failure"); };
        auto before = bridge->currentOutput();
        auto beforePreview = bridge->currentToolpathPreview();
        const auto count = DocumentManager::instance()->getDBInstancesByType(AppDBTypes::TOOLPATH_PREVIEW_DB).size();
        auto imported = record(external, false, ToolpathPreviewSourceScope::ImportedGCode);
        auto failed = publishToolpathResult(imported, prepared, bridge->beginOutputTask(), fault);
        require(!failed.accepted && !failed.error.isEmpty() && bridge->currentOutput() == before &&
            bridge->currentToolpathPreview() == beforePreview && QFile::exists(external), "import rollback changed active result");
        require(DocumentManager::instance()->getDBInstancesByType(AppDBTypes::TOOLPATH_PREVIEW_DB).size() == count, "candidate DB leaked");
        const auto path = dir.filePath(QString("slice-fault-%1.gcode").arg(int(stage))); write(path, code);
        auto sliced = record(path, true);
        auto accepted = publishToolpathResult(sliced, prepared, bridge->beginOutputTask(), fault);
        sliced.reset();
        require(accepted.accepted && !bridge->geometryAvailable() && QFile::exists(path) &&
            bridge->exportCurrentPrintOutputAs("gcode", exported) && read(exported) == code, "slice rollback lost usable output");
    }
    // A05: superseded/queued work cannot replace the active result or publish progress.
    const auto old = bridge->currentOutput();
    const auto stalePath = dir.filePath("stale.gcode"); write(stalePath, code);
    auto stale = record(stalePath, true);
    auto firstEpoch = bridge->beginOutputTask();
    auto secondEpoch = bridge->beginOutputTask();
    bool oldProgress = false;
    QTimer::singleShot(0, &app, [&] { if (bridge->acceptsPublication(firstEpoch)) oldProgress = true; });
    require(!publishToolpathResult(stale, prepared, firstEpoch).accepted && bridge->currentOutput() == old, "stale task replaced result");
    stale.reset(); QCoreApplication::processEvents();
    require(!oldProgress && !QFile::exists(stalePath) && bridge->acceptsPublication(secondEpoch), "stale task ownership/progress");
    // A11: 64-bit SDK revisions, unavailable current revision, and no-geometry output.
    auto* settings = SliceSettingsBridge::instance();
    const std::uint64_t revision = (std::uint64_t(1) << 40) + 7;
    settings->markAsSlicedForRevision(revision, revision); require(!settings->hasPendingReslice(), "matching revision remained dirty");
    settings->markAsSlicedForRevision(revision, revision + 1); require(settings->hasPendingReslice(), "mismatched revision cleared dirty");
    settings->markCurrentAsSliced(); settings->markAsSlicedForRevision(revision, std::nullopt);
    require(settings->hasPendingReslice(), "unknown active revision cleared dirty");
    // A15: import an active generated file through an alias; retain one existing lease.
    auto sharedPath = dir.filePath("shared.gcode"); write(sharedPath, code);
    auto owner = record(sharedPath, true);
    require(publishToolpathResult(owner, noGeometry, bridge->beginOutputTask()).accepted, "install shared output");
    owner.reset();
#ifdef Q_OS_WIN
    // QFile::link creates a .lnk shortcut on Windows, not a filesystem symlink.
    const auto alias = dir.filePath("./SHARED.GCODE");
#else
    const auto alias = dir.filePath("alias.gcode"); require(QFile::link(sharedPath, alias), "create symlink");
#endif
    for (bool cancelled : {false, true}) {
        auto candidate = record(alias, false, ToolpathPreviewSourceScope::ImportedGCode);
        const auto epoch = bridge->beginOutputTask();
        if (cancelled) bridge->beginOutputTask();
        const auto declined = publishToolpathResult(candidate, prepared, epoch, [](auto stage) {
            if (stage == PreviewPublicationStage::Attach) throw std::runtime_error("Injected alias import failure");
        });
        candidate.reset();
        require(!declined.accepted && QFile::exists(sharedPath) && bridge->printOutputPath() == sharedPath,
            "failed/cancelled alias import lost original lease");
    }
    auto imported = record(alias, false, ToolpathPreviewSourceScope::ImportedGCode);
    auto lease = imported->gcode.lease;
    require(bool(lease), "import did not retain existing generated lease");
    QSignalSpy changedOutput(bridge, &SlicingPreviewBridge::printOutputPathChanged);
    require(publishToolpathResult(imported, prepared, bridge->beginOutputTask()).accepted, "same-file import publication");
    imported.reset(); lease.reset();
    require(QFile::exists(sharedPath) && changedOutput.count() > 0 && bridge->exportCurrentPrintOutputAs("gcode", exported)
        && read(exported) == code && read(bridge->printOutputPath()) == code, "replacement deleted or misrouted same-file output");
    auto sameOutputOnly = record(alias, true);
    require(publishToolpathResult(sameOutputOnly, noGeometry, bridge->beginOutputTask()).accepted &&
        !bridge->geometryAvailable() && QFile::exists(sharedPath), "same-file geometry downgrade deleted input");
    sameOutputOnly.reset();
    bridge->clearAllDBReferences(); require(!QFile::exists(sharedPath), "last shared lease leaked generated file");
    // A06: every cleanup entry handles records without DBs; preserve only a matching single model.
    for (int mode = 0; mode < 5; ++mode) {
        auto path = dir.filePath(QString("clear-%1.gcode").arg(mode)); write(path, code);
        auto result = record(path, true); result->sourceScope = ToolpathPreviewSourceScope::SingleModel;
        const auto sourceId = int(source.instance->getDBInstanceID().getValue());
        result->sourceModelId = source.instance->getDBInstanceID();
        result->displayModelId = sourceId;
        require(publishToolpathResult(result, noGeometry, bridge->beginOutputTask()).accepted, "install cleanup output"); result.reset();
        bridge->clearPreviewPreservingModel(sourceId); require(QFile::exists(path) && bridge->printOutputReady(), "preserved result lost output");
        if (mode == 0) bridge->clearPreview();
        if (mode == 1) bridge->removeToolpathPreview(sourceId);
        if (mode == 2) bridge->clearAllToolpathPreviews();
        if (mode == 3) bridge->clearAllDBReferences();
        if (mode == 4) bridge->clearPreviewPreservingModel(sourceId+1);
        require(!QFile::exists(path) && !bridge->printOutputReady() && bridge->previewStatusMessage().isEmpty(), "no-DB cleanup leaked result");
    }
    require(QFile::exists(external), "external input deleted");
    document->unregisterDBInstance(bed->getDBInstanceID());
    document->flushPendingChanges();
    transactions.clearHistory();
    std::cout << "Output publication, source fallback, ownership and revision checks passed\n";
}

void checkSourceInvalidation() {
    auto* document = DocumentManager::instance();
    auto* bridge = SlicingPreviewBridge::instance();
    auto& transactions = DocumentManager::instance()->transactionDocument();
    QTemporaryDir dir;
    auto library = libslicer::Library::open();
    const auto input = dir.filePath("two-layers.gcode");
    QByteArray layers("; total layer number: 2\nG21\nG90\nM83\n");
    for (int i = 0; i < 2; ++i) {
        const auto z = QByteArray::number(.2 * (i + 1), 'f', 1);
        layers += ";LAYER_CHANGE\n;Z:" + z + "\n;HEIGHT:0.2\n;WIDTH:0.4\n;TYPE:Outer wall\n"
            "G1 X10 Y10 Z" + z + " F3000\nG1 X20 Y10 E.5 F1200\nG1 X20 Y20 E.5\n"
            "G1 X10 Y20 E.5\nG1 X10 Y10 E.5\n";
    }
    write(input, layers);
    const auto prepared = prepareImportedToolpath(input,
        [&](const std::string& path) { return library->load_gcode_preview({path}); });
    require(prepared.geometryAvailable && prepared.data.layers.size() >= 2, "source test needs real multi-layer preview");
    const auto drain = [] { QTest::qWait(5); };
    for (int victim = 0; victim < 3; ++victim) {
        auto bed = trans::TransDB::create<PrintBedDB>();
        std::vector<TestModelGraphFixture> models;
        std::vector<DBInstanceID> ids;
        for (int i = 0; i < 4; ++i) {
            if (i == 1) {
                models.push_back(models.front());
                models.back().instance = trans::TransDB::create<ModelInstanceDB>();
                require(document->attachOwnedChild(models.front().object->getDBInstanceID(),
                    models.back().instance->getDBInstanceID(), ModelInstanceDB::kObjectRelation), "shared-object instance fixture");
            } else {
                models.push_back(createTestModelGraph());
            }
            models.back().instance->setParentPrintBedDBId(bed->getDBInstanceID());
            if (i < 3) ids.push_back(models.back().instance->getDBInstanceID());
        }
        const auto outputFor = [&](QString name, std::vector<DBInstanceID> sources) {
            const auto path = dir.filePath(name + ".gcode"); write(path, code);
            auto output = std::make_shared<SliceOutputRecord>();
            output->sourceScope = ToolpathPreviewSourceScope::Plate;
            output->printBedId = bed->getDBInstanceID();
            output->sourceModelIds = std::move(sources);
            output->setArtifacts(path, true, {}, false);
            return output;
        };
        auto output = outputFor(QString("plate-%1").arg(victim), ids);
        const auto path = output->gcode.path;
        auto accepted = publishToolpathResult(output, prepared, bridge->beginOutputTask());
        require(accepted.accepted && accepted.preview &&
            ToolpathPreviewRelations::sourceEdgesMatch(accepted.preview->getDBInstanceID(), ids), "plate source dependencies incomplete");
        const auto previewId = accepted.preview->getDBInstanceID();
        const auto materialId = accepted.preview->getMaterial()->getDBInstanceID();
        bridge->setLayerRange(1, 1);
        require(bridge->layerRangeStart() == 1 && bridge->layerRangeEnd() == 1, "layer range did not change before source deletion");
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("delete unrelated instance").value();
            require(document->unregisterDBInstance(models.back().instance->getDBInstanceID()), "delete unrelated instance");
            transaction.commit();
        }
        drain();
        require(bridge->currentOutput() == output && document->getDBInstance(previewId), "unrelated deletion invalidated plate");
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("rollback source deletion").value();
            require(document->unregisterDBInstance(ids[victim]), "delete rollback source");
            transaction.rollback();
            document->flushPendingChanges();
        }
        drain();
        require(bridge->currentOutput() == output && document->getDBInstance(previewId) && QFile::exists(path), "rollback destroyed valid output");
        // An unrelated pending B must survive retiring A. Pending A is checked
        // again at publication, independently from whether A had a preview DB.
        const auto pendingEpoch = bridge->beginOutputTask();
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("delete participating instance").value();
            require(document->unregisterDBInstance(ids[victim]), "delete participating instance");
            transaction.commit();
        }
        output.reset(); accepted.preview.reset();
        require(QTest::qWaitFor([&] { return !bridge->currentOutput(); }, 1000), "source cascade did not retire Bridge output");
        require(!document->getDBInstance(previewId) && !document->getDBInstance(materialId) &&
            !bridge->geometryAvailable() && !bridge->printOutputReady() && bridge->totalLayers() == 0 &&
            !QFile::exists(path), "source deletion retained DB, material, controls or temporary output");
        require(bridge->acceptsPublication(pendingEpoch), "retiring A cancelled unrelated pending B");
        require(transactions.undo(), "cannot undo model deletion after derived cleanup");
        drain();
        require(document->getDBInstance(ids[victim]) && !bridge->currentOutput(), "undo resurrected retired slice or failed to restore model");
        require(transactions.redo(), "derived cleanup destroyed redo history");
        drain();
        const auto remaining = ids[(victim + 1) % 3];
        auto b = outputFor(QString("pending-b-%1").arg(victim), {remaining});
        require(publishToolpathResult(b, prepared, pendingEpoch).accepted, "valid pending B did not publish");
        auto stale = outputFor(QString("stale-a-%1").arg(victim), ids);
        require(!publishToolpathResult(stale, prepared, bridge->beginOutputTask()).accepted && bridge->currentOutput() == b,
            "pending A published despite missing source");
        // Real sources but deliberately broken candidate bindings must reject,
        // rather than hide the failure by falling back to output-only success.
        auto broken = outputFor(QString("broken-%1").arg(victim), {remaining});
        const auto rejected = publishToolpathResult(broken, prepared, bridge->beginOutputTask(), [&](auto stage) {
            if (stage != PreviewPublicationStage::Commit) return;
            for (const auto& db : document->getDBInstancesByType(AppDBTypes::TOOLPATH_PREVIEW_DB)) {
                const auto preview = std::dynamic_pointer_cast<ToolpathPreviewDB>(db);
                if (preview && preview != bridge->currentToolpathPreview()) {
                    ImmediateNotifyGuard immediate;
                    preview->setSourceModelDBIds({});
                }
            }
        });
        drain();
        require(!rejected.accepted && bridge->currentOutput() == b, "binding error downgraded or late notification cleared B");
        bridge->clearPreview(); b.reset(); broken.reset(); stale.reset();
        auto fileOnly = outputFor(QString("file-only-%1").arg(victim), {remaining});
        require(publishToolpathResult(fileOnly, {}, bridge->beginOutputTask()).accepted && !bridge->geometryAvailable(), "file-only publication");
        const auto fileOnlyPath = fileOnly->gcode.path;
        fileOnly.reset();
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("delete file-only source").value();
            require(document->unregisterDBInstance(remaining), "delete file-only source");
            transaction.commit();
        }
        require(QTest::qWaitFor([&] { return !bridge->currentOutput(); }, 1000) && !QFile::exists(fileOnlyPath),
            "file-only output survived source deletion");
        require(document->unregisterDBInstance(bed->getDBInstanceID()), "cleanup source test bed");
        drain(); transactions.clearHistory();
    }
    for (const auto scope : {ToolpathPreviewSourceScope::ImportedGCode, ToolpathPreviewSourceScope::Calibration}) {
        auto bed = trans::TransDB::create<PrintBedDB>();
        auto graph = createTestModelGraph(); graph.instance->setParentPrintBedDBId(bed->getDBInstanceID());
        auto output = std::make_shared<SliceOutputRecord>();
        output->sourceScope = scope; output->printBedId = bed->getDBInstanceID();
        output->setArtifacts(input, false, {}, false);
        auto result = publishToolpathResult(output, prepared, bridge->beginOutputTask());
        require(result.accepted && result.preview &&
            ToolpathPreviewRelations::sourceEdgesMatch(result.preview->getDBInstanceID(), {}), "non-model output gained model dependencies");
        {
            auto transaction = DocumentManager::instance()->transactionDocument().beginTransaction("delete model unrelated to imported/calibration output").value();
            require(document->unregisterDBInstance(graph.instance->getDBInstanceID()), "delete isolated source fixture");
            transaction.commit();
        }
        drain();
        require(bridge->currentOutput() == output && document->getDBInstance(result.preview->getDBInstanceID()),
            "ordinary source deletion invalidated imported/calibration output");
        bridge->clearPreview();
        document->unregisterDBInstance(bed->getDBInstanceID());
        drain(); transactions.clearHistory();
    }
    require(QFile::exists(input), "source invalidation deleted caller-owned G-code");
    std::cout << "Multi-source dependency deletion, rollback, history, publication guards and output-only checks passed\n";
}

void checkOutputShutdown(QGuiApplication& app, bool helperExit) {
    QTemporaryDir dir;
    auto bed = trans::TransDB::create<PrintBedDB>();
    auto* bridge = SlicingPreviewBridge::instance();
    const auto external = dir.filePath("external.gcode"); write(external, code);
    const auto shutdownPath = dir.filePath("shutdown.gcode"); write(shutdownPath, code);
    auto shutdown = std::make_shared<SliceOutputRecord>();
    shutdown->setArtifacts(shutdownPath, true, {}, false);
    shutdown->sourceScope = ToolpathPreviewSourceScope::Plate;
    shutdown->printBedId = bed->getDBInstanceID();
    const auto source = createTestModelGraph();
    source.instance->setParentPrintBedDBId(bed->getDBInstanceID());
    shutdown->sourceModelIds = {source.instance->getDBInstanceID()};
    require(publishToolpathResult(shutdown, {}, bridge->beginOutputTask()).accepted, "install shutdown output");
    shutdown.reset();
    const auto closingEpoch = bridge->beginOutputTask();
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app,
        [] { ApplicationHelper::getInstance()->prepareForExit(); }, Qt::DirectConnection);
    QTimer::singleShot(0, &app, [&] {
        if (helperExit) ApplicationHelper::getInstance()->exit(0);
        else app.quit();
    });
    app.exec();
    ApplicationHelper::getInstance()->prepareForExit();
    require(!QFile::exists(shutdownPath) && !bridge->acceptsPublication(closingEpoch) && bridge->beginOutputTask() == 0,
        "normal shutdown retained output or accepts callbacks");
    require(QFile::exists(external), "shutdown deleted external input");
    std::cout << "Output shutdown checks passed\n";
}
}

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    NotificationManager::initialize(app);
    try {
        QTemporaryDir settingsDirectory;
        require(settingsDirectory.isValid(), "temporary settings directory");
        QCoreApplication::setOrganizationName("GeoPlatformLifecycleTests");
        QCoreApplication::setApplicationName("ToolpathLifecycle");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDirectory.path());
        DBRelations::registerModule();
        const auto arguments = app.arguments();
        const auto mode = arguments.value(1);
        require(arguments.size() <= 2, "Unexpected lifecycle test arguments");
        if (mode.isEmpty()) {
            checkToolpathResults(app);
            checkSourceInvalidation();
            checkToolpathHandlerCompletion();
            checkOutputShutdown(app, false);
        } else if (mode == "--output-helper-exit") {
            checkOutputShutdown(app, true);
        } else if (mode == "--slice-qt-exit" || mode == "--slice-helper-exit" ||
                   mode == "--import-qt-exit" || mode == "--import-helper-exit") {
            checkToolpathHandlerShutdown(app, mode.startsWith("--import-"), mode.endsWith("helper-exit"));
        } else {
            throw std::runtime_error("Unknown lifecycle test mode");
        }
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
