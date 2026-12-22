#pragma once

#include <PrintBedPlacementUtil.hpp>
#include <RendererRole.hpp>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>
#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <optional>

namespace PrintBedToolbar {

inline bool enabledForRole(GeoPlatform::Rendering::RendererRole role) {
    using namespace GeoPlatform::Rendering;
    return supportsRendererRole(RendererRoleSets::Prepare, role);
}

enum class Button { Add, Delete, Orient, Lock, EditName, MoveFront };
struct Slot {
    Button button;
    const char* imageResource;
};

inline constexpr std::array buttonSlots{
    Slot{Button::Add, ":/qt/qml/GeoPlatform/res/images/print-bed-add.svg"},
    Slot{Button::Delete, ":/qt/qml/GeoPlatform/res/images/print-bed-delete.svg"},
    Slot{Button::Orient, ":/qt/qml/GeoPlatform/res/images/print-bed-orient.svg"},
    Slot{Button::Lock, ":/qt/qml/GeoPlatform/res/images/print-bed-lock.svg"},
    Slot{Button::EditName, ":/qt/qml/GeoPlatform/res/images/print-bed-edit-name.svg"},
    Slot{Button::MoveFront, ":/qt/qml/GeoPlatform/res/images/print-bed-move-front.svg"}
};
inline constexpr char lockedIconResource[] = ":/qt/qml/GeoPlatform/res/images/print-bed-locked.svg";

struct Target {
    DBInstanceID bed;
    Button button;

    bool operator==(const Target&) const = default;
};

namespace Detail {
inline std::mutex hoverMutex;
inline std::map<DBInstanceID, Target> hoveredByView;
}

inline void setHover(DBInstanceID viewId, std::optional<Target> target) {
    if (!viewId.isValid()) return;
    const std::lock_guard lock(Detail::hoverMutex);
    const auto previous = Detail::hoveredByView.find(viewId);
    if (!target) {
        if (previous != Detail::hoveredByView.end()) Detail::hoveredByView.erase(previous);
    } else if (previous == Detail::hoveredByView.end() || previous->second != *target) {
        Detail::hoveredByView.insert_or_assign(viewId, *target);
    }
}

inline std::optional<Target> hoverForView(DBInstanceID viewId) {
    const std::lock_guard lock(Detail::hoverMutex);
    const auto found = Detail::hoveredByView.find(viewId);
    if (found == Detail::hoveredByView.end()) return {};
    return found->second;
}

inline bool tiePrecedes(const Target& a, const Target& b) {
    return a.bed == b.bed ? a.button < b.button : a.bed < b.bed;
}

using Quad = std::array<Vector3, 4>;

inline std::optional<std::array<Quad, buttonSlots.size()>> geometry(const PrintBedDB& bed) {
    if (!bed.getTemplateDB()) return {};
    Vector3 offset;
    try {
        offset = PrintBedPlacementUtil::sceneOffset(bed);
    } catch (const std::invalid_argument&) {
        return {};
    }

    constexpr float buttonSize = 13.0f;
    constexpr float gap = 4.0f;
    constexpr float margin = 8.0f;
    constexpr float outsideGap = 6.0f;
    constexpr float totalHeight = buttonSlots.size() * buttonSize + (buttonSlots.size() - 1) * gap;
    const auto center = bed.getCenter() + offset;
    const float height = bed.getHeight();
    const float usableHeight = std::max(0.0f, height - 2.0f * margin);
    const float top = center.y + height * 0.5f - margin
        - std::max(0.0f, usableHeight - totalHeight) * 0.5f;
    const float x0 = center.x + bed.getWidth() * 0.5f + outsideGap;
    const float x1 = x0 + buttonSize;
    const float z = bed.getOrigin().z + offset.z + 0.42f;

    std::array<Quad, buttonSlots.size()> quads;
    for (std::size_t i = 0; i < quads.size(); ++i) {
        const float y1 = top - i * (buttonSize + gap);
        const float y0 = y1 - buttonSize;
        quads[i] = {Vector3(x0, y0, z), Vector3(x1, y0, z), Vector3(x1, y1, z), Vector3(x0, y1, z)};
    }
    return quads;
}

inline const QImage& icon(Button button, bool hovered = false, bool locked = false) {
    static const auto images = [] {
        const auto rasterize = [](const QByteArray& source) -> QImage {
            QSvgRenderer svg(source);
            if (!svg.isValid()) return {};
            QImage image(64, 64, QImage::Format_RGBA8888);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            painter.setRenderHint(QPainter::Antialiasing);
            svg.render(&painter);
            painter.end();
            return image;
        };
        const auto load = [&](const char* resource) -> std::array<QImage, 2> {
            QFile file(QString::fromLatin1(resource));
            if (!file.open(QIODevice::ReadOnly)) return {};
            auto source = file.readAll();
            // The assets use the original texture row order, with the first
            // row uploaded at VTK v=0 and sampled at the same v by covers().
            auto normal = rasterize(source);
            // Recolor the SVG without changing its geometry or opacity.
            source.replace("#fafafa", "#007acc");
            source.replace("#787e84", "#007acc");
            source.replace("#2a2d30", "#ffffff");
            return {std::move(normal), rasterize(source)};
        };
        std::array<std::array<QImage, 2>, buttonSlots.size() + 1> result;
        for (std::size_t i = 0; i < buttonSlots.size(); ++i)
            result[i] = load(buttonSlots[i].imageResource);
        result.back() = load(lockedIconResource);
        return result;
    }();
    const auto index = locked && button == Button::Lock ? buttonSlots.size() : static_cast<std::size_t>(button);
    return images[index][hovered];
}

inline bool covers(Button button, float u, float v, bool locked = false) {
    if (!(u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f)) return false;
    const auto& image = icon(button, false, locked);
    if (image.isNull()) return false;
    // The existing texture is edge-clamped and uses linear filtering.
    const auto x = std::clamp(u * image.width() - 0.5f, 0.0f, float(image.width() - 1));
    const auto y = std::clamp(v * image.height() - 0.5f, 0.0f, float(image.height() - 1));
    const auto x0 = int(x), y0 = int(y);
    const auto x1 = std::min(x0 + 1, image.width() - 1), y1 = std::min(y0 + 1, image.height() - 1);
    return qAlpha(image.pixel(x0, y0)) || (x > x0 && qAlpha(image.pixel(x1, y0))) ||
        (y > y0 && qAlpha(image.pixel(x0, y1))) ||
        (x > x0 && y > y0 && qAlpha(image.pixel(x1, y1)));
}
} // namespace PrintBedToolbar
