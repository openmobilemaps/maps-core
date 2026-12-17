#include "Tiled2dMapVectorSourceSymbolDataManager.h"
#include "Tiled2dMapVectorSymbolState.h"
#include "MapCamera3dInterface.h"
#include <utility>

namespace {
using Appearance = Tiled2dMapVectorSymbolState::Appearance;

// Compare shaping inputs. Paint, size, rotation and offset are evaluated continuously on the shared label.
bool sameLabel(SymbolVectorStyle &style, const EvaluationContext &a, const EvaluationContext &b) {
    return style.getTextField(a) == style.getTextField(b) && style.getTextFont(a) == style.getTextFont(b) &&
           style.getTextTransform(a) == style.getTextTransform(b) && style.getTextAnchor(a) == style.getTextAnchor(b) &&
           style.getTextVariableAnchor(a) == style.getTextVariableAnchor(b) && style.getTextJustify(a) == style.getTextJustify(b) &&
           style.getTextRadialOffset(a) == style.getTextRadialOffset(b) && style.getTextLetterSpacing(a) == style.getTextLetterSpacing(b) &&
           style.getTextLineHeight(a) == style.getTextLineHeight(b) && style.getTextMaxWidth(a) == style.getTextMaxWidth(b) &&
           style.getTextMaxAngle(a) == style.getTextMaxAngle(b) && style.getTextSymbolPlacement(a) == style.getTextSymbolPlacement(b) &&
           style.getTextRotationAlignment(a).value == style.getTextRotationAlignment(b).value &&
           style.getTextPitchAlignment(a).value == style.getTextPitchAlignment(b).value &&
           style.getSymbolSpacing(a) == style.getSymbolSpacing(b) && style.getIconOptional(a) == style.getIconOptional(b) &&
           style.getTextOptional(a) == style.getTextOptional(b);
}

void dispose(const std::shared_ptr<Appearance> &appearance) {
    if (appearance->group) appearance->group.syncAccess([](const auto &group) { group->clearGraphics(); });
}
}

void Tiled2dMapVectorSourceSymbolDataManager::captureSymbolStates(
    std::optional<uint64_t> identifier, const std::shared_ptr<Tiled2dMapVectorStateManager> &previous) {
    const auto map = mapInterface.lock();
    if (!map) return;
    const auto camera = map->getCamera();
    const double density = camera->getScreenDensityPpi() / 160.0;
    for (size_t i = 0; i < mapDescription->layers.size(); ++i) {
        const auto &layer = mapDescription->layers[i];
        if (layer->getType() != VectorLayerType::symbol) continue;
        const auto style = std::static_pointer_cast<SymbolVectorLayerDescription>(layer);
        if (!(style->featureStateTransitions || style->keepAlive) || (!identifier && !style->keepAlive)) continue;
        if (style->source != source) continue;
        const double zoom = layerConfig->getZoomIdentifier(camera->getZoom());
        if (zoom < style->minZoom || zoom > style->maxZoom) continue;
        const auto features = getStateFeatures(*style, identifier);
        for (const auto &[tile, feature] : features) {
            const auto context = std::get<0>(feature);
            const EvaluationContext evaluation(zoom, density, context, featureStateManager);
            if (!identifier && !style->keepAlive->evaluateOr(evaluation, false)) continue;
            const auto found = std::find_if(symbolStates.begin(), symbolStates.end(), [&, tile = tile](const auto &state) {
                return state->style == style && state->feature->identifier == context->identifier &&
                       (!state->originalTile() || state->tile.tileInfo == tile.tileInfo);
            });
            if (found != symbolStates.end()) continue;
            auto state = std::make_shared<Tiled2dMapVectorSymbolState>(style, tile, feature, static_cast<int32_t>(i),
                                                                      previous ? previous : featureStateManager->snapshot(context->identifier));
            state->requestedState = state->originalState;
            for (const auto &object : getSymbolsForState(style->identifier, context->identifier, false, state->originalTile())) object->setStateManager(state->originalState);
            symbolStates.push_back(std::move(state));
        }
    }
}

