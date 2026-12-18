/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorBackgroundSubLayer.h"
#include "MapInterface.h"
#include "ColorShaderInterface.h"
#include "MapConfig.h"
#include "RenderPass.h"
#include "RenderObject.h"
#include "SchedulerInterface.h"
#include "LambdaTask.h"
#include "PolygonPatternGroup2dInterface.h"
#include "MapCameraInterface.h"
#include "PolygonGroupShaderInterface.h"
#include "PolygonHelper.h"
#include "Tiled2dMapElevationProvider.h"
#include "TerrainHeightField.h"
#include "TessellationSettings.h"
#include <algorithm>
#include <cmath>

void Tiled2dMapVectorBackgroundSubLayer::onAdded(const std::shared_ptr<MapInterface> &mapInterface, int32_t layerIndex) {
    Tiled2dMapVectorSubLayer::onAdded(mapInterface, layerIndex);
    std::lock_guard<std::recursive_mutex> lck(mutex);

    this->dpFactor = mapInterface->getCamera()->getScreenDensityPpi() / 160.0;

    auto context = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 0);
    auto evalContext = EvaluationContext(0.0, dpFactor, context, featureStateManager);

    is3d = mapInterface->is3d();

    std::vector<float> vertices;
    std::vector<float> patternVertices;
    std::vector<uint16_t> indices = {
        0, 2, 1, // ACB
        0, 3, 2, // ADC
    };

    if (is3d) {
        auto converter = mapInterface->getCoordinateConverterHelper();

        RectCoord globe = RectCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), -180.0, 90.0, 0),
                                     Coord(CoordinateSystemIdentifiers::EPSG4326(),  180.0, -90.0, 0));

        std::vector<Vec2D> vecVertices;
        auto globeConverted = converter->convertRectToRenderSystem(globe);
        for (auto const &coord: PolygonHelper::coordsFromRect(globeConverted).positions) {
            vecVertices.push_back(Vec2D(coord.x, coord.y));
        }

        PolygonHelper::subdivision(vecVertices, indices, std::abs(
                (globeConverted.bottomRight.x - globeConverted.topLeft.x) / std::pow(2, SUBDIVISION_FACTOR_3D_DEFAULT)));

        for (const auto &v: vecVertices) {
            double x = 1.0 * sin(v.y) * cos(v.x);
            double y =  1.0 * cos(v.y);
            double z = -1.0 * sin(v.y) * sin(v.x);

            vertices.push_back(x);
            vertices.push_back(y);
            vertices.push_back(z);
            vertices.push_back(0.0);

            patternVertices.push_back(x);
            patternVertices.push_back(y);
            patternVertices.push_back(z);
            patternVertices.push_back(0.0);
            patternVertices.push_back(v.x);
            patternVertices.push_back(v.y);
        }
    } else {
        vertices = {
            -1,  1, 0, 0,//A
             1,  1, 0, 0,//B
             1, -1, 0, 0,//C
            -1, -1, 0, 0 //D
        };
        patternVertices = {
            -1,  1, 0, 0, -1,  1,//A
             1,  1, 0, 0,  1,  1,//B
             1, -1, 0, 0,  1, -1,//C
            -1, -1, 0, 0, -1, -1 //D
        };
    }

    patternName = description->style.getPattern(evalContext);
    if (!patternName.empty()) {
        auto shader = mapInterface->getShaderFactory()->createPolygonPatternGroupShader(false, is3d);

        shader->asShaderProgramInterface()->setBlendMode(description->style.getBlendMode(evalContext));

        auto object = mapInterface->getGraphicsObjectFactory()->createPolygonPatternGroup(shader->asShaderProgramInterface());
        object->asGraphicsObject()->setDebugLabel(description->identifier);
        patternObject = std::make_shared<PolygonPatternGroup2dLayerObject>(mapInterface->getCoordinateConverterHelper(), object, shader);
        
        patternObject->setVertices(patternVertices, indices, Vec3D(0, 0, 0));
        patternObject->setOpacities({toHalfFloat(alpha)});

        if (spriteTexture && spriteData) {
            setSprites(spriteData, spriteTexture);
        }
    }

    auto shader = mapInterface->getShaderFactory()->createPolygonGroupShader(false, is3d);
    auto object = mapInterface->getGraphicsObjectFactory()->createPolygonGroup(shader->asShaderProgramInterface());
    object->asGraphicsObject()->setDebugLabel(description->identifier);
    polygonObject = std::make_shared<PolygonGroup2dLayerObject>(mapInterface->getCoordinateConverterHelper(), object, shader);

    auto color = description->style.getColor(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager));
    polygonObject->setStyles({
        PolygonStyle(color, alpha)
    });

    polygonObject->setVertices(vertices, indices, Vec3D(0, 0, 0));

    frontRenderObjects.clear();
    frontRenderObjects.push_back(std::make_shared<RenderObject>(object->asGraphicsObject(), !is3d));
    if (patternObject) {
        frontRenderObjects.push_back(std::make_shared<RenderObject>(patternObject->getPolygonObject(), !is3d));
    }

    // drawn last within the background pass, so it sits on the background colour but still below
    // every other style layer. Renders nothing until update() has built its geometry.
    const auto gridColor = description->style.getGridColor(
            EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager));
    if (gridColor) {
        gridObject = std::make_shared<BackgroundGridObject>(mapInterface, *gridColor);
        gridObject->setAlpha(alpha);
        gridRenderObject = std::make_shared<RenderObject>(gridObject->getGraphicsObject());
    }

    if (is3d && elevationProvider && mapInterface->getGraphicsObjectFactory()->supportsHardwareTessellation()) {
        terrainShader = mapInterface->getShaderFactory()->createQuadTessellatedDisplacedColorShader();
        if (terrainShader) {
            terrainShader->setColor(color.r, color.g, color.b, color.a * alpha);
        }
    }

    rebuildRenderPasses();

    std::weak_ptr<Tiled2dMapVectorBackgroundSubLayer> weakSelfPtr = weak_from_this();
    auto scheduler = mapInterface->getScheduler();
    if (!scheduler) {
        return;
    }
    scheduler->addTask(std::make_shared<LambdaTask>(
           TaskConfig("Tiled2dMapVectorBackgroundSubLayer_setup", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS), [weakSelfPtr] {
                auto selfPtr = weakSelfPtr.lock();
                if (!selfPtr) {
                    return;
                }
                auto mapInterface = selfPtr->mapInterface;

               if (mapInterface && !selfPtr->polygonObject->getPolygonObject()->isReady()) {
                   selfPtr->polygonObject->getPolygonObject()->setup(mapInterface->getRenderingContext());
               }
            }));
}

