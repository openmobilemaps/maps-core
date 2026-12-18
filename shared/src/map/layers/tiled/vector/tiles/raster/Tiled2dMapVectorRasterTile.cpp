/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include <stdexcept>
#include "Tiled2dMapVectorRasterTile.h"
#include "Tiled2dMapElevationProvider.h"
#include "DateHelper.h"
#include "MapCameraInterface.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "RasterShaderInterface.h"
#include "RenderPass.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "TessellationSettings.h"
#include "TileSphereSubdivision.h"
#include "PolygonCoord.h"
#include "Logger.h"

#include <algorithm>

namespace {
std::shared_ptr<Textured2dLayerObject> createRasterTileObject(const std::weak_ptr<MapInterface> &mapInterface,
                                                              const std::shared_ptr<RasterVectorLayerDescription> &description,
                                                              const Tiled2dMapVersionedTileInfo &tileInfo,
                                                              const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                                              double dpFactor,
                                                              int32_t subdivisionFactor,
                                                              bool isTerrainCapable,
                                                              int32_t displacedSubdivisionFactor,
                                                              bool useSkirtGeometry, const std::shared_ptr<RasterRenderingInterface> &rendering,
                                                              const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig) {
    auto pMapInterface = mapInterface.lock();
    if (!pMapInterface) {
        return nullptr;
    }

    auto graphicsFactory = pMapInterface->getGraphicsObjectFactory();
    bool hardwareTessellationSupported = graphicsFactory->supportsHardwareTessellation();
    std::shared_ptr<RasterShaderInterface> shader;
    if (rendering) {
        // Quad UVs already account for overlap; skirted polygon UVs need shader compensation.
        shader = rendering->createShader(tileInfo.tileInfo.bounds, pMapInterface->is3d(), isTerrainCapable,
                                         hardwareTessellationSupported, useSkirtGeometry,
                                         useSkirtGeometry ? RASTER_TILE_RENDER_OVERLAP_FACTOR : 0.0f);
    } else if (!pMapInterface->is3d()) {
        shader = pMapInterface->getShaderFactory()->createRasterShader();
    } else if (isTerrainCapable) {
        // also for skirted textured polygons: they select their displaced pipeline from this shader
        shader = pMapInterface->getShaderFactory()->createQuadTessellatedDisplacedShader();
    } else if (hardwareTessellationSupported) {
        shader = pMapInterface->getShaderFactory()->createQuadTessellatedShader();
    } else {
        shader = pMapInterface->getShaderFactory()->createUnitSphereRasterShader();
    }

    shader->asShaderProgramInterface()->setBlendMode(rendering ? rendering->getBlendMode() : description->style.getBlendMode(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager)));

