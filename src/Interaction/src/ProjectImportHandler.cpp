#include "ProjectImportHandler.hpp"
#include "ModelFileController.hpp"
#include <FiberMaskDB.hpp>
#include "InteractionRegistration.hpp"
#include "AIDescriptorHelper.hpp"
#include "ModelCreationUtil.hpp"
#include "EnvironmentSwitchHandler.hpp"
#include <DocumentManager.hpp>
#include <UndoRedoManager.hpp>
#include <TransactionManager.hpp>
#include <ModelGraphUtil.hpp>
#include <MeshConvexHull.hpp>
#include <Eigen/Geometry>
#include <limits>
#include <ModelGeometryDB.hpp>
#include <ModelObjectDB.hpp>
#include <ModelPartDB.hpp>
#include <ModelInstanceDB.hpp>
#include <ManualSupportDB.hpp>
#include <ManualSupportRelations.hpp>
#include <ModelSurfaceColorDB.hpp>
#include <ModelSurfaceColorCodec.hpp>
#include <PrintBedDB.hpp>
#include <PrintBedTemplateDB.hpp>
#include <PrintBedPlacementUtil.hpp>
#include <ToolpathPreviewRelations.hpp>
#include <MaterialDB.hpp>
#include <SlicingConfigDB.hpp>
#include <SliceSettingsBridge.hpp>
#include <SelectionBridge.hpp>
#include <SlicingPreviewBridge.hpp>
#include <CameraNavigationController.hpp>
#include <ActionManager.hpp>
#include <NotificationManager.h>
#include <TaskStateNotifier.hpp>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QUuid>
#include <QUrl>
#include <QScopeGuard>
#include <QXmlStreamReader>
#include <QtConcurrent/QtConcurrentRun>
#include <miniz.h>
#include <vtkPoints.h>
#include <vtkCellArray.h>
#include <vtkPolyData.h>
#include <algorithm>
#include <cstdlib>
#include <map>
#include <cmath>
#include <stdexcept>
#include <condition_variable>
#include <chrono>
#include <mutex>

REGISTER_INTERACTION_ACTION(ProjectImportHandler, "project.import", "project.open")
REGISTER_INTERACTION_ACTION(ProjectControlHandler, "plate.activate", "plate.add", "plate.delete", "model.autoOrient", "plate.toggle_lock", "plate.rename", "plate.move_to_front", "project.cancel")
REGISTER_INTERACTION_ACTION(ProjectControlHandler, "printer.switch")

namespace {
struct ProjectRuntime {
    bool busy{false};
    QString activeRequest;
    QPointer<ProjectImportHandler> importer;
};
ProjectRuntime& runtime() { static ProjectRuntime value; return value; }
QString text(const std::string& value) { return QString::fromStdString(value); }
QString fileHash(const QString& path) {
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly)) throw std::runtime_error("Cannot read the source file");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&input)) throw std::runtime_error("Cannot hash the source file");
    return QString::fromLatin1(hash.result().toHex());
}

bool sdkDefaultPlateName(const libslicer::ProjectPlate& plate) {
    return plate.native_plate_index >= 0 &&
        plate.name == "Plate " + std::to_string(std::int64_t(plate.native_plate_index) + 1);
}

bool needsNativePlateName(const libslicer::ProjectPlate& plate) {
    return sdkDefaultPlateName(plate) || plate.name.find_first_of("&<>") != std::string::npos;
}

// Expat already decoded the attribute when Orca applied this additional pass.
std::string orcaPlateName(const std::string& xmlName) {
    std::string name;
    name.reserve(xmlName.size());
    for (std::size_t offset = 0; offset < xmlName.size();) {
        if (xmlName.compare(offset, 4, "&lt;") == 0) {
            name += '<';
            offset += 4;
        } else if (xmlName.compare(offset, 4, "&gt;") == 0) {
            name += '>';
            offset += 4;
        } else if (xmlName.compare(offset, 5, "&amp;") == 0) {
            name += '&';
            offset += 5;
        } else {
            name += xmlName[offset++];
        }
    }
    return name;
}

// Traverse the central directory and resolve member names as the native importer
// does. An empty map proves absence, while nullopt leaves the SDK value intact.
std::optional<std::map<int, std::string>> nativePlateNames(const QString& path,
                                                          const std::atomic_bool& cancelled) {
    struct Reader { QFile file; mz_uint64 size = 0; } reader{QFile(path)};
    if (!reader.file.open(QIODevice::ReadOnly) || reader.file.size() <= 0) return {};
    reader.size = mz_uint64(reader.file.size());
    mz_zip_archive archive{};
    archive.m_pIO_opaque = &reader;
    archive.m_pRead = [](void* opaque, mz_uint64 offset, void* buffer, size_t count) -> size_t {
        auto& input = *static_cast<Reader*>(opaque);
        if (offset > input.size || count > input.size - offset ||
            (input.file.pos() != qint64(offset) && !input.file.seek(qint64(offset)))) return 0;
        const auto read = input.file.read(static_cast<char*>(buffer), qint64(count));
        return read > 0 ? size_t(read) : 0;
    };
    if (!mz_zip_reader_init(&archive, reader.size, 0)) return {};
    const auto close = qScopeGuard([&] { mz_zip_reader_end(&archive); });
    std::map<int, std::string> rows;
    for (mz_uint index = 0; index < mz_zip_reader_get_num_files(&archive); ++index) {
        if (cancelled.load()) return {};
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&archive, index, &stat)) return {};
        QByteArray name(stat.m_filename);
        if (name.replace('\\', '/').toLower() != "metadata/model_settings.config") continue;

        const auto memberSize = stat.m_uncomp_size;
        const int selected = mz_zip_reader_locate_file(&archive, stat.m_filename, nullptr, 0);
        if (selected < 0 || !mz_zip_reader_file_stat(&archive, mz_uint(selected), &stat) ||
            stat.m_uncomp_size != memberSize) return {};
        // The native importer passes the member length to Expat as an int.
        if (stat.m_uncomp_size == 0 || stat.m_uncomp_size > mz_uint64(std::numeric_limits<int>::max()))
            return {};
        auto* iterator = mz_zip_reader_extract_iter_new(&archive, mz_uint(selected), 0);
        if (!iterator) return {};
        struct MemberStream final : QIODevice {
            mz_zip_reader_extract_iter_state* iterator;
            const std::atomic_bool& cancelled;
            mz_uint64 size;
            mz_uint64 supplied = 0;
            bool failed = false;

            MemberStream(mz_zip_reader_extract_iter_state* it, const std::atomic_bool& cancel, mz_uint64 length)
                : iterator(it), cancelled(cancel), size(length) { open(ReadOnly | Unbuffered); }
            bool isSequential() const override { return true; }
            bool atEnd() const override { return failed || supplied == size; }
            qint64 readData(char* data, qint64 maximum) override {
                if (cancelled.load()) { failed = true; return -1; }
                const auto bound = std::min<mz_uint64>(size - supplied, 32 * 1024);
                if (!bound || maximum <= 0) return 0;
                const auto count = mz_zip_reader_extract_iter_read(iterator, data,
                    size_t(std::min(bound, mz_uint64(maximum))));
                if (!count || count > bound) { failed = true; return -1; }
                supplied += count;
                return qint64(count);
            }
            qint64 writeData(const char*, qint64) override { return -1; }
        } member(iterator, cancelled, stat.m_uncomp_size);
        auto release = qScopeGuard([&] { mz_zip_reader_extract_iter_free(iterator); });

        QXmlStreamReader xml(&member);
        xml.setNamespaceProcessing(false);
        bool inPlate = false;
        long row = 0;
        std::string rowName;
        while (!xml.atEnd()) {
            if (cancelled.load()) return {};
            const auto token = xml.readNext();
            if (token == QXmlStreamReader::StartElement && xml.qualifiedName() == u"plate") {
                if (inPlate) return {};
                inPlate = true;
                row = 0;
                rowName.clear();
            } else if (token == QXmlStreamReader::EndElement && xml.qualifiedName() == u"plate") {
                if (!inPlate || row <= 0 || row > std::numeric_limits<int>::max()) return {};
                rows.try_emplace(int(row - 1), std::move(rowName));
                inPlate = false;
            } else if (token == QXmlStreamReader::StartElement && inPlate &&
                       xml.qualifiedName() == u"metadata") {
                const auto attrs = xml.attributes();
                const auto key = attrs.value(u"key");
                if (key == u"plater_id") {
                    const auto value = attrs.value(u"value").toLatin1();
                    row = std::strtol(value.constData(), nullptr, 10);
                } else if (key == u"plater_name") {
                    rowName = attrs.value(u"value").toString().toStdString();
                }
            }
        }
        if (member.failed || member.supplied != member.size || !xml.isEndDocument() || xml.hasError() || inPlate)
            return {};
        char extra = 0;
        if (mz_zip_reader_extract_iter_read(iterator, &extra, 1) != 0) return {};
        release.dismiss();
        if (!mz_zip_reader_extract_iter_free(iterator)) return {};
    }
    return rows;
}

std::map<int, std::string> restoreProjectPlateNames(const libslicer::ProjectReadResult& result,
                                                   const QString& path, const std::atomic_bool& cancelled) {
    std::map<int, std::string> restored;
    if (!result || !result.scene || !result.load_config || cancelled.load() ||
        !std::any_of(result.scene->plates.begin(), result.scene->plates.end(), needsNativePlateName))
        return restored;

    const auto native = nativePlateNames(path, cancelled);
    if (!native) {
        if (!cancelled.load()) LOG_WARN("Could not verify native 3MF print plate names; using SDK values");
        return restored;
    }
    for (const auto& plate : result.scene->plates) {
        if (!needsNativePlateName(plate)) continue;
        const auto row = native->find(plate.native_plate_index);
        if (row != native->end() && !row->second.empty()) {
            if (orcaPlateName(row->second) == plate.name) {
                restored.emplace(plate.native_plate_index, row->second);
                continue;
            }
        } else if (sdkDefaultPlateName(plate)) {
            restored.emplace(plate.native_plate_index, std::string{});
            continue;
        }
        LOG_WARN("Native 3MF name disagrees with SDK for plate {}; using SDK value", plate.native_plate_index);
    }
    return restored;
}

