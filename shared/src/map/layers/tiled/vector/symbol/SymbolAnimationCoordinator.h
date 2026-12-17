/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "AnimationInterpolator.h"
#include "Tiled2dMapTileInfo.h"
#include "Vec2D.h"
#include <algorithm>
#include <atomic>
#include <optional>

class SymbolAnimationCoordinator {
public:
    SymbolAnimationCoordinator(const Vec2D &coordinate,
                               const int zoomIdentifier,
                               const double xTolerance,
                               const double yTolerance,
                               const int64_t animationDuration,
                               const int64_t animationDelay,
                               const InterpolatorFunction easing = InterpolatorFunction::EaseInOut):
    interpolator(easing),
    coordinate(coordinate),
    zoomIdentifier(zoomIdentifier),
    xTolerance(xTolerance),
    yTolerance(yTolerance),
    animationDuration(animationDuration),
    animationDelay(animationDelay){}

    bool isMatching(const Vec2D &coordinate, const int zoomIdentifier) const {
        const double toleranceFactor = 1 << std::max(0, this->zoomIdentifier - zoomIdentifier); // more efficient than: std::max(1.0, std::pow(2, this->zoomIdentifier - zoomIdentifier))
        const double xDistance = std::abs(this->coordinate.x - coordinate.x);
        const double yDistance = std::abs(this->coordinate.y - coordinate.y);
        const bool matching = xDistance <= xTolerance * toleranceFactor && yDistance <= yTolerance * toleranceFactor;
        return matching;
    }

    float getIconAlpha(float targetAlpha, int64_t now) {
        return internalGetAlpha(targetAlpha, now, iconAnimation);
    }

    float getStretchIconAlpha(float targetAlpha, int64_t now) {
        return internalGetAlpha(targetAlpha, now, stretchIconAnimation);
    }

    float getTextAlpha(float targetAlpha, int64_t now) {
        return internalGetAlpha(targetAlpha, now, textAnimation);
    }

    void inheritAlphas(SymbolAnimationCoordinator &other, int64_t now, float factor = 1) {
        const auto inherit = [&](AlphaAnimation &destination, AlphaAnimation &source) {
            const float value = other.internalGetAlpha(source.target, now, source) * factor;
            destination = {value, value, value, std::nullopt};
        };
        inherit(iconAnimation, other.iconAnimation);
        inherit(stretchIconAnimation, other.stretchIconAnimation);
        inherit(textAnimation, other.textAnimation);
    }

    void inheritVisibility(SymbolAnimationCoordinator &other, int64_t now, double iconOpacity, double textOpacity) {
        inheritAlphas(other, now);
        const auto normalize = [&](AlphaAnimation &animation, double opacity) {
            const float value = opacity > 0 ? std::clamp(float(animation.value / opacity), 0.0f, 1.0f)
                                            : other.isColliding() ? 0.0f : 1.0f;
            animation = {value, value, value, std::nullopt};
        };
        normalize(iconAnimation, iconOpacity);
        normalize(stretchIconAnimation, iconOpacity);
        normalize(textAnimation, textOpacity);
    }

    bool isAnimating() {
        if (cacheCount >= usageCount) {
            return false;
            
        }
        if (isIconAnimating() || isStretchIconAnimating() || isTextAnimating()) {
            return true;
        }
        else {
            return false;
        }
    }

    void stopIconAnimation() {
        iconAnimation = {iconAnimation.value, iconAnimation.value, iconAnimation.value, std::nullopt};
    }

    bool isIconAnimating() {
        return iconAnimation.start.has_value();
    }

    bool isTextAnimating() {
        return textAnimation.start.has_value();
    }

    bool isStretchIconAnimating() {
        return stretchIconAnimation.start.has_value();
    }

    bool isUsed() {
        return usageCount > 0;
    }

    int getUsageCount() {
        return usageCount;
    }

    int increaseUsage() {;
        return ++usageCount;
    }

    int decreaseUsage() {
        return --usageCount;
    }

    int increaseCache() {;
        return ++cacheCount;
    }

    int decreaseCache() {
        return --cacheCount;
    }

    std::atomic_flag isOwned = ATOMIC_FLAG_INIT;

    // returns true if the value was changed
    bool setColliding(const bool isColliding) {
        const bool wasChanged = collides != isColliding;
        collides = isColliding;
        return wasChanged;
    }

    bool isColliding() {
        return collides;
    }

    void enableAnimations(bool enabled) {
        animationsEnabled = enabled;
    }

    const Vec2D coordinate;
    const int zoomIdentifier;
private:
    const double xTolerance;
    const double yTolerance;

    struct AlphaAnimation {
        float from = 0;
        float target = 0;
        float value = 0;
        std::optional<int64_t> start;
    };
    AlphaAnimation iconAnimation;
    AlphaAnimation stretchIconAnimation;
    AlphaAnimation textAnimation;

    std::atomic_int usageCount = 0;
    std::atomic_int cacheCount = 0;

    bool collides = true;

    AnimationInterpolator interpolator;

    const int64_t animationDuration;
    const int64_t animationDelay;
    bool animationsEnabled = true;

    float internalGetAlpha(float targetAlpha, int64_t now, AlphaAnimation &animation) {
        if (animationDuration <= 0 || !animationsEnabled) {
            animation = {targetAlpha, targetAlpha, targetAlpha, std::nullopt};
            return targetAlpha;
        }
        // Sample the previous target before retargeting, including when no frame was drawn in between.
        if (animation.start) {
            const double progress = std::clamp(double(now - *animation.start) / animationDuration, 0.0, 1.0);
            animation.value = animation.from + (animation.target - animation.from) * interpolator.interpolate(progress);
            if (progress == 1.0) {
                animation.value = animation.target;
                animation.start.reset();
            }
        }
        if (animation.target != targetAlpha) {
            animation.from = animation.value;
            animation.target = targetAlpha;
            animation.start = animation.value != targetAlpha
                                  ? std::optional<int64_t>(now + std::max<int64_t>(animationDelay, 0))
                                  : std::nullopt;
        }
        return animation.value;
    }
};