void Tiled2dMapVectorBackgroundSubLayer::update() {
    std::lock_guard<std::recursive_mutex> lck(mutex);
    if (gridObject) {
        gridObject->update();
    }
}

void Tiled2dMapVectorBackgroundSubLayer::rebuildRenderPasses() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    std::vector<std::shared_ptr<::RenderObjectInterface>> renderObjects = frontRenderObjects;
    for (const auto &[tileInfo, tile] : terrainTiles) {
        // Backgrounds also sample the shared field. Do not draw a patch across
        // unfilled height texels: it would connect real mountain heights to sea level.
        auto bounds = tileInfo.bounds;
        const double dx = (bounds.bottomRight.x - bounds.topLeft.x) * RASTER_TILE_RENDER_OVERLAP_FACTOR;
        const double dy = (bounds.bottomRight.y - bounds.topLeft.y) * RASTER_TILE_RENDER_OVERLAP_FACTOR;
        bounds.topLeft.x -= dx;
        bounds.topLeft.y -= dy;
        bounds.bottomRight.x += dx;
        bounds.bottomRight.y += dy;
        // Check the spacing of the mesh this tile actually draws, including
        // extra subdivisions on coarse tiles that span several DEM tiles.
        if (heightField && heightField->isDraped(bounds, tile.segments)) {
            renderObjects.push_back(tile.renderObject);
        }
    }
    if (gridRenderObject) {
        renderObjects.push_back(gridRenderObject);
    }
    renderPasses = {std::make_shared<RenderPass>(
        RenderPassConfig(0, false, renderTarget, StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none),
        renderObjects)};
}

void Tiled2dMapVectorBackgroundSubLayer::onElevationTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
    {
        std::lock_guard<std::recursive_mutex> lck(mutex);
        if (!terrainShader) {
            return;
        }
        pendingTerrainTiles.assign(tiles.begin(), tiles.end());
        ++terrainRevision;
    }
    scheduleTerrainUpdate();
}