// SDK diagnostics remain structured English data. Localize only the UI projection.
QString diagnosticText(const QString& code, const QString& context, const QString& detail = {}) {
    struct Message { const char* code; const char* source; };
    static const Message messages[] = {
        {"project.input", QT_TR_NOOP("The 3MF file cannot be read.")},
        {"project.archive", QT_TR_NOOP("The 3MF archive cannot be opened.")},
        {"project.gcode_job", QT_TR_NOOP("This file is a sliced print job. Open it in G-code preview instead.")},
        {"project.empty", QT_TR_NOOP("This 3MF contains no editable models.")},
        {"project.invalid_relationship", QT_TR_NOOP("The 3MF contains a missing or invalid model reference: %1")},
        {"project.unsupported_extension", QT_TR_NOOP("This 3MF feature cannot be fully restored: %1")},
        {"project.configuration_missing", QT_TR_NOOP("The current configuration is unavailable.")},
        {"project.obsolete_setting", QT_TR_NOOP("Retired project setting: %1")},
        {"project.unknown_setting_ignored", QT_TR_NOOP("Omitted unsupported project setting: %1")},
        {"project.settings_migrated", QT_TR_NOOP("Project settings were converted using Orca compatibility rules.")},
        {"project.geometry_fallback", QT_TR_NOOP("This 3MF can only be imported as model geometry; its project settings were not applied.")},
        {"project.newer_version", QT_TR_NOOP("This 3MF was created with a newer version. Some features may not be fully compatible. Version: %1")},
        {"project.bambu_version", QT_TR_NOOP("This 3MF was created by Bambu Studio. Some settings or features may differ from OrcaSlicer. Version: %1")},
        {"project.preset_substitutions", QT_TR_NOOP("Embedded presets were converted using Orca compatibility rules.")},
        {"project.preset_gcode_warning", QT_TR_NOOP("This 3MF contains modified G-code or customized printer/filament presets. Review them before printing.")},
        {"project.zero_volume_removed", QT_TR_NOOP("Objects with zero volume were removed: %1")},
        {"project.oversized_mesh_scaled", QT_TR_NOOP("An oversized model was scaled down to avoid coordinate overflow: %1")},
        {"project.preview_unavailable", QT_TR_NOOP("The print plate G-code has no drawable preview. Plate: %1")},
        {"project.material_reference", QT_TR_NOOP("The model references an invalid or unavailable filament slot: %1")},
        {"project.empty_volume", QT_TR_NOOP("An empty model volume was skipped: %1")},
        {"project.material_mapping", QT_TR_NOOP("The model material assignments could not be restored.")},
        {"project.unsupported_technology", QT_TR_NOOP("Only FFF printer settings can be opened as a project.")},
        {"project.decision_required", QT_TR_NOOP("Confirm the import options to continue.")},
        {"project.legacy_infill_rotation_fixed", QT_TR_NOOP("The incompatible legacy infill rotation setting was cleared.")},
        {"project.legacy_prime_tower_migrated", QT_TR_NOOP("The legacy prime tower settings were converted.")},
        {"project.machine_setting_inherited", QT_TR_NOOP("Restored a missing printer setting: %1")},
        {"project.legacy_plate_layout_migrated", QT_TR_NOOP("The legacy print plate layout was converted.")},
        {"project.geometry_settings_cleared", QT_TR_NOOP("Imported model geometry and material assignments; source process settings were not applied.")},
        {"project.invalid_configuration", QT_TR_NOOP("The project contains an invalid setting: %1")},
        {"project.read_failed", QT_TR_NOOP("The 3MF could not be read. Check that the file is complete and supported.")},
        {"project.prepare_failed", QT_TR_NOOP("The 3MF could not be prepared. The current project was kept.")},
        {"project.cancelled", QT_TR_NOOP("Project import cancelled.")},
        {"project.invalid_intent", QT_TR_NOOP("Choose a valid import mode.")},
        {"project.commit_failed", QT_TR_NOOP("The 3MF could not be added. The current project was kept.")},
        {"project.recovery_failed", QT_TR_NOOP("The import failed and the previous configuration could not be restored. Reopen the project before continuing.")},
        {"project.publication_warning", QT_TR_NOOP("The project was loaded, but some views could not be refreshed.")}
    };
    for (const auto& message : messages) {
        if (code == QLatin1String(message.code)) {
            auto result = QCoreApplication::translate("ProjectImportHandler", message.source);
            if (result.contains("%1")) return result.arg(context);
            if (code == QLatin1String("project.preset_gcode_warning") && !context.isEmpty())
                result += "\n" + context;
            return result;
        }
    }
    auto result = detail.isEmpty()
        ? QCoreApplication::translate("ProjectImportHandler", "3MF diagnostic: %1").arg(code)
        : detail;
    if (!context.isEmpty()) result += "\n" + context;
    return result;
}
QJsonArray diagnostics(const std::vector<libslicer::ProjectDiagnostic>& source) {
    QJsonArray result;
    for (const auto& item : source) result.append(QJsonObject{{"code", text(item.code)},
        {"severity", text(item.severity)}, {"context", text(item.context)}, {"message", text(item.message)}});
    return result;
}
template<class T> std::vector<std::shared_ptr<T>> objects(TypeID type) {
    std::vector<std::shared_ptr<T>> result;
    for (const auto& db : DocumentManager::instance()->getDBInstancesByType(type))
        if (auto value = std::dynamic_pointer_cast<T>(db)) result.push_back(value);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a->getDBInstanceID().getValue() < b->getDBInstanceID().getValue();
    });
    return result;
}
std::shared_ptr<GPlatform::SlicingConfigDB> documentConfig() {
    const auto configs = objects<GPlatform::SlicingConfigDB>(TypeID::SLICING_CONFIG_DB);
    if (configs.empty()) throw std::runtime_error("No project slicing configuration is available");
    return configs.front();
}

DBInstanceID requiredPrintBedId(const QVariant& requestedId) {
    const auto id = requestedId.toString();
    bool valid = false;
    const auto value = id.toLongLong(&valid);
    if (requestedId.metaType().id() != QMetaType::QString || !valid || value <= 0 ||
        !std::all_of(id.cbegin(), id.cend(), [](QChar digit) { return digit >= u'0' && digit <= u'9'; }))
        throw std::runtime_error("A valid printBedId string is required");
    return DBInstanceID(value);
}

void ensurePrintBedEditAvailable(const char* busyMessage) {
    auto* preview = SlicingPreviewBridge::instance();
    if (TaskStateNotifier::instance()->isBusy() || preview->isLoading() ||
        TransactionManager::instance().isInTransaction())
        throw std::runtime_error(busyMessage);
}

QVariantMap togglePrintBedLock(const QVariant& requestedId) {
    const auto id = requiredPrintBedId(requestedId);
    ensurePrintBedEditAvailable("Wait for the current operation before toggling a print plate lock");
    auto* document = DocumentManager::instance();
    const auto bed = document->getDB<PrintBedDB>(id);
    if (!bed) throw std::runtime_error("The requested print plate does not exist");

    const bool locked = !bed->getLocked();
    auto& history = TransactionManager::instance();
    const auto previousCommitId = history.getUndoTransactionSummary().id;
    TransactionGuard transaction("Toggle Print Plate Lock");
    try {
        if (!history.isInTransaction())
            throw std::runtime_error("Unable to begin the print plate lock transaction");
        bed->setLocked(locked);
        transaction.commit();
    } catch (...) {
        if (history.getUndoTransactionSummary().id == previousCommitId) {
            transaction.rollback();
            document->flushPendingChanges();
            throw;
        }
        // An observer failed after history was installed. Close the moved-from
        // transaction before delivering pending changes and refreshing the menu.
        transaction.commit();
        document->flushPendingChanges();
        if (history.onUndoStackChanged) history.onUndoStackChanged();
        LOG_WARN("Print plate {} lock changed, but a transaction observer failed", id.getValue());
    }
    return {{"printBedId", id.toQString()}, {"locked", locked}};
}

QVariantMap renamePrintBed(const QVariant& requestedId, const QVariant& requestedName) {
    const auto id = requiredPrintBedId(requestedId);
    const auto busy = ProjectControlHandler::tr("Wait for the current operation before renaming a print plate.").toUtf8();
    ensurePrintBedEditAvailable(busy.constData());
    auto* document = DocumentManager::instance();
    const auto bed = document->getDB<PrintBedDB>(id);
    if (!bed) throw std::runtime_error("The requested print plate does not exist");

    if (requestedName.metaType().id() != QMetaType::QString)
        throw std::runtime_error(ProjectControlHandler::tr("Enter a print plate name.").toStdString());
    const auto original = requestedName.toString();
    const auto trimmed = original.trimmed();
    if (trimmed.isEmpty())
        throw std::runtime_error(ProjectControlHandler::tr("Enter a print plate name.").toStdString());
    const auto stored = QString::fromStdString(bed->getPlateName());
    QVariantMap result{{"printBedId", id.toQString()}, {"changed", false}};
    if (original == stored) return result;
    if (!trimmed.isValidUtf16() || std::any_of(trimmed.cbegin(), trimmed.cend(), [](QChar ch) {
            return ch.category() == QChar::Other_Control || ch == u'\ufffe' || ch == u'\uffff';
        })) {
        throw std::runtime_error(ProjectControlHandler::tr("The print plate name contains an invalid character.").toStdString());
    }
    if (trimmed == stored) return result;

    auto& history = TransactionManager::instance();
    const auto previousCommitId = history.getUndoTransactionSummary().id;
    TransactionGuard transaction("Rename Print Plate");
    try {
        if (!history.isInTransaction())
            throw std::runtime_error("Unable to begin the print plate rename transaction");
        bed->setPlateName(trimmed.toStdString());
        transaction.commit();
    } catch (...) {
        if (history.getUndoTransactionSummary().id == previousCommitId) {
            transaction.rollback();
            document->flushPendingChanges();
            throw;
        }
        // Finish the moved-from transaction after a commit observer threw.
        transaction.commit();
        document->flushPendingChanges();
        if (history.onUndoStackChanged) history.onUndoStackChanged();
        LOG_WARN("Print plate {} name changed, but a transaction observer failed", id.getValue());
    }
    result.insert("changed", true);
    return result;
}

QVariantMap addPrintBed(const QVariant& requestedId) {
    requiredPrintBedId(requestedId);
    ensurePrintBedEditAvailable("Wait for the current operation before adding a print plate");

    auto* preview = SlicingPreviewBridge::instance();
    const auto source = ModelCreationUtil::resolvePrintBed(requestedId);
    const auto definition = source ? source->getTemplateDB() : nullptr;
    if (!definition) throw std::runtime_error("The requested print plate or its template is unavailable");
    const auto config = documentConfig();
    const auto beds = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
    if (beds.size() >= 36) throw std::runtime_error("A project can contain up to 36 print plates");

    auto position = PrintBedPlacementUtil::sceneOffset(*source);
    float right = position.x + source->getOrigin().x + source->getWidth();
    for (const auto& bed : beds) {
        const float edge = PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).x + bed->getWidth();
        right = std::max(right, edge);
    }
    position.x = right + definition->getWidth() * 0.2f - source->getOrigin().x;
    const bool activate = !preview->currentOutput();

    auto* document = DocumentManager::instance();
    // Keep factory-created objects alive through rollback and the document queue flush.
    std::vector<std::shared_ptr<AutoRegisterDB>> retained;
    const auto retention = document->addChangeListener([&](const auto& change) {
        if (change.changeType == ChangeType::OBJECT_CREATED)
            if (auto db = document->getDBInstance(change.id)) retained.push_back(std::move(db));
    });
    const auto stopRetention = qScopeGuard([&] { document->removeChangeListener(retention); });
    std::shared_ptr<PrintBedDB> newBed;
    auto& history = TransactionManager::instance();
    const auto previousCommitId = history.getUndoTransactionSummary().id;
    TransactionGuard transaction("Add Print Plate");
    try {
        if (!history.isInTransaction())
            throw std::runtime_error("Unable to begin the print plate transaction");
        newBed = trans::TransDB::create<PrintBedDB>();
        if (!newBed || document->getDB<PrintBedDB>(newBed->getDBInstanceID()) != newBed)
            throw std::runtime_error("Cannot create the new print plate");
        newBed->setTemplateDBId(definition->getDBInstanceID());
        newBed->setPosition(position);
        if (activate) config->setActivePrintBedDBId(newBed->getDBInstanceID());
        transaction.commit();
    } catch (...) {
        if (history.getUndoTransactionSummary().id == previousCommitId) {
            transaction.rollback();
            document->rebuildRelationsFromReferenceFields();
            document->flushPendingChanges();
            throw;
        }
        // A commit observer can throw after the new entry has been installed.
        transaction.commit(); // Close the moved-from current transaction.
        LOG_WARN("Print plate added, but a transaction observer failed");
    }

    try {
        document->flushPendingChanges();
        if (activate) SelectionBridge::instance()->clearSelection();
        if (auto camera = CameraNavigationController::currentCamera())
            CameraNavigationController::fitScene(camera);
    } catch (...) {
        LOG_WARN("Print plate added, but its view could not be refreshed");
    }
    return {{"printBedId", newBed->getDBInstanceID().toQString()}, {"activated", activate}};
}

