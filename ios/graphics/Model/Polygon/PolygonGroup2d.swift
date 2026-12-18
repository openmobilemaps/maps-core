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

class PolygonGroup2d: BaseGraphicsObject, MCPolygonGroup2dInterface, MCMaskingObjectInterface, @unchecked Sendable {
    // The existing CPU subdivision limits a global polygon edge to 2π / 2^4.
    // Hardware tessellation refines only edges that are still longer than the
    // previous fixed factor of 2^5 would have produced at that largest scale.
    private static let tessellationTargetChordLength = 2.0 * sin(Float.pi / 512.0)
    private static let maximumTessellationFactor: Float = 32.0

    private var shader: PolygonGroupShader

    var vertexStride: Int { shader.isExtruded ? 4 : 1 }

    private var geometry: IndexedGeometry?
    private var verticesBuffer: MTLBuffer? { geometry?.vertices }
    private var indicesBuffer: MTLBuffer? { geometry?.indices }
    private var indicesCount: Int { geometry?.indexCount ?? 0 }

    private var renderPassStencilState: MTLDepthStencilState?

    // depth-tested variants used when the polygons are draped onto the terrain,
    // so that they are correctly occluded by the displaced surface
    private var elevationRenderPassStencilState: MTLDepthStencilState?
    private var elevationDepthState: MTLDepthStencilState?

    private var terrainDisplacementEnabled = false
    private var terrainDisplacementBuffer: MTLBuffer?
    private var tileOriginBuffer: MTLBuffer?
    private var tessellationFactorsBuffer: MTLBuffer?

    init(shader: MCShaderProgramInterface, metalContext: MetalContext) {
        guard let shader = shader as? PolygonGroupShader else {
            fatalError("PolygonGroup2d only supports PolygonGroupShader")
        }
        self.shader = shader
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(Sampler.linear.rawValue)!,
                label: "PolygonGroup2d")

