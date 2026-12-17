#pragma once

#include "Vec2F.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

// All coordinates are logical points. Platform adapters provide the pixel scale.
class TwoFingerTiltGesture {
  public:
    using Points = std::array<Vec2F, 2>;
    enum class Mode { Pending, Combined, Tilt, Transform };
    Points start, transformPoints;
    Mode mode = Mode::Pending;
    bool hasTilt = false;
    std::optional<float> tiltDelta;

    explicit TwoFingerTiltGesture(Points points)
        : start(points)
        , transformPoints(points)
        , lastY((points[0].y + points[1].y) / 2)
        , lastForwardedY(lastY) {}

    Mode update(const Points &points) {
        tiltDelta.reset();
        for (const auto &pair : {start, points}) {
            for (const auto &p : pair) {
                if (!std::isfinite(p.x) || !std::isfinite(p.y))
                    return Mode::Pending;
            }
        }
        const float y = (points[0].y + points[1].y) / 2;
        if (mode == Mode::Tilt) {
            tiltDelta = y - lastY;
            lastY = y;
            return mode;
        }
        const auto transform = [&] {
            transformPoints = points;
            for (auto &p : transformPoints)
                p.y -= panYOffset;
        };
        if (mode == Mode::Transform) {
            transform();
            return mode;
        }
        const float dx0 = points[0].x - start[0].x, dx1 = points[1].x - start[1].x;
        const float dy0 = points[0].y - start[0].y, dy1 = points[1].y - start[1].y;
        const float dx = (dx0 + dx1) / 2, dy = (dy0 + dy1) / 2;
        const float relativeMotion = std::hypot(dx1 - dx0, dy1 - dy0) / 2;
        const bool verticalIntent = std::abs(dy) >= 8 && std::abs(dy) >= std::abs(dx) * 1.5f && dy0 * dy1 > 0 &&
                                    std::min(std::abs(dy0), std::abs(dy1)) >= 4;
        if (verticalIntent && std::abs(dy) >= 24 && std::abs(dy) >= relativeMotion * 2 && std::abs(dy) >= std::abs(dx) * 2) {
            mode = Mode::Tilt;
            tiltDelta = hasTilt ? y - lastY : 0;
            hasTilt = true;
            lastY = y;
            return mode;
        }
        if ((relativeMotion >= 18 && relativeMotion >= std::abs(dy) * 2) ||
            (std::abs(dx) >= 24 && std::abs(dx) >= std::abs(dy) * 2)) {
            mode = Mode::Transform;
            transform();
            return mode;
        }
        hasTransform = hasTransform || relativeMotion >= 4;
        if (!verticalIntent && !hasTilt && !hasTransform && std::abs(dx) < 8)
            return Mode::Pending;
        mode = Mode::Combined;
        if (verticalIntent || hasTilt) {
            if (hasTilt) {
                tiltDelta = y - lastY;
                panYOffset += y - lastY;
            } else {
                hasTilt = true;
                tiltDelta = 0;
                panYOffset = y - lastForwardedY;
            }
        }
        lastY = y;
        lastForwardedY = y - panYOffset;
        if (hasTransform)
            transform();
        else {
            const float x = (points[0].x + points[1].x) / 2;
            const float initialX = (start[0].x + start[1].x) / 2, initialY = (start[0].y + start[1].y) / 2;
            for (int i = 0; i < 2; ++i)
                transformPoints[i] = Vec2F(x + start[i].x - initialX, lastForwardedY + start[i].y - initialY);
        }
        return mode;
    }

  private:
    bool hasTransform = false;
    float lastY, lastForwardedY, panYOffset = 0;
};
