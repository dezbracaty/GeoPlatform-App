#include <PickService.hpp>

#include <QCoreApplication>

#include <cmath>
#include <memory>
#include <vector>

using namespace GeoPlatform::Rendering;

namespace {

class FakePickCapability final : public IRenderPickCapability {
public:
    explicit FakePickCapability(
        PickFeatures features = pickFeature(PickFeature::Object) |
            pickFeature(PickFeature::Surface) |
            pickFeature(PickFeature::Primitive))
        : m_features(features) {}

    PickFeatures capabilities() const noexcept override {
        return m_features;
    }

    void requestPick(const RenderPickRequest& request) override {
        requests.push_back(request);
    }

    void cancelPick(std::uint64_t requestId) override {
        cancellations.push_back(requestId);
    }

    void complete(std::uint64_t requestId,
                  DBInstanceID viewId,
                  PickStatus status,
                  DBInstanceID objectId = INVALID_DB_ID) {
        RenderPickResult result;
        result.requestId = requestId;
        result.windowId = viewId;
        result.status = status;
        result.payload.objectId = objectId;
        emit pickCompleted(result);
    }

    std::vector<RenderPickRequest> requests;
    std::vector<std::uint64_t> cancellations;

private:
    PickFeatures m_features;
};

void drainEvents() {
    for (int i = 0; i < 3; ++i) {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents();
    }
}

bool near(double actual, double expected) {
    return std::abs(actual - expected) < 1e-9;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    PickService service;
    auto firstCapability = std::make_shared<FakePickCapability>();
    auto secondViewCapability = std::make_shared<FakePickCapability>();
    const DBInstanceID firstView(101);
    const DBInstanceID secondView(102);

    RenderViewAttachment attachment;
    attachment.viewId = firstView;
    attachment.generation = 1;
    attachment.logicalSize = QSizeF(200.0, 100.0);
    attachment.pickCapability = firstCapability;
    service.attachRenderView(std::move(attachment));
    RenderViewAttachment secondAttachment;
    secondAttachment.viewId = secondView;
    secondAttachment.generation = 1;
    secondAttachment.logicalSize = QSizeF(100.0, 200.0);
    secondAttachment.pickCapability = secondViewCapability;
    service.attachRenderView(std::move(secondAttachment));

    std::vector<PickSnapshot> completions;
    QObject::connect(&service, &PickService::pickCompleted,
                     [&completions](const PickSnapshot& snapshot) {
                         completions.push_back(snapshot);
                     });

    if (!service.supportsFeature(firstView, PickFeature::Primitive) ||
        service.supportsFeature(firstView, PickFeature::SubTarget)) {
        return 1;
    }

    const auto first = service.requestForView(
        firstView, QPoint(50, 25), PickChannel::Hover, PickDetail::Object,
        PickDelivery::LatestOnly);
    const auto second = service.requestForView(
        firstView, QPoint(60, 30), PickChannel::Hover, PickDetail::Object,
        PickDelivery::LatestOnly);
    const auto otherView = service.requestForView(
        secondView, QPoint(25, 50), PickChannel::Hover, PickDetail::Object,
        PickDelivery::LatestOnly);
    if (first == 0 || second == 0 || first == second ||
        otherView == 0 || firstCapability->requests.size() != 2 ||
        secondViewCapability->requests.size() != 1 ||
        firstCapability->cancellations !=
            std::vector<std::uint64_t>{first} ||
        !near(firstCapability->requests.back().normalizedPosition.x(), 0.3) ||
        !near(firstCapability->requests.back().normalizedPosition.y(), 0.3) ||
        !near(secondViewCapability->requests.back().normalizedPosition.x(), 0.25) ||
        !near(secondViewCapability->requests.back().normalizedPosition.y(), 0.25)) {
        return 2;
    }

    firstCapability->complete(first, firstView, PickStatus::Hit,
                              DBInstanceID(201));
    firstCapability->complete(second, firstView, PickStatus::Hit,
                              DBInstanceID(202));
    secondViewCapability->complete(otherView, secondView, PickStatus::Hit,
                                   DBInstanceID(302));
    drainEvents();
    if (completions.size() != 2 || completions.front().requestId != second ||
        completions.front().result.objectId != DBInstanceID(202) ||
        completions.back().requestId != otherView ||
        completions.back().viewId != secondView) {
        return 3;
    }

    const auto exact = service.cachedForView(
        firstView, PickChannel::Hover, PickDetail::Object, QPoint(60, 30));
    const auto wrongPosition = service.cachedForView(
        firstView, PickChannel::Hover, PickDetail::Object, QPoint(61, 30));
    const auto wrongChannel = service.latestForView(
        firstView, PickChannel::Click, PickDetail::Object);
    const auto otherCache = service.cachedForView(
        secondView, PickChannel::Hover, PickDetail::Object, QPoint(25, 50));
    if (!exact || exact->requestId != second || wrongPosition || wrongChannel ||
        !otherCache || otherCache->requestId != otherView) {
        return 4;
    }

    const auto requestCount = firstCapability->requests.size();
    if (service.requestForView(firstView, QPoint(-1, 0), PickChannel::Hover,
                               PickDetail::Object) != 0 ||
        service.requestForView(firstView, QPoint(200, 0), PickChannel::Hover,
                               PickDetail::Object) != 0 ||
        service.requestForView(firstView, QPoint(0, 100), PickChannel::Hover,
                               PickDetail::Object) != 0 ||
        firstCapability->requests.size() != requestCount) {
        return 5;
    }

    const auto beforeResize = service.requestForView(
        firstView, QPoint(70, 35), PickChannel::Cell,
        PickDetail::Primitive);
    service.updateRenderViewSize(firstView, 1, QSizeF(400.0, 200.0));
    if (firstCapability->cancellations.back() != beforeResize ||
        service.latestForView(firstView, PickChannel::Hover,
                              PickDetail::Object)) {
        return 6;
    }
    const auto completionCountBeforeOldResult = completions.size();
    firstCapability->complete(beforeResize, firstView, PickStatus::Hit,
                              DBInstanceID(203));
    drainEvents();
    if (completions.size() != completionCountBeforeOldResult) {
        return 7;
    }

    const auto afterResize = service.requestForView(
        firstView, QPoint(100, 50), PickChannel::Hover, PickDetail::Object);
    if (afterResize == 0 ||
        !near(firstCapability->requests.back().normalizedPosition.x(), 0.25) ||
        !near(firstCapability->requests.back().normalizedPosition.y(), 0.25)) {
        return 8;
    }

    auto replacement = std::make_shared<FakePickCapability>();
    RenderViewAttachment replacementAttachment;
    replacementAttachment.viewId = firstView;
    replacementAttachment.generation = 2;
    replacementAttachment.logicalSize = QSizeF(400.0, 200.0);
    replacementAttachment.pickCapability = replacement;
    service.attachRenderView(std::move(replacementAttachment));
    if (firstCapability->cancellations.back() != afterResize) {
        return 9;
    }
    firstCapability->complete(afterResize, firstView, PickStatus::Hit,
                              DBInstanceID(204));
    drainEvents();
    if (completions.size() != completionCountBeforeOldResult) {
        return 10;
    }

    const auto cancelled = service.requestForView(
        firstView, QPoint(120, 60), PickChannel::Click, PickDetail::Object);
    service.cancel(cancelled);
    replacement->complete(cancelled, firstView, PickStatus::Hit,
                          DBInstanceID(205));
    drainEvents();
    if (replacement->cancellations !=
            std::vector<std::uint64_t>{cancelled} ||
        completions.size() != completionCountBeforeOldResult) {
        return 11;
    }

    auto objectOnly = std::make_shared<FakePickCapability>(
        pickFeature(PickFeature::Object));
    RenderViewAttachment limitedAttachment;
    limitedAttachment.viewId = DBInstanceID(103);
    limitedAttachment.generation = 1;
    limitedAttachment.logicalSize = QSizeF(100.0, 100.0);
    limitedAttachment.pickCapability = objectOnly;
    service.attachRenderView(std::move(limitedAttachment));
    const auto unsupportedDetail = service.requestForView(
        DBInstanceID(103), QPoint(10, 10), PickChannel::Cell,
        PickDetail::Primitive);
    if (unsupportedDetail == 0 || !objectOnly->requests.empty()) {
        return 12;
    }
    drainEvents();
    if (completions.size() != completionCountBeforeOldResult + 1 ||
        completions.back().requestId != unsupportedDetail ||
        completions.back().status != PickStatus::Unsupported) {
        return 13;
    }

    RenderViewAttachment noCapabilityAttachment;
    noCapabilityAttachment.viewId = DBInstanceID(104);
    noCapabilityAttachment.generation = 1;
    noCapabilityAttachment.logicalSize = QSizeF(100.0, 100.0);
    service.attachRenderView(std::move(noCapabilityAttachment));
    const auto unsupportedFirst = service.requestForView(
        DBInstanceID(104), QPoint(20, 20), PickChannel::Hover,
        PickDetail::Object, PickDelivery::LatestOnly);
    const auto unsupportedLatest = service.requestForView(
        DBInstanceID(104), QPoint(21, 20), PickChannel::Hover,
        PickDetail::Object, PickDelivery::LatestOnly);
    drainEvents();
    if (unsupportedFirst == 0 || unsupportedLatest == 0 ||
        completions.size() != completionCountBeforeOldResult + 2 ||
        completions.back().requestId != unsupportedLatest ||
        completions.back().status != PickStatus::Unsupported) {
        return 14;
    }

    const auto detachPending = service.requestForView(
        firstView, QPoint(100, 50), PickChannel::Cell,
        PickDetail::Primitive);
    service.detachRenderView(firstView, 2);
    if (replacement->cancellations.back() != detachPending ||
        service.latestForView(firstView, PickChannel::Hover,
                              PickDetail::Object)) {
        return 15;
    }
    replacement->complete(detachPending, firstView, PickStatus::Hit,
                          DBInstanceID(206));
    drainEvents();
    return completions.size() == completionCountBeforeOldResult + 2 ? 0 : 16;
}
