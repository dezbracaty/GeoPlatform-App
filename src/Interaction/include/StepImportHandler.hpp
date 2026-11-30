#pragma once

#include "StandardBackgroundHandler.hpp"

#include <BaseID.hpp>
#include <memory>

class StepImportHandler final : public StandardBackgroundHandler {
    Q_OBJECT
public:
    explicit StepImportHandler(QObject* parent = nullptr);
    ~StepImportHandler() override;

    static QString pendingInvocation();
    static bool cancel(const QString& invocationId);

protected:
    bool onInitialize() override;
    void onBackgroundStarted() override;
    void onBackgroundCompleted() override;
    void onCleanup() override;
    QVariant getCompletionResult() const override;
    QString getTaskDescription() const override;

private:
    struct Operation;
    void fail(QString error, bool recoveryRequired = false);
    std::unique_ptr<Operation> m_operation;
};