void Tiled2dMapVectorSourceSymbolDataManager::onFeatureStateChanged(
    uint64_t identifier, const std::shared_ptr<Tiled2dMapVectorStateManager> &previous,
    const std::shared_ptr<Tiled2dMapVectorStateManager> &requested) {
    captureSymbolStates(identifier, previous);
    for (const auto &state : symbolStates) {
        if (state->feature->identifier == identifier) state->requestedState = requested;
    }
    symbolStatesDirty = true;
}

bool Tiled2dMapVectorSourceSymbolDataManager::updateSymbolStates(int64_t now) {
    const auto mapInterface = this->mapInterface.lock();
    if (!mapInterface) return false;
    const auto camera = mapInterface->getCamera();
    const auto renderingContext = mapInterface->getRenderingContext();
    const auto viewport = renderingContext->getViewportSize();
    if (viewport.x <= 0 || viewport.y <= 0) return false;
    const double density = camera->getScreenDensityPpi() / 160.0;
    const double zoom = layerConfig->getZoomIdentifier(camera->getZoom());
    const auto stateId = featureStateManager->getCurrentState();
    // Zoom can change keep-alive expressions and layer visibility without replacing a tile.
    const bool refreshSources = std::exchange(symbolStatesDirty, false) || stateId != lastSymbolStateId ||
                                lastSymbolStateZoom != zoom;
    lastSymbolStateId = stateId;
    lastSymbolStateZoom = zoom;
    if (refreshSources) captureSymbolStates(std::nullopt);
    if (symbolStates.empty()) return false;
    const auto originals = [&](const Tiled2dMapVectorSymbolState &state, bool visibleOnly) {
        return getSymbolsForState(state.style->identifier, state.feature->identifier, visibleOnly, state.originalTile());
    };
    bool collisionChanged = false;
    const auto vp = camera->asCameraInterface()->getVpMatrix();
    const auto origin = camera->asCameraInterface()->getOrigin();
    const auto camera3d = camera->asMapCamera3d();
    const double rotation = camera3d && camera3d->isPoseCameraActive() ? 0.0 : camera->getRotation();
    retainedSymbols.clear();
    retainedSymbolGroups.clear();
    std::unordered_map<std::string, std::string> layersToReload;
    bool needsFrame = false;
    for (auto it = symbolStates.begin(); it != symbolStates.end();) {
        auto &state = **it;
        bool hideOriginals = refreshSources && state.active;
        const auto release = [&] {
            if (std::find(mapDescription->layers.begin(), mapDescription->layers.end(), state.style) != mapDescription->layers.end()) {
                layersToReload[state.style->identifier] = state.style->sourceLayer;
            }
            for (const auto &object : originals(state, false)) {
                object->setStateManager(featureStateManager);
                object->setStateHidden(false);
            }
            for (const auto &appearance : state.appearances) dispose(appearance);
            collisionChanged = true;
            symbolStateRenderPassesDirty = true;
        };
        if (std::find(mapDescription->layers.begin(), mapDescription->layers.end(), state.style) == mapDescription->layers.end()) {
            release();
            it = symbolStates.erase(it);
            continue;
        }
        if (refreshSources) {
            const auto sourceFeatures = getStateFeatures(*state.style, state.feature->identifier);
            auto sourceFeature = std::find_if(sourceFeatures.begin(), sourceFeatures.end(), [&](const auto &entry) {
                return entry.first == state.tile;
            });
            if (sourceFeature == sourceFeatures.end()) {
                sourceFeature = std::find_if(sourceFeatures.begin(), sourceFeatures.end(), [&](const auto &entry) {
                    return !state.originalTile() || entry.first.tileInfo == state.tile.tileInfo;
                });
            }
            const bool sourceVisible = sourceFeature != sourceFeatures.end();
            if (sourceVisible && !state.hasSameFeatureData(sourceFeature->second)) {
                // Source replacement updates the feature itself, independently of feature-state animation.
                release();
                state = Tiled2dMapVectorSymbolState(state.style, sourceFeature->first, sourceFeature->second, state.layerIndex,
                                                   featureStateManager->snapshot(state.feature->identifier));
                state.requestedState = state.originalState;
            } else if (sourceVisible && state.originalTile()) {
                state.tile = sourceFeature->first;
            }
            state.sourceVisible = sourceVisible;
        }
        const bool sourceVisible = state.sourceVisible;
        const EvaluationContext live(zoom, density, state.feature, featureStateManager);
        const bool keepAlive = state.style->keepAlive && state.style->keepAlive->evaluateOr(live, false);
        const bool allowed = (!state.style->filter || state.style->filter->evaluateOr(live, false)) &&
                             zoom >= state.style->minZoom && zoom <= state.style->maxZoom;
        const bool visible = allowed && (keepAlive || sourceVisible);

        const auto prepareGroup = [&](const std::shared_ptr<Appearance> &appearance) {
            appearance->state->copyGlobalStateFrom(*featureStateManager);
            appearance->style = std::shared_ptr<SymbolVectorLayerDescription>(
                static_cast<SymbolVectorLayerDescription *>(state.style->clone().release()));
            // Visibility remains live; the snapshot is only for the appearance being transitioned.
            appearance->style->filter.reset();
            auto groupMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
            appearance->group = Actor<Tiled2dMapVectorSymbolGroup>(groupMailbox, 0, std::weak_ptr<MapInterface>(mapInterface),
                vectorLayer.unsafe(),
                layerConfig, fontProviderManager.weakActor<FontProvider>(), state.tile,
                state.style->identifier, appearance->style, appearance->state, symbolDelegate);
            appearance->group.message(MFN(&Tiled2dMapVectorSymbolGroup::initializeRetained), state.features, appearance->preparation);
        };
        if (std::exchange(state.needsRebuild, false)) {
            // Retained geometry can outlive its tile. Reshape each transition endpoint using
            // its own feature state, preserving the target, progress and current weights.
            for (const auto &appearance : state.appearances) {
                dispose(appearance);
                appearance->objects.clear();
                appearance->setup = false;
                appearance->preparation = std::make_shared<std::atomic<SymbolPreparationState>>(SymbolPreparationState::Loading);
                prepareGroup(appearance);
            }
            state.renderObjects.clear();
            state.active = false;
            collisionChanged = true;
            symbolStateRenderPassesDirty = true;
        }
        const auto makeAppearance = [&](const std::shared_ptr<Tiled2dMapVectorStateManager> &snapshot) {
            auto appearance = std::make_shared<Appearance>();
            appearance->state = snapshot;
            prepareGroup(appearance);
            state.appearances.push_back(appearance);
            return appearance;
        };
        if (state.appearances.empty()) {
            state.target = makeAppearance(state.originalState);
            state.target->weight = state.target->startWeight = 1;
        }
        if (state.requestedState) {
            const auto requested = state.requestedState->getFeatureState(state.feature->identifier);
            auto found = std::find_if(state.appearances.begin(), state.appearances.end(), [&](const auto &appearance) {
                return appearance->state->getFeatureState(state.feature->identifier) == requested;
            });
            state.pending = found == state.appearances.end() ? makeAppearance(state.requestedState) : *found;
            state.requestedState.reset();
        }
        const auto pruneAppearances = [&] {
            state.appearances.erase(std::remove_if(state.appearances.begin(), state.appearances.end(), [&](const auto &appearance) {
                if (appearance != state.target && appearance != state.pending && appearance->weight == 0) {
                    dispose(appearance);
                    symbolStateRenderPassesDirty = true;
                    return true;
                }
                return false;
            }), state.appearances.end());
        };
        pruneAppearances();
        bool failedInitial = false;
        for (const auto &appearance : state.appearances) {
            appearance->state->copyGlobalStateFrom(*featureStateManager);
            if (appearance->preparation->load() != SymbolPreparationState::Ready) {
                if (appearance->preparation->load() == SymbolPreparationState::Failed && appearance == state.target && !state.active) failedInitial = true;
                continue;
            }
            if (!appearance->setup) {
                appearance->group.syncAccess([&](const auto &group) {
                    group->setupObjects(sprites);
                    appearance->objects = group->getSymbolObjectsForCollision();
                });
                appearance->style->style.setStateTransition(state.values);
                appearance->group.syncAccess([&](const auto &group) { group->updateLayerDescription(appearance->style); });
                appearance->setup = true;
                symbolStateRenderPassesDirty = true;
                appearance->spriteCount = sprites.size();
            }
            while (appearance->spriteCount < sprites.size()) {
                const auto &sprite = sprites[appearance->spriteCount++];
                symbolStateRenderPassesDirty = true;
                appearance->group.syncAccess([&](const auto &group) {
                    group->addSprite(sprite.first, sprite.second);
                });
            }
        }
        const auto assetsReady = [&](const std::shared_ptr<Appearance> &appearance) {
            if (!appearance || !appearance->setup || appearance->preparation->load() == SymbolPreparationState::Failed) return false;
            const EvaluationContext evaluation(zoom, density, state.feature, appearance->state);
            const auto text = state.style->style.getTextField(evaluation);
            const bool needsFont = std::any_of(text.begin(), text.end(), [](const auto &entry) { return !entry.text.empty(); });
            if (needsFont && std::none_of(appearance->objects.begin(), appearance->objects.end(), [](const auto &object) {
                return object->getFont() != nullptr;
            })) {
                appearance->preparation->store(SymbolPreparationState::Failed);
                return false;
            }
            if (!state.style->style.getIconImage(evaluation).value.empty() &&
                !state.style->style.getIconImageCustomProvider(evaluation) && appearance->objects.size() == 1 &&
                appearance->objects.front()->getInstanceCounts().stretchedIcons == 0) {
                const auto presentation = appearance->group.syncAccess([&](const auto &group) {
                    return group->getStatePresentation(zoom, state.style->style);
                });
                if (!presentation) {
                    if (sprites.size() == mapDescription->sprites.size()) appearance->preparation->store(SymbolPreparationState::Failed);
                    return false;
                }
            }
            return true;
        };
        if (!state.active && (failedInitial || state.target->preparation->load() == SymbolPreparationState::Failed)) {
            release();
            it = symbolStates.erase(it);
            continue;
        }
        if (!state.active && (assetsReady(state.target) || (state.target->setup && state.target->preparation->load() == SymbolPreparationState::Failed))) {
            state.active = true;
            hideOriginals = true;
            const auto visibleOriginals = originals(state, true);
            const EvaluationContext old(zoom, density, state.feature, state.originalState);
            for (const auto &object : state.target->objects) {
                const auto original = std::find_if(visibleOriginals.begin(), visibleOriginals.end(), [&](const auto &candidate) {
                    return candidate->isCoordinateOwner && candidate->getCoordinate() == object->getCoordinate();
                });
                if (original != visibleOriginals.end()) {
                    // Retention must preserve the original tie-break order between equal sort keys.
                    object->symbolTileIndex = (*original)->symbolTileIndex;
                    object->animationCoordinator->inheritVisibility(*(*original)->animationCoordinator, now,
                        state.style->style.getIconOpacity(old).value, state.style->style.getTextOpacity(old).value);
                    object->setHideFromCollision((*original)->animationCoordinator->isColliding());
                }
            }
        }
        if (!state.active) {
            if (state.target->preparation->load() == SymbolPreparationState::Failed) {
                release();
                it = symbolStates.erase(it);
            } else {
                ++it;
            }
            continue;
        }
        if (state.transition) {
            // Interpolated bounds and sort keys change placement even with a stationary camera.
            // Include the final frame before getIconAlpha clears the animation flag.
            if (state.transition->isIconAnimating()) {
                collisionChanged = true;
            }
            state.transition->enableAnimations(animationsEnabled);
            const double progress = state.transition->getIconAlpha(1, now);
            for (const auto &appearance : state.appearances) {
                appearance->weight = appearance->startWeight * (1 - progress) + (appearance == state.target ? progress : 0);
            }
        }
        if (state.pending && assetsReady(state.pending)) {
            if (state.pending != state.target) {
                for (const auto &object : state.pending->objects) {
                    const auto &previous = state.target->objects;
                    const auto match = std::find_if(previous.begin(), previous.end(), [&](const auto &candidate) {
                        return candidate->getCoordinate() == object->getCoordinate();
                    });
                    if (match != previous.end()) {
                        object->symbolTileIndex = (*match)->symbolTileIndex;
                        object->animationCoordinator->inheritAlphas(*(*match)->animationCoordinator, now);
                        object->setHideFromCollision((*match)->animationCoordinator->isColliding());
                    }
                }
                for (const auto &appearance : state.appearances) appearance->startWeight = appearance->weight;
                state.target = state.pending;
                state.transition = std::make_unique<SymbolAnimationCoordinator>(Vec2D(0, 0), 0, 0, 0,
                    state.style->featureStateTransitions ? state.style->style.getFeatureStateTransitionDuration() : 0,
                    state.style->featureStateTransitions ? state.style->style.getFeatureStateTransitionDelay() : 0,
                    state.style->style.getFeatureStateTransitionEasing());
                state.transition->enableAnimations(animationsEnabled);
                const double progress = state.transition->getIconAlpha(1, now);
                for (const auto &appearance : state.appearances) {
                    appearance->weight = appearance->startWeight * (1 - progress) + (appearance == state.target ? progress : 0);
                }
                collisionChanged = true;
            }
            state.pending.reset();
        } else if (state.pending && state.pending->preparation->load() == SymbolPreparationState::Failed) {
            LogError <<= "Unable to prepare feature-state appearance for " + state.style->identifier;
            state.pending.reset(); // Keep the last complete appearance when a resource cannot be loaded.
        }
        pruneAppearances();
        state.values->endpoints.clear();
        for (const auto &appearance : state.appearances) state.values->endpoints.push_back({appearance->state, appearance->weight});
        if (hideOriginals) for (const auto &object : originals(state, false)) {
            collisionChanged |= object->setStateHidden(true);
        }

        SymbolStatePresentation geometry;
        double geometryWeight = 0;
        for (const auto &appearance : state.appearances) {
            if (appearance->weight <= 0 || !appearance->setup) continue;
            const auto presentation = appearance->group.syncAccess([&](const auto &group) {
                return group->getStatePresentation(zoom, state.style->style);
            });
            if (!presentation) continue;
            geometryWeight += appearance->weight;
            geometry.width += presentation->width * appearance->weight;
            geometry.height += presentation->height * appearance->weight;
            geometry.offsetX += presentation->offsetX * appearance->weight;
            geometry.offsetY += presentation->offsetY * appearance->weight;
        }
        if (geometryWeight > 0) {
            geometry.hasIconGeometry = true;
            geometry.width /= geometryWeight; geometry.height /= geometryWeight;
            geometry.offsetX /= geometryWeight; geometry.offsetY /= geometryWeight;
        }
        std::vector<double> iconWeights, textWeights;
        for (const auto &appearance : state.appearances) {
            iconWeights.push_back(appearance->weight);
            textWeights.push_back(appearance->weight);
        }
        for (size_t i = 0; i < state.appearances.size(); ++i) {
            const EvaluationContext a(zoom, density, state.feature, state.appearances[i]->state);
            for (size_t j = 0; j < i; ++j) {
                const EvaluationContext b(zoom, density, state.feature, state.appearances[j]->state);
                if (textWeights[j] > 0 && sameLabel(state.style->style, a, b)) {
                    textWeights[j] += textWeights[i]; textWeights[i] = 0;
                    break;
                }
            }
            for (size_t j = 0; j < i; ++j) {
                const EvaluationContext b(zoom, density, state.feature, state.appearances[j]->state);
                if (iconWeights[j] > 0 && geometry.hasIconGeometry &&
                    state.style->style.getIconImage(a).value == state.style->style.getIconImage(b).value &&
                    state.style->style.getIconRotationAlignment(a) == state.style->style.getIconRotationAlignment(b)) {
                    iconWeights[j] += iconWeights[i]; iconWeights[i] = 0;
                    break;
                }
            }
        }
        auto representative = state.target;
        if (representative->objects.empty()) {
            for (const auto &appearance : state.appearances) if (appearance->weight > 0 && !appearance->objects.empty()) {
                representative = appearance;
                break;
            }
        }
        auto &colliders = retainedSymbols[state.style->identifier];
        if (visible) colliders.insert(colliders.end(), representative->objects.begin(), representative->objects.end());
        std::vector<std::shared_ptr<RenderObjectInterface>> renderObjects;
        bool fading = false;
        for (size_t i = 0; i < state.appearances.size(); ++i) {
            const auto &appearance = state.appearances[i];
            if (!appearance->setup) continue;
            auto presentation = geometry;
            presentation.hasIconGeometry &= appearance->objects.size() == 1;
            presentation.iconAlpha = iconWeights[i];
            presentation.textAlpha = textWeights[i];
            for (const auto &object : appearance->objects) {
                if (appearance != representative) {
                    const auto match = std::find_if(representative->objects.begin(), representative->objects.end(), [&](const auto &candidate) {
                        return candidate->getCoordinate() == object->getCoordinate();
                    });
                    if (match != representative->objects.end()) object->setHideFromCollision((*match)->animationCoordinator->isColliding());
                }
                object->setStatePresentation(presentation);
                object->animationCoordinator->enableAnimations(animationsEnabled);
            }
            appearance->group.syncAccess([&](const auto &group) {
                group->setTerrainElevationReader(terrainElevationReader);
                group->setAlpha(visible ? alpha : 0);
                symbolStateRenderPassesDirty |= group->update(zoom, rotation, camera->getScalingFactor(), now, viewport, vp, origin);
                const auto rendered = group->getRenderObjects();
                renderObjects.insert(renderObjects.end(), rendered.begin(), rendered.end());
            });
            if (visible) retainedSymbolGroups[state.style->identifier].push_back(appearance->group);
            for (const auto &object : appearance->objects) fading |= object->animationCoordinator->isAnimating();
        }
        needsFrame |= fading || (state.transition && state.transition->isIconAnimating());
        if (!sourceVisible && !keepAlive && !state.pending && !fading && (!state.transition || !state.transition->isIconAnimating())) {
            release();
            it = symbolStates.erase(it);
            continue;
        }
        state.renderObjects = std::move(renderObjects);
        ++it;
    }
    if (!layersToReload.empty()) {
        std::vector<SymbolLayerReload> identifiers;
        for (const auto &[layer, sourceLayer] : layersToReload) identifiers.push_back({sourceLayer, layer});
        // Rebuild cached copies on release so they cannot revive stale state-dependent labels or filters.
        WeakActor(mailbox, weak_from_this()).message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::reloadLayerContent), identifiers);
    }
    if (collisionChanged) vectorLayer.syncAccess([](const auto &layer) {
        if (auto strong = layer.lock()) strong->invalidateCollisionState();
    });
    if (needsFrame) mapInterface->invalidate();
    return needsFrame;
}

bool Tiled2dMapVectorSourceSymbolDataManager::hasPendingSymbolStates() const {
    return std::any_of(symbolStates.begin(), symbolStates.end(), [](const auto &state) {
        return state->needsRebuild || !state->active || state->pending || state->requestedState;
    });
}