void Tiled2dMapVectorBackgroundSubLayer::onElevationReferenceChanged() {
    {
        std::lock_guard<std::recursive_mutex> lck(mutex);
        if (!terrainShader) {
            return;
        }
        ++terrainRevision;
    }
    scheduleTerrainUpdate();
}

void Tiled2dMapVectorBackgroundSubLayer::setTerrain(const std::shared_ptr<Tiled2dMapElevationProvider> &provider,
                                                     const std::shared_ptr<TerrainHeightField> &field) {
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        if (elevationProvider == provider && heightField == field) return;
        elevationProvider = provider;
        heightField = field;
        if (is3d && provider && !terrainShader && mapInterface &&
            mapInterface->getGraphicsObjectFactory()->supportsHardwareTessellation()) {
            terrainShader = mapInterface->getShaderFactory()->createQuadTessellatedDisplacedColorShader();
            if (terrainShader) {
                auto color = description->style.getColor(EvaluationContext(
                    0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager));
                terrainShader->setColor(color.r, color.g, color.b, color.a * alpha);
            }
        }
        if (!provider) pendingTerrainTiles.clear();
        ++terrainRevision;
    }
    scheduleTerrainUpdate();
}

void Tiled2dMapVectorBackgroundSubLayer::setRenderPassesChangedCallback(std::function<void()> callback) {
    std::lock_guard<std::recursive_mutex> lck(mutex);
    renderPassesChangedCallback = std::move(callback);
}

bool Tiled2dMapVectorBackgroundSubLayer::hasTerrainBackground() const {
    std::lock_guard<std::recursive_mutex> lck(mutex);
    return terrainShader != nullptr && elevationProvider != nullptr;
}

bool Tiled2dMapVectorBackgroundSubLayer::isTerrainBackgroundUpToDate() const {
    std::lock_guard<std::recursive_mutex> lck(mutex);
    return !terrainShader || terrainRevision == terrainBuiltRevision;
}

