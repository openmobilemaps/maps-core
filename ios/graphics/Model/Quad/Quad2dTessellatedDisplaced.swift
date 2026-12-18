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

final class Quad2dTessellatedDisplaced: BaseGraphicsObject, @unchecked Sendable {
    private let terrain = TerrainMeshBuffers()
    private var verticesBuffer: MTLBuffer?

    private var tessellationFactorsBuffer: MTLBuffer?
    private var is3dBuffer: MTLBuffer?
    private var webMercatorBuffer: MTLBuffer?
    private var is3d = false
    private var webMercator = false
    private var subdivisionFactor: Int32 = 0
    // subdivision factors above 5 split the quad into 2^(factor - 5) patches per side, each with 2^5
    // segments, beyond the per-patch limit of the hardware
    private var patchesPerSide = 1
    private var patchCount: Int { patchesPerSide * patchesPerSide }

    private var texture: MTLTexture?
    private var lookupTexture: MTLTexture?
    // terrain height field displacement (see set_terrain_displacement)
    private var terrainDisplacementEnabled = false
    private var terrainDisplacementBuffer: MTLBuffer?

    private var shader: MCShaderProgramInterface

    private var depthStencilState: MTLDepthStencilState?
    private var renderPassDepthStencilState: MTLDepthStencilState?
    private var renderPassDepthNoWriteStencilState: MTLDepthStencilState?
    private var renderPassStencilState: MTLDepthStencilState?

    private var frame: MCQuad3dD?
    private var textureCoordinates: MCRectD?

    private let elevationSampler: MTLSamplerState
    private var nearestSampler: MTLSamplerState
    // Mipmapped textures (raster tiles) are filtered trilinearly and anisotropically.
    private let mipmappedSampler: MTLSamplerState

    private var samplerToUse = Sampler.magLinear

    init(
        shader: MCShaderProgramInterface, metalContext: MetalContext,
        label: String = "Quad2dTessellated"
    ) {
        self.shader = shader
        elevationSampler = metalContext.samplerLibrary.value(
            Sampler.linear.rawValue)!
        nearestSampler = metalContext.samplerLibrary.value(
            Sampler.magNearest.rawValue)!
        mipmappedSampler = metalContext.samplerLibrary.value(Sampler.mipAnisotropic.rawValue)!
        super
            .init(
                device: metalContext.device,
                sampler: metalContext.samplerLibrary.value(
                    Sampler.magLinear.rawValue)!,
                label: label)

        updateTessellationFactors()

        var terrainDisplacementParams: [Float] = [0, 0, 0, 0]
        terrainDisplacementBuffer = metalContext.device.makeBuffer(bytes: &terrainDisplacementParams, length: MemoryLayout<Float>.stride * terrainDisplacementParams.count, options: [])
    }

    private func setupDepthStencilStates() {
        let stencil = MTLStencilDescriptor()
        stencil.stencilCompareFunction = .equal
        stencil.stencilFailureOperation = .zero
        stencil.depthFailureOperation = .keep
        stencil.depthStencilPassOperation = .keep
        // Displaced terrain still clips against geometry-mask bits while keeping depth testing enabled.
        stencil.readMask = 0b1100_0000
        stencil.writeMask = 0b0000_0000

        let depthStencil = MTLDepthStencilDescriptor()
        depthStencil.depthCompareFunction = .lessEqual
        depthStencil.isDepthWriteEnabled = true
        depthStencil.frontFaceStencil = stencil
        depthStencil.backFaceStencil = stencil

        depthStencilState = device.makeDepthStencilState(descriptor: depthStencil)
    }

    override func isReady() -> Bool {
        guard ready else {
            return false
        }
        if shader is AlphaShader || shader is RasterShader {
            return texture != nil
        }
        return true
    }

