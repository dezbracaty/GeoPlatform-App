#pragma once

#include "StandardActionHandler.hpp"

class ModelMeshAnalysisHandler final : public StandardActionHandler {
    Q_OBJECT

public:
    bool supportsEnvironment(const QString& environment) const override;
    ActionState onEnter(std::shared_ptr<ActionContext> context) override;
};
