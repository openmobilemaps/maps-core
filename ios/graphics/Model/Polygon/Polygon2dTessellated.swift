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
import simd

final class Polygon2dTessellated: BaseGraphicsObject, @unchecked Sendable {
    private var shader: MCShaderProgramInterface

    private var verticesBuffer: MTLBuffer?
    private var indicesBuffer: MTLBuffer?
    private var indicesCount: Int = 0

    private var tessellationFactorsBuffer: MTLBuffer?
    private var is3d = false
    private var subdivisionFactor: Int32 = 0

    private var stencilState: MTLDepthStencilState?
    private var screenSpaceDepthTestEnabled = false
    private var renderPassStencilState: MTLDepthStencilState?

    private var terrainDisplacementEnabled = false
    private var terrainDisplacementBuffer: MTLBuffer?

    init(shader: MCShaderProgramInterface, metalContext: MetalContext) {
        self.shader = shader
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(
                    Sampler.linear.rawValue)!,
                label: "Polygon2dTessellated")

        var terrainDisplacementParams: [Float] = [0, 0, 0, 0]
        terrainDisplacementBuffer = metalContext.device.makeBuffer(bytes: &terrainDisplacementParams, length: MemoryLayout<Float>.stride * terrainDisplacementParams.count, options: [])

        let factorH = Half(pow(2, Float(self.subdivisionFactor))).bits

        var tessellationFactors = MTLTriangleTessellationFactorsHalf(
            edgeTessellationFactor: (factorH, factorH, factorH),
            insideTessellationFactor: factorH
        )

        self.tessellationFactorsBuffer.copyOrCreate(
            bytes: &tessellationFactors,
            length: MemoryLayout<MTLTriangleTessellationFactorsHalf>.stride,
            device: device)
    }

    override func render(
        encoder: MTLRenderCommandEncoder,
        context: RenderingContext,
        renderPass pass: MCRenderPassConfig,
        vpMatrix: Int64,
        mMatrix: Int64,
        origin: MCVec3D,
        isMasked: Bool,
        screenPixelAsRealMeterFactor _: Double,
        isScreenSpaceCoords: Bool
    ) {
        lock.lock()
        defer {
            lock.unlock()
        }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer {
                encoder.popDebugGroup()
            }
        #endif

        if isMasked {
            encoder.setDepthStencilState(maskStencilState(for: pass))
            encoder.setStencilReferenceValue(maskStencilReference(for: pass))
        }

        if pass.isPassMasked {
            if renderPassStencilState == nil {
                renderPassStencilState = self.renderPassMaskStencilState()
            }

            encoder.setDepthStencilState(renderPassStencilState)
            // The mask pass may have written a reference other than the hardcoded 0xC0 legacy
            // convention (e.g. tile-boundary clipping writes only the vectorClip bit, 0x80).
            // Reuse the same reference the mask-read branch above already computed correctly.
            encoder.setStencilReferenceValue(isMasked ? maskStencilReference(for: pass) : 0b0000_0000)
        }

        let readsScreenDepth = screenSpaceDepthTestEnabled && isScreenSpaceCoords && !isMasked && !pass.isPassMasked
        if readsScreenDepth { encoder.setDepthStencilState(context.readOnlyDepthState) }
        defer {
            if readsScreenDepth { encoder.setDepthStencilState(context.defaultMask) }
        }

        renderMain(
            encoder: encoder,
            context: context,
            vpMatrix: vpMatrix,
            mMatrix: mMatrix,
            origin: origin,
            isScreenSpaceCoords: isScreenSpaceCoords)
    }

    private func renderMain(
        encoder: MTLRenderCommandEncoder,
        context: RenderingContext,
        vpMatrix: Int64,
        mMatrix: Int64,
        origin: MCVec3D,
        isScreenSpaceCoords: Bool,
        renderAsMask: Bool = false
    ) {
        guard let verticesBuffer,
            let indicesBuffer,
            let tessellationFactorsBuffer
        else { return }

        if renderAsMask {
            shader.setupMaskProgram(context)
        } else {
            shader.setupProgram(context)
        }
        defer {
            if renderAsMask {
                shader.finishMaskProgram()
            }
        }
        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        if shader.usesModelMatrix() {
            if let mMatrixPointer = UnsafeRawPointer(bitPattern: Int(mMatrix)) {
                encoder.setVertexBytes(mMatrixPointer, length: 64, index: 2)
            }
        }

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 3)

        encoder.setVertexBytes(&self.is3d, length: MemoryLayout<Bool>.stride, index: 5)

        encoder.setVertexBuffer(terrainDisplacementBuffer, offset: 0, index: 6)

        encoder.setTessellationFactorBuffer(tessellationFactorsBuffer, offset: 0, instanceStride: 0)

        #if HARDWARE_TESSELLATION_WIREFRAME_METAL
            if !renderAsMask {
                let wireframePipeline = MetalContext.current.pipelineLibrary.value(
                    Pipeline(
                        type: .polygonTessellatedWireframeShader,
                        blendMode: (shader as? BaseShader)?.blendMode ?? .NORMAL)
                )
                if let wireframePipeline {
                    context.setRenderPipelineStateIfNeeded(wireframePipeline)
                }
                encoder.setTriangleFillMode(.lines)
                encoder.drawIndexedPatches(
                    numberOfPatchControlPoints: 3,
                    patchStart: 0,
                    patchCount: indicesCount / 3,
                    patchIndexBuffer: nil,
                    patchIndexBufferOffset: 0,
                    controlPointIndexBuffer: indicesBuffer,
                    controlPointIndexBufferOffset: 0,
                    instanceCount: 1,
                    baseInstance: 0)
                encoder.setTriangleFillMode(.fill)
                shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)
            }
        #endif

        encoder.drawIndexedPatches(
            numberOfPatchControlPoints: 3,
            patchStart: 0,
            patchCount: indicesCount / 3,
            patchIndexBuffer: nil,
            patchIndexBufferOffset: 0,
            controlPointIndexBuffer: indicesBuffer,
            controlPointIndexBufferOffset: 0,
            instanceCount: 1,
            baseInstance: 0)
    }

    private func setupStencilStates() {
        let ss2 = MTLStencilDescriptor()
        ss2.stencilCompareFunction = .equal
        ss2.stencilFailureOperation = .zero
        ss2.depthFailureOperation = .keep
        ss2.depthStencilPassOperation = .keep
        ss2.readMask = 0b1100_0000
        ss2.writeMask = 0b0000_0000

        let s2 = MTLDepthStencilDescriptor()
        s2.frontFaceStencil = ss2
        s2.backFaceStencil = ss2

        stencilState = device.makeDepthStencilState(descriptor: s2)
    }
}