    override func render(
        encoder: MTLRenderCommandEncoder,
        context: RenderingContext,
        renderPass: MCRenderPassConfig,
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

        guard isReady(),
            let verticesBuffer,
            let tessellationFactorsBuffer
        else { return }

        if shader is AlphaShader || shader is RasterShader, texture == nil {
            ready = false
            return
        }

        #if DEBUG
            encoder.pushDebugGroup(label)
            defer {
                encoder.popDebugGroup()
            }
        #endif

        let usesTerrainMesh = is3d && terrain.prepare(device: device)
        (shader as? BaseShader)?.terrainTessellationEnabled = usesTerrainMesh

        // draped over a terrain depth written by another object: test only
        let writesDepth = (shader as? RasterShader)?.drapedDepthWritesDepth ?? true
        // Sphere rasters preserve depth for later 3D content while compositing in style order.
        let testsTerrainDepth = context.hasTerrainHeightField
        if isMasked {
            // The masked displaced draw combines the shared stencil read with the model's depth state.
            // Inverse reads target the cleared value for outside-of-mask rendering.
            encoder.setDepthStencilState(
                testsTerrainDepth
                    ? maskDepthStencilState(for: renderPass, writesDepth: writesDepth)
                    : maskStencilState(for: renderPass, writesDepth: true))
            encoder.setStencilReferenceValue(maskStencilReference(for: renderPass))
        } else if renderPass.isPassMasked {
            // Self-masked displaced passes use only the low stencil bit.
            if !testsTerrainDepth {
                if renderPassStencilState == nil {
                    renderPassStencilState = self.renderPassMaskStencilState(writesDepth: true)
                }
                encoder.setDepthStencilState(renderPassStencilState)
            } else if writesDepth {
                if renderPassDepthStencilState == nil {
                    renderPassDepthStencilState = self.renderPassMaskDepthStencilState()
                }
                encoder.setDepthStencilState(renderPassDepthStencilState)
            } else {
                if renderPassDepthNoWriteStencilState == nil {
                    renderPassDepthNoWriteStencilState = self.renderPassMaskDepthStencilState(writesDepth: false)
                }
                encoder.setDepthStencilState(renderPassDepthNoWriteStencilState)
            }
            encoder.setStencilReferenceValue(0b0000_0000)
        } else {
            encoder.setDepthStencilState(
                testsTerrainDepth ? (writesDepth ? context.defaultMaskDepth : context.defaultMaskDepthNoWrite) : context.defaultMaskDepthAlways)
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

        if samplerToUse == .magNearest {
            encoder.setFragmentSamplerState(nearestSampler, index: 0)
        } else if (texture?.mipmapLevelCount ?? 1) > 1 {
            encoder.setFragmentSamplerState(mipmappedSampler, index: 0)
        } else {
            encoder.setFragmentSamplerState(sampler, index: 0)
        }
        encoder.setVertexSamplerState(elevationSampler, index: 0)

        if let texture {
            encoder.setFragmentTexture(texture, index: 0)
        }
        // The displaced quad renders with the raster fragment shader, which samples the lookup sprite
        // at fragment texture index 1 when the raster style is in texture-lookup mode. Bind the lookup
        // texture when present, otherwise fall back to the color texture to keep the binding satisfied.
        if let lookupTexture {
            encoder.setFragmentTexture(lookupTexture, index: 1)
        } else if let texture {
            encoder.setFragmentTexture(texture, index: 1)
        }

        var is3dFlag: UInt32 = self.is3d ? 1 : 0
        is3dBuffer.copyOrCreate(bytes: &is3dFlag, length: MemoryLayout<UInt32>.stride, device: device)
        encoder.setVertexBuffer(is3dBuffer, offset: 0, index: 5)

        encoder.setVertexBuffer(terrainDisplacementBuffer, offset: 0, index: 6)

        var webMercatorFlag: UInt32 = self.webMercator ? 1 : 0
        webMercatorBuffer.copyOrCreate(bytes: &webMercatorFlag, length: MemoryLayout<UInt32>.stride, device: device)
        encoder.setVertexBuffer(webMercatorBuffer, offset: 0, index: 7)

        encoder.setTessellationFactorBuffer(tessellationFactorsBuffer, offset: 0, instanceStride: 0)

        if usesTerrainMesh {
            terrain.draw(encoder: encoder, device: device, vp: vpMatrix, model: mMatrix, origin: origin, context: context)
            return
        }

        #if HARDWARE_TESSELLATION_WIREFRAME_METAL
            let wireframePipeline = MetalContext.current.pipelineLibrary.value(
                Pipeline(
                    type: .quadTessellatedWireframeShader,
                    blendMode: (shader as? BaseShader)?.blendMode ?? .NORMAL)
            )
            if let wireframePipeline {
                context.setRenderPipelineStateIfNeeded(wireframePipeline)
            }
            encoder.setTriangleFillMode(.lines)
            encoder.drawPatches(
                numberOfPatchControlPoints: 4,
                patchStart: 0,
                patchCount: patchCount,
                patchIndexBuffer: nil,
                patchIndexBufferOffset: 0,
                instanceCount: 1,
                baseInstance: 0)
            encoder.setTriangleFillMode(.fill)
            shader.preRender(context, isScreenSpaceCoords: isScreenSpaceCoords)
        #endif

        encoder.drawPatches(
            numberOfPatchControlPoints: 4,
            patchStart: 0,
            patchCount: patchCount,
            patchIndexBuffer: nil,
            patchIndexBufferOffset: 0,
            instanceCount: 1,
            baseInstance: 0)
    }
}

extension Quad2dTessellatedDisplaced: MCQuad2dInterface {
    func setMinMagFilter(_ filterType: MCTextureFilterType) {
        switch filterType {
            case .NEAREST:
                samplerToUse = .magNearest
            case .LINEAR:
                samplerToUse = .magLinear
            default:
                break
        }
    }

