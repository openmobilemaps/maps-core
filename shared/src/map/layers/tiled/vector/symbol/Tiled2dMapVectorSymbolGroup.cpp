/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSymbolGroup.h"
#include "SymbolLineGeometryCache.h"
#include "SymbolLinePlacement.h"
#include "TextHelper.h"
#include "Vec2DHelper.h"
#include "AlphaInstancedShaderInterface.h"
#include "TextInstancedShaderInterface.h"
#include "Quad2dInstancedInterface.h"
#include "StretchInstancedShaderInterface.h"
#include "CoordinateSystemIdentifiers.h"
#include "Tiled2dMapVectorSourceSymbolDataManager.h"
#include "RenderObject.h"
#include "Tiled2dMapVectorAssetInfo.h"
#include <algorithm>

Tiled2dMapVectorSymbolGroup::Tiled2dMapVectorSymbolGroup(uint32_t groupId,
                                                         const std::weak_ptr<MapInterface> &mapInterface,
                                                         const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                                                         const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                         const WeakActor<FontProvider> &fontProvider,
                                                         const Tiled2dMapVersionedTileInfo &tileInfo,
                                                         const std::string &layerIdentifier,
                                                         const std::shared_ptr<SymbolVectorLayerDescription> &layerDescription,
                                                         const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                                         const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate)
: groupId(groupId),
mapInterface(mapInterface),
vectorLayer(vectorLayer),
layerConfig(layerConfig),
tileInfo(tileInfo),
layerIdentifier(layerIdentifier),
layerDescription(layerDescription),
fontProvider(fontProvider),
featureStateManager(featureStateManager),
symbolDelegate(symbolDelegate),
usedKeys(layerDescription->getUsedKeys()),
tileOrigin(0, 0, 0),
is3d(mapInterface.lock()->is3d()){
    if (auto strongMapInterface = mapInterface.lock()) {
        dpFactor = strongMapInterface->getCamera()->getScreenDensityPpi() / 160.0;
    }
    auto convertedTileBounds = mapInterface.lock()->getCoordinateConverterHelper()->convertRectToRenderSystem(tileInfo.tileInfo.bounds);
    double cx = (convertedTileBounds.bottomRight.x + convertedTileBounds.topLeft.x) / 2.0;
    double cy = (convertedTileBounds.bottomRight.y + convertedTileBounds.topLeft.y) / 2.0;
    double rx = is3d ? 1.0 * sin(cy) * cos(cx) : cx;
    double ry = is3d ? 1.0 * cos(cy) : cy;
    double rz = is3d ? -1.0 * sin(cy) * sin(cx) : 0.0;
    tileOrigin = Vec3D(rx, ry, rz);
}

void Tiled2dMapVectorSymbolGroup::initializeRetained(
    std::shared_ptr<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>> features,
    std::shared_ptr<std::atomic<SymbolPreparationState>> ready) {
    retainedReady = std::move(ready);
    initialize(features, 0, static_cast<int32_t>(features->size()),
               std::make_shared<SymbolAnimationCoordinatorMap>(), {}, 1.0f);
}

void Tiled2dMapVectorSymbolGroup::notifyInitialized(
    bool success, const WeakActor<Tiled2dMapVectorSourceSymbolDataManager> &manager) {
    if (retainedReady) {
        retainedReady->store(success ? SymbolPreparationState::Ready : SymbolPreparationState::Failed);
        if (auto map = mapInterface.lock()) map->invalidate();
    } else {
        manager.message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::onSymbolGroupInitialized),
                        success, tileInfo, layerIdentifier, WeakActor<Tiled2dMapVectorSymbolGroup>(mailbox, shared_from_this()));
    }
}

std::optional<SymbolStatePresentation> Tiled2dMapVectorSymbolGroup::getStatePresentation(double zoomIdentifier, SymbolVectorStyle &style) {
    if (!isInitialized || symbolObjects.size() != 1) return std::nullopt;
    const auto &object = symbolObjects.front();
    const auto icon = object->getUpdatedSpriteIconRef(zoomIdentifier, spriteLookup);
    if (!icon || object->hasCustomTexture || object->getInstanceCounts().stretchedIcons != 0) return std::nullopt;
    return object->getStatePresentation(zoomIdentifier, spriteIconData.at(icon->icon), style);
}

void Tiled2dMapVectorSymbolGroup::initialize(std::weak_ptr<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>> weakFeatures,
                                             int32_t featuresBase,
                                             int32_t featuresCount,
                                             std::shared_ptr<SymbolAnimationCoordinatorMap> animationCoordinatorMap,
                                             const WeakActor<Tiled2dMapVectorSourceSymbolDataManager> &symbolManagerActor,
                                             float alpha) {
    std::map<std::vector<std::string>, std::string> textsByFont;
    if (const auto features = weakFeatures.lock()) {
        const int32_t featuresRBase = static_cast<int32_t>(features->size()) - (featuresBase + featuresCount);
        for (auto it = features->rbegin() + featuresRBase; it != features->rbegin() + featuresRBase + featuresCount; ++it) {
            const auto &[context, geometry] = *it;
            const auto evalContext = EvaluationContext(tileInfo.tileInfo.zoomIdentifier, dpFactor, context, featureStateManager);
            if (layerDescription->filter && !layerDescription->filter->evaluateOr(evalContext, false)) continue;

            auto text = layerDescription->style.getTextField(evalContext);
            if (layerDescription->style.getTextTransform(evalContext) == TextTransform::UPPERCASE) {
                for (auto &entry : text) entry.text = TextHelper::uppercase(entry.text);
            }
            std::string fullText;
            for (const auto &entry : text) fullText += entry.text;
            if (!fullText.empty()) {
                textsByFont[layerDescription->style.getTextFont(evalContext)] += fullText;
            }
        }
    }

    fontRequests.clear();
    for (auto &[fontNames, text] : textsByFont) {
        fontRequests.emplace_back(std::move(fontNames), std::move(text));
    }

    auto preload = fontProvider.syncAccess([this](const auto &weakProvider) {
        if (const auto provider = weakProvider.lock()) return provider->preloadFonts(fontRequests);
        return ::djinni::Promise<void>::resolve(true);
    });
    auto selfActor = WeakActor<Tiled2dMapVectorSymbolGroup>(mailbox, shared_from_this());
    preload.then([selfActor, weakFeatures, featuresBase, featuresCount, animationCoordinatorMap,
                  symbolManagerActor, alpha](::djinni::Future<void> result) {
        try {
            result.get();
        } catch (const std::exception &error) {
            LogError <<= "Unable to preload symbol glyphs: " + std::string(error.what());
        }
        selfActor.message(MFN(&Tiled2dMapVectorSymbolGroup::initializeLoaded), weakFeatures, featuresBase,
                          featuresCount, animationCoordinatorMap, symbolManagerActor, alpha);
    });
}