    std::shared_ptr<Textured2dLayerObject> tileObject;
    if (useSkirtGeometry) {
        auto texturedPolygon = graphicsFactory->createTexturedPolygon(shader->asShaderProgramInterface());
#ifdef DEBUG
        texturedPolygon->asGraphicsObject()->setDebugLabel(description->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif
        tileObject = std::make_shared<Textured2dLayerObject>(texturedPolygon, shader, pMapInterface, pMapInterface->is3d());
        // full-tile ring so a downward skirt strip is generated around every tile edge
        const auto &b = tileInfo.tileInfo.bounds;
        const auto sys = b.topLeft.systemIdentifier;
        const PolygonCoord tilePolygon({Coord(sys, b.topLeft.x, b.topLeft.y, 0.0),
                                        Coord(sys, b.bottomRight.x, b.topLeft.y, 0.0),
                                        Coord(sys, b.bottomRight.x, b.bottomRight.y, 0.0),
                                        Coord(sys, b.topLeft.x, b.bottomRight.y, 0.0),
                                        Coord(sys, b.topLeft.x, b.topLeft.y, 0.0)},
                                       {});
        tileObject->setPolygons({tilePolygon}, tileInfo.tileInfo.bounds, RASTER_TILE_RENDER_OVERLAP_FACTOR);
    } else {
        std::shared_ptr<Quad2dInterface> quad;
        if (isTerrainCapable) {
            quad = graphicsFactory->createQuadTessellatedDisplaced(shader->asShaderProgramInterface());
        } else if (pMapInterface->is3d() && hardwareTessellationSupported) {
            quad = graphicsFactory->createQuadTessellated(shader->asShaderProgramInterface());
        } else {
            quad = graphicsFactory->createQuad(shader->asShaderProgramInterface());
        }
#ifdef DEBUG
        quad->asGraphicsObject()->setDebugLabel(description->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif
        tileObject = std::make_shared<Textured2dLayerObject>(quad, shader, pMapInterface, pMapInterface->is3d());
        // In 2d the overlap strips of neighboring tiles double-blend while crossfading (alpha < 1) and
        // show up as a grid; the opaque fallback level below covers any hairline gaps instead.
        tileObject->setRectCoord(tileInfo.tileInfo.bounds, pMapInterface->is3d() ? RASTER_TILE_RENDER_OVERLAP_FACTOR : 0.0);
    }

    if  (pMapInterface->is3d()) {
        // displaced tiles need a mesh fine enough to track the elevation raster; a coarser
        // mesh cuts across valleys and buries the draped line geometry, which samples the
        // elevation at a higher resolution
        const int32_t effectiveSubdivisionFactor = isTerrainCapable ? displacedSubdivisionFactor : subdivisionFactor;
        int32_t factor = std::clamp(effectiveSubdivisionFactor + tileInfo.tileInfo.tessellationFactor, 0, 5);
        if (!isTerrainCapable) {
            // Without terrain the mesh only follows the sphere. This can exceed 3 + tessellationFactor:
            // the finest visible tiles of a globe view (z1-z3) need up to 2^5 segments, with fewer the
            // limb and the edges between tiles of different levels show gaps.
            factor = tileSphereSubdivisionFactor(pMapInterface, layerConfig, tileInfo.tileInfo, 5);
        }
        tileObject->setSubdivisionFactor(factor);
    }

    return tileObject;
}

float currentFadeAlpha(float startAlpha, float targetAlpha, int64_t startTimeMillis, int64_t durationMillis, bool &needsInvalidate) {
    if (durationMillis <= 0) {
        return targetAlpha;
    }

    const double progress = std::clamp((DateHelper::currentTimeMillis() - startTimeMillis) / (double)durationMillis, 0.0, 1.0);
    needsInvalidate |= progress < 1.0;
    return startAlpha + (targetAlpha - startAlpha) * progress;
}

}

Tiled2dMapVectorRasterTile::Tiled2dMapVectorRasterTile(const std::weak_ptr<MapInterface> &mapInterface,
                                                       const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                                                       const Tiled2dMapVersionedTileInfo &tileInfo,
                                                       const WeakActor<Tiled2dMapVectorLayerTileCallbackInterface> &tileCallbackInterface,
                                                       const std::shared_ptr<RasterVectorLayerDescription> &description,
                                                       const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                       const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager)
                                                       : Tiled2dMapVectorTile(mapInterface, vectorLayer, tileInfo, description, layerConfig, tileCallbackInterface, featureStateManager),
                                                       usedKeys(description->getUsedKeys()), zoomInfo(layerConfig->getZoomInfo()) {
    isStyleZoomDependant = description->textureLookup.has_value() || usedKeys.containsUsedKey(ValueKeys::ZOOM);
    isStyleStateDependant = usedKeys.isStateDependant();
    auto pMapInterface = mapInterface.lock();
    if (pMapInterface) {
        auto strongVectorLayer = vectorLayer.lock();
        rendering = strongVectorLayer ? strongVectorLayer->getRasterRendering(description->identifier) : nullptr;
        if (rendering && description->textureLookup) throw std::invalid_argument("Custom raster rendering cannot use sprite texture lookup");
        isTerrainCapable = wantsTerrainCapability();
    }

    buildTileObjects();
}

// Terrain-capable geometry (skirted, displaced pipeline, 2^5 segments) only pays off with a terrain
// source. Maps without one get plain tessellated quads; updateTerrainDisplacement rebuilds the tile
// objects when a terrain source is added or removed later.
bool Tiled2dMapVectorRasterTile::wantsTerrainCapability() const {
    const auto map = mapInterface.lock();
    const auto layer = vectorLayer.lock();
    return map && map->is3d() && map->getGraphicsObjectFactory()->supportsHardwareTessellation() &&
           layer && layer->getElevationProvider() != nullptr;
}

void Tiled2dMapVectorRasterTile::buildTileObjects() {
    const auto rasterDescription = std::static_pointer_cast<RasterVectorLayerDescription>(description);
    // Displaced terrain gets skirts (to hide cracks between tiles) only via the textured-polygon
    // setPolygons path; the quad path renders a plain patch. Skirts need hardware tessellation and
    // elevation-draped tessellated polygons, which the GL renderer does not support yet (see
    // Polygon2dTessellatedOpenGl) — so this is Metal-only for now.
    // Over the terrain depth reference of a style background the tile is a quad split into a patch
    // grid that follows the reference (see applyDisplacedSubdivision); skirts are not needed there.
    auto strongVectorLayerForGrid = vectorLayer.lock();
    usesPatchGrid = isTerrainCapable && strongVectorLayerForGrid && strongVectorLayerForGrid->drapesOverTerrainDepth();
    const bool useSkirtGeometry =
#if defined(__APPLE__) && HARDWARE_TESSELLATION_SUPPORTED
        isTerrainCapable && zoomInfo.maskTile && !usesPatchGrid;
#else
        false;
#endif

    tileObject = createRasterTileObject(mapInterface, rasterDescription, tileInfo, featureStateManager, dpFactor, subdivisionFactor, isTerrainCapable, displacedSubdivisionFactor, useSkirtGeometry, rendering, layerConfig);
    if (layerConfig->getCrossfadeDrawPreviousLayers() && layerConfig->getForceDrawPreviousLayers()) {
        overlayTileObject = createRasterTileObject(mapInterface, rasterDescription, tileInfo, featureStateManager, dpFactor, subdivisionFactor, isTerrainCapable, displacedSubdivisionFactor, useSkirtGeometry, rendering, layerConfig);
        if (overlayTileObject) {
            overlayTileObject->getRenderObject()->setHidden(true);
        }
    } else {
        overlayTileObject.reset();
    }

    applyDisplacedSubdivision();

    // The style's terrain-following background writes the terrain depth; displaced tiles then only
    // test against it (with a tolerance for their coarser meshes) so draped layers cannot z-fight.
    if (isTerrainCapable) {
        if (auto strongVectorLayer = vectorLayer.lock(); strongVectorLayer && strongVectorLayer->drapesOverTerrainDepth()) {
            for (const auto &object : {tileObject, overlayTileObject}) {
                if (object) {
                    object->setDrapedDepth(false, DRAPED_RASTER_DEPTH_TOLERANCE_METERS);
                }
            }
        }
    }
}

void Tiled2dMapVectorRasterTile::updateRasterLayerDescription(const std::shared_ptr<VectorLayerDescription> &description,
                                                        const Tiled2dMapVectorTileDataRaster &tileData) {
    Tiled2dMapVectorTile::updateRasterLayerDescription(description, tileData);
    auto rasterDescription = std::static_pointer_cast<RasterVectorLayerDescription>(description);
    isStyleZoomDependant = rasterDescription->textureLookup.has_value() || usedKeys.containsUsedKey(ValueKeys::ZOOM);
    isStyleStateDependant = usedKeys.isStateDependant();
    lastZoom = std::nullopt;
    setRasterTileData(tileData);
}

bool Tiled2dMapVectorRasterTile::update() {
    auto mapInterface = this->mapInterface.lock();
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!mapInterface || !camera) {
        return false;
    }

