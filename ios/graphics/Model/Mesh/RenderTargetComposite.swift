/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

import Foundation
import MapCoreSharedModule
@preconcurrency import Metal

/// Composites offscreen mesh color onto the map, rejecting pixels where terrain is closer.
final class RenderTargetComposite: BaseGraphicsObject, @unchecked Sendable {
    private var sourceTarget: RenderTargetTexture?
    private var pipeline: MTLRenderPipelineState?
    private var depthSampler: MTLSamplerState?
    private var compositeDepth: MTLDepthStencilState?

    init(metalContext: MetalContext, label: String = "RenderTargetComposite") {
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(Sampler.magLinear.rawValue)!,
                label: label)
    }

    override func render(
        encoder: MTLRenderCommandEncoder,
        context: RenderingContext,
        renderPass pass: MCRenderPassConfig,
        vpMatrix _: Int64,
        mMatrix _: Int64,
        origin _: MCVec3D,
        isMasked _: Bool,
        screenPixelAsRealMeterFactor _: Double,
        isScreenSpaceCoords: Bool
    ) {
        guard isScreenSpaceCoords else { return }

        lock.lock()
        var sourceTarget = self.sourceTarget
        var pipeline = self.pipeline
        var depthSampler = self.depthSampler
        var compositeDepth = self.compositeDepth
        lock.unlock()

        if pipeline == nil {
            ensurePipeline()
            lock.lock()
            sourceTarget = self.sourceTarget
            pipeline = self.pipeline
            depthSampler = self.depthSampler
            compositeDepth = self.compositeDepth
            lock.unlock()
        }

        guard let sourceTarget, let pipeline, let depthSampler else { return }
        guard let colorTexture = sourceTarget.texture(context: context),
            let meshDepthTarget = context.getCreateOffscreenRenderTarget(RenderTargetTexture.triangleMeshDepthTargetName)
                as? RenderTargetTexture,
            let meshDepthTexture = meshDepthTarget.depthStencilTexture(context: context)
        else { return }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer { encoder.popDebugGroup() }
        #endif

        if let compositeDepth {
            encoder.setDepthStencilState(compositeDepth)
        } else {
            encoder.setDepthStencilState(context.defaultMask)
        }
        encoder.setRenderPipelineState(pipeline)
        encoder.setFragmentTexture(colorTexture, index: 0)
        encoder.setFragmentTexture(meshDepthTexture, index: 1)
        encoder.setFragmentSamplerState(sampler, index: 0)
        encoder.setFragmentSamplerState(depthSampler, index: 1)
        encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        encoder.setDepthStencilState(context.defaultMaskDepth)
    }

    private func ensurePipeline() {
        lock.withCritical {
            guard pipeline == nil else {
                ready = true
                return
            }

            let depthSamplerDescriptor = MTLSamplerDescriptor()
            depthSamplerDescriptor.minFilter = .nearest
            depthSamplerDescriptor.magFilter = .nearest
            depthSamplerDescriptor.sAddressMode = .clampToEdge
            depthSamplerDescriptor.tAddressMode = .clampToEdge
            depthSampler = device.makeSamplerState(descriptor: depthSamplerDescriptor)

            let depthStencilDescriptor = MTLDepthStencilDescriptor()
            depthStencilDescriptor.depthCompareFunction = .lessEqual
            depthStencilDescriptor.isDepthWriteEnabled = false
            compositeDepth = device.makeDepthStencilState(descriptor: depthStencilDescriptor)

            let source = """
                #include <metal_stdlib>
                using namespace metal;

                struct CompositeVertexOut {
                    float4 position [[position]];
                    float2 uv;
                };

                struct CompositeFragmentOut {
                    half4 color [[color(0)]];
                    float depth [[depth(any)]];
                };

                vertex CompositeVertexOut renderTargetCompositeVertex(uint vertexID [[vertex_id]]) {
                    constexpr float2 positions[3] = {
                        float2(-1.0, -1.0),
                        float2( 3.0, -1.0),
                        float2(-1.0,  3.0)
                    };
                    float2 position = positions[vertexID];
                    CompositeVertexOut out;
                    out.position = float4(position, 0.0, 1.0);
                    out.uv = float2(position.x * 0.5 + 0.5, 1.0 - (position.y * 0.5 + 0.5));
                    return out;
                }

                fragment CompositeFragmentOut renderTargetCompositeFragment(CompositeVertexOut in [[stage_in]],
                                                                            texture2d<half> colorTexture [[texture(0)]],
                                                                            depth2d<float> meshDepthTexture [[texture(1)]],
                                                                            sampler colorSampler [[sampler(0)]],
                                                                            sampler depthSampler [[sampler(1)]]) {
                    half4 color = colorTexture.sample(colorSampler, in.uv);
                    if (color.a <= half(0.0)) {
                        discard_fragment();
                    }
                    float meshDepth = meshDepthTexture.sample(depthSampler, in.uv);
                    CompositeFragmentOut out;
                    out.color = color;
                    out.depth = meshDepth;
                    return out;
                }
                """

            do {
                let library = try device.makeLibrary(source: source, options: nil)
                guard let vertexFunction = library.makeFunction(name: "renderTargetCompositeVertex"),
                    let fragmentFunction = library.makeFunction(name: "renderTargetCompositeFragment")
                else {
                    return
                }

                let descriptor = MTLRenderPipelineDescriptor()
                descriptor.label = label
                descriptor.vertexFunction = vertexFunction
                descriptor.fragmentFunction = fragmentFunction
                descriptor.colorAttachments[0].pixelFormat = MetalContext.colorPixelFormat
                descriptor.colorAttachments[0].isBlendingEnabled = true
                descriptor.colorAttachments[0].rgbBlendOperation = .add
                descriptor.colorAttachments[0].alphaBlendOperation = .add
                descriptor.colorAttachments[0].sourceRGBBlendFactor = .one
                descriptor.colorAttachments[0].sourceAlphaBlendFactor = .one
                descriptor.colorAttachments[0].destinationRGBBlendFactor = .oneMinusSourceAlpha
                descriptor.colorAttachments[0].destinationAlphaBlendFactor = .oneMinusSourceAlpha
                descriptor.depthAttachmentPixelFormat = MetalContext.depthPixelFormat
                descriptor.stencilAttachmentPixelFormat = MetalContext.depthPixelFormat

                pipeline = try device.makeRenderPipelineState(descriptor: descriptor)
                ready = pipeline != nil
            } catch {
                ready = false
            }
        }
    }
}

extension RenderTargetComposite: MCRenderTargetCompositeInterface {
    func setSourceRenderTarget(_ target: (any MCRenderTargetInterface)?) {
        lock.withCritical {
            sourceTarget = target as? RenderTargetTexture
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? { self }
}
