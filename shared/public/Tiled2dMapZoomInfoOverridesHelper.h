#pragma once

#include "Tiled2dMapZoomInfo.h"
#include "Tiled2dMapZoomInfoOverrides.h"

class Tiled2dMapZoomInfoOverridesHelper {
public:
    static Tiled2dMapZoomInfo apply(const Tiled2dMapZoomInfo& zoomInfo, const std::optional<Tiled2dMapZoomInfoOverrides> &overrides) {
        if (overrides) {
            return apply(zoomInfo, *overrides);
        }
        return zoomInfo;
    }

    static Tiled2dMapZoomInfo apply(const Tiled2dMapZoomInfo& zoomInfo, const Tiled2dMapZoomInfoOverrides &overrides) {
        return Tiled2dMapZoomInfo(
            overrides.zoomLevelScaleFactor.value_or(zoomInfo.zoomLevelScaleFactor),
            overrides.numDrawPreviousLayers.value_or(zoomInfo.numDrawPreviousLayers),
            overrides.numDrawPreviousOrLaterTLayers.value_or(zoomInfo.numDrawPreviousOrLaterTLayers),
            overrides.adaptScaleToScreen.value_or(zoomInfo.adaptScaleToScreen),
            overrides.maskTile.value_or(zoomInfo.maskTile),
            overrides.underzoom.value_or(zoomInfo.underzoom),
            overrides.overzoom.value_or(zoomInfo.overzoom)
        );
    }
};