    const double cameraZoom = camera->getZoom();
    const double currentZoomIdentifier = layerConfig->getZoomIdentifier(cameraZoom);
    const double zoomIdentifier = std::max(currentZoomIdentifier, static_cast<double>(tileInfo.tileInfo.zoomIdentifier));

    auto rasterDescription = std::static_pointer_cast<RasterVectorLayerDescription>(description);
    bool inZoomRange = (rasterDescription->maxZoom >= zoomIdentifier || zoomInfo.overzoom) && (rasterDescription->minZoom <= zoomIdentifier || zoomInfo.underzoom);

    if (inZoomRange != isVisible) {
        isVisible = inZoomRange;
        assert(tileObject);
        tileObject->getRenderObject()->setHidden(!inZoomRange);
        if (overlayTileObject) {
            overlayTileObject->getRenderObject()->setHidden(!inZoomRange);
        }
    }

    if (!inZoomRange) {
        return false;
    }

    bool needsInvalidate = false;
    // Terrain-capable tiles with geometry masks are mutually exclusive: a parent's mesh already has holes
    // wherever ready children render. Applying the ordinary crossfade alpha can therefore make
    // both sides of an LOD transition transparent. This matches the native displaced raster layer,
    // which renders geometry-masked tiles fully opaque and relies on their masks for replacement.
    const bool usesGeometryMask = isTerrainCapable && zoomInfo.maskTile;
    const float zoomLevelAlpha = usesGeometryMask
        ? 1.0f
        : (zoomLevelFadeInfo.useBaseOverlayAlpha
            ? currentFadeAlpha(zoomLevelFadeInfo.baseStartAlpha, zoomLevelFadeInfo.baseTargetAlpha, zoomLevelFadeInfo.startTimeMillis, zoomLevelFadeInfo.durationMillis, needsInvalidate)
            : currentFadeAlpha(zoomLevelFadeInfo.startAlpha, zoomLevelFadeInfo.targetAlpha, zoomLevelFadeInfo.startTimeMillis, zoomLevelFadeInfo.durationMillis, needsInvalidate));
    const float overlayZoomLevelAlpha = usesGeometryMask
        ? 0.0f
        : (zoomLevelFadeInfo.useBaseOverlayAlpha
            ? currentFadeAlpha(zoomLevelFadeInfo.overlayStartAlpha, zoomLevelFadeInfo.overlayTargetAlpha, zoomLevelFadeInfo.startTimeMillis, zoomLevelFadeInfo.durationMillis, needsInvalidate)
            : 0.0f);
    if (needsInvalidate) {
        mapInterface->invalidate();
    }