void rejectPrintBedDeletion(ActionContext& context, const std::exception& error) {
    const auto message = QString::fromUtf8(error.what());
    context.setError(ActionErrorCode::ContractValidation, message);
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
        NotificationManager::instance()->showWarning(ProjectControlHandler::tr("Print Plates"), message);
}

bool usablePrintBed(const std::shared_ptr<PrintBedDB>& bed) {
    return bed && bed->getTemplateDB() &&
        std::isfinite(bed->getWidth()) && bed->getWidth() > 0.0f &&
        std::isfinite(bed->getHeight()) && bed->getHeight() > 0.0f;
}

constexpr double plateLayoutTolerance = 0.002; // mm at the supported scene scale

struct PrintBedRow {
    std::vector<double> leftEdges;
    std::vector<double> gaps;
};

PrintBedRow readPrintBedRow(const std::vector<std::shared_ptr<PrintBedDB>>& beds) {
    PrintBedRow row;
    for (const auto& bed : beds) {
        if (!usablePrintBed(bed))
            throw std::runtime_error("Invalid print plate layout");
        const auto origin = bed->getOrigin();
        const double left = PrintBedPlacementUtil::leftEdge(*bed);
        if (!std::isfinite(left) || !std::isfinite(origin.y) || !std::isfinite(origin.z))
            throw std::runtime_error("Invalid print plate origin");
        if (!row.leftEdges.empty()) {
            const double gap = left - row.leftEdges.back() - beds[row.leftEdges.size() - 1]->getWidth();
            if (gap < 0) throw std::runtime_error("Print plates overlap");
            row.gaps.push_back(gap);
        }
        row.leftEdges.push_back(left);
    }
    return row;
}

struct PrintBedMove {
    struct Write {
        std::shared_ptr<ActorDB> actor;
        Transform transform;
    };
    std::vector<Write> writes;
    std::vector<DBInstanceID> changedBeds;
};

Transform printBedTransformAtLeft(const PrintBedDB& bed, double left) {
    auto next = bed.getTransform();
    next.getMatrix()(0, 3) = float(left - bed.getOrigin().x);
    return next;
}

void appendPrintBedXMove(const std::shared_ptr<PrintBedDB>& bed, const Transform& next,
    const std::vector<std::shared_ptr<ModelInstanceDB>>& models, PrintBedMove& move,
    bool verifyFloatLocalX = false) {
    if (next == bed->getTransform()) return;
    const auto oldOffsetX = PrintBedPlacementUtil::sceneOffset(*bed).x;
    const auto offsetX = next.getMatrix()(0, 3);
    const auto bedId = bed->getDBInstanceID();
    move.changedBeds.push_back(bedId);
    move.writes.push_back({bed, next});

    const auto translate = [&](const std::shared_ptr<ActorDB>& actor) {
        const auto before = actor->getTransform();
        auto after = before;
        auto& matrix = after.getMatrix();
        const auto beforeX = before.getMatrix()(0, 3);
        const double localX = double(beforeX) - oldOffsetX;
        matrix(0, 3) = float(localX + offsetX);
        if (!matrix.allFinite() || std::abs(double(matrix(0, 3)) - offsetX - localX) > plateLayoutTolerance)
            throw std::runtime_error("An actor cannot retain its plate-local transform");
        const bool changed = after != before;
        if (verifyFloatLocalX) {
            // The setter skips equivalent matrices. Slicing reads float plate-local coordinates.
            const float actualX = changed ? matrix(0, 3) : beforeX;
            const float actualLocalX = actualX - offsetX;
            const float beforeLocalX = beforeX - oldOffsetX;
            if (!std::isfinite(actualLocalX) || !std::isfinite(beforeLocalX) ||
                std::abs(double(actualLocalX) - beforeLocalX) > plateLayoutTolerance)
                throw std::runtime_error("An actor cannot retain its plate-local transform");
        }
        if (changed) move.writes.push_back({actor, after});
    };
    for (const auto& model : models) {
        if (model->getParentPrintBedDBId() != bedId) continue;
        translate(model);
        if (const auto support = ManualSupportRelations::findForModel(model->getDBInstanceID()))
            translate(support);
    }
}

QVariantMap movePrintBedToFront(const QVariant& requestedId) {
    const auto id = requiredPrintBedId(requestedId);
    ensurePrintBedEditAvailable("Wait for the current operation before moving a print plate");
    auto* document = DocumentManager::instance();
    const auto beds = PrintBedPlacementUtil::physicalOrder(*document);
    const auto target = std::find_if(beds.begin(), beds.end(), [&](const auto& bed) {
        return bed->getDBInstanceID() == id;
    });
    if (target == beds.end() || !usablePrintBed(*target))
        throw std::runtime_error("The requested print plate or its template is unavailable");
    if (!std::isfinite(PrintBedPlacementUtil::leftEdge(**target)))
        throw std::runtime_error("Invalid print plate origin");
    QVariantMap result{{"printBedId", id.toQString()}, {"moved", false}};
    if (target == beds.begin()) return result;

    const auto [leftEdges, gaps] = readPrintBedRow(beds);
    PrintBedMove move;
    const auto models = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    const auto prefixLast = static_cast<std::size_t>(target - beds.begin());
    double left = leftEdges.front();
    double previousRight = left;
    for (std::size_t position = 0; position <= prefixLast; ++position) {
        const auto& bed = beds[position == 0 ? prefixLast : position - 1];
        const auto next = printBedTransformAtLeft(*bed, left);
        const double offsetX = next.getMatrix()(0, 3);
        const double actualLeft = offsetX + bed->getOrigin().x;
        if (!std::isfinite(actualLeft) || std::abs(actualLeft - left) > plateLayoutTolerance ||
            (position > 0 && (actualLeft < previousRight ||
                std::abs(actualLeft - previousRight - gaps[position - 1]) > plateLayoutTolerance))) {
            throw std::runtime_error("The print plate layout exceeds transform precision");
        }
        previousRight = actualLeft + bed->getWidth();
        if (position < gaps.size()) left += bed->getWidth() + gaps[position];
        appendPrintBedXMove(bed, next, models, move);
    }
    if (prefixLast + 1 < beds.size() &&
        (leftEdges[prefixLast + 1] < previousRight ||
         std::abs(leftEdges[prefixLast + 1] - previousRight - gaps[prefixLast]) > plateLayoutTolerance)) {
        throw std::runtime_error("The print plate layout exceeds transform precision");
    }
    if (move.writes.empty()) throw std::runtime_error("The print plates cannot be reordered");

    auto& history = TransactionManager::instance();
    const auto previousCommitId = history.getUndoTransactionSummary().id;
    TransactionGuard transaction("Move Print Plate to Front");
    bool observerFailed = false;
    try {
        if (!history.isInTransaction())
            throw std::runtime_error("Unable to begin the print plate move transaction");
        for (const auto& write : move.writes) write.actor->setTransform(write.transform);
        transaction.commit();
    } catch (...) {
        if (history.getUndoTransactionSummary().id == previousCommitId) {
            transaction.rollback();
            document->flushPendingChanges();
            throw;
        }
        transaction.commit();
        observerFailed = true;
        LOG_WARN("Print plate moved, but a transaction observer failed");
    }

    auto* preview = SlicingPreviewBridge::instance();
    preview->queuePrintBedRecheck(move.changedBeds);
    try {
        preview->notifyDocumentEditFinished();
        if (observerFailed && history.onUndoStackChanged) history.onUndoStackChanged();
    } catch (...) {
        LOG_WARN("Print plate moved, but a document observer failed");
    }
    result.insert("moved", true);
    return result;
}

struct PrintBedDeletion {
    std::shared_ptr<PrintBedDB> target;
    std::shared_ptr<GPlatform::SlicingConfigDB> config;
    DBInstanceID previousActive;
    DBInstanceID nextActive;
    std::vector<std::shared_ptr<PrintBedDB>> beds;
};

PrintBedDeletion validatePrintBedDeletion(DBInstanceID id) {
    if (runtime().busy)
        throw std::runtime_error("Project import has not reached its terminal published state");
    ensurePrintBedEditAvailable("Wait for the current operation before deleting a print plate");

    auto* document = DocumentManager::instance();
    auto target = document->getDB<PrintBedDB>(id);
    if (!usablePrintBed(target))
        throw std::runtime_error("The requested print plate or its template is unavailable");

    auto config = documentConfig();
    const auto previousActive = config->getActivePrintBedDBId();
    auto beds = PrintBedPlacementUtil::physicalOrder(*document);
    DBInstanceID alternative = INVALID_DB_ID;
    bool passedTarget = false;
    for (const auto& bed : beds) {
        const auto candidate = bed->getDBInstanceID();
        if (candidate == id) {
            passedTarget = true;
            continue;
        }
        if (!usablePrintBed(bed)) continue;
        alternative = candidate;
        if (passedTarget) break;
    }
    if (!alternative.isValid())
        throw std::runtime_error("The last print plate cannot be deleted");
    for (const auto& instance : objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB)) {
        if (instance->getParentPrintBedDBId() == id)
            throw std::runtime_error("A print plate containing models cannot be deleted");
    }
    const auto output = SlicingPreviewBridge::instance()->currentOutput();
    if ((output && output->printBedId == id) ||
        !document->getOwnedChildren(id, ToolpathPreviewRelations::PrintBedPreviewsRelation).empty())
        throw std::runtime_error("A print plate containing toolpaths cannot be deleted");

    const auto nextActive = previousActive == id ? alternative : previousActive;
    return {std::move(target), std::move(config), previousActive, nextActive, std::move(beds)};
}

