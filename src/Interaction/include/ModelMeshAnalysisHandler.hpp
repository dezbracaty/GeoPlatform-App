#pragma once

#include "StandardActionHandler.hpp"

class ModelMeshAnalysisHandler final : public StandardActionHandler {
    Q_OBJECT

public:
    bool supportsEnvironment(const QString& environment) const override;
    void onEnter(std::shared_ptr<ActionContext> context) override;
};