    lastZoom = zoomIdentifier;
    lastAlpha = alpha;
    lastZoomLevelAlpha = zoomLevelAlpha;
    lastOverlayZoomLevelAlpha = overlayZoomLevelAlpha;

    const EvaluationContext evalContext(zoomIdentifier, dpFactor, nullptr, featureStateManager);
    auto rasterStyle = rasterDescription->style.getRasterStyle(evalContext);
    auto lookupStyle = getTextureLookupStyle(rasterStyle, zoomIdentifier);
    if (rasterDescription->textureLookup && !lookupStyle) {
        tileObject->getRenderObject()->setHidden(true);
        if (overlayTileObject) {
            overlayTileObject->getRenderObject()->setHidden(true);
        }
        lastStyle = std::nullopt;
        lastOverlayStyle = std::nullopt;
        return false;
    }
    if (lookupStyle) {
        rasterStyle = *lookupStyle;
    }
    auto overlayRasterStyle = rasterStyle;
    rasterStyle.opacity *= alpha * zoomLevelAlpha;
    overlayRasterStyle.opacity *= alpha * overlayZoomLevelAlpha;

    if (rasterStyle == lastStyle && (!overlayTileObject || overlayRasterStyle == lastOverlayStyle)) {
        return false;
    }
    tileObject->setStyle(rasterStyle);
    // A fully transparent tile (e.g. raster-opacity 0 at this zoom) must not be drawn at all: in 3d its
    // displaced surface would still write depth and occlude the draped layers above it.
    tileObject->getRenderObject()->setHidden(!inZoomRange || zoomLevelAlpha <= 0.0f || rasterStyle.opacity <= 0.0f);
    lastStyle = rasterStyle;
    if (overlayTileObject) {
        overlayTileObject->setStyle(overlayRasterStyle);
        overlayTileObject->getRenderObject()->setHidden(!inZoomRange || overlayZoomLevelAlpha <= 0.0f ||
                                                        overlayRasterStyle.opacity <= 0.0f);
        lastOverlayStyle = overlayRasterStyle;
    }

    return false;
}

void Tiled2dMapVectorRasterTile::clear() {
    tileObject->getGraphicsObject()->clear();
    if (overlayTileObject) {
        overlayTileObject->getGraphicsObject()->clear();
    }
}

void Tiled2dMapVectorRasterTile::setup() {
    auto mapInterface = this->mapInterface.lock();
    const auto &renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }
    tileObject->getGraphicsObject()->setup(renderingContext);
    if (overlayTileObject) {
        overlayTileObject->getGraphicsObject()->setup(renderingContext);
    }
    if (auto lookup = resolveLookupTexture()) {
        tileObject->loadTextures(renderingContext, tileData, lookup->first);
        if (overlayTileObject) {
            overlayTileObject->loadTextures(renderingContext, tileData, lookup->first);
        }
    } else {
        tileObject->loadTexture(renderingContext, tileData);
        if (overlayTileObject) {
            overlayTileObject->loadTexture(renderingContext, tileData);
        }
    }
    applyElevation();

    update();

    reportReady();
}