    func setSubdivisionFactor(_ factor: Int32) {
        lock.withCritical {
            terrain.setSubdivisionFactor(factor)
            let capped = min(max(factor, 0), 9)
            if self.subdivisionFactor != capped {
                self.subdivisionFactor = capped
                // The shared mesh owns high-detail 3D subdivision. Keep the patch grid only
                // for flat quads, which do not use that mesh.
                let patches = is3d ? 1 : 1 << Int(max(capped - 5, 0))
                if patches != patchesPerSide {
                    patchesPerSide = patches
                    rebuildGeometry()
                }
                updateTessellationFactors()
            }
        }
    }

    /// One entry per patch (drawPatches reads them per patch); every patch gets 2^min(factor, 5) segments.
    private func updateTessellationFactors() {
        let factorH = Half(pow(2, Float(min(subdivisionFactor, 5)))).bits
        let factors = [MTLQuadTessellationFactorsHalf](
            repeating: MTLQuadTessellationFactorsHalf(
                edgeTessellationFactor: (factorH, factorH, factorH, factorH),
                insideTessellationFactor: (factorH, factorH)),
            count: patchCount)
        self.tessellationFactorsBuffer.copyOrCreate(
            bytes: factors,
            length: MemoryLayout<MTLQuadTessellationFactorsHalf>.stride * factors.count,
            device: device)
    }

    func setTextureProjection(_ projection: MCTextureProjection) {
        lock.withCritical {
            let webMercator = projection == .WEB_MERCATOR
            if webMercator != self.webMercator {
                self.webMercator = webMercator
                terrain.webMercator = webMercator
                if patchesPerSide > 1 {
                    rebuildGeometry()
                }
            }
        }
    }

    func setFrame(
        _ frame: MCQuad3dD, textureCoordinates: MCRectD, origin: MCVec3D, is3d: Bool
    ) {
        lock.withCritical {
            self.is3d = is3d
            self.originOffset = origin
            terrain.origin = origin
            self.frame = frame
            self.textureCoordinates = textureCoordinates
            let patches = is3d ? 1 : 1 << Int(max(subdivisionFactor - 5, 0))
            if patches != patchesPerSide {
                patchesPerSide = patches
                updateTessellationFactors()
            }
            rebuildGeometry()
        }
    }