PrintBedMove preparePrintBedCompaction(const PrintBedDeletion& deletion) {
    const auto& beds = deletion.beds;
    const auto target = std::find(beds.begin(), beds.end(), deletion.target);
    if (target == beds.end()) throw std::runtime_error("The requested print plate is unavailable");
    const auto targetIndex = static_cast<std::size_t>(target - beds.begin());
    const auto firstMoved = targetIndex + 1;
    if (firstMoved == beds.size()) return {};

    const double shift = PrintBedPlacementUtil::leftEdge(*beds[firstMoved]) -
        PrintBedPlacementUtil::leftEdge(*deletion.target);
    if (shift == 0.0) return {}; // Preserve deletion in legacy layouts with coincident left edges.

    const auto [leftEdges, gaps] = readPrintBedRow(beds);
    const auto models = objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB);
    PrintBedMove move;
    double previousRight = targetIndex == 0 ? leftEdges.front() :
        leftEdges[targetIndex - 1] + beds[targetIndex - 1]->getWidth();
    for (std::size_t index = firstMoved; index < beds.size(); ++index) {
        const auto& bed = beds[index];
        const double left = index == firstMoved ? leftEdges[targetIndex] : leftEdges[index] - shift;
        const auto before = bed->getTransform();
        const auto next = printBedTransformAtLeft(*bed, left);
        const auto& effective = next == before ? before : next;
        const double actualLeft = double(effective.getMatrix()(0, 3)) + bed->getOrigin().x;
        const bool hasLeftNeighbor = index > firstMoved || targetIndex > 0;
        if (!std::isfinite(actualLeft) || std::abs(actualLeft - left) > plateLayoutTolerance ||
            (hasLeftNeighbor && (actualLeft < previousRight ||
                std::abs(actualLeft - previousRight -
                    gaps[index == firstMoved ? targetIndex - 1 : index - 1]) > plateLayoutTolerance))) {
            throw std::runtime_error("The print plate layout exceeds transform precision");
        }
        previousRight = actualLeft + bed->getWidth();
        appendPrintBedXMove(bed, next, models, move, true);
    }
    return move;
}

void refreshAfterPrintBedDeletion(const PrintBedDeletion& deletion) {
    try {
        if (deletion.previousActive != deletion.nextActive) {
            TransientUpdateGuard transient;
            SelectionBridge::instance()->clearSelection();
        }
        if (auto camera = CameraNavigationController::currentCamera())
            CameraNavigationController::fitScene(camera);
    } catch (...) {
        LOG_WARN("Print plate deleted, but its view could not be refreshed");
    }
}

QVariantMap deletePrintBed(DBInstanceID id) {
    const auto deletion = validatePrintBedDeletion(id);
    const auto move = preparePrintBedCompaction(deletion);
    // The document's Actor ownership unregisters the material. Keep both alive
    // until the queued deletion or rollback notifications have drained.
    const auto material = deletion.target->getMaterial();
    auto* document = DocumentManager::instance();
    auto& history = TransactionManager::instance();
    const auto previousCommitId = history.getUndoTransactionSummary().id;
    TransactionGuard transaction("Delete Print Plate");
    bool observerFailed = false;
    try {
        if (!history.isInTransaction())
            throw std::runtime_error("Unable to begin the print plate transaction");
        if (deletion.previousActive != deletion.nextActive)
            deletion.config->setActivePrintBedDBId(deletion.nextActive);
        for (const auto& write : move.writes) write.actor->setTransform(write.transform);
        if (!document->unregisterDBInstance(id))
            throw std::runtime_error("Cannot remove the requested print plate");
        transaction.commit();
    } catch (...) {
        if (history.getUndoTransactionSummary().id == previousCommitId) {
            transaction.rollback();
            document->rebuildRelationsFromReferenceFields();
            document->flushPendingChanges();
            throw;
        }
        transaction.commit();
        observerFailed = true;
        LOG_WARN("Print plate deleted, but a transaction observer failed");
    }

    const auto refresh = [](const char* step, const auto& update) {
        try {
            update();
        } catch (...) {
            LOG_WARN("Print plate deleted, but {} failed", step);
        }
    };
    refresh("draining document changes", [&] { document->flushPendingChanges(); });
    if (observerFailed) {
        const auto publish = [&](const auto& object, const char* field) {
            refresh(field, [&] {
                if (document->getDBInstance(object->getDBInstanceID()) == object)
                    document->notifyPropertyChangeIsolatingListeners(object.get(), field);
            });
        };
        if (deletion.previousActive != deletion.nextActive)
            publish(deletion.config, "ActivePrintBedDBId");
        for (const auto& write : move.writes) {
            publish(write.actor, "Transform");
            publish(write.actor, "WorldBounds");
        }
        refresh("refreshing the history menu", [&] { if (history.onUndoStackChanged) history.onUndoStackChanged(); });
    }
    if (!move.changedBeds.empty()) {
        auto* preview = SlicingPreviewBridge::instance();
        refresh("queuing the moved print plates", [&] { preview->queuePrintBedRecheck(move.changedBeds); });
        refresh("notifying the slicing preview", [&] { preview->notifyDocumentEditFinished(); });
    }
    refreshAfterPrintBedDeletion(deletion);
    return {{"printBedId", id.toQString()}, {"activePrintBedId", deletion.nextActive.toQString()}};
}

using Eigen::Matrix3f;
using Eigen::Vector3f;

std::vector<Vector3f> printablePoints(const ModelInstanceDB& instance,
                                      const Transform::Matrix4& matrix) {
    std::vector<Vector3f> points;
    for (const auto& part : instance.parts()) {
        if (!part || part->getRole() != static_cast<int>(ModelPartRole::Model)) continue;
        const auto geometry = part->geometry();
        const auto read = geometry ? geometry->read() : ModelGeometryDB::ReadHandle{};
        if (!read) return {};
        auto& polyData = const_cast<vtkPolyData&>(read.polyData());
        const Transform::Matrix4 combined = matrix * part->getLocalTransform().getMatrix();
        if (!combined.allFinite()) return {};
        for (vtkIdType index = 0; index < polyData.GetNumberOfPoints(); ++index) {
            double vertex[3];
            polyData.GetPoint(index, vertex);
            const Vector3f point = (combined * Eigen::Vector4f(
                float(vertex[0]), float(vertex[1]), float(vertex[2]), 1.0f)).head<3>();
            if (!point.allFinite()) return {};
            points.push_back(point);
        }
    }
    return points;
}

Eigen::AlignedBox3f bounds(const std::vector<Vector3f>& points, const Matrix3f& rotation) {
    Eigen::AlignedBox3f result;
    for (const auto& point : points) result.extend(rotation * point);
    return result;
}

struct FaceGroup {
    Vector3f normal{Vector3f::Zero()};
    float area{0.0f};
};

// Port of the historical auto-orient grouping and scoring. MeshConvexHull
// already welds hull vertices and supplies outward winding and adjacency.
std::optional<Matrix3f> chooseRotation(const GPlatform::Geometry::IndexedTriangleMesh& hull) {
    const auto normals = GPlatform::Geometry::meshFaceNormals(hull);
    const auto neighbors = GPlatform::Geometry::meshFaceNeighbors(hull);
    std::vector<bool> grouped(hull.indices.size(), false);
    std::vector<FaceGroup> groups;
    std::vector<int> queue;
    for (std::size_t seed = 0; seed < hull.indices.size(); ++seed) {
        if (grouped[seed]) continue;
        grouped[seed] = true;
        queue.assign(1, static_cast<int>(seed));
        FaceGroup group;
        for (std::size_t index = 0; index < queue.size(); ++index) {
            const int face = queue[index];
            const auto& vertices = hull.indices[face];
            const Vector3f first = hull.vertices[vertices[1]] - hull.vertices[vertices[0]];
            const Vector3f second = hull.vertices[vertices[2]] - hull.vertices[vertices[0]];
            group.area += 0.5f * first.cross(second).norm();
            group.normal += normals[face];
            for (const int neighbor : neighbors[face]) {
                if (neighbor < 0 || grouped[neighbor] || normals[neighbor].dot(normals[seed]) < 0.9994f)
                    continue;
                grouped[neighbor] = true;
                queue.push_back(neighbor);
            }
        }
        if (group.area >= 5.0f && group.normal.squaredNorm() > 1e-12f)
            groups.push_back(group);
    }
    std::stable_sort(groups.begin(), groups.end(),
        [](const FaceGroup& a, const FaceGroup& b) { return a.area > b.area; });

    std::optional<Matrix3f> bestRotation;
    float bestScore = -std::numeric_limits<float>::infinity();
    for (const auto& group : groups) {
        const Vector3f down = -Vector3f::UnitZ();
        const auto normal = group.normal.normalized();
        // An already downward face needs the exact identity rotation.
        const Matrix3f rotation = (normal - down).cwiseAbs().maxCoeff() < 1e-6f
            ? Matrix3f(Matrix3f::Identity())
            : Eigen::Quaternionf::FromTwoVectors(normal, down).toRotationMatrix();
        // Hull vertices give the same axis-aligned extrema as the full mesh.
        const Vector3f size = bounds(hull.vertices, rotation).sizes();
        const float score = group.area * 8.0f - size.z() * 15.0f
            - size.x() * size.y() * 0.02f;
        if (std::isfinite(score) && score > bestScore) {
            bestScore = score;
            bestRotation = rotation;
        }
    }
    return bestRotation;
}
std::optional<Transform> autoOrientPlacement(const ModelInstanceDB& instance, float groundZ) {
    const auto original = instance.getTransformMatrix();
    const Vector3f origin = original.block<3, 1>(0, 3);
    auto linear = original;
    linear.block<3, 1>(0, 3).setZero();
    // Evaluate world-space geometry relative to the instance origin. This
    // keeps mirrored/nonuniform transforms and avoids distant-plate rounding.
    const auto points = printablePoints(instance, linear);
    const auto hull = GPlatform::Geometry::meshConvexHull(points);
    if (hull.indices.empty()) return {};
    const auto best = chooseRotation(hull);
    if (!best || !origin.allFinite() || !std::isfinite(groundZ)) return {};

    const auto before = bounds(hull.vertices, Matrix3f::Identity());
    const auto after = bounds(hull.vertices, *best);
    auto adjusted = original;
    adjusted.block<3, 3>(0, 0) = *best * original.block<3, 3>(0, 0);
    adjusted(0, 3) += before.center().x() - after.center().x();
    adjusted(1, 3) += before.center().y() - after.center().y();
    // Calculate contact from the stored linear matrix. Rotating the sampled
    // hull separately can round the contact by a float ULP on a repeat click.
    adjusted(2, 3) = 0.0f;
    const auto contact = instance.modelPartBoundsAt(adjusted);
    if (!contact.valid) return {};
    adjusted(2, 3) = groundZ - contact.min.z;
    if (!adjusted.allFinite() || std::abs(after.min().z() + adjusted(2, 3) - groundZ) > 0.01f)
        return {};
    Transform result;
    result.setMatrix(adjusted);
    return result;
}


