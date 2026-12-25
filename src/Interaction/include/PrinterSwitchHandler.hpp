#pragma once

#include "StandardActionHandler.hpp"
#include "SliceSettingsBridge.hpp"
#include <QPointer>

// One invocation owns preparation, user decisions and the committed terminal result.
class PrinterSwitchHandler final : public StandardActionHandler {
    Q_OBJECT
public:
    explicit PrinterSwitchHandler(QObject* parent = nullptr);
    ~PrinterSwitchHandler() override;
    HandlerType getHandlerType() const override { return HandlerType::Middleware; }
    ActionState onEnter(std::shared_ptr<ActionContext>) override;
    void onExit() override;
private slots:
    void handleDialogInput(QVariant value);
private:
    bool createDialog();
    QPointer<QObject> m_dialog;
    using Status = SliceSettingsBridge::PrinterSwitchStatus;
    Status prepare(const QString&, const QString&, const QString&, const QString&,
                   SliceSettingsBridge::PrinterSwitchCompletion);
    void showPrinterSwitchDecision();
    void resolvePrinterSwitch(const QString&, const QString&);
    QVariantMap printerSwitchPresetNameStatus(const QString&);
    void publishPresentation();
    void consumeResponse();
    QVariantMap m_preset, m_nameStatus;
    QString m_name, m_responseAction, m_responseName;
    int m_confirmation{0};
    bool m_responseQueued{false};
    bool m_confirmOpen{false}, m_nameOpen{false}, m_nameClosing{false}, m_closing{false};
    void finish(Status, const QString& = {});
    void finishMachinePreparation();
    void stop();
    SliceSettingsBridge* m_bridge;
    std::optional<SliceSettingsBridge::PendingPrinterSwitch> m_printerSwitch;
    QFuture<libslicer::PrinterSwitchReview> m_switchReview;
    QString m_switchReviewTask;
};