void Tiled2dMapVectorSymbolGroup::initializeLoaded(std::weak_ptr<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>> weakFeatures,
                                                   int32_t featuresBase,
                                                   int32_t featuresCount,
                                                   std::shared_ptr<SymbolAnimationCoordinatorMap> animationCoordinatorMap,
                                                   const WeakActor<Tiled2dMapVectorSourceSymbolDataManager> &symbolManagerActor,
                                                   float alpha) {
    auto features = weakFeatures.lock();
    if (!features) {
        notifyInitialized(false, symbolManagerActor);
        return;
    }


    auto strongMapInterface = this->mapInterface.lock();
    auto strongVectorLayer = vectorLayer.lock();
    auto camera = strongMapInterface ? strongMapInterface->getCamera() : nullptr;
    if (!strongMapInterface || !camera || !strongVectorLayer) {
        notifyInitialized(false, symbolManagerActor);
        return;
    }

    fontResults.clear();
    fontGlyphIndices.clear();
    for (const auto &request : fontRequests) {
        auto result = fontProvider.syncAccess([&request](const auto &weakProvider) {
            const auto provider = weakProvider.lock();
            return provider ? provider->loadFont(request.first, request.second) : nullptr;
        });
        if (result && result->status == LoaderStatus::OK && result->fontData && result->imageData) {
            auto &index = fontGlyphIndices[request.first];
            for (size_t i = 0; i < result->fontData->glyphs.size(); ++i) {
                index.emplace(result->fontData->glyphs[i].charCode, static_cast<int>(i));
            }
            fontResults.emplace(request.first, std::move(result));
        }
    }

    layerBlendMode = layerDescription->style.getBlendMode(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager));
    auto alphaInstancedShader =
        is3d ? strongMapInterface->getShaderFactory()->createUnitSphereAlphaInstancedShader()->asShaderProgramInterface()
             : strongMapInterface->getShaderFactory()->createAlphaInstancedShader()->asShaderProgramInterface();
    alphaInstancedShader->setBlendMode(layerBlendMode);

    const auto &tileBounds = tileInfo.tileInfo.bounds;
    const RectD symbolTile(tileBounds.topLeft.x, tileBounds.topLeft.y,
                           tileBounds.bottomRight.x - tileBounds.topLeft.x,
                           tileBounds.bottomRight.y - tileBounds.topLeft.y);
    // Style spacing uses a 512-pixel vector tile, independent of screen density.
    const double tilePixelFactor = std::abs(symbolTile.width) / 512.0;
    const double tileGridTolerance = getSymbolTileEdgeTolerance(symbolTile, tileInfo.tileInfo.x, tileInfo.tileInfo.y);

    std::unordered_map<std::string, std::vector<Vec2D>> textPositionMap;

    std::vector<std::shared_ptr<FeatureContext>> featuresWithCustomAssets;

    bool warnedCustomImageWithoutSymbolDelegate = false;

    size_t featureTileIndex = -1;
    int32_t featuresRBase = (int32_t)features->size() - (featuresBase + featuresCount);
    for (auto it = features->rbegin() + featuresRBase; it != features->rbegin() + featuresRBase + featuresCount; it++) {
        featureTileIndex++;
        auto const &[context, geometry] = *it;
        const auto evalContext = EvaluationContext(tileInfo.tileInfo.zoomIdentifier, dpFactor, context, featureStateManager);

        if ((layerDescription->filter != nullptr && !layerDescription->filter->evaluateOr(evalContext, false))) {
            continue;
        }

        if (!anyInteractable && layerDescription->isInteractable(evalContext)) {
            anyInteractable = true;
        }

        std::vector<FormattedStringEntry> text = layerDescription->style.getTextField(evalContext);

        if (layerDescription->style.getTextTransform(evalContext) == TextTransform::UPPERCASE) {
            for (auto &e: text) {
                e.text = TextHelper::uppercase(e.text);
            }
        }

        std::string fullText;
        for (const auto &textEntry: text) {
            fullText += textEntry.text;
        }

        auto anchor = layerDescription->style.getTextAnchor(evalContext);
        const auto &justify = layerDescription->style.getTextJustify(evalContext);
        const auto &placement = layerDescription->style.getTextSymbolPlacement(evalContext);

        const auto &variableTextAnchor = layerDescription->style.getTextVariableAnchor(evalContext);

        if (!variableTextAnchor.empty()) {
            // TODO: evaluate all anchors correctly and choose best one
            // for now the first one is simply used
            anchor = *variableTextAnchor.begin();
        }

        const auto &fontList = layerDescription->style.getTextFont(evalContext);

        const double symbolSpacingPx = layerDescription->style.getSymbolSpacing(evalContext);
        const double symbolSpacingMeters = symbolSpacingPx * tilePixelFactor;

        const bool hasImageFromCustomProviderRequested = layerDescription->style.getIconImageCustomProvider(evalContext);
        if (hasImageFromCustomProviderRequested && !symbolDelegate) {
            if (!warnedCustomImageWithoutSymbolDelegate) {
                LogError << layerIdentifier
                         <<= ": icon-image-custom-provider enabled but no symbol delegate present.";
                warnedCustomImageWithoutSymbolDelegate = true;
            }
        }
        const bool hasImageFromCustomProvider = (hasImageFromCustomProviderRequested && symbolDelegate);

        bool hasIconPotentially;
        if (hasImageFromCustomProvider) {
            hasIconPotentially = true;
        } else if (!hasImageFromCustomProviderRequested && layerDescription->style.iconImageEvaluator.getValue()) {
            const auto iconImageUsedKeys = layerDescription->style.iconImageEvaluator.getValue()->getUsedKeys();
            if (iconImageUsedKeys.isStateDependant() ||
                iconImageUsedKeys.containsUsedKey(ValueKeys::ZOOM)) {
                hasIconPotentially = true;
            } else {
                // Expression independent of zoom/state, so we can evaluate to see if there is an icon for this feature.
                const auto iconImage = layerDescription->style.getIconImage(evalContext);
                hasIconPotentially = !iconImage.value.empty();
            }
        } else {
            hasIconPotentially = false;
        }
        if(!hasIconPotentially && fullText.empty()) {
            continue;
        }

        const bool iconOptional = layerDescription->style.getIconOptional(evalContext);
        const bool textOptional = layerDescription->style.getTextOptional(evalContext);

        const auto &pointCoordinates = geometry->getPointCoordinates();

        bool wasPlaced = false;

        if (context->geomType != vtzero::GeomType::POINT) {
            // MVT vertices already use this tile's grid; projected GeoJSON may differ by float grid rounding.
            const double tileEdgeTolerance = geometry->hasTileCoordinateGrid() ? 0 : tileGridTolerance;
            for (const auto &sourceLine : pointCoordinates) {
                std::shared_ptr<SymbolLineGeometryCache> lineGeometryCache;
                const auto placeLine = [&](const std::vector<Vec2D> &points) {
                    const auto anchors = getSymbolLineAnchors(points, symbolSpacingMeters,
                                                             placement == TextSymbolPlacement::LINE_CENTER,
                                                             placement == TextSymbolPlacement::LINE &&
                                                                 symbolLineStartsAtTileEdge(points, symbolTile, tileEdgeTolerance));
                    if (anchors.empty()) {
                        return;
                    }
                    if (!fullText.empty() && !lineGeometryCache) {
                        // Glyphs may extend past the tile edge even though their anchor belongs to this tile.
                        lineGeometryCache = SymbolLineGeometryCache::create(
                            strongMapInterface->getCoordinateConverterHelper(), sourceLine,
                            tileInfo.tileInfo.bounds.topLeft.systemIdentifier, is3d);
                    }
                    for (const auto &lineAnchor : anchors) {
                        auto pointIt = points.begin() + lineAnchor.segmentEnd;
                        const auto pos = getPositioning(pointIt, points, lineAnchor.interpolation);
                        if (!pos) {
                            continue;
                        }
                        const auto position = pos->centerPosition;
                        if ((placement == TextSymbolPlacement::LINE || placement == TextSymbolPlacement::LINE_CENTER) &&
                            !isSymbolAnchorInTile(position, symbolTile)) {
                            continue;
                        }
                        if (lineAnchor.isMidpoint && !fullText.empty()) {
                            const auto existingPositions = textPositionMap.find(fullText);
                            if (existingPositions != textPositionMap.end() &&
                                std::any_of(existingPositions->second.begin(), existingPositions->second.end(),
                                            [&](const auto &other) {
                                                return Vec2DHelper::distance(position, other) < symbolSpacingMeters;
                                            })) {
                                continue;
                            }
                        }

                        const auto symbolObject = createSymbolObject(tileInfo, layerIdentifier, layerDescription, layerConfig,
                                                                     context, text, fullText, position, lineGeometryCache, fontList, anchor,
                                                                     pos->angle, justify, placement, false, animationCoordinatorMap, featureTileIndex, hasImageFromCustomProvider, featureTileIndex);
                        if (symbolObject) {
                            symbolObjects.push_back(symbolObject);
                            if (!fullText.empty()) {
                                textPositionMap[fullText].push_back(position);
                            }
                            wasPlaced = true;
                        }

                        if (hasIconPotentially) {
                            if (textOptional) {
                                const auto symbolObject = createSymbolObject(tileInfo, layerIdentifier, layerDescription,
                                                                             layerConfig, context, {}, "", position, lineGeometryCache, fontList,
                                                                             anchor, pos->angle, justify, placement, false, animationCoordinatorMap, featureTileIndex, hasImageFromCustomProvider, featureTileIndex);

                                if (symbolObject) {
                                    symbolObjects.push_back(symbolObject);
                                    if (!fullText.empty()) {
                                        textPositionMap[fullText].push_back(position);
                                    }
                                    wasPlaced = true;
                                }
                            }
                            if (iconOptional) {
                                const auto symbolObject = createSymbolObject(tileInfo, layerIdentifier, layerDescription,
                                                                             layerConfig, context, text, fullText, position, lineGeometryCache,
                                                                             fontList, anchor, pos->angle, justify, placement,
                                                                             true, animationCoordinatorMap, featureTileIndex, hasImageFromCustomProvider, featureTileIndex);

                                if (symbolObject) {
                                    symbolObjects.push_back(symbolObject);
                                    if (!fullText.empty()) {
                                        textPositionMap[fullText].push_back(position);
                                    }
                                    wasPlaced = true;
                                }
                            }
                        }
                    }
                };
                if (placement == TextSymbolPlacement::LINE && symbolLineNeedsClipping(sourceLine, symbolTile)) {
                    const auto clippedLines = clipSymbolLineToTile(sourceLine, symbolTile);
                    for (const auto &points : clippedLines) {
                        placeLine(points);
                    }
                } else {
                    placeLine(sourceLine);
                }
            }
        } else {
            for (const auto &p: pointCoordinates) {
                for (const auto &mp: p) {
                    std::optional<double> angle = std::nullopt;

                    const auto symbolObject = createSymbolObject(tileInfo, layerIdentifier, layerDescription, layerConfig, context,
                                                                 text, fullText, mp, nullptr, fontList, anchor, angle, justify,
                                                                 placement, false, animationCoordinatorMap, featureTileIndex, hasImageFromCustomProvider, featureTileIndex);

                    if (symbolObject) {
                        symbolObjects.push_back(symbolObject);
                        wasPlaced = true;
                    }

                    if (hasIconPotentially && !fullText.empty()) {
                        if (textOptional) {
                            const auto symbolObject = createSymbolObject(tileInfo, layerIdentifier, layerDescription, layerConfig,
                                                                         context, {}, "", mp, nullptr, fontList, anchor, angle,
                                                                         justify, placement, false, animationCoordinatorMap, featureTileIndex, hasImageFromCustomProvider, featureTileIndex);

                            if (symbolObject) {
                                symbolObjects.push_back(symbolObject);
                                wasPlaced = true;
                            }
                        }
                        if (iconOptional) {
                            const auto symbolObject = createSymbolObject(tileInfo, layerIdentifier, layerDescription, layerConfig,
                                                                         context, text, fullText, mp, nullptr, fontList, anchor,
                                                                         angle, justify, placement, true, animationCoordinatorMap, featureTileIndex, hasImageFromCustomProvider, featureTileIndex);

                            if (symbolObject) {
                                symbolObjects.push_back(symbolObject);
                                wasPlaced = true;
                            }
                        }
                    }
                }
            }
        }
        if (wasPlaced) {
            // load custom icon if flag is set
            if (hasImageFromCustomProvider && symbolDelegate) {
                featuresWithCustomAssets.push_back(context);
            }
        }
    }

    if (symbolObjects.empty() && !retainedReady) {
        notifyInitialized(false, symbolManagerActor);
        return;
    }

    if (!featuresWithCustomAssets.empty()) {
        assert(symbolDelegate != nullptr);
#ifdef __EMSCRIPTEN__
        // WEB: can only touch symbolDelegate, which is a JS object, on the main thread.
        auto selfActor = Actor<Tiled2dMapVectorSymbolGroup>(mailbox, shared_from_this());
        selfActor.message(MailboxExecutionEnvironment::graphics, MFN(&Tiled2dMapVectorSymbolGroup::initializeCustomTexture), featuresWithCustomAssets);
#else
        initializeCustomTexture(featuresWithCustomAssets);
#endif
    }

    //Tiled2dMapVectorSymbolObject::SymbolObjectInstanceCounts instanceCounts{0, 0, 0};
    std::unordered_map<std::shared_ptr<FontLoaderResult>, std::tuple<int32_t, int32_t>> fontStylesAndCharactersCountMap;

    for (auto const object: symbolObjects) {
        const auto &counts = object->getInstanceCounts();
        if (counts.textCharacters > 0) {
            auto font = object->getFont();
            int32_t charactersCount = 0;
            auto currentEntry = fontStylesAndCharactersCountMap.find(font);
            if (currentEntry != fontStylesAndCharactersCountMap.end()) {
                charactersCount = std::get<1>(currentEntry->second);
            }
            fontStylesAndCharactersCountMap[font] = {featuresCount, charactersCount + counts.textCharacters};
        }
    }

    if (!fontStylesAndCharactersCountMap.empty()) {
        for (auto const &[fontResult, styleTextCharactersCounts]: fontStylesAndCharactersCountMap) {
            auto shader =  is3d ? strongMapInterface->getShaderFactory()->createUnitSphereTextInstancedShader()->asShaderProgramInterface() : strongMapInterface->getShaderFactory()->createTextInstancedShader()->asShaderProgramInterface();
            shader->setBlendMode(
                    layerDescription->style.getBlendMode(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager)));
            auto textInstancedObject = strongMapInterface->getGraphicsObjectFactory()->createTextInstanced(shader);
#ifdef DEBUG
            textInstancedObject->asGraphicsObject()->setDebugLabel(layerDescription->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif
            auto textStyleCount = std::get<0>(styleTextCharactersCounts);
            auto textCharactersCount = std::get<1>(styleTextCharactersCounts);

            textInstancedObject->setInstanceCount(textCharactersCount);

            textInstancedObjects.push_back(textInstancedObject);
            textDescriptors.emplace_back(std::make_shared<TextDescriptor>(textStyleCount, textCharactersCount, fontResult, is3d));
        }
    }

    rebuildRenderOrderedSymbolObjects();