    /// Control points of a patchesPerSide x patchesPerSide grid over the frame. Rows are split
    /// uniformly in texture v (mercator y for web mercator tiles) so the per-patch warp of the
    /// vertex shader continues the global one; each patch has the corner order B C A D of the
    /// single-patch quad. Called with the lock held.
    private func rebuildGeometry() {
        guard let frame, let textureCoordinates else { return }
        let origin = originOffset
        let is3d = self.is3d
        let n = patchesPerSide

        func transform(_ x: Double, _ y: Double) -> MCVec3D {
            if is3d {
                return MCVec3D(
                    x: 1.0 * sin(y) * cos(x) - origin.x,
                    y: 1.0 * cos(y) - origin.y,
                    z: -1.0 * sin(y) * sin(x) - origin.z)
            }
            return MCVec3D(x: x - origin.x, y: y - origin.y, z: 0)
        }
        func mercatorY(_ theta: Double) -> Double { log(tan((theta + .pi) * 0.5)) }
        func mercatorTheta(_ y: Double) -> Double { 2.0 * atan(exp(y)) - .pi }
        func mix(_ a: Double, _ b: Double, _ t: Double) -> Double { a + (b - a) * t }
        let warp = webMercator && is3d

        var xs = [Double](repeating: 0, count: (n + 1) * (n + 1))
        var ys = xs
        for row in 0...n {
            let v = Double(row) / Double(n)
            let yLeft = warp ? mercatorTheta(mix(mercatorY(frame.topLeft.y), mercatorY(frame.bottomLeft.y), v)) : mix(frame.topLeft.y, frame.bottomLeft.y, v)
            let yRight = warp ? mercatorTheta(mix(mercatorY(frame.topRight.y), mercatorY(frame.bottomRight.y), v)) : mix(frame.topRight.y, frame.bottomRight.y, v)
            let xLeft = mix(frame.topLeft.x, frame.bottomLeft.x, v)
            let xRight = mix(frame.topRight.x, frame.bottomRight.x, v)
            for column in 0...n {
                let u = Double(column) / Double(n)
                xs[row * (n + 1) + column] = mix(xLeft, xRight, u)
                ys[row * (n + 1) + column] = mix(yLeft, yRight, u)
            }
        }
        func vertex(_ row: Int, _ column: Int) -> Vertex3DTextureTessellated {
            let index = row * (n + 1) + column
            let u = Double(column) / Double(n)
            let v = Double(row) / Double(n)
            return Vertex3DTextureTessellated(
                position: transform(xs[index], ys[index]),
                frameCoordX: Float(xs[index]),
                frameCoordY: Float(ys[index]),
                textureU: Float(textureCoordinates.x + textureCoordinates.width * u),
                textureV: Float(textureCoordinates.y + textureCoordinates.height * v))
        }
        var vertices: [Vertex3DTextureTessellated] = []
        vertices.reserveCapacity(4 * n * n)
        for row in 0..<n {
            for column in 0..<n {
                vertices.append(vertex(row, column))  // B
                vertices.append(vertex(row, column + 1))  // C
                vertices.append(vertex(row + 1, column))  // A
                vertices.append(vertex(row + 1, column + 1))  // D
            }
        }
        terrain.vertices = vertices.withUnsafeBytes { Data($0) }
        self.verticesBuffer.copyOrCreate(
            bytes: vertices,
            length: MemoryLayout<Vertex3DTextureTessellated>.stride * vertices.count,
            device: device)
    }

    func loadTexture(
        _ context: MCRenderingContextInterface?,
        textureHolder: MCTextureHolderInterface?
    ) {
        guard let textureHolder = textureHolder as? TextureHolder else {
            return
        }
        lock.withCritical {
            texture = textureHolder.texture
        }
    }

    func loadTextures(
        _ context: MCRenderingContextInterface?,
        textureHolder: MCTextureHolderInterface?,
        lookupHolder: MCTextureHolderInterface?
    ) {
        guard let textureHolder = textureHolder as? TextureHolder else {
            fatalError("unexpected TextureHolder")
        }
        let lookupHolder = lookupHolder as? TextureHolder
        lock.withCritical {
            texture = textureHolder.texture
            lookupTexture = lookupHolder?.texture
        }
    }

    func setTerrainDisplacement(_ enabled: Bool, heightOffset: Float) {
        lock.withCritical {
            terrainDisplacementEnabled = enabled
            terrain.displacementEnabled = enabled
            terrain.heightOffset = heightOffset
            // a fresh buffer per change; a frame in flight may still read the previous parameters
            var params: [Float] = [enabled ? 1 : 0, heightOffset, 0, 0]
            if let fresh = MetalContext.current.device.makeBuffer(bytes: &params, length: MemoryLayout<Float>.stride * params.count, options: []) {
                terrainDisplacementBuffer = fresh
            }
        }
    }

    func removeTexture() {
        lock.withCritical {
            texture = nil
            lookupTexture = nil
        }
    }

    func asGraphicsObject() -> MCGraphicsObjectInterface? {
        self
    }

    func asMaskingObject() -> MCMaskingObjectInterface? {
        fatalError("Don't use this as a mask.")
    }
}
