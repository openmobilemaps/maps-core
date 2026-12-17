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

final class Polygon2d: BaseGraphicsObject, @unchecked Sendable {
    private var shader: MCShaderProgramInterface

    private var verticesBuffer: MTLBuffer?
    private var indicesBuffer: MTLBuffer?
    private var indicesCount: Int = 0

    private var screenSpaceDepthTestEnabled = false

    private var stencilState: MTLDepthStencilState?
    private var renderPassStencilState: MTLDepthStencilState?

    init(shader: MCShaderProgramInterface, metalContext: MetalContext) {
        self.shader = shader
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(
                    Sampler.magLinear.rawValue)!,
                label: "Polygon2d")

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

        guard let verticesBuffer,
            let indicesBuffer
        else { return }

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

        // Depth-bearing screen polygons can be hidden by terrain without changing its depth.
        let readsScreenDepth = screenSpaceDepthTestEnabled && isScreenSpaceCoords && !isMasked && !pass.isPassMasked
        if readsScreenDepth { encoder.setDepthStencilState(context.readOnlyDepthState) }
        defer {
            if readsScreenDepth { encoder.setDepthStencilState(context.defaultMask) }
        }

        shader.setupProgram(context)
        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        if shader.usesModelMatrix() {
            if let mMatrixPointer = UnsafeRawPointer(bitPattern: Int(mMatrix)) {
                encoder.setVertexBytes(mMatrixPointer, length: 64, index: 2)
            }
        }

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 3)

        encoder.drawIndexedPrimitives(
            type: .triangle,
            indexCount: indicesCount,
            indexType: .uint16,
            indexBuffer: indicesBuffer,
            indexBufferOffset: 0)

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

extension Polygon2d: MCMaskingObjectInterface {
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

        guard let verticesBuffer,
            let indicesBuffer
        else { return }

        #if DEBUG
            encoder.pushDebugGroup("Polygon2dMask")
            defer {
                encoder.popDebugGroup()
            }
        #endif

        applyMaskWriteState(context: context, renderPass: renderPass)

        // stencil prepare pass
        shader.setupMaskProgram(context)
        defer { shader.finishMaskProgram() }
        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        if shader.usesModelMatrix() {
            if let mMatrixPointer = UnsafeRawPointer(bitPattern: Int(mMatrix)) {
                encoder.setVertexBytes(mMatrixPointer, length: 64, index: 2)
            }
        }

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 3)

        encoder.drawIndexedPrimitives(
            type: .triangle,
            indexCount: indicesCount,
            indexType: .uint16,
            indexBuffer: indicesBuffer,
            indexBufferOffset: 0)
    }
}

extension Polygon2d: MCPolygon2dInterface {
    func setScreenSpaceDepthTestEnabled(_ enabled: Bool) {
        lock.withCritical { screenSpaceDepthTestEnabled = enabled }
    }

    func setSubdivisionFactor(_ factor: Int32) {}

    func setVertices(
        _ vertices: MCSharedBytes, indices: MCSharedBytes, origin: MCVec3D, is3d: Bool
    ) {
        lock.withCritical {
            // Encoded frames retain these buffers until the GPU finishes reading them.
            self.verticesBuffer = device.makeBuffer(from: vertices)
            self.indicesBuffer = device.makeBuffer(from: indices)
            if self.verticesBuffer != nil, self.indicesBuffer != nil {
                self.indicesCount = Int(indices.elementCount)
            } else {
                self.indicesCount = 0
            }
            self.originOffset = origin
        }
    }

    // terrain displacement is only supported by the tessellated variant (Polygon2dTessellated)
    func setTerrainDisplacement(_ enabled: Bool, heightOffset: Float) {}

    func asGraphicsObject() -> MCGraphicsObjectInterface? { self }

    func asMaskingObject() -> MCMaskingObjectInterface? { self }
}
