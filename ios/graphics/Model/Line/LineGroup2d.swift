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

final class LineGroup2d: BaseGraphicsObject, @unchecked Sendable {
    private var shader: LineGroupShader

    private var geometry: IndexedGeometry?
    private var is3d: Bool { geometry?.kind == .line3d }
    private var lineVerticesBuffer: MTLBuffer? { geometry?.vertices }
    private var lineIndicesBuffer: MTLBuffer? { geometry?.indices }
    private var vertexLayout: IndexedGeometry.VertexLayout { geometry?.vertexLayout ?? .standard }
    private var indexType: MTLIndexType { geometry?.indexType ?? .uint32 }
    private var indicesCount: Int { geometry?.indexCount ?? 0 }

    private var renderPassStencilState: MTLDepthStencilState?

    // Read the existing terrain depth for draped lines and world-space 3D
    // lines with explicit coordinate heights; neither writes depth.
    private var elevationMaskStencilStates: [UInt32: MTLDepthStencilState] = [:]
    private var elevationRenderPassStencilState: MTLDepthStencilState?
    private var elevationDepthState: MTLDepthStencilState?

    private var customScreenPixelFactor: Float = 0
    private var tileOriginBuffer: MTLBuffer?

    // nil identifies native geometry with explicit heights; vector tiles configure true or false.
    private var terrainDisplacementEnabled: Bool?
    private var terrainDraped = false
    private var terrainDisplacementBuffer: MTLBuffer?

    init(shader: MCShaderProgramInterface, metalContext: MetalContext) {
        guard let shader = shader as? LineGroupShader else {
            fatalError("LineGroup2d only supports LineGroupShader")
        }
        self.shader = shader
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(Sampler.linear.rawValue)!,
                label: "LineGroup2d")
        var originOffset: simd_float4 = simd_float4(0, 0, 0, 0)
        tileOriginBuffer = metalContext.device.makeBuffer(bytes: &originOffset, length: MemoryLayout<simd_float4>.stride, options: [])
        var terrainDisplacementParams: [Float] = [0, 0, 0, 0]
        terrainDisplacementBuffer = metalContext.device.makeBuffer(bytes: &terrainDisplacementParams, length: MemoryLayout<Float>.stride * terrainDisplacementParams.count, options: [])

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

        guard let lineVerticesBuffer,
            let lineIndicesBuffer,
            shader.lineStyleBuffer != nil
        else { return }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer {
                encoder.popDebugGroup()
            }
        #endif

        let hasElevation = terrainDisplacementEnabled == true
        var draped = hasElevation || terrainDraped
        let twoSided = is3d && shader.rendersVerticalLines
        let testsTerrainDepth = draped || (is3d && !isScreenSpaceCoords && (twoSided || terrainDisplacementEnabled == nil || context.hasTerrainHeightField))

        if isMasked {
            if testsTerrainDepth {
                encoder.setDepthStencilState(elevationMaskStencilState(for: pass))
            } else {
                encoder.setDepthStencilState(maskStencilState(for: pass))
            }
            encoder.setStencilReferenceValue(maskStencilReference(for: pass))
        }

        if pass.isPassMasked {
            if testsTerrainDepth {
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
            encoder.setStencilReferenceValue(isMasked ? maskStencilReference(for: pass) : 0b0000_0000)
        }

        if testsTerrainDepth, !isMasked, !pass.isPassMasked {
            if elevationDepthState == nil {
                elevationDepthState = makeElevationStencilState(base: .none)
            }
            encoder.setDepthStencilState(elevationDepthState)
        } else if !isMasked, !pass.isPassMasked {
            encoder.setDepthStencilState(context.defaultMask)
        }

        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords, vertexLayout: vertexLayout)

        // A vertical ribbon must be visible from either side. Keep the context's
        // frame-wide culling policy intact for the objects drawn after this one.
        if twoSided { encoder.setCullMode(.none) }
        defer {
            if twoSided {
                switch context.cullMode ?? .NONE {
                    case .BACK: encoder.setCullMode(.front)
                    case .FRONT: encoder.setCullMode(.back)
                    case .NONE: encoder.setCullMode(.none)
                    @unknown default: encoder.setCullMode(.none)
                }
            }
        }

        var isPassMaskedFlag = pass.isPassMasked
        encoder.setFragmentBytes(&isPassMaskedFlag, length: MemoryLayout<Bool>.stride, index: 5)