        var terrainDisplacementParams: [Float] = [0, 0, 0, 0]
        terrainDisplacementBuffer = metalContext.device.makeBuffer(bytes: &terrainDisplacementParams, length: MemoryLayout<Float>.stride * terrainDisplacementParams.count, options: [])
        var tileOrigin: simd_float4 = simd_float4(0, 0, 0, 0)
        tileOriginBuffer = metalContext.device.makeBuffer(bytes: &tileOrigin, length: MemoryLayout<simd_float4>.stride, options: [])
    }

    override func render(
        encoder: MTLRenderCommandEncoder,
        context: RenderingContext,
        renderPass pass: MCRenderPassConfig,
        vpMatrix: Int64,
        mMatrix: Int64,
        origin: MCVec3D,
        isMasked: Bool,
        screenPixelAsRealMeterFactor: Double,
        isScreenSpaceCoords: Bool
    ) {
        lock.lock()
        defer {
            lock.unlock()
        }

        guard let verticesBuffer,
            let indicesBuffer, shader.polygonStyleBuffer != nil
        else { return }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer {
                encoder.popDebugGroup()
            }
        #endif

        let hasElevation = terrainDisplacementEnabled
        let usesDepth = hasElevation || shader.isExtruded

        if isMasked {
            if usesDepth {
                encoder.setDepthStencilState(maskDepthStencilState(for: pass, writesDepth: shader.isExtruded))
            } else {
                encoder.setDepthStencilState(maskStencilState(for: pass))
            }
            encoder.setStencilReferenceValue(maskStencilReference(for: pass))
        }

        if pass.isPassMasked {
            if usesDepth {
                if elevationRenderPassStencilState == nil {
                    elevationRenderPassStencilState = makeElevationStencilState(base: .renderPassMask)
                }
                encoder.setDepthStencilState(elevationRenderPassStencilState)
            } else {
                if renderPassStencilState == nil {
                    renderPassStencilState = self.renderPassMaskStencilState()
                }
                encoder.setDepthStencilState(renderPassStencilState)
            }

            // The mask pass may have written a reference other than the hardcoded 0xC0 legacy
            // convention (e.g. tile-boundary clipping writes only the vectorClip bit, 0x80).
            // Reuse the same reference the mask-read branch above already computed correctly.
            encoder.setStencilReferenceValue(isMasked ? maskStencilReference(for: pass) : 0b0000_0000)
        }

        if usesDepth, !isMasked, !pass.isPassMasked {
            if elevationDepthState == nil {
                elevationDepthState = makeElevationStencilState(base: .none)
            }
            encoder.setDepthStencilState(elevationDepthState)
        }

        shader.setupProgram(context)
        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 2)

        if self.shader.isStriped {
            let scale = pow(2.0, ceil(log2(screenPixelAsRealMeterFactor)))
            let offsets = patternOffsets(scaleFactor: scale)
            offsets.withUnsafeBytes { encoder.setVertexBytes($0.baseAddress!, length: $0.count, index: 3) }
            var scaleFactors = SIMD2<Float>(Float(screenPixelAsRealMeterFactor), Float(scale))
            encoder.setFragmentBytes(&scaleFactors, length: MemoryLayout<SIMD2<Float>>.stride, index: 2)
        }

        encoder.setVertexBuffer(tileOriginBuffer, offset: 0, index: 4)
        encoder.setVertexBuffer(terrainDisplacementBuffer, offset: 0, index: 5)

        var discardTransparent = pass.stencilWriteMask != 0
        encoder.setFragmentBytes(&discardTransparent, length: MemoryLayout<Bool>.stride, index: 10)

        var depthToleranceMeters =
            hasElevation && !shader.isExtruded ? MetalDepthConfiguration.drapedLayerToleranceMeters : 0.0
        encoder.setFragmentBytes(
            &depthToleranceMeters,
            length: MemoryLayout<Float>.stride,
            index: MetalBufferIndex.drapedDepthTolerance)

        drawGeometry(encoder: encoder, indicesBuffer: indicesBuffer)
        if shader.isExtruded { encoder.setDepthStencilState(context.defaultMask) }

    }

    private func drawGeometry(encoder: MTLRenderCommandEncoder, indicesBuffer: MTLBuffer) {
        if shader.isTessellated {
            guard let tessellationFactorsBuffer else { return }
            encoder.setTessellationFactorBuffer(tessellationFactorsBuffer, offset: 0, instanceStride: 0)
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
        } else {
            encoder.drawIndexedPrimitives(
                type: .triangle,
                indexCount: indicesCount,
                indexType: .uint16,
                indexBuffer: indicesBuffer,
                indexBufferOffset: 0)
        }
    }

    private func makeTessellationFactorsBuffer(for geometry: IndexedGeometry) -> MTLBuffer? {
        guard shader.isTessellated, geometry.indexCount >= 3 else { return nil }

        let vertices = geometry.vertices.contents().assumingMemoryBound(to: SIMD4<Float>.self)
        let indices = geometry.indices.contents().assumingMemoryBound(to: UInt16.self)
        let patchCount = geometry.indexCount / 3
        var factors = [MTLTriangleTessellationFactorsHalf]()
        factors.reserveCapacity(patchCount)

        for patchIndex in 0..<patchCount {
            let indexOffset = patchIndex * 3
            let i0 = indices[indexOffset]
            let i1 = indices[indexOffset + 1]
            let i2 = indices[indexOffset + 2]
            let stride = vertexStride
            let v0 = vertices[Int(i0) * stride]
            let v1 = vertices[Int(i1) * stride]
            let v2 = vertices[Int(i2) * stride]
            let p0 = SIMD3<Float>(v0.x, v0.y, v0.z)
            let p1 = SIMD3<Float>(v1.x, v1.y, v1.z)
            let p2 = SIMD3<Float>(v2.x, v2.y, v2.z)

            let edge0 = tessellationFactor(for: simd_length(p1 - p2))
            let edge1 = tessellationFactor(for: simd_length(p2 - p0))
            let edge2 = tessellationFactor(for: simd_length(p0 - p1))
            let inside = max(edge0, max(edge1, edge2))
            factors.append(
                MTLTriangleTessellationFactorsHalf(
                    edgeTessellationFactor: (Half(edge0).bits, Half(edge1).bits, Half(edge2).bits),
                    insideTessellationFactor: Half(inside).bits))
        }

        return factors.withUnsafeBytes { bytes in
            guard let baseAddress = bytes.baseAddress else { return nil }
            return device.makeBuffer(bytes: baseAddress, length: bytes.count, options: [])
        }
    }

    private func tessellationFactor(for edgeLength: Float) -> Float {
        min(
            max(ceil(edgeLength / Self.tessellationTargetChordLength), 1.0),
            Self.maximumTessellationFactor)
    }

    private enum ElevationStencilBase {
        case none
        case renderPassMask
    }

    private func makeElevationStencilState(base: ElevationStencilBase) -> MTLDepthStencilState? {
        let desc = MTLDepthStencilDescriptor()
        desc.depthCompareFunction = .lessEqual
        desc.isDepthWriteEnabled = shader.isExtruded

        switch base {
            case .none:
                break
            case .renderPassMask:
                let s = MTLStencilDescriptor()
                s.stencilCompareFunction = .equal
                s.stencilFailureOperation = .keep
                s.depthFailureOperation = .keep
                s.depthStencilPassOperation = .incrementWrap
                s.readMask = 0b1111_1111
                s.writeMask = 0b0000_0001
                desc.frontFaceStencil = s
                desc.backFaceStencil = s
        }

        return device.makeDepthStencilState(descriptor: desc)
    }
}

