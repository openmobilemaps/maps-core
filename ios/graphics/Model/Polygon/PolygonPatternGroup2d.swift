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

final class PolygonPatternGroup2d: BaseGraphicsObject, @unchecked Sendable {
    private var shader: PolygonPatternGroupShader

    private var geometry: IndexedGeometry?
    private var verticesBuffer: MTLBuffer? { geometry?.vertices }
    private var indicesBuffer: MTLBuffer? { geometry?.indices }
    private var indicesCount: Int { geometry?.indexCount ?? 0 }

    private var opacitiesBuffer: MTLBuffer?
    private var textureCoordinatesBuffer: MTLBuffer?

    private var stencilState: MTLDepthStencilState?
    private var renderPassStencilState: MTLDepthStencilState?

    // depth-tested variants used when the patterns are draped onto the terrain,
    // so that they are correctly occluded by the displaced surface
    private var elevationRenderPassStencilState: MTLDepthStencilState?
    private var elevationDepthState: MTLDepthStencilState?

    private var terrainDisplacementEnabled = false
    private var terrainDisplacementBuffer: MTLBuffer?
    private var tileOriginBuffer: MTLBuffer?

    private var texture: MTLTexture?

    private var screenPixelFactor: Float = 0
    var customScreenPixelFactor = SIMD2<Float>([0.0, 0.0])

    init(shader: MCShaderProgramInterface, metalContext: MetalContext) {
        guard let shader = shader as? PolygonPatternGroupShader else {
            fatalError("PolygonPatternGroup2d only supports PolygonPatternGroupShader")
        }
        self.shader = shader
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(Sampler.magLinear.rawValue)!,
                label: "PolygonPatternGroup2d")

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
            let indicesBuffer,
            let opacitiesBuffer,
            let textureCoordinatesBuffer,
            let texture
        else {
            return
        }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer {
                encoder.popDebugGroup()
            }
        #endif

        let hasElevation = terrainDisplacementEnabled

        if isMasked {
            if hasElevation {
                encoder.setDepthStencilState(maskDepthStencilState(for: pass, writesDepth: false))
            } else {
                encoder.setDepthStencilState(maskStencilState(for: pass))
            }
            encoder.setStencilReferenceValue(maskStencilReference(for: pass))
        }

        if pass.isPassMasked {
            if hasElevation {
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

        if hasElevation, !isMasked, !pass.isPassMasked {
            if elevationDepthState == nil {
                elevationDepthState = makeElevationStencilState(base: .none)
            }
            encoder.setDepthStencilState(elevationDepthState)
        }

        shader.setupProgram(context)
        shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)

        encoder.setVertexBuffer(verticesBuffer, offset: 0, index: 0)

        // scale factors for shaders
        let pixelFactor: Float = Float(screenPixelAsRealMeterFactor)
        var patternScale = customScreenPixelFactor.x != 0 ? customScreenPixelFactor : SIMD2<Float>(pixelFactor, pixelFactor)
        let patternOrigins = patternOrigins(scalingFactor: patternScale)
        patternOrigins.withUnsafeBytes { encoder.setVertexBytes($0.baseAddress!, length: $0.count, index: 3) }

        if self.shader.fadeInPattern {
            var scaleFactors = SIMD2<Float>([pixelFactor, pixelFactor])
            encoder.setVertexBytes(&scaleFactors, length: MemoryLayout<SIMD2<Float>>.stride, index: 2)
            encoder.setFragmentBytes(&patternScale, length: MemoryLayout<SIMD2<Float>>.stride, index: 3)
        } else {
            encoder.setVertexBytes(&patternScale, length: MemoryLayout<SIMD2<Float>>.stride, index: 2)
        }

        // texture
        encoder.setFragmentTexture(texture, index: 0)
        encoder.setFragmentSamplerState(sampler, index: 0)

        encoder.setFragmentBuffer(opacitiesBuffer, offset: 0, index: 0)
        encoder.setFragmentBuffer(textureCoordinatesBuffer, offset: 0, index: 1)

        setOriginOffsetBytes(encoder: encoder, origin: origin, index: 4)
        encoder.setVertexBuffer(tileOriginBuffer, offset: 0, index: 5)
        encoder.setVertexBuffer(terrainDisplacementBuffer, offset: 0, index: 6)

        var discardTransparent = pass.stencilWriteMask != 0
        encoder.setFragmentBytes(&discardTransparent, length: MemoryLayout<Bool>.stride, index: 10)

        var depthToleranceMeters =
            hasElevation ? MetalDepthConfiguration.drapedLayerToleranceMeters : 0.0
        encoder.setFragmentBytes(
            &depthToleranceMeters,
            length: MemoryLayout<Float>.stride,
            index: MetalBufferIndex.drapedDepthTolerance)

        encoder.drawIndexedPrimitives(
            type: .triangle,
            indexCount: indicesCount,
            indexType: .uint16,
            indexBuffer: indicesBuffer,
            indexBufferOffset: 0)
    }

    private enum ElevationStencilBase {
        case none
        case renderPassMask
    }