void Tiled2dMapVectorBackgroundSubLayer::scheduleTerrainUpdate() {
    auto mapInterface = this->mapInterface;
    auto scheduler = mapInterface ? mapInterface->getScheduler() : nullptr;
    if (!scheduler) {
        return;
    }
    std::weak_ptr<Tiled2dMapVectorBackgroundSubLayer> weakSelf = weak_from_this();
    scheduler->addTask(std::make_shared<LambdaTask>(
        TaskConfig("Tiled2dMapVectorBackgroundSubLayer_terrain", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
        [weakSelf] {
            if (auto self = weakSelf.lock()) {
                self->updateTerrainTiles();
            }
        }));
}

void Tiled2dMapVectorBackgroundSubLayer::updateTerrainTiles() {
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    auto graphicsFactory = mapInterface ? mapInterface->getGraphicsObjectFactory() : nullptr;
    if (!renderingContext || !graphicsFactory) {
        return;
    }
    std::function<void()> callback;
    {
        std::lock_guard<std::recursive_mutex> lck(mutex);
        if (!terrainShader || terrainRevision == terrainBuiltRevision) {
            return;
        }
        const uint64_t revision = terrainRevision;
        const int32_t finestZoom = elevationProvider ? elevationProvider->getFinestZoomIdentifier() : 0;
        const bool hasHeightContent = heightField && heightField->hasContent();
        std::unordered_set<Tiled2dMapTileInfo> currentTiles;
        for (const auto &tile : pendingTerrainTiles) {
            const auto &tileInfo = tile.tileInfo.tileInfo;
            const int32_t overzoom = std::max(0, finestZoom - tileInfo.zoomIdentifier);
            const int32_t elevatedFactor = std::clamp(TERRAIN_SUBDIVISION_FACTOR + overzoom, 0, 9);
            const int32_t elevatedSegments = 1 << elevatedFactor;
            // Use the same coverage and effective patch-spacing rule as draped rasters.
            // Before the field has content, still probe whether the backend supports
            // displaced geometry; these patches will not render until it is ready.
            if (hasHeightContent && !heightField->isDraped(tileInfo.bounds, elevatedSegments)) {
                continue;
            }
            currentTiles.insert(tileInfo);
            auto it = terrainTiles.find(tileInfo);
            if (it == terrainTiles.end()) {
                auto quad = graphicsFactory->createQuadTessellatedDisplaced(terrainShader->asShaderProgramInterface());
                // A backend may expose the shader without being able to create its geometry.
                // Keep the ordinary sphere background and settle this update safely.
                if (!quad) {
                    terrainShader.reset();
                    currentTiles.clear();
                    break;
                }
#ifdef DEBUG
                quad->asGraphicsObject()->setDebugLabel(description->identifier + "_terrain_" + tileInfo.to_string_short());
#endif
                auto object = std::make_shared<Textured2dLayerObject>(quad, mapInterface, true);
                const int32_t initialFactor = std::clamp(TERRAIN_SUBDIVISION_FACTOR + tile.tessellationFactor, 0, 5);
                object->setSubdivisionFactor(initialFactor);
                object->setRectCoord(tileInfo.bounds, RASTER_TILE_RENDER_OVERLAP_FACTOR);
                it = terrainTiles.emplace(tileInfo, TerrainTile{object, object->getRenderObject(), 1 << initialFactor}).first;
            }
            if (applyTerrainElevation(tileInfo, it->second, renderingContext)) {
                // height field: share the patch grid of the draped raster tiles (one patch of 2^5 segments per
                // finest-zoom DEM tile, see Tiled2dMapVectorRasterTile::applyDisplacedSubdivision), so both
                // meshes sample the same heights at the same vertices wherever the grid is available
                it->second.object->setSubdivisionFactor(elevatedFactor);
                it->second.segments = elevatedSegments;
            }
            if (!it->second.object->getGraphicsObject()->isReady()) {
                it->second.object->getGraphicsObject()->setup(renderingContext);
            }
        }
        for (auto it = terrainTiles.begin(); it != terrainTiles.end();) {
            if (currentTiles.count(it->first) == 0) {
                it->second.object->getGraphicsObject()->clear();
                it = terrainTiles.erase(it);
            } else {
                ++it;
            }
        }
        terrainBuiltRevision = revision;
        rebuildRenderPasses();
        callback = renderPassesChangedCallback;
    }
    if (callback) {
        callback();
    }
    mapInterface->invalidate();
}

bool Tiled2dMapVectorBackgroundSubLayer::applyTerrainElevation(const Tiled2dMapTileInfo &tileInfo, const TerrainTile &tile,
                                                               const std::shared_ptr<RenderingContextInterface> &renderingContext) {
    if (!heightField || !heightField->hasContent()) {
        // stays on the sphere until the field has content
        tile.object->setTerrainDisplacement(false, 0.0f);
        return false;
    }
    // the background is the depth reference and must stay below the draped layers at every silhouette
    // (TessellationSettings.h), so it is drawn a floor below the field
    tile.object->setTerrainDisplacement(true, static_cast<float>(DRAPED_REFERENCE_FLOOR_METERS / 6378137.0));
    return true;
}

std::vector<std::shared_ptr<RenderPassInterface>> Tiled2dMapVectorBackgroundSubLayer::buildRenderPasses() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if (patternObject) {
        Vec2I viewportSize = mapInterface->getRenderingContext()->getViewportSize();
        patternObject->setScalingFactor(Vec2F(1.0 / viewportSize.x, 1.0 / viewportSize.y));
    }

    return renderPasses;
}

std::vector<std::shared_ptr<RenderPassInterface>> Tiled2dMapVectorBackgroundSubLayer::buildRenderPasses(const std::unordered_set<Tiled2dMapTileInfo> &tiles) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    return renderPasses;
}

void Tiled2dMapVectorBackgroundSubLayer::onRemoved() {
    {
        std::lock_guard<std::recursive_mutex> lck(mutex);
        for (const auto &[tileInfo, tile] : terrainTiles) {
            tile.object->getGraphicsObject()->clear();
        }
        terrainTiles.clear();
        pendingTerrainTiles.clear();
        terrainBuiltRevision = terrainRevision;
        rebuildRenderPasses();
    }
    Tiled2dMapVectorSubLayer::onRemoved();
    if (polygonObject) {
        polygonObject->getPolygonObject()->clear();
    }
    if (patternObject) {
        patternObject->getPolygonObject()->clear();
    }
    if (gridObject) {
        gridObject->clear();
    }
}

void Tiled2dMapVectorBackgroundSubLayer::pause() {
    Tiled2dMapVectorSubLayer::pause();
    {
        std::lock_guard<std::recursive_mutex> lck(mutex);
        for (const auto &[tileInfo, tile] : terrainTiles) {
            tile.object->getGraphicsObject()->clear();
        }
    }
    if (polygonObject) {
        polygonObject->getPolygonObject()->pause();
    }
    if (patternObject) {
        patternObject->getPolygonObject()->pause();
    }
    if (gridObject) {
        gridObject->clear();
    }
}