void Tiled2dMapVectorRasterTile::reportReady() {
    // The source manager keeps the reported mesh segments to decide whether the tile is draped.
    reportedMeshSegments = getTerrainMeshSegments();
    reportedTerrainDisplacement = terrainDisplacement;
    auto selfActor = WeakActor<Tiled2dMapVectorTile>(mailbox, shared_from_this());
    tileCallbackInterface.message(MFN(&Tiled2dMapVectorLayerTileCallbackInterface::tileIsReady), tileInfo, description->identifier, selfActor);
}

void Tiled2dMapVectorRasterTile::pause() {
    tileObject->getGraphicsObject()->pause();
    if (overlayTileObject) {
        overlayTileObject->getGraphicsObject()->pause();
    }
}

void Tiled2dMapVectorRasterTile::resume() {
    setup();
}

void Tiled2dMapVectorRasterTile::setAlpha(float alpha) {
    Tiled2dMapVectorTile::setAlpha(alpha);
}

float Tiled2dMapVectorRasterTile::getAlpha() {
    return Tiled2dMapVectorTile::getAlpha();
}

void Tiled2dMapVectorRasterTile::setZoomLevelFade(const Tiled2dMapTileFadeInfo &zoomLevelFadeInfo) {
    if (this->zoomLevelFadeInfo == zoomLevelFadeInfo) {
        return;
    }

    this->zoomLevelFadeInfo = zoomLevelFadeInfo;
    lastZoomLevelAlpha = std::nullopt;
    lastOverlayZoomLevelAlpha = std::nullopt;

    auto mapInterface = this->mapInterface.lock();
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapVectorRasterTile::setRasterTileData(const Tiled2dMapVectorTileDataRaster &tileData) {

    if (!mapInterface.lock()) {
        return;
    }

    this->tileData = tileData;

#ifdef __APPLE__
    setupTile(tileData);
#else
    auto selfActor = WeakActor(mailbox, shared_from_this()->weak_from_this());
    selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorRasterTile::setupTile), tileData);
#endif
}

void Tiled2dMapVectorRasterTile::setRasterTileMask(const std::vector<PolygonCoord> &masks) {
    lastRasterTileMasks = masks;
#if defined(__APPLE__) && HARDWARE_TESSELLATION_SUPPORTED
    // the patch-grid quad keeps its full frame and is clipped by the stencil mask of the manager
    if (!isTerrainCapable || !zoomInfo.maskTile || usesPatchGrid) {
        return;
    }
    auto effectiveMasks = masks;
    if (effectiveMasks.empty()) {
        const auto &b = tileInfo.tileInfo.bounds;
        const auto sys = b.topLeft.systemIdentifier;
        effectiveMasks.emplace_back(
            std::vector<Coord>{Coord(sys, b.topLeft.x, b.topLeft.y, 0.0),
                               Coord(sys, b.bottomRight.x, b.topLeft.y, 0.0),
                               Coord(sys, b.bottomRight.x, b.bottomRight.y, 0.0),
                               Coord(sys, b.topLeft.x, b.bottomRight.y, 0.0),
                               Coord(sys, b.topLeft.x, b.topLeft.y, 0.0)},
            std::vector<std::vector<Coord>>{});
    }
    tileObject->setPolygons(effectiveMasks, tileInfo.tileInfo.bounds, RASTER_TILE_RENDER_OVERLAP_FACTOR);
    if (overlayTileObject) {
        overlayTileObject->setPolygons(effectiveMasks, tileInfo.tileInfo.bounds, RASTER_TILE_RENDER_OVERLAP_FACTOR);
    }
    if (const auto map = mapInterface.lock()) {
        // Signal after applying the geometry so offscreen readiness cannot capture an older mask.
        map->invalidate();
    }
#endif
}