#ifdef DRAW_TEXT_BOUNDING_BOX
    textSymbolPlacement = layerDescription->style.getTextSymbolPlacement(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager));
    labelRotationAlignment = layerDescription->style.getTextRotationAlignment(EvaluationContext(0.0, dpFactor, std::make_shared<FeatureContext>(), featureStateManager)).value;
    if (labelRotationAlignment == SymbolAlignment::AUTO) {
        switch (textSymbolPlacement) {
            case TextSymbolPlacement::POINT:
                labelRotationAlignment = SymbolAlignment::VIEWPORT;
                break;
            case TextSymbolPlacement::LINE:
            case TextSymbolPlacement::LINE_CENTER:
                labelRotationAlignment = SymbolAlignment::MAP;
                break;
        }
    }
    if (!symbolObjects.empty()) {
        auto shader = strongMapInterface->getShaderFactory()->createPolygonGroupShader(false, is3d);
        auto object = strongMapInterface->getGraphicsObjectFactory()->createPolygonGroup(shader->asShaderProgramInterface());
        boundingBoxLayerObject = std::make_shared<PolygonGroup2dLayerObject>(strongMapInterface->getCoordinateConverterHelper(),
                                                                             object, shader);
        boundingBoxLayerObject->setStyles({
                                                  PolygonStyle(Color(0, 1, 0, 0.3), 0.3),
                                                  PolygonStyle(Color(1, 0, 0, 0.3), 1.0),
                                                  PolygonStyle(Color(0, 0, 1, 0.3), 1.0)
                                          });
    }
#endif

    setAlpha(alpha);

    notifyInitialized(true, symbolManagerActor);
}

void Tiled2dMapVectorSymbolGroup::initializeCustomTexture(std::vector<std::shared_ptr<FeatureContext>> featuresWithCustomAssets) {
    auto strongMapInterface = mapInterface.lock();
    auto strongVectorLayer = vectorLayer.lock();
    if (!strongMapInterface || !strongVectorLayer) {
        return;
    }
    std::vector<VectorLayerFeatureInfo> featureInfosWithCustomAssets;
    featureInfosWithCustomAssets.reserve(featuresWithCustomAssets.size());
    for (const auto &f : featuresWithCustomAssets) {
          featureInfosWithCustomAssets.push_back(f->getFeatureInfo(strongVectorLayer->getStringInterner()));
    }

    auto customAssetPages = symbolDelegate->getCustomAssetsFor(featureInfosWithCustomAssets, layerDescription->identifier);
    auto alphaInstancedShader =
        is3d ? strongMapInterface->getShaderFactory()->createUnitSphereAlphaInstancedShader()->asShaderProgramInterface()
             : strongMapInterface->getShaderFactory()->createAlphaInstancedShader()->asShaderProgramInterface();
    alphaInstancedShader->setBlendMode(layerBlendMode);
    for (const auto &page: customAssetPages) {
        auto object = strongMapInterface->getGraphicsObjectFactory()->createQuadInstanced(alphaInstancedShader);
        object->setInstanceCount((int32_t) page.featureIdentifiersUv.size());
        customTextures.push_back(CustomIconDescriptor(page.texture, object, page.featureIdentifiersUv, is3d));
    }
}

void Tiled2dMapVectorSymbolGroup::updateLayerDescription(const std::shared_ptr<SymbolVectorLayerDescription> layerDescription) {
    this->layerDescription = layerDescription;
    usedKeys = layerDescription->getUsedKeys();
    for (auto const &object: symbolObjects) {
        object->updateLayerDescription(layerDescription, usedKeys);
    }
    rebuildRenderOrderedSymbolObjects();
}

void Tiled2dMapVectorSymbolGroup::setupObjects(const std::vector<std::pair<std::shared_ptr<SpriteData>, std::shared_ptr<::TextureHolderInterface>>> &sprites, const std::optional<WeakActor<Tiled2dMapVectorSourceSymbolDataManager>> &symbolDataManager) {
    if(isInitialized) {
        // TODO: it appears that we land here (at least) twice
        // - during resume
        // - onSymbolGroupInitialized
        // -> figure out if/how we can avoid this
        return;
    }
    const auto context = mapInterface.lock()->getRenderingContext();

    std::unordered_map<std::string, int32_t> textOffsets;

    const auto &renderOrderedObjects = getRenderOrderedSymbolObjects();
    for (auto const &object: renderOrderedObjects) {
        if (object->hasCustomTexture) {
            for (size_t i = 0; i != customTextures.size(); i++) {
                auto identifier = object->stringIdentifier;
                auto uvIt = customTextures[i].featureIdentifiersUv.find(identifier);
                if (uvIt != customTextures[i].featureIdentifiersUv.end()) {
                    object->customTexturePage = i;
                    object->customTextureOffset = (int)std::distance(customTextures[i].featureIdentifiersUv.begin(),uvIt);

                    [[ maybe_unused ]] uint32_t offset = object->customTextureOffset;
                    assert(offset < customTextures[i].iconRotations.size());

                    object->setupCustomIconInfo(uvIt->second);
                    break;
                }
            }
        }

        auto font = object->getFont();
        if (font) {
            const auto &textDescriptor = std::find_if(textDescriptors.begin(), textDescriptors.end(),
                                                      [&font](const auto &textDescriptor) {
                                                          return font->fontData->info.name ==
                                                                 textDescriptor->fontResult->fontData->info.name;
                                                      });
            if (textDescriptor != textDescriptors.end()) {
                int32_t currentTextOffset = textOffsets[font->fontData->info.name];
                object->setupTextProperties((*textDescriptor)->textTextureCoordinates,
                                            (*textDescriptor)->textStyleIndices,
                                            currentTextOffset,
                                            tileInfo.tileInfo.zoomIdentifier);
                textOffsets[font->fontData->info.name] = currentTextOffset;
            }
        }
    }

    setupGraphicsObjects(context, false);

    for(auto &[spriteData, spriteTexture] : sprites) {
        addSprite(spriteData, spriteTexture);
    }


    if (symbolDataManager.has_value()) {
        auto selfActor = WeakActor<Tiled2dMapVectorSymbolGroup>(mailbox, shared_from_this());
        symbolDataManager->message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::onSymbolGroupInitialized), true, tileInfo,
                                   layerIdentifier, selfActor);
    }

    isInitialized = true;
}

