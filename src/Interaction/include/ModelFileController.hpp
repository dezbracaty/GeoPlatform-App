#pragma once
#include <QObject>
#include <QVariantList>
#include <QQmlEngine>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <optional>

// UI projection and current editable-project location. Geometry remains in DB;
// writing and its terminal result belong to ModelFileExportHandler.
class ModelFileController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString projectFile READ projectFile NOTIFY projectFileChanged)
    Q_PROPERTY(bool canExportSelection READ canExportSelection NOTIFY capabilitiesChanged)
    Q_PROPERTY(bool canSaveProject READ canSaveProject NOTIFY capabilitiesChanged)
    Q_PROPERTY(bool canExportPlate READ canExportPlate NOTIFY capabilitiesChanged)
public:
    static ModelFileController* instance();
    static ModelFileController* create(QQmlEngine*, QJSEngine*);
    QString projectFile() const;
    bool canExportSelection() const;
    bool canExportPlate() const;
    bool canSaveProject() const;
    Q_INVOKABLE QVariantList exportTargets(const QString& scope) const;
    void setProjectPath(const QString& path);
    Q_INVOKABLE QVariantMap importLocal(const QString& action, const QVariantMap& parameters);
    Q_INVOKABLE QVariantMap importFromUi(const QString& action, const QVariantMap& parameters);
signals:
    void projectFileChanged();
    void capabilitiesChanged();
    void localImportCompleted(const QString& requestId, const QVariantMap& outcome);
    void stepImportCompleted(const QVariantMap& outcome);
private slots:
    void resolveStepOptions(const QVariant& decision);
private:
    ModelFileController();
    QVariantMap dispatchImport(const QString& action, const QVariantMap& parameters);
    struct DeferredOpen {
        QString action;
        QVariantMap parameters;
        QString waitingFor;
        QString requestId;
    };
    std::optional<DeferredOpen> m_deferredOpen;
    struct StepConfirmation {
        QPointer<QObject> dialog;
        QString requestId;
        QVariantMap parameters;
        std::uint64_t generation;
    };
    std::optional<StepConfirmation> m_stepConfirmation;
    QHash<QString, QString> m_deferredInvocations;
    QSet<QString> m_localStepInvocations;
    QString m_projectPath;
};