void Tiled2dMapVectorRasterTile::setupTile(const Tiled2dMapVectorTileDataRaster tileData) {
    tileObject->removeTexture();
    if (overlayTileObject) {
        overlayTileObject->removeTexture();
    }

    auto mapInterface = this->mapInterface.lock();
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    auto graphicsObject = tileObject->getGraphicsObject();
    if (!graphicsObject->isReady()) {
        graphicsObject->setup(renderingContext);
    }
    if (overlayTileObject) {
        auto overlayGraphicsObject = overlayTileObject->getGraphicsObject();
        if (!overlayGraphicsObject->isReady()) {
            overlayGraphicsObject->setup(renderingContext);
        }
    }

    if (auto lookup = resolveLookupTexture()) {
        tileObject->loadTextures(renderingContext, tileData, lookup->first);
        if (overlayTileObject) {
            overlayTileObject->loadTextures(renderingContext, tileData, lookup->first);
        }
    } else {
        tileObject->loadTexture(renderingContext, tileData);
        if (overlayTileObject) {
            overlayTileObject->loadTexture(renderingContext, tileData);
        }
    }
    applyElevation();

    update();

    reportReady();
}

void Tiled2dMapVectorRasterTile::setSpriteData(const std::string &spriteId,
                                               const std::shared_ptr<SpriteData> &spriteData,
                                               const std::shared_ptr<TextureHolderInterface> &spriteTexture) {
    sprites[spriteId] = {spriteData, spriteTexture};
    auto rasterDescription = std::static_pointer_cast<RasterVectorLayerDescription>(description);
    if (!rasterDescription->textureLookup) {
        return;
    }

    const auto lookupSpriteId = rasterDescription->textureLookup->sprite.sheet.empty() ? "default" : rasterDescription->textureLookup->sprite.sheet;
    if (spriteId != lookupSpriteId) {
        return;
    }

    if (tileData) {
        lastZoom = std::nullopt;
        lastStyle = std::nullopt;
        lastOverlayStyle = std::nullopt;
        setupTile(tileData);
        update();
    }
}

std::optional<std::pair<std::shared_ptr<TextureHolderInterface>, RectD>> Tiled2dMapVectorRasterTile::resolveLookupTexture() {
    auto rasterDescription = std::static_pointer_cast<RasterVectorLayerDescription>(description);
    if (!rasterDescription->textureLookup) {
        return std::nullopt;
    }

    auto spriteId = rasterDescription->textureLookup->sprite.sheet.empty() ? "default" : rasterDescription->textureLookup->sprite.sheet;
    const auto spriteSheet = sprites.find(spriteId);
    if (spriteSheet == sprites.end() || !spriteSheet->second.first || !spriteSheet->second.second) {
        LogWarning << "Unable to find raster lookup sprite sheet " <<= spriteId;
        return std::nullopt;
    }

    const auto &spriteName = rasterDescription->textureLookup->sprite.icon;
    const auto spriteIt = spriteSheet->second.first->sprites.find(spriteName);
    if (spriteIt == spriteSheet->second.first->sprites.end()) {
        LogError << "Unable to find raster lookup sprite " <<= spriteName;
        return std::nullopt;
    }

    const auto &sprite = spriteIt->second;
    const auto &texture = spriteSheet->second.second;
    const double width = std::max(1, sprite.width);
    const double height = std::max(1, sprite.height);
    // Lookup textures are sampled directly in the shader. On Android the backing GPU
    // texture can be padded, so normalize by texture size instead of logical image size.
    const double textureWidth = std::max(1, texture->getTextureWidth());
    const double textureHeight = std::max(1, texture->getTextureHeight());
    const RectD uvRect((sprite.x + 0.5) / textureWidth,
                       (sprite.y + 0.5) / textureHeight,
                       std::max(0.0, width - 1.0) / textureWidth,
                       std::max(0.0, height - 1.0) / textureHeight);
    return std::make_pair(texture, uvRect);
}

std::optional<RasterShaderStyle> Tiled2dMapVectorRasterTile::getTextureLookupStyle(const RasterShaderStyle &baseStyle, double zoomIdentifier) {
    auto rasterDescription = std::static_pointer_cast<RasterVectorLayerDescription>(description);
    if (!rasterDescription->textureLookup) {
        return std::nullopt;
    }

    auto lookup = resolveLookupTexture();
    if (!lookup) {
        return std::nullopt;
    }

    const auto &config = *rasterDescription->textureLookup;
    const double zoomRange = config.zoomMax - config.zoomMin;
    if (zoomRange == 0.0) {
        return std::nullopt;
    }

    const double paletteZoom = config.paletteZoom(zoomIdentifier, tileInfo.tileInfo.zoomIdentifier);
    const double lookupY = std::clamp((paletteZoom - config.zoomMin) / zoomRange, 0.0, 1.0);
    const auto &uv = lookup->second;

    // brightnessMin < 0 is an internal sentinel interpreted by platform raster shaders as texture lookup mode.
    // -1: mono lookup, -2: dual lookup, -3: quad lookup.
    const float lookupMode = config.mode == RasterTextureLookupMode::QUAD
                                 ? -3.0f
                                 : (config.mode == RasterTextureLookupMode::DUAL ? -2.0f : -1.0f);
    return RasterShaderStyle(baseStyle.opacity,
                             lookupMode,
                             (float) uv.x,
                             (float) uv.y,
                             (float) uv.width,
                             (float) uv.height,
                             (float) lookupY);
}