void Tiled2dMapVectorSymbolGroup::setupGraphicsObjects(const std::shared_ptr<::RenderingContextInterface> &context, bool forceAll) {
    int positionSize = is3d ? 3 : 2;

    for (auto &customDescriptor: customTextures) {
        customDescriptor.renderObject->setFrame(Quad2dD(Vec2D(-0.5, 0.5), Vec2D(0.5, 0.5), Vec2D(0.5, -0.5), Vec2D(-0.5, -0.5)), tileOrigin, is3d);
        customDescriptor.renderObject->loadTexture(context, customDescriptor.texture);
        customDescriptor.renderObject->asGraphicsObject()->setup(context);

        int32_t count = (int32_t)customDescriptor.featureIdentifiersUv.size();
        customDescriptor.renderObject->setPositions(SharedBytes((int64_t) customDescriptor.iconPositions.data(), count, positionSize * (int32_t) sizeof(float)));
        customDescriptor.renderObject->setTextureCoordinates(SharedBytes((int64_t) customDescriptor.iconTextureCoordinates.data(), count, 4 * (int32_t) sizeof(float)));

        customDescriptor.iconAlphas.setModified();
        customDescriptor.iconScales.setModified();
        customDescriptor.iconRotations.setModified();
        customDescriptor.iconOffsets.setModified();
    }

    for (size_t i = 0; i < textDescriptors.size(); i++) {
        const auto &textDescriptor = textDescriptors[i];
        const auto &textInstancedObject = textInstancedObjects[i];
        textInstancedObject->setFrame(Quad2dD(Vec2D(-0.5, 0.5), Vec2D(0.5, 0.5), Vec2D(0.5, -0.5), Vec2D(-0.5, -0.5)), tileOrigin, is3d);
        textInstancedObject->loadFont(context, *textDescriptor->fontResult->fontData, textDescriptor->fontResult->imageData);
        textInstancedObject->asGraphicsObject()->setup(context);
        textInstancedObject->setTextureCoordinates(
                SharedBytes((int64_t) textDescriptor->textTextureCoordinates.data(), (int32_t) textDescriptor->textRotations.size(), 4 * (int32_t) sizeof(float)));
        textInstancedObject->setStyleIndices(
                SharedBytes((int64_t) textDescriptor->textStyleIndices.data(), (int32_t) textDescriptor->textStyleIndices.size(), 1 * (int32_t) sizeof(uint16_t)));

        textDescriptor->textReferencePositions.setModified();
        textDescriptor->textStyles.setModified();
        textDescriptor->textScales.setModified();
        textDescriptor->textRotations.setModified();
        textDescriptor->textPositions.setModified();
        textDescriptor->textAlphas.setModified();
    }

    if (!forceAll) {
        return;
    }

    for(auto &spriteDescriptor : sprites) {
        if(spriteDescriptor.iconInstancedObject) {
            int32_t iconCount = (int32_t) spriteDescriptor.iconAlphas.size();
            spriteDescriptor.iconInstancedObject->setFrame(Quad2dD(Vec2D(-0.5, 0.5), Vec2D(0.5, 0.5), Vec2D(0.5, -0.5), Vec2D(-0.5, -0.5)), tileOrigin, is3d);
            spriteDescriptor.iconInstancedObject->loadTexture(context, spriteDescriptor.spriteTexture);
            spriteDescriptor.iconInstancedObject->asGraphicsObject()->setup(context);
            spriteDescriptor.iconInstancedObject->setPositions(SharedBytes((int64_t) spriteDescriptor.iconPositions.data(), iconCount, positionSize * (int32_t) sizeof(float)));
            spriteDescriptor.iconInstancedObject->setAlphas(SharedBytes((int64_t) spriteDescriptor.iconAlphas.data(), iconCount, (int32_t) sizeof(float)));
            spriteDescriptor.iconInstancedObject->setScales(SharedBytes((int64_t) spriteDescriptor.iconScales.data(), iconCount, 2 * (int32_t) sizeof(float)));
            spriteDescriptor.iconInstancedObject->setRotations(SharedBytes((int64_t) spriteDescriptor.iconRotations.data(), iconCount, 1 * (int32_t) sizeof(float)));
            spriteDescriptor.iconInstancedObject->setPositionOffset(SharedBytes((int64_t) spriteDescriptor.iconOffsets.data(), iconCount, 2 * (int32_t) sizeof(float)));
            spriteDescriptor.iconInstancedObject->setTextureCoordinates(SharedBytes((int64_t) spriteDescriptor.iconTextureCoordinates.data(), iconCount, 4 * (int32_t) sizeof(float)));
        }

        if(spriteDescriptor.stretchedInstancedObject) {
            int32_t iconCount = (int32_t) spriteDescriptor.stretchedIconAlphas.size();
            spriteDescriptor.stretchedInstancedObject->setFrame(Quad2dD(Vec2D(-0.5, 0.5), Vec2D(0.5, 0.5), Vec2D(0.5, -0.5), Vec2D(-0.5, -0.5)), tileOrigin, is3d);
            spriteDescriptor.stretchedInstancedObject->loadTexture(context, spriteDescriptor.spriteTexture);
            spriteDescriptor.stretchedInstancedObject->asGraphicsObject()->setup(context);
            spriteDescriptor.stretchedInstancedObject->setPositions(SharedBytes((int64_t) spriteDescriptor.stretchedIconPositions.data(), iconCount, positionSize * (int32_t) sizeof(float)));
            spriteDescriptor.stretchedInstancedObject->setAlphas(SharedBytes((int64_t) spriteDescriptor.stretchedIconAlphas.data(), iconCount, (int32_t) sizeof(float)));
            spriteDescriptor.stretchedInstancedObject->setScales(SharedBytes((int64_t) spriteDescriptor.stretchedIconScales.data(), iconCount, 2 * (int32_t) sizeof(float)));
            spriteDescriptor.stretchedInstancedObject->setRotations(SharedBytes((int64_t) spriteDescriptor.stretchedIconRotations.data(), iconCount, 1 * (int32_t) sizeof(float)));
            spriteDescriptor.stretchedInstancedObject->setStretchInfos(SharedBytes((int64_t) spriteDescriptor.stretchedIconStretchInfos.data(), iconCount, 10 * (int32_t) sizeof(float)));
            spriteDescriptor.stretchedInstancedObject->setTextureCoordinates(SharedBytes((int64_t) spriteDescriptor.stretchedIconTextureCoordinates.data(), iconCount, 4 * (int32_t) sizeof(float)));
        }
    }
}

void Tiled2dMapVectorSymbolGroup::addSprite(const std::shared_ptr<SpriteData> &spriteData, const std::shared_ptr<TextureHolderInterface> &spriteTexture) {
   
    // Skip if sprite already added.
    // This can occur because it is called when a sprite is done loading via
    // setupExistingSymbolWithSprite; this can race with the group being setup,
    // and the list passed to setupObjects may or may not contain that sprite.
    auto it = std::find_if(sprites.begin(), sprites.end(), [&spriteData](const SpriteIconDescriptor &spriteDescriptor) {
        return spriteData->identifier == spriteDescriptor.identifier;
    });
    if (it != sprites.end()) {
        return;
    }

    SpriteIconDescriptor &spriteDescriptor = sprites.emplace_back();
    spriteDescriptor.identifier = spriteData->identifier;
    spriteDescriptor.spriteTexture = spriteTexture;

    uint32_t sheetIndex = (uint32_t)sprites.size() - 1;
    std::string sheetName = spriteData->identifier;
    if (sheetName == "default") {
        sheetName = "";
    }
    spriteLookup.reserve(spriteLookup.size() + spriteData->sprites.size());
    spriteIconData.reserve(spriteLookup.size() + spriteData->sprites.size());
    for (auto &[iconName, spriteDesc] : spriteData->sprites) {
        SpriteIconId iconId{sheetName, iconName};
        assert(spriteLookup.count(iconId) == 0);
        uint32_t iconIndex = (uint32_t)spriteIconData.size();
        spriteLookup[iconId] = ResolvedSpriteIconId{sheetIndex, iconIndex};
        spriteIconData.push_back(spriteDesc);
    }
}