QVariantMap autoOrientPrintBed(const QVariant& requestedId) {
    const auto id = requiredPrintBedId(requestedId);
    ensurePrintBedEditAvailable("Wait for the current operation before orienting models");
    const auto bed = ModelCreationUtil::resolvePrintBed(requestedId);
    if (!bed) throw std::runtime_error("The requested print plate is unavailable");
    const float groundZ = PrintBedPlacementUtil::plateToScene(*bed, bed->getOrigin()).z;

    struct Placement {
        std::shared_ptr<ModelInstanceDB> model;
        Transform before;
        Transform after;
    };
    std::vector<Placement> placements;
    int processed = 0;
    for (const auto& model : objects<ModelInstanceDB>(TypeID::MODEL_INSTANCE_DB)) {
        if (model->getParentPrintBedDBId() != id || !model->isValid() || !model->getPrintable())
            continue;
        ++processed;
        const auto before = model->getTransform();
        const auto after = autoOrientPlacement(*model, groundZ);
        if (!after) throw std::runtime_error("Cannot find a printable orientation for every model on the plate");
        const auto beforeBounds = model->modelPartBoundsAt(before.getMatrix());
        const auto afterBounds = model->modelPartBoundsAt(after->getMatrix());
        const auto center = [](float min, float max) { return (double(min) + max) * 0.5; };
        if (!beforeBounds.valid || !afterBounds.valid ||
            !(std::abs(afterBounds.min.z - groundZ) <= 0.01f) ||
            !(std::abs(center(beforeBounds.min.x, beforeBounds.max.x) -
                       center(afterBounds.min.x, afterBounds.max.x)) <= 0.01) ||
            !(std::abs(center(beforeBounds.min.y, beforeBounds.max.y) -
                       center(afterBounds.min.y, afterBounds.max.y)) <= 0.01) ||
            !std::isfinite(afterBounds.max.z))
            throw std::runtime_error("Cannot verify the final placement of every model on the plate");
        if (before != *after) placements.push_back({model, before, *after});
    }
    if (processed == 0) throw std::runtime_error("The requested print plate has no orientable models");

    std::vector<DBInstanceID> changedModels;
    changedModels.reserve(placements.size());
    if (!placements.empty()) {
        auto& history = TransactionManager::instance();
        const auto previousCommitId = history.getUndoTransactionSummary().id;
        {
            TransactionGuard transaction("Auto Orient Print Plate");
            try {
                if (!history.isInTransaction())
                    throw std::runtime_error("Unable to begin the orientation transaction");
                for (const auto& placement : placements) placement.model->setTransform(placement.after);
                transaction.commit();
            } catch (...) {
                if (history.getUndoTransactionSummary().id == previousCommitId) {
                    transaction.rollback();
                    DocumentManager::instance()->flushPendingChanges();
                    throw;
                }
                transaction.commit();
                LOG_WARN("Print plate oriented, but a transaction observer failed");
            }
        }
        for (const auto& placement : placements) {
            if (placement.model->getTransform() != placement.before)
                changedModels.push_back(placement.model->getDBInstanceID());
        }
        SlicingPreviewBridge::instance()->queueDocumentRecheck(changedModels);
    }
    static const bool timing = qEnvironmentVariableIsSet("GPLATFORM_AUTO_ORIENT_TIMING");
    if (timing)
        LOG_INFO("[ORIENT TIMING] transaction ns={} bed={} changed={}",
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count(),
            id.getValue(), changedModels.size());
    return {{"printBedId", id.toQString()}, {"processedModels", processed},
            {"changedModels", int(changedModels.size())}};
}

Transform transform(const std::array<double, 16>& input) {
    Transform result;
    Transform::Matrix4 matrix;
    for (int row = 0; row < 4; ++row) for (int column = 0; column < 4; ++column)
        matrix(row, column) = static_cast<float>(input[row * 4 + column]);
    if (!matrix.allFinite()) throw std::runtime_error("A project transform is not finite");
    result.setMatrix(matrix);
    return result;
}
struct PreparedPart {
    ModelGraphUtil::PartCreateInfo info;
    std::string semantics, annotations, fingerprint, colors;
};
PreparedPart preparePart(const libslicer::ProjectPart& source, int order) {
    if (!source.mesh) throw std::runtime_error("Project part has no indexed mesh");
    PreparedPart output;
    auto points = vtkSmartPointer<vtkPoints>::New();
    points->SetDataTypeToFloat();
    for (const auto& p : source.mesh->vertices) points->InsertNextPoint(p.x, p.y, p.z);
    auto cells = vtkSmartPointer<vtkCellArray>::New();
    std::vector<GeomTriangle> triangles;
    triangles.reserve(source.mesh->triangles.size());
    for (const auto& face : source.mesh->triangles) {
        if (face.vertex_a >= source.mesh->vertices.size() || face.vertex_b >= source.mesh->vertices.size() || face.vertex_c >= source.mesh->vertices.size())
            throw std::runtime_error("Project part contains an invalid vertex index");
        const vtkIdType ids[3]{face.vertex_a, face.vertex_b, face.vertex_c};
        cells->InsertNextCell(3, ids);
        const auto& a = source.mesh->vertices[face.vertex_a];
        const auto& b = source.mesh->vertices[face.vertex_b];
        const auto& c = source.mesh->vertices[face.vertex_c];
        triangles.emplace_back(Vector3(a.x,a.y,a.z), Vector3(b.x,b.y,b.z), Vector3(c.x,c.y,c.z));
    }
    auto geometry = vtkSmartPointer<vtkPolyData>::New();
    geometry->SetPoints(points); geometry->SetPolys(cells);
    std::string error;
    if (!ModelGeometryDB::validatePolyData(geometry, &error)) throw std::runtime_error(error);
    output.info.name = source.name; output.info.geometry = geometry;
    output.info.localTransform = transform(source.local_transform);
    output.info.orderIndex = order;
    output.info.defaultFilamentSlot = std::max(1, source.default_filament_slot);
    output.info.filamentBindingMode = source.explicit_filament_binding
        ? ModelFilamentBindingMode::ExplicitSlot : source.inherit_project_filament
        ? ModelFilamentBindingMode::InheritProjectDefault : ModelFilamentBindingMode::InheritObject;
    switch (source.role) {
        case libslicer::ProjectPartRole::Model: output.info.role = ModelPartRole::Model; break;
        case libslicer::ProjectPartRole::NegativeVolume: output.info.role = ModelPartRole::NegativeVolume; break;
        case libslicer::ProjectPartRole::ParameterModifier: output.info.role = ModelPartRole::ParameterModifier; break;
        case libslicer::ProjectPartRole::SupportEnforcer: output.info.role = ModelPartRole::SupportEnforcer; break;
        case libslicer::ProjectPartRole::SupportBlocker: output.info.role = ModelPartRole::SupportBlocker; break;
        default: throw std::runtime_error("Unsupported project part role");
    }
    output.semantics = libslicer::encode_project_part_semantics(source);
    output.annotations = libslicer::encode_project_part_annotations(source);
    output.fingerprint = ModelSurfaceColorCodec::topologyFingerprint(triangles);
    if (!source.material_facets.empty()) {
        ManualSupportOrcaScaffold::TriangleSplittingData state;
        for (const auto& root : source.material_facets.roots)
            state.trianglesToSplit.push_back({int(root.triangle_index), int(root.bitstream_start_index)});
        for (auto bit : source.material_facets.bitstream) state.bitstream.push_back(bit != 0);
        state.update_used_states();
        if (!ModelSurfaceColorCodec::encode(state, &output.colors)) throw std::runtime_error("Unable to encode imported material painting");
    }
    return output;
}
std::shared_ptr<PrintBedTemplateDB> projectTemplate(const libslicer::ProjectMachine& machine) {
    auto value = trans::TransDB::create<PrintBedTemplateDB>();
    const auto& variant = machine.variant;
    value->setModelId(machine.model.id); value->setVariantId(variant.id);
    value->setVendor(machine.model.vendor_id); value->setPrinterModel(machine.model.name);
    value->setWidth(float(variant.printable_width)); value->setHeight(float(variant.printable_depth));
    value->setPrintHeight(float(variant.printable_height)); value->setThickness(0.08f);
    value->setBedModelPath(machine.model.bed_model_path); value->setBedTexturePath(machine.model.bed_texture_path);
    Polygon2 area;
    float minX = 0, minY = 0;
    if (!variant.printable_area.empty()) {
        minX = float(variant.printable_area.front().x); minY = float(variant.printable_area.front().y);
        for (const auto& p : variant.printable_area) {
            area.emplace_back(float(p.x), float(p.y));
            minX = std::min(minX,float(p.x)); minY = std::min(minY,float(p.y));
        }
    }
    value->setPrintableArea(area); value->setOrigin(Vector3(minX,minY,0));
    value->setToolOnlyRegions(SliceSettingsBridge::bedToolRegions(variant));
    return value;
}
}

struct ProjectImportHandler::DecisionWait {
    std::mutex mutex;
    std::condition_variable ready;
    std::optional<libslicer::ProjectDecisionAnswer> answer;
};