void Tiled2dMapVectorRasterTile::applyDisplacedSubdivision() {
    if (!usesPatchGrid) {
        return;
    }
    auto strongVectorLayer = vectorLayer.lock();
    const auto provider = strongVectorLayer ? strongVectorLayer->getElevationProvider() : nullptr;
    if (!provider) {
        return;
    }
    // one patch of 2^5 segments per zoom level the tile is overzoomed against the finest DEM tiles,
    // so its chords match those of the background tiles built from them (factor 9 = 16 x 16 patches)
    const int32_t overzoom = std::max(0, provider->getFinestZoomIdentifier() - tileInfo.tileInfo.zoomIdentifier);
    // a tile the terrain height field keeps on the sphere needs no grid
    const bool flat = !terrainDisplacement.value_or(false);
    const int32_t factor = flat ? displacedSubdivisionFactor : std::clamp(displacedSubdivisionFactor + overzoom, 0, 9);
    if (factor == appliedSubdivisionFactor) {
        return;
    }
    appliedSubdivisionFactor = factor;
    for (const auto &object : {tileObject, overlayTileObject}) {
        if (object) {
            object->setSubdivisionFactor(factor);
        }
    }
}

int32_t Tiled2dMapVectorRasterTile::getTerrainMeshSegments() const {
    if (usesPatchGrid) return 0;
    if (isTerrainCapable && fixedMeshSegments > 0) return fixedMeshSegments;
    return baseTerrainMeshSegments();
}

int32_t Tiled2dMapVectorRasterTile::baseTerrainMeshSegments() const {
    const auto factor = isTerrainCapable ? displacedSubdivisionFactor : subdivisionFactor;
    return 1 << std::clamp(factor + tileInfo.tileInfo.tessellationFactor, 0, 5);
}

void Tiled2dMapVectorRasterTile::applyFixedMeshSegments(int32_t segments) {
    if (segments == fixedMeshSegments) {
        return;
    }
    fixedMeshSegments = segments;
    const auto factor = static_cast<int32_t>(std::lround(std::log2(std::max(segments, 1))));
    for (const auto &object : {tileObject, overlayTileObject}) {
        if (object) {
            object->setSubdivisionFactor(factor);
        }
    }
}

void Tiled2dMapVectorRasterTile::updateTerrainDisplacement(std::optional<bool> draped) {
    if (const bool terrainCapable = wantsTerrainCapability(); terrainCapable != isTerrainCapable) {
        rebuildTileObjects(terrainCapable);
    }
    if (auto layer = vectorLayer.lock()) {
        if (const auto field = layer->getTerrainHeightField(); field && isTerrainCapable) {
            // Fixed meshes cannot use the adaptive patch-grid criterion. Tiles far coarser than the DEM
            // (a source capped at a low level) refine their mesh until its chords follow the terrain.
            if (!usesPatchGrid) {
                applyFixedMeshSegments(field->fixedMeshSegmentsFor(tileInfo.tileInfo.bounds, baseTerrainMeshSegments(),
                                                                   1 << MAX_FIXED_MESH_SUBDIVISION_FACTOR));
            }
            // The raster tile is the terrain surface: it drapes wherever the DEM covers it, also with a mesh
            // coarser than the DEM (distant tiles at the mesh cap would otherwise vanish), and stays undecided
            // while its DEM is still loading.
            draped = field->rasterDisplacementFor(tileInfo.tileInfo.bounds);
        }
    }
    terrainDisplacement = draped;
    applyDisplacedSubdivision();
    applyElevation();
    if (reportedMeshSegments && (*reportedMeshSegments != getTerrainMeshSegments() ||
                                 (terrainDisplacement && terrainDisplacement != reportedTerrainDisplacement))) {
        // The source manager draws the tile by its reported mesh and drape decision.
        reportReady();
    }
    if (auto layer = vectorLayer.lock()) {
        // Without a background depth reference the tiles occlude each other through their own depth.
        // A tolerance would let skirts and rear surfaces overwrite nearer ground (see
        // Tiled2dMapRasterLayer::applySharedTerrainToTile).
        const bool writesDepth = !layer->drapesOverTerrainDepth();
        const float toleranceMeters = writesDepth ? 0.0f : DRAPED_RASTER_DEPTH_TOLERANCE_METERS;
        for (const auto &object : {tileObject, overlayTileObject}) {
            if (object) object->setDrapedDepth(writesDepth, toleranceMeters);
        }
    }
    if (const auto map = mapInterface.lock()) {
        map->invalidate();
    }
}