void Tiled2dMapVectorBackgroundSubLayer::resume() {
    Tiled2dMapVectorSubLayer::resume();

    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    if (polygonObject && !polygonObject->getPolygonObject()->isReady()) {
        polygonObject->getPolygonObject()->resume(renderingContext);
    }
    if (patternObject && !patternObject->getPolygonObject()->isReady()) {
        patternObject->getPolygonObject()->resume(renderingContext);
    }
    // the terrain tiles are set up again, with their elevation, on the graphics thread
    onElevationReferenceChanged();
}

void Tiled2dMapVectorBackgroundSubLayer::hide() {
    Tiled2dMapVectorSubLayer::hide();
}

void Tiled2dMapVectorBackgroundSubLayer::show() {
    Tiled2dMapVectorSubLayer::show();
}

std::string Tiled2dMapVectorBackgroundSubLayer::getLayerDescriptionIdentifier() {
    return description->identifier;
}

void Tiled2dMapVectorBackgroundSubLayer::setAlpha(float alpha) {
    Tiled2dMapVectorSubLayer::setAlpha(alpha);

    std::lock_guard<std::recursive_mutex> lck(mutex);
    auto color = description->style.getColor(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager));
    polygonObject->setStyles({
        PolygonStyle(color, alpha)
    });
    if (terrainShader) {
        terrainShader->setColor(color.r, color.g, color.b, color.a * alpha);
    }
    if (patternObject) {
        patternObject->setOpacities({
            toHalfFloat(alpha)
        });
    }
    if (gridObject) {
        gridObject->setAlpha(alpha);
    }
}

void Tiled2dMapVectorBackgroundSubLayer::setSprites(std::shared_ptr<SpriteData> spriteData, std::shared_ptr<TextureHolderInterface> spriteTexture) {
    std::lock_guard<std::recursive_mutex> lck(mutex);
    this->spriteData = spriteData;
    this->spriteTexture = spriteTexture;
    if (spriteData && spriteTexture && mapInterface && patternObject && !patternName.empty()) {
        const auto spriteIt = spriteData->sprites.find(patternName);
        if (spriteIt != spriteData->sprites.end()) {
            std::vector<float> textureCoordinates(5);

            // Background patterns use reversed UVs. Keep both ends on texel
            // centers to avoid bleeding from adjacent atlas entries.
            textureCoordinates[0] = ((float) spriteIt->second.x + spriteIt->second.width - 0.5f)
                                    / spriteTexture->getImageWidth();
            textureCoordinates[1] = ((float) spriteIt->second.y + spriteIt->second.height - 0.5f)
                                    / spriteTexture->getImageHeight();
            textureCoordinates[2] = ((float) -std::max(spriteIt->second.width - 1, 0))
                                    / spriteTexture->getImageWidth();
            textureCoordinates[3] = ((float) -std::max(spriteIt->second.height - 1, 0))
                                    / spriteTexture->getImageHeight();
            textureCoordinates[4] = spriteIt->second.getPackedPatternSize(dpFactor);

            patternObject->setTextureCoordinates(textureCoordinates);

            std::weak_ptr<Tiled2dMapVectorBackgroundSubLayer> weakSelfPtr = weak_from_this();
            auto scheduler = mapInterface->getScheduler();
            if (!scheduler) {
                return;
            }
            scheduler->addTask(std::make_shared<LambdaTask>(
                                                            TaskConfig("Tiled2dMapVectorBackgroundSubLayer_setSprites", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS), [weakSelfPtr] {
                                                                auto selfPtr = weakSelfPtr.lock();
                                                                if (!selfPtr || !selfPtr->spriteTexture) {
                                                                    return;
                                                                }
                                                                auto mapInterface = selfPtr->mapInterface;

                                                                selfPtr->patternObject->loadTexture(mapInterface->getRenderingContext(), selfPtr->spriteTexture);

                                                                if (mapInterface && selfPtr->patternObject && !selfPtr->patternObject->getPolygonObject()->isReady()) {

                                                                    selfPtr->patternObject->getPolygonObject()->setup(mapInterface->getRenderingContext());
                                                                }
                                                            }));
        } else {
            LogError << "Unable to find sprite " <<= patternName;
        }
    }
}