extension Polygon2dTessellated: MCMaskingObjectInterface {
    func render(
        asMask context: MCRenderingContextInterface?,
        renderPass: MCRenderPassConfig,
        vpMatrix: Int64,
        mMatrix: Int64,
        origin: MCVec3D,
        screenPixelAsRealMeterFactor _: Double,
        isScreenSpaceCoords: Bool
    ) {

        lock.lock()
        defer {
            lock.unlock()
        }

        guard isReady(),
            let context = context as? RenderingContext,
            let encoder = context.encoder
        else { return }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer {
                encoder.popDebugGroup()
            }
        #endif

        applyMaskWriteState(context: context, renderPass: renderPass)

        // stencil prepare pass
        renderMain(
            encoder: encoder,
            context: context,
            vpMatrix: vpMatrix,
            mMatrix: mMatrix,
            origin: origin,
            isScreenSpaceCoords: isScreenSpaceCoords,
            renderAsMask: true)
    }
}

extension Polygon2dTessellated: MCPolygon2dInterface {
    func setScreenSpaceDepthTestEnabled(_ enabled: Bool) {
        lock.withCritical { screenSpaceDepthTestEnabled = enabled }
    }

    func setSubdivisionFactor(_ factor: Int32) {
        lock.withCritical {
            if self.subdivisionFactor != factor {
                self.subdivisionFactor = factor

                let factorH = Half(pow(2, Float(self.subdivisionFactor))).bits

                var tessellationFactors = MTLTriangleTessellationFactorsHalf(
                    edgeTessellationFactor: (factorH, factorH, factorH),
                    insideTessellationFactor: factorH
                )

                self.tessellationFactorsBuffer.copyOrCreate(
                    bytes: &tessellationFactors,
                    length: MemoryLayout<MTLTriangleTessellationFactorsHalf>.stride,
                    device: device)
            }
        }
    }

    func setVertices(
        _ vertices: MCSharedBytes, indices: MCSharedBytes, origin: MCVec3D, is3d: Bool
    ) {
        lock.withCritical {
            self.is3d = is3d
            self.verticesBuffer.copyOrCreate(from: vertices, device: device)
            self.indicesBuffer.copyOrCreate(from: indices, device: device)
            if self.verticesBuffer != nil, self.indicesBuffer != nil {
                self.indicesCount = Int(indices.elementCount)
            } else {
                self.indicesCount = 0
            }
            self.originOffset = origin
        }
    }

    func setTerrainDisplacement(_ enabled: Bool, heightOffset: Float) {
        lock.withCritical {
            terrainDisplacementEnabled = enabled
            // a fresh buffer per change; a frame in flight may still read the previous parameters
            var params: [Float] = [enabled ? 1 : 0, heightOffset, 0, 0]
            if let fresh = MetalContext.current.device.makeBuffer(bytes: &params, length: MemoryLayout<Float>.stride * params.count, options: []) {
                terrainDisplacementBuffer = fresh
            }
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? { self }

    func asMaskingObject() -> MCMaskingObjectInterface? { self }
}