void Tiled2dMapVectorRasterTile::rebuildTileObjects(bool terrainCapable) {
    for (const auto &object : {tileObject, overlayTileObject}) {
        if (object) object->getGraphicsObject()->clear();
    }
    isTerrainCapable = terrainCapable;
    appliedSubdivisionFactor = -1;
    fixedMeshSegments = 0;
    terrainDisplacement = std::nullopt;
    buildTileObjects();

    isVisible = true;
    lastZoom = std::nullopt;
    lastStyle = std::nullopt;
    lastOverlayStyle = std::nullopt;
    lastZoomLevelAlpha = std::nullopt;
    lastOverlayZoomLevelAlpha = std::nullopt;
    if (lastRasterTileMasks) {
        setRasterTileMask(*lastRasterTileMasks);
    }
    // Uploads the texture to the new objects and reports them via tileIsReady, so the layer picks up
    // their render objects.
    if (tileData) {
        setupTile(tileData);
    }
}

std::optional<bool> Tiled2dMapVectorRasterTile::getReportedTerrainDisplacement() const {
    return isTerrainCapable ? reportedTerrainDisplacement : std::nullopt;
}

bool Tiled2dMapVectorRasterTile::awaitsTerrainDecision() const {
    if (!isTerrainCapable || reportedTerrainDisplacement) return false;
    const auto layer = vectorLayer.lock();
    const auto field = layer ? layer->getTerrainHeightField() : nullptr;
    return field && field->hasContent();
}

bool Tiled2dMapVectorRasterTile::hasRequiredElevation() const {
    if (!isTerrainCapable) return true;
    if (!terrainDisplacement.has_value()) return false;
    if (reportedMeshSegments && *reportedMeshSegments != getTerrainMeshSegments()) return false;
    // A rebuilt height field can change the mesh and the drape; its refresh may still be queued.
    const auto layer = vectorLayer.lock();
    const auto field = layer ? layer->getTerrainHeightField() : nullptr;
    if (!field) return true;
    const auto &bounds = tileInfo.tileInfo.bounds;
    if (!usesPatchGrid &&
        field->fixedMeshSegmentsFor(bounds, baseTerrainMeshSegments(), 1 << MAX_FIXED_MESH_SUBDIVISION_FACTOR) != getTerrainMeshSegments()) {
        return false;
    }
    const auto current = field->rasterDisplacementFor(bounds);
    return !current.has_value() || *current == *terrainDisplacement;
}

void Tiled2dMapVectorRasterTile::applyElevation() {
    if (!isTerrainCapable) {
        return;
    }
    if (!terrainDisplacement) {
        return;
    }
    for (const auto &object : {tileObject, overlayTileObject}) {
        if (object) {
            object->setTerrainDisplacement(*terrainDisplacement, 0.0f);
        }
    }
}

std::vector<std::shared_ptr<RenderObjectInterface>> Tiled2dMapVectorRasterTile::generateRenderObjects() {
    return {tileObject->getRenderObject()};
}

std::vector<std::pair<int32_t, std::vector<std::shared_ptr<RenderObjectInterface>>>> Tiled2dMapVectorRasterTile::generateRenderObjectGroups() {
    if (overlayTileObject) {
        return {
            {tileInfo.tileInfo.zoomIdentifier, {tileObject->getRenderObject()}},
            {overlayRenderIndexOffset + tileInfo.tileInfo.zoomIdentifier, {overlayTileObject->getRenderObject()}},
        };
    }
    return {{tileInfo.tileInfo.zoomIdentifier, {tileObject->getRenderObject()}}};
}

bool Tiled2dMapVectorRasterTile::performClick(const Coord &coord) {
    return false;
}