ProjectImportHandler::ProjectImportHandler(QObject* parent) : StandardBackgroundHandler(parent) {
    connect(&m_watcher, &QFutureWatcher<PreparedProject>::finished, this, &ProjectImportHandler::workerFinished);
}
ProjectImportHandler::~ProjectImportHandler() {
    cancelPendingRead();
    closeDecision();
    if (m_watcher.isRunning()) m_watcher.waitForFinished();
}
void ProjectImportHandler::cancelPendingRead() {
    if (m_decisionWait) {
        std::lock_guard lock(m_decisionWait->mutex);
        if (m_cancelled) m_cancelled->store(true);
        m_decisionWait->ready.notify_all();
    } else if (m_cancelled) m_cancelled->store(true);
}
void ProjectImportHandler::cancelImport() {
    if (m_terminal) return;
    cancelPendingRead();
    closeDecision();
    if (!m_watcher.isRunning()) {
        finish("cancelled","project.cancelled",tr("Project import cancelled."));
        if (getState()==State::Background) requestResumeFromBackground();
    }
}
bool ProjectImportHandler::onKeyPressEvent(QKeyEvent* event) {
    if (event && event->key()==Qt::Key_Escape && !m_terminal) { cancelImport(); return true; }
    return false;
}
const QHash<QString, QVariantMap>& ProjectImportHandler::aiDescriptorTable() const {
    static const auto result = [] {
        QHash<QString,QVariantMap> table;
        for (const auto* action : {"project.import", "project.open"}) {
            auto descriptor = makeDescriptor(action,"Import 3MF","Read a 3MF and append its models or open its project.","write",
                makeInputSchema({{"filePath","string",true},{"intent","string",false},{"printBedId","number",false},
                    {"confirmReplace","boolean",false},
                    {"requestId","string",false},{"acceptLegacyInfillRotationFix","boolean",false}}), {"3mf","project","import"});
            descriptor.insert("async",true); table.insert(action,descriptor);
        }
        return table;
    }(); return result;
}
std::optional<QVariantMap> ProjectImportHandler::getAIDescriptor(const QString& action) const {
    const auto& table = aiDescriptorTable();
    const auto found = table.constFind(action);
    return found==table.cend() ? std::nullopt : std::optional<QVariantMap>{*found};
}
bool ProjectImportHandler::onInitialize() {
    if (runtime().busy || m_watcher.isRunning()) {
        m_context->setError(ActionErrorCode::ContractValidation,tr("A project import is already in progress.")); return false;
    }
    const QUrl url = getParam("filePath").toUrl();
    m_path = url.isLocalFile() ? url.toLocalFile() : getParam("filePath").toString();
    const QFileInfo info(m_path);
    if (!info.isFile() || !info.isReadable()) {
        m_context->setError(ActionErrorCode::TargetNotFound,tr("The project file is not readable.")); return false;
    }
    m_parameters = getParams();
    m_intent = m_parameters.value("intent").toString();
    // project.open remains an explicit API shortcut; interactive UI uses project.import.
    if (m_intent.isEmpty() && getActionCode() == "project.open") m_intent = "project";
    if (!m_intent.isEmpty() && m_intent != "project" && m_intent != "geometry") {
        m_context->setError(ActionErrorCode::InvalidParams,tr("intent must be geometry or project")); return false;
    }
    const auto active = GPlatform::SlicingBackend::instance().activeConfigView();
    if (!active) { m_context->setError(ActionErrorCode::SystemUnavailable,tr("No active slicing configuration")); return false; }
    m_requestId = m_parameters.value("requestId").toString();
    if (m_requestId.isEmpty()) m_requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_revision = GPlatform::SlicingBackend::instance().configurationRevision();
    m_sourceHash = fileHash(m_path);
    m_cancelled = std::make_shared<std::atomic_bool>(false);
    m_decisionWait = std::make_shared<DecisionWait>();
    m_terminal = false; m_pending = true;
    m_candidate = {}; m_completion.clear();
    runtime().busy = true; runtime().activeRequest = m_requestId; runtime().importer = this;

    return true;
}
void ProjectImportHandler::onBackgroundStarted() {
    if (m_intent.isEmpty()) {
        if (!showDecision("mode")) {
            finish("rejected","project.decision_required",tr("Choose whether to open this 3MF as a project or import its models."));
            // ActionManager installs its suspended slot after onSuspend returns.
            QTimer::singleShot(0,this,[this] { requestResumeFromBackground(); });
        }
    } else startRead();
}
void ProjectImportHandler::startRead() {
    closeDecision();
    libslicer::ProjectReadRequest request;
    request.path = m_path.toStdString();
    request.mode = m_intent == "project" ? libslicer::ProjectReadMode::Project : libslicer::ProjectReadMode::Geometry;
    request.accept_legacy_infill_rotation_fix = m_parameters.value("acceptLegacyInfillRotationFix").toBool();
    const auto cancelled = m_cancelled;
    const auto path = m_path;
    const auto hash = m_sourceHash;
    const auto wait = m_decisionWait;
    const auto parameters = m_parameters;
    m_watcher.setFuture(QtConcurrent::run([this,request,cancelled,path,hash,wait,parameters] {
        if (fileHash(path) != hash) throw std::runtime_error("Source file changed during project preparation");
        libslicer::SliceCallbacks callbacks; callbacks.is_cancelled = [cancelled] { return cancelled->load(); };
        const auto decisions = [this,cancelled,wait,parameters](const libslicer::ProjectDecision& decision) {
            using Kind = libslicer::ProjectDecisionKind;
            using Answer = libslicer::ProjectDecisionAnswer;
            if (decision.kind == Kind::LegacyInfillRotation && parameters.contains("acceptLegacyInfillRotationFix"))
                return parameters.value("acceptLegacyInfillRotationFix").toBool() ? Answer::Yes : Answer::No;
            std::unique_lock lock(wait->mutex);
            if (cancelled->load()) return Answer::Cancel;
            wait->answer.reset();
            // The SDK invokes this on its read thread. Only the modal decision
            // enters the GUI thread; it must not call back into the busy Backend.
            if (!QMetaObject::invokeMethod(this,[this,cancelled,wait,kind=decision.kind] {
                if (cancelled->load()) return;
                QString question;
                switch (kind) {
                    case Kind::LegacyInfillRotation: question = tr("Clear the legacy OrcaSlicer 2.3.1-alpha infill rotation template?"); break;
                    case Kind::ConvertMeters: question = tr("The object may be in meters. Scale to millimetres?"); break;
                    case Kind::ConvertInches: question = tr("The object may be in inches. Scale to millimetres?"); break;
                    case Kind::MultipartObject: question = tr("Load objects positioned at multiple heights as one object with multiple parts?"); break;
                    case Kind::ScaleOversizedInstance: question = tr("Scale the oversized object down to fit the print bed?"); break;
                }
                if (!showDecision("native",question)) {
                    std::lock_guard answerLock(wait->mutex);
                    wait->answer = Answer::Cancel;
                    wait->ready.notify_all();
                }
            },Qt::QueuedConnection)) return Answer::Cancel;
            wait->ready.wait(lock,[&] { return cancelled->load() || wait->answer.has_value(); });
            return cancelled->load() ? Answer::Cancel : *wait->answer;
        };
        PreparedProject result;
        result.project = GPlatform::SlicingBackend::instance().readProject(request, callbacks, decisions);
        result.restoredPlateNames = restoreProjectPlateNames(result.project, path, *cancelled);
        if (fileHash(path) != hash) throw std::runtime_error("Source file changed while reading the project");
        return result;
    }));
}
void ProjectImportHandler::workerFinished() {
    if (m_terminal || getState() == State::Inactive) return;
    try {
        auto result = m_watcher.result();
        m_candidate = std::move(result.project);
        m_restoredPlateNames = std::move(result.restoredPlateNames);
    }
    catch (const std::exception& e) { finish("failed","project.prepare_failed",QString::fromUtf8(e.what())); }
    catch (...) { finish("failed","project.prepare_failed",tr("Project preparation failed.")); }
    if (getState() == State::Background) requestResumeFromBackground();
    else if (!m_terminal) consumeCandidate();
}
void ProjectImportHandler::onBackgroundCompleted() { m_resuming = true; if (!m_terminal) consumeCandidate(); m_resuming = false; }
void ProjectImportHandler::consumeCandidate() {
    if (m_cancelled->load() || m_candidate.cancelled) { finish("cancelled","project.cancelled",tr("Project import cancelled.")); return; }
    if (!m_candidate || !m_candidate.scene) {
        QString message = tr("The 3MF could not be prepared.");
        if (!m_candidate.diagnostics.empty()) message = text(m_candidate.diagnostics.front().message);
        finish("failed",{},message); return;
    }
    if (m_candidate.scene->objects.empty()) { finish("rejected","project.empty",tr("This 3MF contains no editable models.")); return; }
    const bool replacesModels = m_candidate.replace_document &&
        (!objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB).empty() ||
         !DocumentManager::instance()->getDBInstancesByType(TypeID::GLB_DB).empty());
    if (replacesModels && !m_parameters.value("confirmReplace").toBool()) {
        if (!showDecision("replace")) finish("rejected","project.decision_required",tr("Confirm replacing the current project."));
        return;
    }
    commit();
}
void ProjectImportHandler::commit() {
    if (m_terminal) return;
    auto* document = DocumentManager::instance();
    auto& backend = GPlatform::SlicingBackend::instance();
    const bool opening = m_candidate.replace_document;
    const bool configurationChanged = m_candidate.configuration_changed;
    try {
        if (m_cancelled->load()) throw std::runtime_error("Project request was cancelled");
        if (TransactionManager::instance().isInTransaction()) throw std::runtime_error("A document edit is still in progress");
        const auto config = documentConfig();
        if (backend.configurationRevision() != m_revision) throw std::runtime_error("Slicing configuration changed; prepare the project again");
        std::optional<SliceSettingsBridge::PreparedConfiguration> preparedView;
        std::vector<GPlatform::SlicingConfigDB::Filament> filaments;
        if (configurationChanged) {
            if (!m_candidate.configuration.valid()) throw std::runtime_error("The project has no complete configuration");
            preparedView = SliceSettingsBridge::prepareConfiguration(m_candidate.configuration.view(),m_candidate.configuration.machine());
            filaments = SliceSettingsBridge::documentFilaments(m_candidate.configuration.view().filament_slots);
        }
        bool projectPalette = m_candidate.load_config;
        if (configurationChanged && !projectPalette) {
            const auto active = backend.configSnapshot();
            const auto imported = m_candidate.configuration.snapshot();
            for (const auto* key : {"filament_colour", "filament_multi_colour", "filament_colour_type"}) {
                if (!active || active->value(key) != imported.value(key)) {
                    projectPalette = true;
                    break;
                }
            }
        }
        std::vector<std::vector<PreparedPart>> preparedParts;
        std::vector<std::string> objectSemantics, plateSemantics;
        for (const auto& object : m_candidate.scene->objects) {
            std::vector<PreparedPart> parts;
            for (std::size_t index = 0; index < object.parts.size(); ++index) parts.push_back(preparePart(object.parts[index],int(index)));
            preparedParts.push_back(std::move(parts));
            objectSemantics.push_back(libslicer::encode_project_object_semantics(object));
        }
        for (const auto& plate : m_candidate.scene->plates) plateSemantics.push_back(libslicer::encode_project_plate_semantics(plate));
        auto currentBed = ModelCreationUtil::resolvePrintBed(m_parameters.value("printBedId"));
        if (!opening && !currentBed) throw std::runtime_error("The target print bed is unavailable");
        std::map<std::string,std::shared_ptr<PrintBedDB>> targets;
        if (!opening) for (const auto& plate : m_candidate.scene->plates)
            targets.emplace(plate.id, currentBed);
        const auto oldObjects = objects<ModelObjectDB>(TypeID::MODEL_OBJECT_DB);
        const auto oldBeds = objects<PrintBedDB>(TypeID::PRINT_BED_DB);
        const auto oldTemplates = objects<PrintBedTemplateDB>(TypeID::PRINT_BED_TEMPLATE_DB);
        const auto oldGlbs = document->getDBInstancesByType(TypeID::GLB_DB);
        QVariantList created;
        created.reserve(qsizetype(m_candidate.scene->objects.size()));
        // The normal document queue contains raw pointers. Keep the replaced
        // graph alive through commit/rollback and the corresponding queue flush.
        auto retainedObjects = document->getDBInstancesByType(TypeID::UNKNOWN);
        document->flushPendingChanges();
        // Factories may clean up a newly created graph before returning an
        // error. Retain those objects too, until rollback drains raw pointers.
        const auto retention = document->addChangeListener([&](const auto& change) {
            if (change.changeType == ChangeType::OBJECT_CREATED)
                if (auto object = document->getDBInstance(change.id)) retainedObjects.push_back(std::move(object));
        });
        const auto stopRetention = qScopeGuard([&] { document->removeChangeListener(retention); });
        TransactionGuard transaction(opening ? "Open 3MF Project" : "Import 3MF Models");
        bool durable = false, installed = false;
        libslicer::ConfigurationState previous;
        std::uint64_t installedRevision = m_revision;
        try {
            if (!TransactionManager::instance().isInTransaction())
                throw std::runtime_error("Unable to begin the project document transaction");
            auto definition = opening ? projectTemplate(m_candidate.configuration.machine()) : currentBed->getTemplateDB();
            float nextX = 0;
            std::shared_ptr<PrintBedDB> firstBed;
            for (std::size_t index = 0; index < m_candidate.scene->plates.size(); ++index) {
                const auto& source = m_candidate.scene->plates[index];
                auto bed = opening ? std::shared_ptr<PrintBedDB>{} : targets.at(source.id);
                if (!bed) {
                    bed = trans::TransDB::create<PrintBedDB>();
                    bed->setTemplateDBId(definition->getDBInstanceID());
                    bed->setPosition(Vector3(nextX,0,0)); nextX += definition->getWidth() * 1.2f;
                    if (m_candidate.load_config) {
                        const auto restored = m_restoredPlateNames.find(source.native_plate_index);
                        bed->setPlateName(restored == m_restoredPlateNames.end() ? source.name : restored->second);
                    }
                    bed->setProjectSemantics(plateSemantics[index]);
                    bed->setLocked(source.locked);
                    if (auto material = bed->getMaterial()) material->setOpacity(1.0f);
                }
                targets[source.id] = bed;
                if (!firstBed) firstBed = bed;
            }
            if (opening && !firstBed) throw std::runtime_error("The project contains no usable print plate");
            for (std::size_t objectIndex = 0; objectIndex < m_candidate.scene->objects.size(); ++objectIndex) {
                const auto& source = m_candidate.scene->objects[objectIndex];
                auto& prepared = preparedParts[objectIndex];
                std::vector<ModelGraphUtil::PartCreateInfo> infos;
                for (auto& part : prepared) infos.push_back(std::move(part.info));
                auto graph = ModelGraphUtil::createObject({source.name,m_path.toStdString(),"3mf",true},std::move(infos));
                if (!graph || graph.parts.size() != source.parts.size()) throw std::runtime_error(graph.error.empty() ? "Cannot construct project model" : graph.error);
                graph.object->setDefaultFilamentSlot(source.default_filament_slot);
                graph.object->setProjectSemantics(objectSemantics[objectIndex]);
                for (std::size_t partIndex = 0; partIndex < graph.parts.size(); ++partIndex) {
                    auto& part = graph.parts[partIndex];
                    const auto& data = prepared[partIndex];
                    part->setProjectSemantics(data.semantics); part->setSurfaceAnnotations(data.annotations);
                    part->setAnnotationsTopologyFingerprint(data.fingerprint);
                    part->setAnnotationsSourceTriangleCount(int(source.parts[partIndex].mesh->triangles.size()));
                    if (part->getRole()!=static_cast<int>(ModelPartRole::Model))
                        if (const auto material = part->getMaterial()) material->setOpacity(0.35f);
                    if (!data.colors.empty()) {
                        auto colors = trans::TransDB::create<ModelSurfaceColorDB>();
                        if (!document->attachOwnedChild(part->getDBInstanceID(),colors->getDBInstanceID(),ModelPartDB::kSurfaceColorsRelation))
                            throw std::runtime_error("Cannot attach project material painting");
                        colors->setSurfaceColorData(data.colors); colors->setTopologyFingerprint(data.fingerprint);
                        colors->setSourceTriangleCount(int(source.parts[partIndex].mesh->triangles.size()));
                        colors->setDataVersion(int(ModelSurfaceColorCodec::DataVersion)); colors->setRevision(1);
                    }
                }
                for (const auto& instance : source.instances) {
                    auto placement = transform(instance.transform);
                    std::shared_ptr<PrintBedDB> bed;
                    if (!instance.plate_id.empty()) {
                        const auto target = targets.find(instance.plate_id);
                        if (target == targets.end()) throw std::runtime_error("Project instance references an unknown source plate");
                        bed = target->second;
                        auto matrix = placement.getMatrix();
                        const auto offset = PrintBedPlacementUtil::sceneOffset(*bed);
                        matrix(0,3) += offset.x; matrix(1,3) += offset.y; matrix(2,3) += offset.z;
                        placement.setMatrix(matrix);
                    }
                    std::string error;
                    auto output = ModelGraphUtil::createInstance(graph.object->getDBInstanceID(),
                        {placement,bed ? bed->getDBInstanceID() : DBInstanceID{},instance.printable,int(created.size()),config->getDBInstanceID()},&error);
                    if (!output) throw std::runtime_error(error.empty() ? "Cannot construct project instance" : error);
                    output->setDisplayName(instance.name.empty() ? source.name : instance.name);
                    for (std::size_t index=0;index<instance.fiber_masks.size();++index) {
                        const auto& input=instance.fiber_masks[index];
                        auto mask=trans::TransDB::create<FiberMaskDB>();
                        if (!document->attachOwnedChild(output->getDBInstanceID(),mask->getDBInstanceID(),FiberMaskDB::kOwnerRelation))
                            throw std::runtime_error("Cannot attach saved fiber mask");
                        mask->setDisplayName(input.name);mask->setShape(int(input.shape));
                        mask->setDimensions(Vector3(float(input.dimensions_mm[0]),float(input.dimensions_mm[1]),float(input.dimensions_mm[2])));
                        mask->setTransform(transform(input.mask_to_object));mask->setEnabled(input.enabled);mask->setOrder(int(index));
                        QJsonObject overrides;
                        for (const auto& [key,value]:input.settings) overrides.insert(text(key),text(value));
                        mask->setParameterOverridesJson(QJsonDocument(overrides).toJson(QJsonDocument::Compact).toStdString());
                    }
                    created.push_back(QString::number(output->getDBInstanceID().getValue()));
                }
            }
            if (opening) {
                config->setDefaultFilamentSlot(m_candidate.scene->default_filament_slot);
                config->setActivePrintBedDBId(firstBed->getDBInstanceID());
                for (const auto& old : oldObjects)
                    if (!document->unregisterDBInstance(old->getDBInstanceID())) throw std::runtime_error("Cannot remove the previous project graph");
                for (const auto& old : oldGlbs)
                    if (!document->unregisterDBInstance(old->getDBInstanceID())) throw std::runtime_error("Cannot remove the previous project graph");
                for (const auto& old : oldBeds)
                    if (!document->unregisterDBInstance(old->getDBInstanceID())) throw std::runtime_error("Cannot remove the previous project graph");
                for (const auto& old : oldTemplates)
                    if (!document->unregisterDBInstance(old->getDBInstanceID())) throw std::runtime_error("Cannot remove the previous project graph");
            }
            if (configurationChanged) {
                // Only configuration CAS/install holds the backend mutex. DB
                // setters and their synchronous observers always run unlocked.
                auto lease = backend.beginProjectCommit(m_revision);
                if (!lease) throw std::runtime_error("Slicing is busy or the configuration changed");
                auto applied = lease.install(m_candidate.configuration);
                if (!applied) throw std::runtime_error(applied.diagnostics.empty() ? "Cannot activate project configuration" : applied.diagnostics.front().message);
                previous = std::move(applied.previous); installedRevision = applied.revision; installed = true;
                lease.release();
                // The palette is a backend configuration projection, as for
                // normal material changes; model undo must not desynchronize it.
                TransientUpdateGuard projection;
                config->setFilaments(filaments);
                config->setActiveRevision(installedRevision);
            } else {
                // Geometry append must also reject a stale configuration.
                auto lease = backend.beginProjectCommit(m_revision);
                if (!lease) throw std::runtime_error("Slicing is busy or the configuration changed");
            }
            // Preserve the existing synchronous transaction notifications.
            auto& history = TransactionManager::instance();
            const auto previousCommitId = history.getUndoTransactionSummary().id;
            QString publicationWarning;
            try { transaction.commit(); }
            catch (...) {
                // TransDB may already have appended the transaction before an
                // observer throws. An installed history entry cannot be rolled back.
                if (history.getUndoTransactionSummary().id == previousCommitId) throw;
                durable = true;
                try { throw; }
                catch (const std::exception& error) { publicationWarning = QString::fromUtf8(error.what()); }
                catch (...) { publicationWarning = tr("Project publication failed."); }
                transaction.commit(); // Finish the moved-from current transaction.
            }
            durable = true;
            if (opening) ModelFileController::instance()->setProjectPath(m_path);
            m_completion.insert("objectIds",created);
            if (!created.empty()) { m_completion.insert("objectId",created.front()); m_completion.insert("modelId",created.front()); }
            if (configurationChanged)
                SliceSettingsBridge::instance()->installCommittedConfiguration(
                    std::move(*preparedView), projectPalette ? std::optional<bool>(true) : std::nullopt);
            if (opening) document->getUndoRedoManager()->clear();
            if (opening) {
                SelectionBridge::instance()->clearSelection();
                SlicingPreviewBridge::instance()->clearAllDBReferences();
            }
            document->flushPendingChanges();
            if (configurationChanged) SliceSettingsBridge::instance()->publishCommittedConfiguration();
            else SliceSettingsBridge::instance()->markNeedsReslice();
            // Publish the terminal outcome only after the editor transition and
            // camera update, so their failures retain a publication diagnostic.
            EnvironmentSwitchHandler::switchEnvironment("normal");
            if (ActionManager::getInstance()->currentEnvironment() != QStringLiteral("normal"))
                throw std::runtime_error(tr("Project publication failed.").toStdString());
            if (auto camera = CameraNavigationController::currentCamera()) CameraNavigationController::fitScene(camera);
            finish("succeeded",publicationWarning.isEmpty() ? QString{} : "project.publication_warning",publicationWarning);
        } catch (...) {
            QString failure = tr("Project publication failed.");
            try { throw; } catch (const std::exception& error) { failure = QString::fromUtf8(error.what()); } catch (...) {}
            if (durable) {
                // Refresh failures cannot undo an already installed transaction.
                // Limit tolerance to this import boundary, never ordinary observers.
                try { document->flushPendingChanges(); }
                catch (const std::exception& error) { failure += "\n" + QString::fromUtf8(error.what()); }
                catch (...) { failure += "\n" + tr("Project publication failed."); }
                finish("succeeded","project.publication_warning",failure);
            } else {
                // Rollback can unregister every newly created child before the
                // queued property notifications are drained.
                std::uint64_t restoredRevision = m_revision;
                bool restoredContent = true;
                if (installed) {
                    try {
                        auto lease = backend.beginProjectCommit(installedRevision);
                        if (!lease) throw std::runtime_error("Cannot restore the previous configuration");
                        const auto restored = lease.install(previous);
                        restoredContent = bool(restored);
                        if (restored) restoredRevision = restored.revision;
                    } catch (...) { restoredContent = false; }
                }
                transaction.rollback();
                if (installed && restoredContent) {
                    TransientUpdateGuard derived;
                    config->setFilaments(SliceSettingsBridge::documentFilaments(previous.view().filament_slots));
                    config->setActiveRevision(restoredRevision);
                }
                document->rebuildRelationsFromReferenceFields();
                document->flushPendingChanges();
                finish("failed",restoredContent ? "project.commit_failed" : "project.recovery_failed",failure);
            }
        }
    } catch (const std::exception& e) { finish("failed","project.commit_failed",QString::fromUtf8(e.what())); }
}