    private func makeElevationStencilState(base: ElevationStencilBase) -> MTLDepthStencilState? {
        let desc = MTLDepthStencilDescriptor()
        desc.depthCompareFunction = .lessEqual
        desc.isDepthWriteEnabled = false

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

extension PolygonPatternGroup2d: MCPolygonPatternGroup2dInterface {
    func getGeometry() -> MCIndexedGeometryInterface? { lock.withCritical { geometry } }

    func setVertices(_ vertices: MCSharedBytes, indices: MCSharedBytes, origin: MCVec3D) {
        guard vertices.elementCount > 0, indices.elementCount > 0 else {
            lock.withCritical { geometry = nil }
            return
        }
        guard
            let geometry = IndexedGeometry(
                device: device, vertices: vertices, indices: indices,
                origin: origin, kind: .polygonPattern)
        else {
            preconditionFailure("Cannot allocate polygon geometry")
        }
        setGeometry(geometry)
    }

    func setGeometry(_ geometry: MCIndexedGeometryInterface?) {
        guard let geometry = geometry as? IndexedGeometry, geometry.kind == .polygonPattern,
            geometry.vertices.device === device
        else { preconditionFailure("Incompatible polygon geometry") }
        lock.withCritical {
            self.geometry = geometry
            self.originOffset = geometry.origin
            tileOriginBuffer?.contents().assumingMemoryBound(to: simd_float4.self).pointee =
                simd_float4(geometry.origin.xF, geometry.origin.yF, geometry.origin.zF, 0)
        }
    }

    func patternOrigins(scalingFactor: SIMD2<Float>) -> [SIMD4<Float>] {
        var origins = [SIMD4<Float>](repeating: .zero, count: 16)
        guard let coordinates = textureCoordinatesBuffer else { return origins }
        let values = coordinates.contents().assumingMemoryBound(to: Float.self)
        var originX = shader.isUnitSphere ? atan2(originOffset.z, -originOffset.x) : originOffset.x
        if shader.isUnitSphere, originX > 0 { originX -= 2 * .pi }
        let originY = shader.isUnitSphere ? atanh(max(-1 + 1e-12, min(1 - 1e-12, originOffset.y))) : originOffset.y
        for i in 0..<min(16, coordinates.length / (5 * MemoryLayout<Float>.stride)) {
            let combined = Double(values[i * 5 + 4])
            let pixelSize = SIMD2<Double>(combined.truncatingRemainder(dividingBy: 65536), floor(combined / 65536))
            origins[i] = Self.patternOrigin(origin: SIMD2(originX, originY), pixelSize: pixelSize, scalingFactor: scalingFactor)
        }
        return origins
    }

    // xy anchor the horizontal projection; z anchors Mercator Y when used as texture U.
    // Keep two repeats to preserve the staggered rows used by fading patterns.
    static func patternOrigin(origin: SIMD2<Double>, pixelSize: SIMD2<Double>, scalingFactor: SIMD2<Float>) -> SIMD4<Float> {
        func reduced(_ value: Double, period: Double) -> Float {
            guard period > 0, period.isFinite else { return 0 }
            return Float(value - floor(value / period) * period)
        }
        let widthPeriod = 2 * pixelSize.x * Double(scalingFactor.x)
        let heightPeriod = 2 * pixelSize.y * Double(scalingFactor.y)
        return SIMD4(
            reduced(origin.x, period: widthPeriod),
            reduced(origin.y, period: heightPeriod),
            reduced(origin.y, period: widthPeriod),
            0)
    }

    func setOpacities(_ values: MCSharedBytes) {
        lock.withCritical {
            opacitiesBuffer.copyOrCreate(from: values, device: device)
        }
    }

    func setTextureCoordinates(_ values: MCSharedBytes) {
        lock.withCritical {
            textureCoordinatesBuffer.copyOrCreate(from: values, device: device)
        }
    }

    func setScalingFactors(_ factor: MCVec2F) {
        lock.withCritical {
            customScreenPixelFactor.x = factor.x
            customScreenPixelFactor.y = factor.y
        }
    }

    func setScalingFactor(_ factor: Float) {
        lock.withCritical {
            customScreenPixelFactor.x = factor
            customScreenPixelFactor.y = factor
        }
    }

    func loadTexture(_ context: MCRenderingContextInterface?, textureHolder: MCTextureHolderInterface?) {
        guard let textureHolder = textureHolder as? TextureHolder else {
            fatalError("unexpected TextureHolder")
        }
        lock.withCritical {
            texture = textureHolder.texture
            ready = true
        }
    }

    func removeTexture() {
        lock.withCritical {
            texture = nil
        }
    }

    func setTerrainDisplacement(_ enabled: Bool, heightOffset: Float) {
        lock.withCritical {
            terrainDisplacementEnabled = enabled
            // a fresh buffer per change; a frame in flight may still read the previous parameters
            var params: [Float] = [enabled ? 1 : 0, heightOffset, 0, 0]
            if let fresh = device.makeBuffer(bytes: &params, length: MemoryLayout<Float>.stride * params.count, options: []) {
                terrainDisplacementBuffer = fresh
            }
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? { self }
}