// Initialize or update sprite icon instanced object and buffers. Adapt the graphics objects to changed icon counts, initializing it only if icons should be visible.
// Returns true if a different render objects will need to be displayed (i.e. the render passes list needs to be updated).
bool Tiled2dMapVectorSymbolGroup::prepareIconObject(SpriteIconDescriptor &spriteDescriptor, uint32_t iconCount, uint32_t stretchedIconCount) {
    bool renderObjectsChanged = false;
    if(iconCount != 0 && spriteDescriptor.iconInstancedObject == nullptr) {
        auto strongMapInterface = this->mapInterface.lock();
        const auto context = strongMapInterface->getRenderingContext();

        auto alphaInstancedShader =
            is3d ? strongMapInterface->getShaderFactory()->createUnitSphereAlphaInstancedShader()->asShaderProgramInterface()
                 : strongMapInterface->getShaderFactory()->createAlphaInstancedShader()->asShaderProgramInterface();
        alphaInstancedShader->setBlendMode(layerBlendMode);
        spriteDescriptor.iconInstancedObject = strongMapInterface->getGraphicsObjectFactory()->createQuadInstanced(alphaInstancedShader);
#ifdef DEBUG
        spriteDescriptor.iconInstancedObject->asGraphicsObject()->setDebugLabel(layerDescription->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif
        spriteDescriptor.iconInstancedObject->setFrame(Quad2dD(Vec2D(-0.5, 0.5), Vec2D(0.5, 0.5), Vec2D(0.5, -0.5), Vec2D(-0.5, -0.5)), tileOrigin, is3d);
        spriteDescriptor.iconInstancedObject->loadTexture(context, spriteDescriptor.spriteTexture);
        spriteDescriptor.iconInstancedObject->asGraphicsObject()->setup(context);
        renderObjectsChanged = true;
    }

    if (stretchedIconCount != 0 && spriteDescriptor.stretchedInstancedObject == nullptr) {
        auto strongMapInterface = this->mapInterface.lock();
        const auto context = strongMapInterface->getRenderingContext();

        auto shader = strongMapInterface->getShaderFactory()->createStretchInstancedShader(is3d)->asShaderProgramInterface();
        shader->setBlendMode(layerBlendMode);
        spriteDescriptor.stretchedInstancedObject = strongMapInterface->getGraphicsObjectFactory()->createQuadStretchedInstanced(shader);
#ifdef DEBUG
        spriteDescriptor.stretchedInstancedObject->asGraphicsObject()->setDebugLabel(layerDescription->identifier + "_" + tileInfo.tileInfo.to_string_short());
#endif

        spriteDescriptor.stretchedInstancedObject->setFrame(Quad2dD(Vec2D(-0.5, 0.5), Vec2D(0.5, 0.5), Vec2D(0.5, -0.5), Vec2D(-0.5, -0.5)), tileOrigin, is3d);
        spriteDescriptor.stretchedInstancedObject->loadTexture(context, spriteDescriptor.spriteTexture);
        spriteDescriptor.stretchedInstancedObject->asGraphicsObject()->setup(context);
        renderObjectsChanged = true;
    }

    const int positionSize = is3d ? 3 : 2;

    if(spriteDescriptor.iconInstancedObject && spriteDescriptor.iconAlphas.size() != iconCount) {
        spriteDescriptor.iconInstancedObject->setInstanceCount(static_cast<int32_t>(iconCount));
        
        spriteDescriptor.iconAlphas.resize(iconCount, 0.0);
        spriteDescriptor.iconRotations.resize(iconCount, 0.0);
        spriteDescriptor.iconScales.resize(iconCount * 2, 0.0);
        spriteDescriptor.iconPositions.resize(iconCount * positionSize, 0.0);
        spriteDescriptor.iconTextureCoordinates.resize(iconCount * 4, 0.0);
        spriteDescriptor.iconOffsets.resize(iconCount * 2, 0.0);
    }


    if(spriteDescriptor.stretchedInstancedObject && spriteDescriptor.stretchedIconAlphas.size() != stretchedIconCount) {
        spriteDescriptor.stretchedInstancedObject->setInstanceCount(static_cast<int32_t>(stretchedIconCount));
        
        spriteDescriptor.stretchedIconAlphas.resize(stretchedIconCount, 0.0);
        spriteDescriptor.stretchedIconRotations.resize(stretchedIconCount, 0.0);
        spriteDescriptor.stretchedIconScales.resize(stretchedIconCount * 2, 0.0);
        spriteDescriptor.stretchedIconPositions.resize(stretchedIconCount * positionSize, 0.0);
        spriteDescriptor.stretchedIconStretchInfos.resize(stretchedIconCount * 10, 1.0);
        spriteDescriptor.stretchedIconTextureCoordinates.resize(stretchedIconCount * 4, 0.0);
    }
    return renderObjectsChanged;
}

bool Tiled2dMapVectorSymbolGroup::update(const double zoomIdentifier, const double rotation, const double scaleFactor, int64_t now, const Vec2I viewPortSize, const std::vector<float>& vpMatrix, const Vec3D& origin) {
    bool renderObjectsChanged = false;
    if (!isInitialized) {
        return renderObjectsChanged;
    }
    if (symbolObjects.empty()) {
        return renderObjectsChanged;
    }

    // Count the number of icons per sheet to update instance counts and buffer sizes.
    for(auto &spriteDescriptor : sprites) {
        spriteDescriptor.tmpIconCounter = 0;
        spriteDescriptor.tmpStretchedIconCounter = 0;
    }
    const auto &renderOrderedObjects = getRenderOrderedSymbolObjects();
    for (auto const &object: renderOrderedObjects) {
        auto spriteIconRef = object->getUpdatedSpriteIconRef(zoomIdentifier, spriteLookup);
        if(spriteIconRef && !object->hasCustomTexture) {
            const auto objectInstanceCounts = object->getInstanceCounts();
            
            auto &spriteDescriptor = sprites.at(spriteIconRef->sheet);
            spriteDescriptor.tmpIconCounter += objectInstanceCounts.icons;
            spriteDescriptor.tmpStretchedIconCounter += objectInstanceCounts.stretchedIcons;
        }
    }
    for(auto &spriteDescriptor : sprites) {
        renderObjectsChanged |= prepareIconObject(spriteDescriptor, spriteDescriptor.tmpIconCounter, spriteDescriptor.tmpStretchedIconCounter);
        spriteDescriptor.tmpIconCounter = 0;
        spriteDescriptor.tmpStretchedIconCounter = 0;
    }
    

        std::unordered_map<std::string, int32_t> textOffsets;
        int32_t singleTextOffset = 0;

        for (auto const &object : renderOrderedObjects) {
            auto spriteIconRef = object->getSpriteIconRef();

            // Resolve label placement before its icon reads isPlaced on this frame.
            auto font = object->getFont();
            if (font) {
                auto n = textDescriptors.size();

                if(n > 1) {
                    auto &name = font->fontData->info.name;

                    const auto &textDescriptor = std::find_if(textDescriptors.begin(), textDescriptors.end(),
                                                              [&name](const auto &textDescriptor) {
                        return name == textDescriptor->fontResult->fontData->info.name;
                    });

                    if (textDescriptor != textDescriptors.end()) {
                        int32_t currentTextOffset = textOffsets[name];
                        object->updateTextProperties((*textDescriptor)->textPositions, (*textDescriptor)->textReferencePositions,
                                                     (*textDescriptor)->textScales, (*textDescriptor)->textRotations,
                                                     (*textDescriptor)->textStyleIndices,
                                                     (*textDescriptor)->textAlphas, (*textDescriptor)->textStyles,
                                                     currentTextOffset,
                                                     zoomIdentifier, scaleFactor, rotation, now, viewPortSize, vpMatrix, origin);
                        textOffsets[name] = currentTextOffset;
                    }
                } else if(n == 1) {
                    // use first, as it has to be this one, otherwise multiple fonts
                    // would have been registered
                    const auto &td = *(textDescriptors.begin());
                    object->updateTextProperties(td->textPositions, td->textReferencePositions,
                                                 td->textScales, td->textRotations,
                                                 td->textStyleIndices,
                                                 td->textAlphas, td->textStyles,
                                                 singleTextOffset,
                                                 zoomIdentifier, scaleFactor, rotation, now, viewPortSize, vpMatrix, origin);
                }
            }

            if (object->hasCustomTexture && object->customTexturePage.has_value()) {
                auto &page = customTextures[*object->customTexturePage];
                uint32_t offset = object->customTextureOffset;
                object->updateIconProperties(page.iconPositions, page.iconScales, page.iconRotations, page.iconAlphas, page.iconOffsets, page.iconTextureCoordinates, offset, zoomIdentifier,scaleFactor, rotation, now, viewPortSize, page.texture, spriteIconData);
            } else if (spriteIconRef) {
                SpriteIconDescriptor &spriteDescriptor = sprites.at(spriteIconRef->sheet);
                if(object->getInstanceCounts().icons) {
                    uint32_t &iconOffset = spriteDescriptor.tmpIconCounter;
                    object->updateIconProperties(spriteDescriptor.iconPositions, spriteDescriptor.iconScales, spriteDescriptor.iconRotations, spriteDescriptor.iconAlphas, spriteDescriptor.iconOffsets, spriteDescriptor.iconTextureCoordinates, iconOffset, zoomIdentifier,
                                                 scaleFactor, rotation, now, viewPortSize, spriteDescriptor.spriteTexture, spriteIconData);
                } else {
                    uint32_t &stretchedIconOffset = spriteDescriptor.tmpStretchedIconCounter;
                    object->updateStretchIconProperties(spriteDescriptor.stretchedIconPositions, spriteDescriptor.stretchedIconScales, spriteDescriptor.stretchedIconRotations,
                                                        spriteDescriptor.stretchedIconAlphas, spriteDescriptor.stretchedIconStretchInfos, spriteDescriptor.stretchedIconTextureCoordinates, stretchedIconOffset, zoomIdentifier,
                                                        scaleFactor, rotation, now, viewPortSize, spriteDescriptor.spriteTexture, spriteIconData);
                }
            } else {
                object->resetLastIconProperties();
            }


        }

        const int positionSize = is3d ? 3 : 2;
        for (auto &customDescriptor: customTextures) {
            int32_t count = (int32_t)customDescriptor.featureIdentifiersUv.size();

            if (customDescriptor.iconPositions.wasModified()) {
                customDescriptor.renderObject->setPositions(
                        SharedBytes((int64_t) customDescriptor.iconPositions.data(), (int32_t) count, positionSize * (int32_t) sizeof(float)));
                customDescriptor.iconPositions.resetModificationFlag();
            }

            if (customDescriptor.iconAlphas.wasModified()) {
                customDescriptor.renderObject->setAlphas(
                                                         SharedBytes((int64_t) customDescriptor.iconAlphas.data(), (int32_t) count, (int32_t) sizeof(float)));
                customDescriptor.iconAlphas.resetModificationFlag();
            }

            if (customDescriptor.iconScales.wasModified()) {
                customDescriptor.renderObject->setScales(
                                                         SharedBytes((int64_t) customDescriptor.iconScales.data(), (int32_t) count, 2 * (int32_t) sizeof(float)));
                customDescriptor.iconScales.resetModificationFlag();
            }

            if (customDescriptor.iconRotations.wasModified()) {
                customDescriptor.renderObject->setRotations(
                                                            SharedBytes((int64_t) customDescriptor.iconRotations.data(), (int32_t) count, 1 * (int32_t) sizeof(float)));
                customDescriptor.iconRotations.resetModificationFlag();
            }

            if (customDescriptor.iconOffsets.wasModified()) {
                customDescriptor.renderObject->setPositionOffset(
                                                                 SharedBytes((int64_t) customDescriptor.iconOffsets.data(), (int32_t) count, 2 * (int32_t) sizeof(float)));
                customDescriptor.iconOffsets.resetModificationFlag();
            }

            if (customDescriptor.iconTextureCoordinates.wasModified()) {
                customDescriptor.renderObject->setTextureCoordinates(
                                                                 SharedBytes((int64_t) customDescriptor.iconTextureCoordinates.data(), (int32_t) count, 4 * (int32_t) sizeof(float)));
                customDescriptor.iconTextureCoordinates.resetModificationFlag();
            }
        }

        for (auto &spriteDescriptor: sprites) {
            if(spriteDescriptor.iconInstancedObject) {
                int32_t iconCount = (int32_t) spriteDescriptor.iconAlphas.size();
                if (spriteDescriptor.iconPositions.wasModified()) {
                    spriteDescriptor.iconInstancedObject->setPositions(
                                                      SharedBytes((int64_t) spriteDescriptor.iconPositions.data(), iconCount, positionSize * (int32_t) sizeof(float)));
                    spriteDescriptor.iconPositions.resetModificationFlag();
                }

                if (spriteDescriptor.iconAlphas.wasModified()) {
                    spriteDescriptor.iconInstancedObject->setAlphas(
                                                   SharedBytes((int64_t) spriteDescriptor.iconAlphas.data(), iconCount, (int32_t) sizeof(float)));
                    spriteDescriptor.iconAlphas.resetModificationFlag();
                }

                if (spriteDescriptor.iconScales.wasModified()) {
                    spriteDescriptor.iconInstancedObject->setScales(
                                                   SharedBytes((int64_t) spriteDescriptor.iconScales.data(), iconCount, 2 * (int32_t) sizeof(float)));
                    spriteDescriptor.iconScales.resetModificationFlag();
                }

                if (spriteDescriptor.iconRotations.wasModified()) {
                    spriteDescriptor.iconInstancedObject->setRotations(
                                                      SharedBytes((int64_t) spriteDescriptor.iconRotations.data(), iconCount, 1 * (int32_t) sizeof(float)));
                    spriteDescriptor.iconRotations.resetModificationFlag();
                }

                if (spriteDescriptor.iconOffsets.wasModified()) {
                    spriteDescriptor.iconInstancedObject->setPositionOffset(
                                                           SharedBytes((int64_t) spriteDescriptor.iconOffsets.data(), iconCount, 2 * (int32_t) sizeof(float)));
                    spriteDescriptor.iconOffsets.resetModificationFlag();
                }

                if (spriteDescriptor.iconTextureCoordinates.wasModified()) {
                    spriteDescriptor.iconInstancedObject->setTextureCoordinates(
                                                           SharedBytes((int64_t) spriteDescriptor.iconTextureCoordinates.data(), iconCount, 4 * (int32_t) sizeof(float)));
                    spriteDescriptor.iconTextureCoordinates.resetModificationFlag();
                }
            }

            if(spriteDescriptor.stretchedInstancedObject) {
                int32_t iconCount = (int32_t) spriteDescriptor.stretchedIconAlphas.size();
                if (spriteDescriptor.stretchedIconPositions.wasModified()) {
                    spriteDescriptor.stretchedInstancedObject->setPositions(SharedBytes((int64_t) spriteDescriptor.stretchedIconPositions.data(), iconCount,
                                                                       positionSize * (int32_t) sizeof(float)));
                    spriteDescriptor.stretchedIconPositions.resetModificationFlag();
                }

                if (spriteDescriptor.stretchedIconAlphas.wasModified()) {
                    spriteDescriptor.stretchedInstancedObject->setAlphas(SharedBytes((int64_t) spriteDescriptor.stretchedIconAlphas.data(), iconCount,
                                                                    (int32_t) sizeof(float)));
                    spriteDescriptor.stretchedIconAlphas.resetModificationFlag();
                }

                if (spriteDescriptor.stretchedIconScales.wasModified()) {
                    spriteDescriptor.stretchedInstancedObject->setScales(SharedBytes((int64_t) spriteDescriptor.stretchedIconScales.data(), iconCount,
                                                                    2 * (int32_t) sizeof(float)));
                    spriteDescriptor.stretchedIconScales.resetModificationFlag();
                }

                if (spriteDescriptor.stretchedIconRotations.wasModified()) {
                    spriteDescriptor.stretchedInstancedObject->setRotations(SharedBytes((int64_t) spriteDescriptor.stretchedIconRotations.data(), iconCount,
                                                                       1 * (int32_t) sizeof(float)));
                    spriteDescriptor.stretchedIconRotations.resetModificationFlag();
                }

                if (spriteDescriptor.stretchedIconStretchInfos.wasModified()) {
                    spriteDescriptor.stretchedInstancedObject->setStretchInfos(SharedBytes((int64_t) spriteDescriptor.stretchedIconStretchInfos.data(), iconCount,
                                                                          10 * (int32_t) sizeof(float)));
                    spriteDescriptor.stretchedIconStretchInfos.resetModificationFlag();
                }

                if (spriteDescriptor.stretchedIconTextureCoordinates.wasModified()) {
                    spriteDescriptor.stretchedInstancedObject->setTextureCoordinates(SharedBytes((int64_t) spriteDescriptor.stretchedIconTextureCoordinates.data(), iconCount,
                                                                          4 * (int32_t) sizeof(float)));
                    spriteDescriptor.stretchedIconTextureCoordinates.resetModificationFlag();
                }
            }
        }

        for (size_t i = 0; i < textDescriptors.size(); i++) {
            const auto &textDescriptor = textDescriptors[i];
            const auto &textInstancedObject = textInstancedObjects[i];
            if (textDescriptor->textPositions.wasModified()) {
                textInstancedObject->setPositions(
                                                  SharedBytes((int64_t) textDescriptor->textPositions.data(), (int32_t) textDescriptor->textRotations.size(), 2 * (int32_t) sizeof(float)));
                textDescriptor->textPositions.resetModificationFlag();
            }
            if (is3d && textDescriptor->textReferencePositions.wasModified()) {
                textInstancedObject->setReferencePositions(
                        SharedBytes((int64_t) textDescriptor->textReferencePositions.data(), (int32_t) textDescriptor->textRotations.size(), positionSize * (int32_t) sizeof(float)));
                textDescriptor->textReferencePositions.resetModificationFlag();
            }

            if (textDescriptor->textStyles.wasModified()) {
                textInstancedObject->setStyles(SharedBytes((int64_t) textDescriptor->textStyles.data(), (int32_t) textDescriptor->textStyles.size() / 4, 4 * (int32_t) sizeof(float)));
                textDescriptor->textStyles.resetModificationFlag();
            }

            if (textDescriptor->textStyleIndices.wasModified()) {
                textInstancedObject->setStyleIndices(SharedBytes(
                    (int64_t) textDescriptor->textStyleIndices.data(),
                    (int32_t) textDescriptor->textStyleIndices.size(), sizeof(uint16_t)));
                textDescriptor->textStyleIndices.resetModificationFlag();
            }

            if (textDescriptor->textScales.wasModified()) {
                textInstancedObject->setScales(SharedBytes((int64_t) textDescriptor->textScales.data(), (int32_t) textDescriptor->textRotations.size(), 2 * (int32_t) sizeof(float)));
                textDescriptor->textScales.resetModificationFlag();
            }

            if (textDescriptor->textAlphas.wasModified()) {
                textInstancedObject->setAlphas(SharedBytes((int64_t) textDescriptor->textAlphas.data(), (int32_t) textDescriptor->textAlphas.size(), 1 * (int32_t) sizeof(float)));
                textDescriptor->textAlphas.resetModificationFlag();
            }

            if (textDescriptor->textRotations.wasModified()) {
                textInstancedObject->setRotations(
                                                  SharedBytes((int64_t) textDescriptor->textRotations.data(), (int32_t) textDescriptor->textRotations.size(), 1 * (int32_t) sizeof(float)));
                textDescriptor->textRotations.resetModificationFlag();
            }

        }

#ifdef DRAW_TEXT_BOUNDING_BOX

        if (boundingBoxLayerObject) {
            std::vector<std::tuple<std::vector<::Coord>, int>> vertices;
            std::vector<uint16_t> indices;


            auto camera = mapInterface.lock()->getCamera();
            auto renderingContext = mapInterface.lock()->getRenderingContext();

            auto viewport = renderingContext->getViewportSize();
            auto angle = camera->getRotation();
            auto origin = camera->asCameraInterface()->getOrigin();
            auto vpMatrix = *camera->getLastVpMatrixD();

            int32_t currentVertexIndex = 0;

            double halfWidth = viewport.x / 2.0f;
            double halfHeight = viewport.y / 2.0f;
            double sinNegGridAngle(std::sin(-angle * M_PI / 180.0));
            double cosNegGridAngle(std::cos(-angle * M_PI / 180.0));
            Vec4D temp1 = {0,0,0,0}, temp2 = {0,0,0,0};
            // absolute camera position for the globe horizon test (getLastCameraPosition is origin-relative)
            const auto lastCameraPosition = camera->getLastCameraPosition();
            const Vec3D cameraPosition =
                lastCameraPosition
                    ? Vec3D(lastCameraPosition->x + origin.x, lastCameraPosition->y + origin.y, lastCameraPosition->z + origin.z)
                    : Vec3D(0.0, 0.0, 0.0);
            CollisionUtil::CollisionEnvironment env(vpMatrix, is3d, temp1, temp2, halfWidth, halfHeight, sinNegGridAngle, cosNegGridAngle, origin, cameraPosition);


            if (lastClickHitCircle) {
                double x = ((lastClickHitCircle->x / viewport.x) * 2.0) - 1.0;
                double y = ((lastClickHitCircle->y / viewport.y) * 2.0) - 1.0;
                float aspectRatio = float(viewport.x) / float(viewport.y);
                double radius = lastClickHitCircle->radius / halfWidth;

                const size_t numCirclePoints = 8;
                std::vector<Coord> coords;
                coords.emplace_back(CoordinateSystemIdentifiers::RENDERSYSTEM(),
                                    x, y, 0.0);
                for (size_t i = 0; i < numCirclePoints; i++) {
                    float angle = i * (2 * M_PI / numCirclePoints);
                    coords.emplace_back(CoordinateSystemIdentifiers::RENDERSYSTEM(),
                                        x + radius * std::cos(angle),
                                        y + radius * aspectRatio * std::sin(angle),
                                        0.0);

                    indices.push_back(currentVertexIndex);
                    indices.push_back(currentVertexIndex + i + 1);
                    indices.push_back(currentVertexIndex + (i + 1) % numCirclePoints + 1);
                }
                vertices.push_back({coords, 2});

                currentVertexIndex += (numCirclePoints + 1);
            }

            std::vector<CollisionCircleD> circles;
            for (const auto &object: symbolObjects) {
                if (currentVertexIndex >= std::numeric_limits<uint16_t>::max()) {
                    LogError <<= "Too many debug collision primitives for uint16 vertex indices!";
                    break;
                }

                if (!object->getIsOpaque()) continue;

                if (!object->isCoordinateOwner) continue;


#ifndef DRAW_TEXT_BOUNDING_BOX_WITH_COLLISIONS
                if (object->animationCoordinator->isColliding()) {
                    continue;
                }
#endif


                object->fillMapAlignedBoundingCircles(circles, zoomIdentifier, false, true);
                if (labelRotationAlignment == SymbolAlignment::MAP && !circles.empty()) {

                    for (const auto &circle: circles) {
                        auto projectedCircle = CollisionUtil::getProjectedCircle(circle, env);
                        if (!projectedCircle) {
                            continue;
                        }

                        projectedCircle->x = ((projectedCircle->x / viewport.x) * 2.0) - 1.0;
                        projectedCircle->y = ((projectedCircle->y / viewport.y) * 2.0) - 1.0;
                        float aspectRatio = float(viewport.x) / float(viewport.y);
                        projectedCircle->radius = projectedCircle->radius / halfWidth;

                        const size_t numCirclePoints = 8;
                        std::vector<Coord> coords;
                        coords.emplace_back(CoordinateSystemIdentifiers::RENDERSYSTEM(),
                                            projectedCircle->x, projectedCircle->y, 0.0);
                        for (size_t i = 0; i < numCirclePoints; i++) {
                            float angle = i * (2 * M_PI / numCirclePoints);
                            coords.emplace_back(CoordinateSystemIdentifiers::RENDERSYSTEM(),
                                                projectedCircle->x + projectedCircle->radius * std::cos(angle),
                                                projectedCircle->y + projectedCircle->radius * aspectRatio * std::sin(angle),
                                                0.0);

                            indices.push_back(currentVertexIndex);
                            indices.push_back(currentVertexIndex + i + 1);
                            indices.push_back(currentVertexIndex + (i + 1) % numCirclePoints + 1);
                        }
                        vertices.push_back({coords, (object->animationCoordinator->isColliding()) ? 1 : 0});

                        currentVertexIndex += (numCirclePoints + 1);
                    }
                } else {
                    const auto &viewportAlignedBox = object->getViewportAlignedBoundingBox(zoomIdentifier, false, false);
                    if (viewportAlignedBox) {
                        auto projectedRectangle = CollisionUtil::getProjectedRectangle(*viewportAlignedBox, env);
                        if (projectedRectangle) {
                            projectedRectangle->x = ((projectedRectangle->x / viewport.x) * 2.0) - 1.0;
                            projectedRectangle->y = ((projectedRectangle->y / viewport.y) * 2.0) - 1.0;
                            projectedRectangle->width = (projectedRectangle->width / halfWidth);
                            projectedRectangle->height = (projectedRectangle->height / halfHeight);

                            vertices.push_back({std::vector<::Coord>{
                                    Coord(CoordinateSystemIdentifiers::RENDERSYSTEM(), projectedRectangle->x, projectedRectangle->y,0.0),
                                    Coord(CoordinateSystemIdentifiers::RENDERSYSTEM(), projectedRectangle->x + projectedRectangle->width, projectedRectangle->y, 0.0),
                                    Coord(CoordinateSystemIdentifiers::RENDERSYSTEM(), projectedRectangle->x + projectedRectangle->width, projectedRectangle->y + projectedRectangle->height, 0.0),
                                    Coord(CoordinateSystemIdentifiers::RENDERSYSTEM(), projectedRectangle->x, projectedRectangle->y + projectedRectangle->height, 0.0),
                            }, object->animationCoordinator->isColliding() ? 1 : 0});

                            indices.push_back(currentVertexIndex);
                            indices.push_back(currentVertexIndex + 1);
                            indices.push_back(currentVertexIndex + 2);

                            indices.push_back(currentVertexIndex);
                            indices.push_back(currentVertexIndex + 2);
                            indices.push_back(currentVertexIndex + 3);

                            currentVertexIndex += 4;
                        }
                    }
                }

                boundingBoxLayerObject->getPolygonObject()->clear();
                boundingBoxLayerObject->setVertices(vertices, indices, false);
                boundingBoxLayerObject->getPolygonObject()->setup(mapInterface.lock()->getRenderingContext());
            }
        }
#endif
    return renderObjectsChanged;
}

void Tiled2dMapVectorSymbolGroup::rebuildRenderOrderedSymbolObjects() {
    renderOrderedSymbolObjects.clear();
    if (symbolObjects.size() < 2) {
        return;
    }
    if (layerDescription->style.symbolSortKeyNeedsRecomputation()) {
        return;
    }

    renderOrderedSymbolObjects = symbolObjects;
    std::stable_sort(renderOrderedSymbolObjects.begin(), renderOrderedSymbolObjects.end(),
                     [](const std::shared_ptr<Tiled2dMapVectorSymbolObject> &a, const std::shared_ptr<Tiled2dMapVectorSymbolObject> &b) {
                         return a->symbolSortKey < b->symbolSortKey;
                     });

    const bool orderChanged = !std::equal(
            renderOrderedSymbolObjects.begin(),
            renderOrderedSymbolObjects.end(),
            symbolObjects.begin(),
            [](const std::shared_ptr<Tiled2dMapVectorSymbolObject> &a, const std::shared_ptr<Tiled2dMapVectorSymbolObject> &b) {
                return a.get() == b.get();
            });
    if (!orderChanged) {
        renderOrderedSymbolObjects.clear();
    }
}

const std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>>& Tiled2dMapVectorSymbolGroup::getRenderOrderedSymbolObjects() const {
    return renderOrderedSymbolObjects.empty() ? symbolObjects : renderOrderedSymbolObjects;
}

std::optional<Tiled2dMapVectorSymbolSubLayerPositioningWrapper>
Tiled2dMapVectorSymbolGroup::getPositioning(std::vector<::Vec2D>::const_iterator &iterator, const std::vector<::Vec2D> &collection,
                                            const double interpolationValue) {

    double distance = 10;

    Vec2D curPoint(iterator->x, iterator->y);


    auto prev = iterator;
    if (prev == collection.begin()) { return std::nullopt; }

    auto onePrev = std::prev(iterator);

    while (Vec2DHelper::distance(Vec2D(prev->x, prev->y), curPoint) < distance) {
        prev = std::prev(prev);

        if (prev == collection.begin()) {
            break;
        }
    }


    auto next = iterator;
    if (next == collection.end()) { return std::nullopt; }

    while (Vec2DHelper::distance(Vec2D(next->x, next->y), curPoint) < distance) {
        next = std::next(next);

        if (next == collection.end()) {
            next = std::prev(next);
            break;
        }
    }

    double angle = -atan2(prev->y - next->y, -(prev->x - next->x)) * (180.0 / M_PI);
    auto midpoint = Vec2D(onePrev->x * (1.0 - interpolationValue) + iterator->x * interpolationValue,
                          onePrev->y * (1.0 - interpolationValue) + iterator->y * interpolationValue);
    return Tiled2dMapVectorSymbolSubLayerPositioningWrapper(angle, midpoint);
}

std::shared_ptr<Tiled2dMapVectorSymbolObject>
Tiled2dMapVectorSymbolGroup::createSymbolObject(const Tiled2dMapVersionedTileInfo &tileInfo,
                                                const std::string &layerIdentifier,
                                                const std::shared_ptr<SymbolVectorLayerDescription> &description,
                                                const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                                const std::shared_ptr<FeatureContext> &featureContext,
                                                const std::vector<FormattedStringEntry> &text,
                                                const std::string &fullText,
                                                const ::Vec2D &coordinate,
                                                const std::shared_ptr<SymbolLineGeometryCache> &lineGeometryCache,
                                                const std::vector<std::string> &fontList,
                                                const Anchor &textAnchor,
                                                const std::optional<double> &angle,
                                                const TextJustify &textJustify,
                                                const TextSymbolPlacement &textSymbolPlacement,
                                                const bool hideIcon,
                                                std::shared_ptr<SymbolAnimationCoordinatorMap> animationCoordinatorMap,
                                                const size_t symbolTileIndex,
                                                const bool hasCustomTexture,
                                                const uint16_t styleIndex) {
    const auto fontIt = fontResults.find(fontList);
    auto fontResult = fontIt == fontResults.end() ? nullptr : fontIt->second;
    static const std::unordered_map<std::string, int> emptyGlyphIndex;
    const auto glyphIndexIt = fontGlyphIndices.find(fontList);
    const auto &glyphIndex = glyphIndexIt == fontGlyphIndices.end() ? emptyGlyphIndex : glyphIndexIt->second;
    auto symbolObject = std::make_shared<Tiled2dMapVectorSymbolObject>(mapInterface, layerConfig, fontResult, tileInfo, layerIdentifier,
                                                          description, featureContext, text, fullText, coordinate, lineGeometryCache,
                                                          fontList, glyphIndex, textAnchor, angle, textJustify, textSymbolPlacement, hideIcon, animationCoordinatorMap,
                                                          featureStateManager, usedKeys, symbolTileIndex, hasCustomTexture, dpFactor,
                                                          is3d, tileOrigin, styleIndex);
    symbolObject->setAlpha(alpha);
    const auto counts = symbolObject->getInstanceCounts();
    if (counts.icons + counts.stretchedIcons + counts.textCharacters == 0) {
        return nullptr;
    } else {
        return symbolObject;
    }
}

const std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>>& Tiled2dMapVectorSymbolGroup::getSymbolObjectsForCollision() const {
    return symbolObjects;
}

std::optional<std::tuple<Coord, VectorLayerFeatureInfo>> Tiled2dMapVectorSymbolGroup::onClickConfirmed(const CircleD &clickHitCircle, double zoomIdentifier, CollisionUtil::CollisionEnvironment &collisionEnvironment) {
    if (!anyInteractable) {
        return std::nullopt;
    }
    auto strongVectorLayer = vectorLayer.lock();
    if (!strongVectorLayer) {
        return std::nullopt;
    }
    const StringInterner& stringTable = strongVectorLayer->getStringInterner();
#ifdef DRAW_TEXT_BOUNDING_BOX
    lastClickHitCircle = clickHitCircle;
    mapInterface.lock()->invalidate();
#endif
    for (auto iter = symbolObjects.rbegin(); iter != symbolObjects.rend(); ++iter) {
        const auto result = (*iter)->onClickConfirmed(clickHitCircle, zoomIdentifier, collisionEnvironment, stringTable);
        if (result) {
            return result;
        }
    }
    return std::nullopt;
}

void Tiled2dMapVectorSymbolGroup::setTerrainElevationReader(const std::shared_ptr<TerrainElevationReader> &reader) {
    // Another group in the same tile may finish setup first. Do not cache the reader
    // before this group's objects exist; setupSymbolGroups will send it again.
    if (symbolObjects.empty()) return;
    if (terrainReaderApplied && appliedTerrainReader == reader) return;
    appliedTerrainReader = reader;
    terrainReaderApplied = true;
    std::vector<Coord> coordinates;
    coordinates.reserve(symbolObjects.size());
    for (const auto &symbolObject : symbolObjects) coordinates.push_back(symbolObject->getCoordinate());

    // One provider lock/batch per group, rather than one lock for every label.
    // A null reader means terrain was removed; a non-null reader may return NaN
    // while its DEM tiles are still loading.
    const auto heights = reader ? reader->sample(coordinates) : std::vector<double>{};
    for (size_t i = 0; i < symbolObjects.size(); ++i) {
        symbolObjects[i]->setTerrainElevation(reader, reader ? heights[i] / 6378137.0 : 0.0);
    }
}

void Tiled2dMapVectorSymbolGroup::setAlpha(float alpha) {
    for (auto const object: symbolObjects) {
        object->setAlpha(alpha);
    }
}

void Tiled2dMapVectorSymbolGroup::pause() {
    for(auto &spriteDescriptor : sprites) {
        if (spriteDescriptor.iconInstancedObject) {
            spriteDescriptor.iconInstancedObject->asGraphicsObject()->pause();
        }
        if (spriteDescriptor.stretchedInstancedObject) {
            spriteDescriptor.stretchedInstancedObject->asGraphicsObject()->pause();
        }
    }
    for (auto const &customTexture : customTextures) {
        customTexture.renderObject->asGraphicsObject()->pause();
    }
    for (const auto &textInstancedObject : textInstancedObjects) {
        textInstancedObject->asGraphicsObject()->pause();
    }
}

void Tiled2dMapVectorSymbolGroup::resume(const std::shared_ptr<::RenderingContextInterface> &context) {
    if (!isInitialized) {
        return;
    }

    for(auto &spriteDescriptor : sprites) {
        if (spriteDescriptor.iconInstancedObject) {
            spriteDescriptor.iconInstancedObject->asGraphicsObject()->resume(context);
        }
        if (spriteDescriptor.stretchedInstancedObject) {
            spriteDescriptor.stretchedInstancedObject->asGraphicsObject()->resume(context);
        }
    }
    for (auto const &customTexture : customTextures) {
        customTexture.renderObject->asGraphicsObject()->resume(context);
    }
    for (const auto &textInstancedObject : textInstancedObjects) {
        textInstancedObject->asGraphicsObject()->resume(context);
    }

    setupGraphicsObjects(context, true);
}

void Tiled2dMapVectorSymbolGroup::clearGraphics() {
    for(auto &spriteDescriptor : sprites) {
        if (spriteDescriptor.iconInstancedObject) {
            spriteDescriptor.iconInstancedObject->asGraphicsObject()->clear();
        }
        if (spriteDescriptor.stretchedInstancedObject) {
            spriteDescriptor.stretchedInstancedObject->asGraphicsObject()->clear();
        }
    }
    for (auto const &customTexture : customTextures) {
        customTexture.renderObject->asGraphicsObject()->clear();
    }
    for (auto const &object: symbolObjects) {
        object->resetLastIconProperties();
        object->resetLastTextProperties();
    }
    for (const auto &textInstancedObject : textInstancedObjects) {
        textInstancedObject->asGraphicsObject()->clear();
    }
}

void Tiled2dMapVectorSymbolGroup::placedInCache() {
    for (auto const object: symbolObjects) {
        object->placedInCache();
    }
}

void Tiled2dMapVectorSymbolGroup::removeFromCache() {
    for (auto const object: symbolObjects) {
        object->removeFromCache();
    }
}


std::vector<std::shared_ptr< ::RenderObjectInterface>> Tiled2dMapVectorSymbolGroup::getRenderObjects() {
    std::vector<std::shared_ptr< ::RenderObjectInterface>> renderObjects;

    for(auto &spriteDescriptor : sprites) {
        auto iconObject = spriteDescriptor.iconInstancedObject;
        if (iconObject) {
            renderObjects.push_back(
                std::make_shared<RenderObject>(iconObject->asGraphicsObject(), iconObject->asMaskingObject()));
        }
        auto stretchIconObject = spriteDescriptor.stretchedInstancedObject;
        if (stretchIconObject) {
            renderObjects.push_back(std::make_shared<RenderObject>(stretchIconObject->asGraphicsObject(),
                                                                   stretchIconObject->asMaskingObject()));
        }
    }

    for (const auto &descriptor: customTextures) {
        renderObjects.push_back(std::make_shared<RenderObject>(descriptor.renderObject->asGraphicsObject(),
                                                               descriptor.renderObject->asMaskingObject()));
    }

    for (const auto &textInstancedObject : textInstancedObjects) {
        renderObjects.push_back(std::make_shared<RenderObject>(textInstancedObject->asGraphicsObject()));
    }

#ifdef DRAW_TEXT_BOUNDING_BOX
    auto boundingBoxLayerObject = this->boundingBoxLayerObject;
    if (boundingBoxLayerObject) {
        renderObjects.push_back(std::make_shared<RenderObject>(boundingBoxLayerObject->getPolygonObject(), true));
    }
#endif

    return renderObjects;
}
