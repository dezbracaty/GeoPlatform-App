#pragma once

#include <AppRendererBackend.hpp>
#include <RendererRole.hpp>
#include <QObject>
#include <QString>
#include <memory>

namespace GeoPlatform::Rendering {
const QString& registerAppRendererFactories();
void registerAppRendering();
std::unique_ptr<QObject> createAppVtkAntialiasingPreferences();
AppPickEligibility appPickEligibility();
QString appRendererBackendId(RendererRole role);
ViewportFactory makeAppViewportFactory(QString backendId,
    std::shared_ptr<IDocumentReadView> document,
    AppPickEligibility eligibility = appPickEligibility());
}