extension PolygonGroup2d {
    func getGeometry() -> MCIndexedGeometryInterface? { lock.withCritical { geometry } }

    func setVertices(_ vertices: MCSharedBytes, indices: MCSharedBytes, origin: MCVec3D) {
        guard vertices.elementCount > 0, indices.elementCount > 0 else {
            lock.withCritical {
                geometry = nil
                tessellationFactorsBuffer = nil
            }
            return
        }
        guard
            let geometry = IndexedGeometry(
                device: device, vertices: vertices, indices: indices,
                origin: origin, kind: .polygon)
        else {
            preconditionFailure("Cannot allocate polygon geometry")
        }
        setGeometry(geometry)
    }

    func setGeometry(_ geometry: MCIndexedGeometryInterface?) {
        guard let geometry = geometry as? IndexedGeometry, geometry.kind == .polygon,
            geometry.vertices.device === device
        else { preconditionFailure("Incompatible polygon geometry") }
        let tessellationFactorsBuffer = makeTessellationFactorsBuffer(for: geometry)
        lock.withCritical {
            self.geometry = geometry
            self.tessellationFactorsBuffer = tessellationFactorsBuffer
            self.originOffset = geometry.origin
            if let bufferPointer = tileOriginBuffer?.contents().assumingMemoryBound(to: simd_float4.self) {
                bufferPointer.pointee.x = geometry.origin.xF
                bufferPointer.pointee.y = geometry.origin.yF
                bufferPointer.pointee.z = geometry.origin.zF
            }
        }
    }

    func patternOffsets(scaleFactor: Double) -> [Float] {
        var offsets = [Float](repeating: 0, count: 16)
        guard let styles = shader.polygonStyleBuffer else { return offsets }
        let values = styles.contents().assumingMemoryBound(to: Float.self)
        let originSum = originOffset.x + originOffset.y
        for i in 0..<min(16, styles.length / (8 * MemoryLayout<Float>.stride)) {
            let period = (Double(values[i * 8 + 5]) + Double(values[i * 8 + 6])) * scaleFactor
            if period > 0, period.isFinite {
                // Reduce the world origin in Double before converting the phase to Float.
                offsets[i] = Float(originSum - floor(originSum / period) * period)
            }
        }
        return offsets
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

extension PolygonGroup2d {
    func render(
        asMask context: MCRenderingContextInterface?,
        renderPass: MCRenderPassConfig,
        vpMatrix _: Int64,
        mMatrix _: Int64,
        origin: MCVec3D,
        screenPixelAsRealMeterFactor: Double,
        isScreenSpaceCoords: Bool
    ) {
        lock.lock()
        defer {
            lock.unlock()
        }

        guard isReady(),
            let context = context as? RenderingContext,
            let encoder = context.encoder,
            let verticesBuffer,
            let indicesBuffer,
            shader.polygonStyleBuffer != nil
        else { return }

        #if DEBUG
            encoder.pushDebugGroup("\(label)Mask")
            defer {
                encoder.popDebugGroup()
            }
        #endif

        applyMaskWriteState(context: context, renderPass: renderPass)

        shader.setupMaskProgram(context)
        defer { shader.finishMaskProgram() }
        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 2)

        if self.shader.isStriped {
            let scale = pow(2.0, ceil(log2(screenPixelAsRealMeterFactor)))
            let offsets = patternOffsets(scaleFactor: scale)
            offsets.withUnsafeBytes { encoder.setVertexBytes($0.baseAddress!, length: $0.count, index: 3) }
            var scaleFactors = SIMD2<Float>(Float(screenPixelAsRealMeterFactor), Float(scale))
            encoder.setFragmentBytes(&scaleFactors, length: MemoryLayout<SIMD2<Float>>.stride, index: 2)
        }

        // the mask pipeline shares the vertex function; without these bindings the encoder
        // inherits stale (wrongly-sized) state from a previous draw
        encoder.setVertexBuffer(tileOriginBuffer, offset: 0, index: 4)
        encoder.setVertexBuffer(terrainDisplacementBuffer, offset: 0, index: 5)

        var discardTransparent = false
        encoder.setFragmentBytes(&discardTransparent, length: MemoryLayout<Bool>.stride, index: 10)

        var depthToleranceMeters: Float = 0.0
        encoder.setFragmentBytes(
            &depthToleranceMeters,
            length: MemoryLayout<Float>.stride,
            index: MetalBufferIndex.drapedDepthTolerance)

        drawGeometry(encoder: encoder, indicesBuffer: indicesBuffer)
    }
}