bool ProjectImportHandler::showDecision(const QString& stage, const QString& question) {
    closeDecision(); m_dialogStage = stage;
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) return false;
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::allWindows()) {
        auto* quick = qobject_cast<QQuickWindow*>(candidate);
        if (quick && quick->isVisible() && qmlEngine(quick)) { window = quick; if (quick->isActive()) break; }
    }
    if (!window) return false;
    QString warning;
    for (const auto& item : m_candidate.diagnostics) {
        warning += diagnosticText(text(item.code),text(item.context),text(item.message));
        warning += "\n";
    }
    QQmlComponent component(qmlEngine(window),QUrl("qrc:/qt/qml/GPlatform/qml/dialogs/ThreeMfImportDialog.qml"));
    auto* dialog = component.createWithInitialProperties({{"hostItem",QVariant::fromValue(window->contentItem())},
        {"stage",stage},{"fileName",QFileInfo(m_path).fileName()},
        {"questionText",question},{"warningText",warning}});
    if (!dialog) { LOG_ERROR("3MF dialog failed: {}",component.errorString().toStdString()); return false; }
    dialog->setParent(this); QQmlEngine::setObjectOwnership(dialog,QQmlEngine::CppOwnership); m_dialog = dialog;
    connect(dialog,SIGNAL(decision(QVariant)),this,SLOT(resolveDecision(QVariant)));
    connect(window,&QObject::destroyed,dialog,[this] { resolveDecision(QVariantMap{{"action","cancel"}}); });
    QMetaObject::invokeMethod(dialog,"open"); return true;
}
void ProjectImportHandler::closeDecision() {
    if (auto* dialog = m_dialog.data()) {
        m_dialog.clear(); disconnect(dialog,nullptr,this,nullptr);
        QMetaObject::invokeMethod(dialog,"close"); dialog->deleteLater();
    }
}
void ProjectImportHandler::resolveDecision(QVariant decision) {
    if (m_terminal || !m_dialog) return;
    const auto values = decision.toMap(); const auto action = values.value("action").toString();
    const auto stage = m_dialogStage; closeDecision();
    if (stage == "native") {
        if (action == "cancel") cancelImport();
        else {
            std::lock_guard lock(m_decisionWait->mutex);
            m_decisionWait->answer = action == "yes"
                ? libslicer::ProjectDecisionAnswer::Yes : libslicer::ProjectDecisionAnswer::No;
            m_decisionWait->ready.notify_all();
        }
        return;
    }
    if (action == "cancel") { m_cancelled->store(true); finish("cancelled","project.cancelled",tr("Project import cancelled.")); }
    else if (stage == "mode") {
        if (action != "geometry" && action != "project") { finish("rejected","project.invalid_intent",tr("Choose a valid import mode.")); }
        else { m_intent = action; startRead(); return; }
    } else if (stage == "replace") {
        m_parameters.insert("confirmReplace",true); consumeCandidate();
    }
    if (getState() == State::Background) requestResumeFromBackground();
}
void ProjectImportHandler::finish(QString status,QString code,QString message) {
    if (m_terminal) return;
    m_terminal = true; m_pending = false;
    auto report = diagnostics(m_candidate.diagnostics);
    if (!code.isEmpty()) report.append(QJsonObject{{"code",code},{"severity",status=="succeeded" ? "warning" : "error"},
        {"context",m_path},{"message",message}});
    const QString observedIntent = m_intent.isEmpty() ? "undecided" : m_intent;
    QJsonArray ignoredSettings;
    if (status=="succeeded") for (const auto& key : m_candidate.ignored_settings) ignoredSettings.append(text(key));
    const QString compatibilityStatus = status!="succeeded" ? "not_applied" : ignoredSettings.isEmpty() ? "complete" : "partial";
    runtime().busy = false; runtime().activeRequest.clear();
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        QStringList messages;
        for (const auto& entry : report) {
            const auto diagnostic = entry.toObject();
            if (diagnostic.value("severity").toString() != "info") {
                const auto localized = diagnosticText(diagnostic.value("code").toString(),
                    diagnostic.value("context").toString(),diagnostic.value("message").toString());
                if (!messages.contains(localized)) messages.push_back(localized);
            }
        }
        if (compatibilityStatus=="partial") {
            messages.prepend(tr("%1 unsupported settings were omitted. Review the project before printing.").arg(ignoredSettings.size()));
        }
        if (!messages.isEmpty()) NotificationManager::instance()->showWarning(
            compatibilityStatus=="partial" ? tr("3MF opened with unsupported settings omitted")
                : status == "succeeded" ? tr("3MF opened with diagnostics") : tr("3MF import"), messages.join("\n"));
    }
    m_completion.insert("success",status=="succeeded"); m_completion.insert("committed",status=="succeeded");
    m_completion.insert("cancelled",status=="cancelled"); m_completion.insert("status",status);
    m_completion.insert("requestId",m_requestId); m_completion.insert("intent",observedIntent);
    m_completion.insert("compatibilityStatus",compatibilityStatus); m_completion.insert("ignoredSettings",ignoredSettings.toVariantList());
    m_completion.insert("configurationDisposition", status=="succeeded" && m_candidate.load_config ? "project" :
        status=="succeeded" && m_candidate.configuration_changed ? "palette" : "preserved");
    m_completion.insert("diagnostics",report.toVariantList()); m_completion.insert("errorMessage",message);
    if (m_context) m_context->setResult(m_completion);
    if (getState() == State::Active && !m_resuming) {
        completeInvocation(m_context,m_completion);
        setActive(false);
    }
}
void ProjectImportHandler::onCleanup() {
    closeDecision();
    cancelPendingRead();
    if (runtime().busy && runtime().activeRequest == m_requestId) finish("cancelled","project.cancelled",tr("Project import cancelled."));
    m_candidate = {};
    m_restoredPlateNames.clear();
}

