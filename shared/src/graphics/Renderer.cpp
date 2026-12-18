/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Renderer.h"
#include "CameraInterface.h"
#include "LogarithmicDepthSettings.h"
#include "Matrix.h"
#include "RenderPass.h"
#include "RenderObject.h"
#include "RenderObjectInterface.h"
#include "ComputeObjectInterface.h"
#include <Logger.h>
#include <algorithm>

void Renderer::addToRenderQueue(const std::shared_ptr<RenderPassInterface> &renderPass) {
    int32_t renderPassIndex = renderPass->getRenderPassConfig().renderPassIndex;
    auto &passes = renderQueue[renderPassIndex];
    // Offscreen renderers may prepare repeatedly while waiting for data. The same pass must still
    // be drawn only once, otherwise alpha blending is amplified by every preparation cycle.
    if (std::find(passes.begin(), passes.end(), renderPass) == passes.end()) {
        passes.push_back(renderPass);
    }
}


void Renderer::addToComputeQueue(const std::shared_ptr<ComputePassInterface> &computePass) {
    computeQueue.push_back(computePass);
}

void Renderer::clearQueues() {
    renderQueue.clear();
    computeQueue.clear();
}

/** Ensure calling on graphics thread */
void Renderer::drawFrame(const std::shared_ptr<RenderingContextInterface> &renderingContext,
                         const std::shared_ptr<CameraInterface> &camera, const /*nullable*/ std::shared_ptr<RenderTargetInterface> & target) {

    const auto vpMatrix = camera->getVpMatrix();
    const auto vpMatrixPointer = (int64_t)vpMatrix.data();
	const auto origin = camera->getOrigin();
    const auto logarithmicDepthSettings = camera->getLogarithmicDepthSettings();
    const auto zeroOrigin = Vec3D(0, 0, 0);

    const double factor = camera->getScalingFactor();

    const auto identityMatrixPointer = (int64_t) identityMatrix.data();

    renderingContext->setupDrawFrame(vpMatrixPointer, origin, factor, logarithmicDepthSettings);

    uint8_t stencilContentMask = StencilBits::none;
    uint8_t knownZeroStencilBits = StencilBits::none;
    bool depthTexturePrepared = false;
    std::shared_ptr<const RenderPassCoverage> activeCoverage;
    uint8_t coverageBit = StencilBits::none;
    std::shared_ptr<MaskingObjectInterface> cachedCoverageClip;
    bool cachedCoverageClipScreenSpace = false;
    auto clearCoverageClip = [&] {
        if (cachedCoverageClip) {
            renderingContext->clearStencilMask(StencilBits::geometryMask);
            renderingContext->postRenderStencilMask();
            cachedCoverageClip.reset();
        }
    };

    for (const auto &[index, passes] : renderQueue) {
        for (const auto &pass : passes) {
            if (pass->getRenderPassConfig().renderTarget != target) {
                continue;
            }
            const auto passConfig = pass->getRenderPassConfig();
            const auto concretePass = std::dynamic_pointer_cast<RenderPass>(pass);
            if (!depthTexturePrepared && concretePass && concretePass->requiresDepthTexture()) {
                clearCoverageClip();
                renderingContext->prepareDepthTexture();
                knownZeroStencilBits = StencilBits::none;
                depthTexturePrepared = true;
            }
            const auto depthTestTarget = concretePass ? concretePass->getDepthTestTarget() : nullptr;
            const auto stencilOptions = concretePass ? concretePass->getStencilOptions() : RenderPassStencilOptions();
            const auto &maskObject = pass->getMaskingObject();
            const auto [maskObjectBit, clearBeforeMask, clearAfterMask, usesStencil] =
                stencilOptions.resolveMasks(maskObject != nullptr, passConfig.isPassMasked);
            const bool readsStencil = stencilOptions.read.isEnabled();
            const bool writesStencil = stencilOptions.write.isEnabled();
            const bool hasMask = maskObjectBit != StencilBits::none || readsStencil;
            const auto &coverage = stencilOptions.coverage;

            const auto &renderObjects = pass->getRenderObjects();

            if (readsStencil && (stencilContentMask & stencilOptions.read.readMask) != stencilOptions.read.readMask) {
                // A read pass without a preceding write would render against undefined stencil content.
                continue;
            }

            // External depth is read-only and scoped to an unmasked main-output pass.
            if (depthTestTarget && (target || usesStencil)) {
                continue;
            }
            bool prepared = false;

            auto scissoringRect = pass->getScissoringRect();
            // A cached tile clip is private to consecutive, unscissored coverage passes.
            const bool cacheCoverageClip = maskObjectBit == StencilBits::geometryMask &&
                coverage && !scissoringRect && !passConfig.isPassMasked;

            for (const auto &renderObject : renderObjects) {
                bool isScreenSpaceCoords = renderObject->isScreenSpaceCoords();

                if (renderObject->isHidden()) {
                    continue;
                }

                if (!prepared) {
                    if (!cacheCoverageClip) {
                        if (!scissoringRect && (clearBeforeMask & StencilBits::geometryMask)) {
                            // This pass will replace the clip with its own full-viewport clear.
                            cachedCoverageClip.reset();
                        } else {
                            clearCoverageClip();
                        }
                    }
                    const bool reuseCoverageClip = cacheCoverageClip && maskObject == cachedCoverageClip &&
                        cachedCoverageClipScreenSpace == isScreenSpaceCoords;

                    // Do not split the main encoder for an empty or fully hidden pass.
                    if (depthTestTarget) {
                        knownZeroStencilBits = StencilBits::none;
                        if (!renderingContext->setDepthTestTarget(depthTestTarget)) {
                            break;
                        }
                    }
                    if (usesStencil) {
                        renderingContext->preRenderStencilMask();
                    }

                    if (coverage && activeCoverage != coverage) {
                        coverageBit <<= 1;
                        if (!(coverageBit & StencilBits::layerCoverage)) {
                            coverageBit = 1;
                            renderingContext->clearStencilMask(StencilBits::layerCoverage);
                            stencilContentMask &= ~StencilBits::layerCoverage;
                        }
                        activeCoverage = coverage;
                    }

                    // A coverage batch may be reused by layers with different scissors.
                    // Clear the whole viewport before restricting this pass to its scissor.
                    if (scissoringRect) {
                        renderingContext->applyScissorRect(scissoringRect);
                    }

                    if (clearBeforeMask != StencilBits::none && !reuseCoverageClip) {
                        if (scissoringRect || (knownZeroStencilBits & clearBeforeMask) != clearBeforeMask) {
                            renderingContext->clearStencilMask(clearBeforeMask);
                        }
                        stencilContentMask = static_cast<uint8_t>(stencilContentMask & ~clearBeforeMask);
                    }

                    // A draw can write stencil. Only a subsequent full-viewport clear establishes known zero bits.
                    knownZeroStencilBits = StencilBits::none;
                    if (maskObjectBit != StencilBits::none && !reuseCoverageClip) {
                        auto maskWriteConfig = RenderPassConfig(passConfig.renderPassIndex, false, passConfig.renderTarget,
                                                                StencilBits::none, StencilBits::none,
                                                                maskObjectBit, maskObjectBit);
                        renderingContext->setupStencilWriteMask(maskWriteConfig.stencilWriteMask,
                                                               maskWriteConfig.stencilWriteReference);
                        maskObject->renderAsMask(renderingContext, maskWriteConfig, vpMatrixPointer,
                                                 identityMatrixPointer, origin, factor, isScreenSpaceCoords);
                        if (cacheCoverageClip) {
                            cachedCoverageClip = maskObject;
                            cachedCoverageClipScreenSpace = isScreenSpaceCoords;
                        } else {
                            stencilContentMask |= maskObjectBit;
                        }
                    }

                    prepared = true;
                }

                const auto &graphicsObject = renderObject->getGraphicsObject();
                const bool objectScreenSpaceCoords = renderObject->isScreenSpaceCoords();
                auto objectVpMatrixPointer = objectScreenSpaceCoords ? identityMatrixPointer : vpMatrixPointer;
                auto objectMMatrixPointer = identityMatrixPointer;
                auto objectOrigin = objectScreenSpaceCoords ? zeroOrigin : origin;
                if (auto renderObjectImpl = std::dynamic_pointer_cast<RenderObject>(renderObject)) {
                    if (!objectScreenSpaceCoords && renderObjectImpl->hasCustomVpMatrix()) {
                        objectVpMatrixPointer = renderObjectImpl->getCustomVpMatrixPointer();
                    }
                }
                std::vector<float> mMatrix;
                if (!objectScreenSpaceCoords && renderObject->hasCustomModelMatrix()) {
                    mMatrix = renderObject->getCustomModelMatrix();
                    if (mMatrix.size() == 16) {
                        objectMMatrixPointer = (int64_t)mMatrix.data();
                    }
                }

                if (writesStencil) {
                    // Some layer objects carry an explicit mask interface for the same underlying object
                    // as their graphics interface; others rely on the graphics object also being maskable.
                    auto maskingObject = renderObject->getMaskingObject();
                    if (!maskingObject) {
                        maskingObject = std::dynamic_pointer_cast<MaskingObjectInterface>(graphicsObject);
                    }
                    auto maskWriteConfig = RenderPassConfig(passConfig.renderPassIndex, false, passConfig.renderTarget,
                                                            StencilBits::none, StencilBits::none,
                                                            stencilOptions.write.writeMask,
                                                            stencilOptions.write.reference);
                    if (maskingObject) {
                        renderingContext->setupStencilWriteMask(maskWriteConfig.stencilWriteMask,
                                                               maskWriteConfig.stencilWriteReference);
                        maskingObject->renderAsMask(renderingContext, maskWriteConfig, objectVpMatrixPointer,
                                                    objectMMatrixPointer, objectOrigin, factor, objectScreenSpaceCoords);
                        stencilContentMask |= stencilOptions.write.writeMask;
                    }
                } else {
                    auto readConfig = passConfig;
                    if (hasMask) {
                        readConfig.stencilReadMask = stencilOptions.read.readMask | maskObjectBit;
                        readConfig.stencilReadReference = stencilOptions.read.reference | maskObjectBit;
                    }
                    if (coverage) {
                        readConfig.stencilReadMask |= coverageBit;
                        readConfig.stencilWriteMask = coverageBit;
                    }
                    graphicsObject->render(renderingContext, readConfig, objectVpMatrixPointer,
                                           objectMMatrixPointer, objectOrigin, hasMask || coverage, factor, objectScreenSpaceCoords);
                }
            }

            // Clear shared stencil bits at the end of the group even if the final raster pass draws nothing.
            const bool finishRasterClip = stencilOptions.rasterClip && (stencilContentMask & clearAfterMask) != 0;
            if (prepared || finishRasterClip) {
                if (clearAfterMask != StencilBits::none && !cacheCoverageClip) {
                    renderingContext->clearStencilMask(clearAfterMask);
                    if (!scissoringRect) {
                        knownZeroStencilBits |= clearAfterMask;
                    }
                    stencilContentMask = static_cast<uint8_t>(stencilContentMask & ~clearAfterMask);
                }

                if (usesStencil) {
                    renderingContext->postRenderStencilMask();
                }

                if (scissoringRect) {
                    renderingContext->applyScissorRect(std::nullopt);
                }
            }
            if (prepared && depthTestTarget) {
                renderingContext->setDepthTestTarget(nullptr);
                knownZeroStencilBits = StencilBits::none;
            }
        }
    }
    clearCoverageClip();
    if (!target) {
        renderQueue.clear();
    }
}

/** Ensure calling on graphics thread */
void Renderer::compute(const std::shared_ptr<RenderingContextInterface> &renderingContext,
                       const std::shared_ptr<CameraInterface> &camera) {
    double factor = camera->getScalingFactor();
    const auto vpMatrix = camera->getVpMatrix();
    const auto vpMatrixPointer = (int64_t)vpMatrix.data();
    const auto origin = camera->getOrigin();

    for (const auto &pass: computeQueue) {
        for (const auto &computeObject : pass->getComputeObjects())
            computeObject->compute(renderingContext, vpMatrixPointer, origin, factor);
    }
    computeQueue.clear();
}