        encoder.setVertexBuffer(lineVerticesBuffer, offset: 0, index: 0)

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 4)
        encoder.setVertexBuffer(tileOriginBuffer, offset: 0, index: 5)

        encoder.setVertexBuffer(terrainDisplacementBuffer, offset: 0, index: 6)
        encoder.setVertexBytes(&draped, length: MemoryLayout<Bool>.stride, index: 9)

        var depthToleranceMeters =
            draped ? MetalDepthConfiguration.drapedLayerToleranceMeters : 0.0
        encoder.setFragmentBytes(
            &depthToleranceMeters,
            length: MemoryLayout<Float>.stride,
            index: MetalBufferIndex.drapedDepthTolerance)

        let viewport = context.getViewportSize()
        var viewportSize = simd_float2(Float(viewport.x), Float(viewport.y))
        encoder.setVertexBytes(&viewportSize, length: MemoryLayout<simd_float2>.stride, index: 8)

        encoder.drawIndexedPrimitives(
            type: .triangle,
            indexCount: indicesCount,
            indexType: indexType,
            indexBuffer: lineIndicesBuffer,
            indexBufferOffset: 0)

        if pass.isPassMasked {
            isPassMaskedFlag = false
            encoder.setFragmentBytes(&isPassMaskedFlag, length: MemoryLayout<Bool>.stride, index: 5)
            encoder.drawIndexedPrimitives(
                type: .triangle,
                indexCount: indicesCount,
                indexType: indexType,
                indexBuffer: lineIndicesBuffer,
                indexBufferOffset: 0)
        }

    }

    private enum ElevationStencilBase {
        case none
        case mask(readMask: UInt32)
        case renderPassMask
    }

    private func elevationMaskStencilState(for renderPass: MCRenderPassConfig) -> MTLDepthStencilState? {
        let readMask = UInt32(renderPass.stencilReadMask == 0 ? 0b1100_0000 : renderPass.stencilReadMask)
        if let state = elevationMaskStencilStates[readMask] {
            return state
        }
        guard let state = makeElevationStencilState(base: .mask(readMask: readMask)) else {
            return nil
        }
        elevationMaskStencilStates[readMask] = state
        return state
    }

    private func makeElevationStencilState(base: ElevationStencilBase) -> MTLDepthStencilState? {
        let desc = MTLDepthStencilDescriptor()
        desc.depthCompareFunction = .lessEqual
        desc.isDepthWriteEnabled = false

        switch base {
            case .none:
                break
            case let .mask(readMask):
                let s = MTLStencilDescriptor()
                s.stencilCompareFunction = .equal
                s.stencilFailureOperation = .zero
                s.depthFailureOperation = .keep
                s.depthStencilPassOperation = .keep
                s.readMask = readMask
                s.writeMask = 0b0000_0000
                desc.frontFaceStencil = s
                desc.backFaceStencil = s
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

extension LineGroup2d: MCLineGroup2dInterface {

    func getGeometry() -> MCIndexedGeometryInterface? { lock.withCritical { geometry } }

    func setGeometry(_ geometry: MCIndexedGeometryInterface?) {
        guard let geometry = geometry as? IndexedGeometry,
            geometry.kind == .line2d || geometry.kind == .line3d,
            geometry.vertices.device === device
        else { preconditionFailure("Incompatible line geometry") }
        lock.withCritical {
            self.geometry = geometry
            originOffset = geometry.origin
            tileOriginBuffer?.contents().assumingMemoryBound(to: simd_float4.self).pointee =
                simd_float4(originOffset.xF, originOffset.yF, originOffset.zF, 0)
        }
    }

    func setLines(_ lines: MCOwnedBytes, indices: MCOwnedBytes, origin: MCVec3D, is3d: Bool) {
        defer {
            MCOwnedBytesDestructor.free(lines)
            MCOwnedBytesDestructor.free(indices)
        }
        guard lines.elementCount > 0, indices.elementCount > 0 else {
            lock.withCritical { geometry = nil }
            return
        }
        let vertices = MCSharedBytes(address: lines.address, elementCount: lines.elementCount, bytesPerElement: lines.bytesPerElement)
        let indexBytes = MCSharedBytes(address: indices.address, elementCount: indices.elementCount, bytesPerElement: indices.bytesPerElement)
        guard
            let geometry = IndexedGeometry(
                device: device, vertices: vertices, indices: indexBytes,
                origin: origin, kind: is3d ? .line3d : .line2d,
                vertexLayout: lines.bytesPerElement == (is3d ? 28 : 20) ? .compactLine : .standard)
        else {
            lock.withCritical { self.geometry = nil }
            return
        }
        setGeometry(geometry)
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

    func setTerrainDraped(_ draped: Bool) {
        lock.withCritical { terrainDraped = draped }
    }

    func setScalingFactor(_ factor: Float) {
        lock.withCritical {
            customScreenPixelFactor = factor
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? {
        self
    }
}