const QHash<QString,QVariantMap>& ProjectControlHandler::aiDescriptorTable() const {
    static const QHash<QString,QVariantMap> descriptors{
        {"project.cancel",makeDescriptor("project.cancel","Cancel Project Import","Cancel the current project preparation or decision.","write",makeInputSchema({}),{"project","cancel"})},
        {"plate.add",makeDescriptor("plate.add","Add Print Plate","Add an empty print plate using the requested plate's template.","write",
            makeInputSchema({{"printBedId","string",true}}),{"plate","add"})},
        {"plate.delete",makeDescriptor("plate.delete","Delete Print Plate","Delete an empty print plate from a multi-plate project.","write",
            makeInputSchema({{"printBedId","string",true}}),{"plate","delete"})},
        {"plate.rename",makeDescriptor("plate.rename","Rename Print Plate","Change the name of the specified print plate.","write",
            makeInputSchema({{"printBedId","string",true},{"name","string",true}}),{"plate","rename"})},
        {"plate.move_to_front",makeDescriptor("plate.move_to_front","Move Print Plate to Front","Move the specified print plate to the first position.","write",
            makeInputSchema({{"printBedId","string",true}}),{"plate","move"})},
        {"model.autoOrient",makeDescriptor("model.autoOrient","Auto Orient Print Plate","Orient the printable models on the specified print plate.","write",
            makeInputSchema({{"printBedId","string",true}}),{"plate","orient"})},
        {"plate.activate",makeDescriptor("plate.activate","Activate Print Plate","Select an existing project print plate.","write",
            makeInputSchema({{"printBedId","number",true}}),{"plate","select"})}};
    return descriptors;
}
void ProjectControlHandler::onEnter(std::shared_ptr<ActionContext> context) {
    StandardActionHandler::onEnter(context); setActive(false);
    try {
        if (context->getActionCode()=="project.cancel") {
            if (runtime().importer && runtime().busy) runtime().importer->cancelImport();
            context->setResult(QVariantMap{{"cancelRequested",true}}); return;
        }
        if (runtime().busy) throw std::runtime_error("Project import has not reached its terminal published state");
        if (context->getActionCode() == QStringLiteral("printer.switch")) {
            using Status = SliceSettingsBridge::PrinterSwitchStatus;
            // The Bridge owns preparation and commit; retain only this invocation's context.
            // Middleware admission must not emit Journal completion before that commit.
            context->deferCompletionEvent();
            const auto complete = [context](Status outcome, const QString& error) {
                context->setResult(QVariantMap{
                    {"pending", outcome == Status::Pending},
                    {"unchanged", outcome == Status::Unchanged},
                    {"cancelled", outcome == Status::Cancelled}});
                if (outcome == Status::Failed)
                    context->setError(ActionErrorCode::ContractValidation,
                        error.isEmpty() ? tr("Could not apply machine configuration") : error);
                if (outcome != Status::Pending && outcome != Status::Unchanged)
                    context->reportCompletion(outcome == Status::Committed, outcome == Status::Cancelled);
            };
            const auto params = context->getParams();
            const auto status = SliceSettingsBridge::instance()->requestPrinterSwitch(
                params.value("modelId").toString(), params.value("variantId").toString(),
                params.value("bedType").toString(), params.value("printerPresetId").toString(), complete);
            complete(status, {});
            return;
        }
        if (context->getActionCode()=="plate.add") {
            context->setResult(addPrintBed(context->getParams().value("printBedId")));
            return;
        }
        if (context->getActionCode()=="plate.delete") {
            context->setResult(deletePrintBed(requiredPrintBedId(context->getParams().value("printBedId"))));
            return;
        }
        if (context->getActionCode()=="plate.move_to_front") {
            context->setResult(movePrintBedToFront(context->getParams().value("printBedId")));
            return;
        }
        if (context->getActionCode()=="model.autoOrient") {
            context->setResult(autoOrientPrintBed(context->getParams().value("printBedId")));
            return;
        }
        if (context->getActionCode()=="plate.toggle_lock") {
            context->setResult(togglePrintBedLock(context->getParams().value("printBedId")));
            return;
        }
        if (context->getActionCode()=="plate.rename") {
            const auto params = context->getParams();
            context->setResult(renamePrintBed(params.value("printBedId"), params.value("name")));
            return;
        }
        if (context->getActionCode()=="plate.activate") {
            const auto params = context->getParams();
            const auto id = params.value("printBedId").toULongLong();
            const DBInstanceID bedId(id);
            if (!ModelCreationUtil::resolvePrintBed(params.value("printBedId", 0)))
                throw std::runtime_error("The requested print plate does not exist");
            if (TaskStateNotifier::instance()->isBusy())
                throw std::runtime_error("Wait for the current task before switching print plates");
            const auto config = documentConfig();
            if (config->getActivePrintBedDBId() != bedId) {
                auto* preview = SlicingPreviewBridge::instance();
                const auto output = preview->currentOutput();
                if (output && output->sourceScope != GPlatform::ToolpathPreviewSourceScope::ImportedGCode &&
                    output->printBedId != bedId) {
                    preview->clearAllToolpathPreviews();
                }
                TransientUpdateGuard derived;
                config->setActivePrintBedDBId(bedId);
            }
            SelectionBridge::instance()->clearSelection();
            context->setResult(QVariantMap{{"printBedId",QString::number(id)}}); return;
        }
    } catch (const std::exception& error) {
        if (context->getActionCode() == "plate.delete")
            rejectPrintBedDeletion(*context, error);
        else
            context->setError(ActionErrorCode::ContractValidation, QString::fromUtf8(error.what()));
    }
}
