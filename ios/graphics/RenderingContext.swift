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

public enum MetalBufferIndex {
    // keep in sync with MC_SAMPLING_VISUALIZATION_*_BUFFER_INDEX in DataStructures.metal
    public static let samplingVisualizationPalette = 17
    public static let samplingVisualization = 18
    public static let drapedDepthTolerance = 19
    public static let globalVpMatrix = 20
    public static let globalOrigin = 21
    public static let globalScreenPixelAsRealMeterFactor = 22
    public static let globalTime = 23
    public static let globalLogarithmicDepth = 24
    public static let globalTerrainField = 25
}

enum MetalTerrainField {
    // keep in sync with MC_GLOBAL_TERRAIN_FIELD_TEXTURE_INDEX / MC_TERRAIN_FIELD_MAX_LEVELS in DataStructures.metal
    static let textureIndex = 16
    static let maxLevels = 12
    // windows, then levelCount, blendBand, manualFiltering and a padding float
    static let paramsLength = maxLevels * MemoryLayout<SIMD4<Float>>.stride + 16
    static let blendBand: Float = 0.15
}

enum MetalDepthConfiguration {
    // Keep in sync with BaseGraphicsObjectOpenGl::drapedDepthToleranceMeters.
    // This is camera-depth tolerance, not a physical displacement of the geometry.
    static let drapedLayerToleranceMeters: Float = 100.0
}

@objc
public class RenderingContext: NSObject, @unchecked Sendable {
    public weak var encoder: MTLRenderCommandEncoder?
    public weak var computeEncoder: MTLComputeCommandEncoder?
    public weak var commandBuffer: MTLCommandBuffer?
    public weak var sceneView: MCMapView?

    public weak var renderTarget: RenderTargetTexture?
    public var isDepthPrepass = false

    private var activeRenderPassDescriptor: MTLRenderPassDescriptor?
    private var activeRenderPassAllowsTemporaryPass = false
    private var activeScissorRect: MTLScissorRect?

    private var mainCommandBuffer: MTLCommandBuffer?
    private var resumedRenderPassDescriptor: MTLRenderPassDescriptor?
    // strong owner of the encoder created when resuming the render pass mid-frame; the public
    // `encoder` property is weak, so without this the encoder dies before endEncoding
    private var resumedRenderEncoder: MTLRenderCommandEncoder?
    private var frameDepthTexture: MTLTexture?
    public private(set) var frameNumber: UInt64 = 0
    private var depthTestTarget: RenderTargetTexture?
    // CPU-readable copy of the depth attachment, captured mid-frame before the symbol passes
    // and sampled by the shared collision code (see getDepthSnapshotData)
    private var depthReadbackBuffer: MTLBuffer?
    private var depthReadbackWidth = 0
    private var depthReadbackHeight = 0
    private var depthSnapshotPrepared = false

    public static let bufferCount = 3  // Triple buffering
    private(set) var currentBufferIndex = 0

    public private(set) var time: Float = 0

    private var globalVpMatrixBuffers: MultiBuffer<simd_float4x4> = .init(device: MetalContext.current.device)
    private var globalIdentityVpMatrixBuffers: MultiBuffer<simd_float4x4> = .init(device: MetalContext.current.device)
    private var globalOriginBuffers: MultiBuffer<simd_float4> = .init(device: MetalContext.current.device)
    private var globalScreenPixelAsRealMeterFactorBuffers: MultiBuffer<simd_float1> = .init(device: MetalContext.current.device)
    private var globalTimeBuffers: MultiBuffer<simd_float1> = .init(device: MetalContext.current.device)
    private var globalLogarithmicDepthBuffers: MultiBuffer<simd_float4> = .init(device: MetalContext.current.device)
    private var globalDisabledLogarithmicDepthBuffers: MultiBuffer<simd_float4> = .init(device: MetalContext.current.device)
    private var globalRenderVpMatrixUsesIdentity = false
    // shared terrain height field: level textures (finest first) and their windows in render
    // system coordinates, bound for every draped vertex function (see DataStructures.metal)
    private var terrainFieldTextures: [MTLTexture] = []
    private var terrainFieldWindows: [SIMD4<Float>] = []
    private var terrainFieldMaximumHeight: Float = -1
    // Internal override permits paired comparisons against the same loaded terrain and camera.
    var terrainPatchCullingEnabled = ProcessInfo.processInfo.environment["OMM_TERRAIN_PATCH_CULLING"] != "0"
    var hasTerrainHeightField: Bool { !terrainFieldTextures.isEmpty && !terrainFieldWindows.isEmpty }

    func terrainDisplacementBound(enabled: Bool, heightOffset: Float) -> Float {
        guard enabled else { return 0 }
        guard heightOffset.isFinite else { return -1 }
        guard !hasTerrainHeightField || terrainFieldMaximumHeight.isFinite && terrainFieldMaximumHeight >= 0 else { return -1 }
        return (hasTerrainHeightField ? terrainFieldMaximumHeight : 0) + abs(heightOffset)
    }
    private let terrainFieldParamsBuffers: [MTLBuffer] = (0..<RenderingContext.bufferCount)
        .compactMap { _ in
            MetalContext.current.device.makeBuffer(length: MetalTerrainField.paramsLength, options: [])
        }
    private lazy var terrainFieldDummyTexture: MTLTexture? = {
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: TerrainHeightFieldBlitShader.colorPixelFormat, width: 1, height: 1, mipmapped: false)
        descriptor.usage = [.shaderRead]
        guard let texture = MetalContext.current.device.makeTexture(descriptor: descriptor) else { return nil }
        var zero = SIMD2<Float>(repeating: 0)
        texture.replace(region: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 0, withBytes: &zero, bytesPerRow: MemoryLayout<SIMD2<Float>>.stride)
        return texture
    }()

    private let start = Date()

    public func beginFrame() {
        frameNumber &+= 1
        currentBufferIndex =
            (currentBufferIndex + 1) % RenderingContext.bufferCount
        time = Float(-start.timeIntervalSinceNow)
    }

    func prepareMainRenderPass(
        commandBuffer: MTLCommandBuffer,
        descriptor: MTLRenderPassDescriptor
    ) {
        self.commandBuffer = commandBuffer
        mainCommandBuffer = commandBuffer
        resumedRenderEncoder = nil
        frameDepthTexture = descriptor.depthAttachment.texture
        depthSnapshotPrepared = false
        depthTestTarget = nil

        if canRetainAttachment(descriptor.depthAttachment.texture) {
            descriptor.depthAttachment.storeAction = .store
        }
        if canRetainAttachment(descriptor.stencilAttachment.texture) {
            descriptor.stencilAttachment.storeAction = .store
        }
        captureRenderPass(descriptor, retainingAttachmentsForTemporaryPass: true)
        resumedRenderPassDescriptor = descriptor.copy() as? MTLRenderPassDescriptor
    }

    /// Register an encoder's attachments before creating it. Opt in to retaining
    /// attachments only when this pass may be interrupted by a temporary pass.
    public func captureRenderPass(
        _ descriptor: MTLRenderPassDescriptor,
        retainingAttachmentsForTemporaryPass: Bool = false
    ) {
        if retainingAttachmentsForTemporaryPass {
            retainRenderPassAttachments(descriptor)
        }
        activeRenderPassAllowsTemporaryPass = retainingAttachmentsForTemporaryPass
        activeRenderPassDescriptor = descriptor.copy() as? MTLRenderPassDescriptor
        activeScissorRect = nil
    }

    // Retention must be declared when the encoder is created: some backends
    // discard attachment backing for a known dontCare/resolve-only action even
    // if a later encoder store override requests preservation.
    private func canRetainAttachment(_ texture: MTLTexture?) -> Bool {
        guard let texture else { return false }
        #if !os(macOS)
            return texture.storageMode != .memoryless
        #else
            return true
        #endif
    }

    private func retainRenderPassAttachments(_ descriptor: MTLRenderPassDescriptor) {
        for index in 0..<8 {
            if let attachment = descriptor.colorAttachments[index], canRetainAttachment(attachment.texture) {
                attachment.storeAction = attachment.resolveTexture == nil ? .store : .storeAndMultisampleResolve
            }
        }
        if canRetainAttachment(descriptor.depthAttachment.texture) {
            descriptor.depthAttachment.storeAction = descriptor.depthAttachment.resolveTexture == nil ? .store : .storeAndMultisampleResolve
        }
        if canRetainAttachment(descriptor.stencilAttachment.texture) {
            descriptor.stencilAttachment.storeAction = descriptor.stencilAttachment.resolveTexture == nil ? .store : .storeAndMultisampleResolve
        }
    }

    public var activeRenderSize: MTLSize? {
        guard let texture = activeRenderPassDescriptor?.colorAttachments[0].texture else { return nil }
        return MTLSize(width: texture.width, height: texture.height, depth: 1)
    }

    /// Encodes an intermediate effect and resumes all current attachments with load.
    /// Callers must use the returned encoder instead of their previous encoder.
    public func withTemporaryRenderPass(
        _ temporary: MTLRenderPassDescriptor,
        encode: (MTLRenderCommandEncoder) -> Void
    ) -> MTLRenderCommandEncoder? {
        guard activeRenderPassAllowsTemporaryPass,
            let commandBuffer, let encoder,
            let descriptor = activeRenderPassDescriptor?.copy() as? MTLRenderPassDescriptor
        else { return nil }
        #if !os(macOS)
            let attachments =
                (0..<8).compactMap { descriptor.colorAttachments[$0]?.texture }
                + [descriptor.depthAttachment.texture, descriptor.stencilAttachment.texture].compactMap { $0 }
            guard attachments.allSatisfy({ $0.storageMode != .memoryless }) else { return nil }
        #endif
        retainRenderPassAttachments(descriptor)
        encoder.endEncoding()
        let intermediate = commandBuffer.makeRenderCommandEncoder(descriptor: temporary)
        if let intermediate {
            encode(intermediate)
            intermediate.endEncoding()
        }
        for index in 0..<8 where descriptor.colorAttachments[index]?.texture != nil {
            descriptor.colorAttachments[index].loadAction = .load
        }
        descriptor.depthAttachment.loadAction = .load
        descriptor.stencilAttachment.loadAction = .load
        guard let resumed = commandBuffer.makeRenderCommandEncoder(descriptor: descriptor) else {
            self.encoder = nil
            resumedRenderEncoder = nil
            return nil
        }
        resumedRenderEncoder = resumed
        self.encoder = resumed
        currentPipeline = nil
        bindGlobalRenderBuffers()
        if let cullMode { resumed.setCullMode(cullMode == .BACK ? .front : cullMode == .FRONT ? .back : .none) }
        if let activeScissorRect { resumed.setScissorRect(activeScissorRect) }
        return intermediate == nil ? nil : resumed
    }

    public var cullMode: MCRenderingCullMode?

    private var offscreenRenderTargetsByName: [String: any MCRenderTargetInterface] = [:]
    private var orderedOffscreenRenderTargetNames: [String] = []

    public lazy var mask: MTLDepthStencilState? = {
        let descriptor = MTLStencilDescriptor()
        descriptor.stencilCompareFunction = .always
        descriptor.stencilFailureOperation = .keep
        descriptor.depthFailureOperation = .keep
        descriptor.depthStencilPassOperation = .replace
        descriptor.writeMask = 0b1100_0000
        let depthStencilDescriptor = MTLDepthStencilDescriptor()
        depthStencilDescriptor.frontFaceStencil = descriptor
        depthStencilDescriptor.backFaceStencil = descriptor
        return MetalContext.current.device.makeDepthStencilState(
            descriptor: depthStencilDescriptor)
    }()

    public lazy var polygonMask: MTLDepthStencilState? = {
        let descriptor = MTLStencilDescriptor()
        descriptor.stencilCompareFunction = .always
        descriptor.stencilFailureOperation = .keep
        descriptor.depthFailureOperation = .keep
        descriptor.depthStencilPassOperation = .replace
        descriptor.writeMask = 0b1100_0000
        let depthStencilDescriptor = MTLDepthStencilDescriptor()
        depthStencilDescriptor.frontFaceStencil = descriptor
        depthStencilDescriptor.backFaceStencil = descriptor
        return MetalContext.current.device.makeDepthStencilState(
            descriptor: depthStencilDescriptor)
    }()

    public lazy var defaultMask: MTLDepthStencilState? = {
        let descriptor = MTLStencilDescriptor()
        descriptor.stencilCompareFunction = .always
        descriptor.depthStencilPassOperation = .keep
        let depthStencilDescriptor = MTLDepthStencilDescriptor()
        depthStencilDescriptor.frontFaceStencil = descriptor
        depthStencilDescriptor.backFaceStencil = descriptor
        return MetalContext.current.device.makeDepthStencilState(
            descriptor: depthStencilDescriptor)
    }()

    lazy var readOnlyDepthState: MTLDepthStencilState? = {
        let descriptor = MTLDepthStencilDescriptor()
        descriptor.depthCompareFunction = .lessEqual
        descriptor.isDepthWriteEnabled = false
        return MetalContext.current.device.makeDepthStencilState(descriptor: descriptor)
    }()

    // draped over a terrain depth written by another object: tested, not written
    public lazy var defaultMaskDepthNoWrite: MTLDepthStencilState? = {
        let descriptor = MTLStencilDescriptor()
        descriptor.stencilCompareFunction = .always
        descriptor.depthStencilPassOperation = .keep
        let depthStencilDescriptor = MTLDepthStencilDescriptor()
        depthStencilDescriptor.depthCompareFunction = .lessEqual
        depthStencilDescriptor.isDepthWriteEnabled = false
        depthStencilDescriptor.frontFaceStencil = descriptor
        depthStencilDescriptor.backFaceStencil = descriptor
        return MetalContext.current.device.makeDepthStencilState(descriptor: depthStencilDescriptor)
    }()

    public lazy var defaultMaskDepth: MTLDepthStencilState? = {
        let descriptor = MTLStencilDescriptor()
        descriptor.stencilCompareFunction = .always
        descriptor.depthStencilPassOperation = .keep
        let depthStencilDescriptor = MTLDepthStencilDescriptor()
        depthStencilDescriptor.depthCompareFunction = .lessEqual
        depthStencilDescriptor.isDepthWriteEnabled = true
        depthStencilDescriptor.frontFaceStencil = descriptor
        depthStencilDescriptor.backFaceStencil = descriptor
        return MetalContext.current.device.makeDepthStencilState(
            descriptor: depthStencilDescriptor)
    }()

    public lazy var defaultMaskDepthAlways: MTLDepthStencilState? = {
        let descriptor = MTLStencilDescriptor()
        descriptor.stencilCompareFunction = .always
        descriptor.depthStencilPassOperation = .keep
        let depthStencilDescriptor = MTLDepthStencilDescriptor()
        depthStencilDescriptor.depthCompareFunction = .always
        depthStencilDescriptor.isDepthWriteEnabled = true
        depthStencilDescriptor.frontFaceStencil = descriptor
        depthStencilDescriptor.backFaceStencil = descriptor
        return MetalContext.current.device.makeDepthStencilState(
            descriptor: depthStencilDescriptor)
    }()

    public var aspectRatio: Float {
        viewportState.aspectRatio
    }

    private var viewportState = ViewportState()

    var isScissoringDirty = false

    var currentPipeline: MTLRenderPipelineState?
    var pendingStencilClearMask: UInt8 = 0xFF
    private var stencilWriteStates: [UInt32: MTLDepthStencilState] = [:]

    open func setRenderPipelineStateIfNeeded(
        _ pipelineState: MTLRenderPipelineState
    ) {
        guard currentPipeline !== pipelineState else {
            return
        }

        currentPipeline = pipelineState
        encoder?.setRenderPipelineState(pipelineState)
    }

    /// a Quad that fills the whole viewport
    /// this is needed to clear the stencilbuffer
    lazy var stencilClearQuad: Quad2d = {
        let quad = Quad2d(
            shader: ClearStencilShader(), metalContext: .current,
            label: "ClearStencil")
        quad.setFrame(
            .init(
                topLeft: .init(x: 1, y: -1, z: 0),
                topRight: .init(x: -1, y: -1, z: 0),
                bottomRight: .init(x: -1, y: 1, z: 0),
                bottomLeft: .init(x: 1, y: 1, z: 0)),
            textureCoordinates: .init(x: 0, y: 0, width: 0, height: 0),
            origin: .init(x: 0, y: 0, z: 0), is3d: false)
        quad.setup(self)
        return quad
    }()

    public func clearStencilBuffer(mask: UInt8 = 0xFF) {
        guard let encoder else { return }
        pendingStencilClearMask = mask
        stencilClearQuad.render(
            encoder: encoder,
            context: self,
            renderPass: .init(
                renderPass: 0,
                isPassMasked: false,
                renderTarget: renderTarget,
                stencilReadMask: 0,
                stencilReadReference: 0,
                stencilWriteMask: 0,
                stencilWriteReference: 0
            ),
            vpMatrix: 0,
            mMatrix: 0,
            origin: .init(x: 0, y: 0, z: 0),
            isMasked: false,
            screenPixelAsRealMeterFactor: 1,
            isScreenSpaceCoords: true
        )
    }
}

extension RenderingContext: MCRenderingContextInterface {
    public func setDepthTestTarget(_ target: (any MCRenderTargetInterface)?) -> Bool {
        if target == nil, depthTestTarget == nil { return true }
        guard renderTarget == nil,
            let commandBuffer = mainCommandBuffer,
            let mainDescriptor = resumedRenderPassDescriptor,
            let descriptor = mainDescriptor.copy() as? MTLRenderPassDescriptor,
            let color = descriptor.colorAttachments[0].texture,
            let encoder
        else { return false }

        var source: RenderTargetTexture?
        if let target {
            guard let textureTarget = target as? RenderTargetTexture,
                let depth = textureTarget.currentFrameDepthTexture(context: self),
                depth.width == color.width, depth.height == color.height,
                depth.sampleCount == color.sampleCount,
                depth.pixelFormat == MetalContext.depthPixelFormat
            else { return false }
            source = textureTarget
            descriptor.depthAttachment.texture = depth
            descriptor.stencilAttachment.texture = depth
        }
        descriptor.colorAttachments[0].loadAction = .load
        descriptor.depthAttachment.loadAction = .load
        // Connector passes neither read nor write stencil; the main stencil remains untouched.
        descriptor.stencilAttachment.loadAction = source == nil ? .load : .dontCare
        descriptor.depthAttachment.storeAction = .store
        descriptor.stencilAttachment.storeAction = source == nil ? .store : .dontCare

        retainRenderPassAttachments(descriptor)
        activeRenderPassDescriptor = descriptor.copy() as? MTLRenderPassDescriptor
        activeRenderPassAllowsTemporaryPass = true
        encoder.endEncoding()
        guard let resumed = commandBuffer.makeRenderCommandEncoder(descriptor: descriptor) else {
            self.encoder = nil
            resumedRenderEncoder = nil
            return false
        }
        resumed.label = source == nil ? "Main depth restored" : "External depth test"
        resumedRenderEncoder = resumed
        self.encoder = resumed
        depthTestTarget = source
        currentPipeline = nil
        bindGlobalRenderBuffers()
        if let cullMode {
            resumed.setCullMode(cullMode == .BACK ? .front : cullMode == .FRONT ? .back : .none)
        }
        return true
    }

    public func prepareDepthTexture() {
        guard !depthSnapshotPrepared,
            let encoder,
            let commandBuffer = mainCommandBuffer,
            let descriptor = resumedRenderPassDescriptor,
            let source = frameDepthTexture
        else { return }

        let blitOptions: MTLBlitOption
        switch source.pixelFormat {
            case .depth32Float: blitOptions = []
            case .depth32Float_stencil8: blitOptions = .depthFromDepthStencil
            default: return
        }

        let byteCount = source.width * source.height * MemoryLayout<Float>.stride
        if depthReadbackWidth != source.width || depthReadbackHeight != source.height || depthReadbackBuffer == nil {
            guard let buffer = MetalContext.current.device.makeBuffer(length: byteCount, options: .storageModeShared) else {
                return
            }
            // initialize to the far plane so collision sees "nothing occluded" until the first
            // captured frame has completed on the GPU
            let floats = buffer.contents().assumingMemoryBound(to: Float.self)
            for i in 0..<(source.width * source.height) {
                floats[i] = 1.0
            }
            depthReadbackBuffer = buffer
            depthReadbackWidth = source.width
            depthReadbackHeight = source.height
        }

        guard let readbackBuffer = depthReadbackBuffer else { return }
        depthSnapshotPrepared = true
        encoder.endEncoding()
        if let blitEncoder = commandBuffer.makeBlitCommandEncoder() {
            blitEncoder.copy(
                from: source,
                sourceSlice: 0,
                sourceLevel: 0,
                sourceOrigin: MTLOrigin(),
                sourceSize: MTLSize(width: source.width, height: source.height, depth: 1),
                to: readbackBuffer,
                destinationOffset: 0,
                destinationBytesPerRow: source.width * MemoryLayout<Float>.stride,
                destinationBytesPerImage: byteCount,
                options: blitOptions
            )
            blitEncoder.endEncoding()
        }

        descriptor.colorAttachments[0].loadAction = .load
        descriptor.depthAttachment.loadAction = .load
        descriptor.stencilAttachment.loadAction = .load
        guard let resumedEncoder = commandBuffer.makeRenderCommandEncoder(descriptor: descriptor) else { return }
        resumedRenderEncoder = resumedEncoder
        self.encoder = resumedEncoder
        currentPipeline = nil
        bindGlobalRenderBuffers()
        if let cullMode {
            resumedEncoder.setCullMode(cullMode == .BACK ? .front : cullMode == .FRONT ? .back : .none)
        }
    }

    public func getDepthSnapshotData() -> Data {
        guard let buffer = depthReadbackBuffer else { return Data() }
        // no copy: the consumer (collision pass on the render thread) only holds this within a
        // single update, before this frame's blit is committed and before any buffer realloc
        return Data(
            bytesNoCopy: buffer.contents(),
            count: depthReadbackWidth * depthReadbackHeight * MemoryLayout<Float>.stride,
            deallocator: .none
        )
    }

    public func getDepthSnapshotSize() -> MCVec2I {
        MCVec2I(x: Int32(depthReadbackWidth), y: Int32(depthReadbackHeight))
    }

    public func getCreateOffscreenRenderTarget(_ name: String) -> (any MCRenderTargetInterface)? {
        if let renderTarget = offscreenRenderTargetsByName[name] {
            return renderTarget
        }

        let renderTarget = RenderTargetTexture(name: name)
        if name == RenderTargetTexture.triangleMeshDepthTargetName {
            renderTarget.configureSampleableDepth()
        }
        offscreenRenderTargetsByName[name] = renderTarget
        orderedOffscreenRenderTargetNames.append(name)
        return renderTarget
    }

    public func getCreateTerrainHeightFieldTarget(_ name: String, size: MCVec2I) -> (any MCRenderTargetInterface)? {
        if let renderTarget = offscreenRenderTargetsByName[name] {
            return renderTarget
        }
        guard size.x > 0, size.y > 0 else { return nil }

        let renderTarget = RenderTargetTexture(name: name, fixedSize: size, colorPixelFormat: TerrainHeightFieldBlitShader.colorPixelFormat)
        renderTarget.setCached(true)
        offscreenRenderTargetsByName[name] = renderTarget
        // drawn before other offscreen targets, which may already drape their content on the field
        orderedOffscreenRenderTargetNames.insert(name, at: 0)
        return renderTarget
    }

    public func deleteOffscreenRenderTarget(_ name: String) {
        guard offscreenRenderTargetsByName.removeValue(forKey: name) != nil else {
            return
        }

        orderedOffscreenRenderTargetNames.removeAll { $0 == name }
    }

    public func getOffscreenRenderTargets() -> [any MCRenderTargetInterface] {
        orderedOffscreenRenderTargetNames.compactMap { offscreenRenderTargetsByName[$0] }
    }

    public func asOpenGlRenderingContext() -> (any MCOpenGlRenderingContextInterface)? {
        nil
    }

    public func setCulling(_ mode: MCRenderingCullMode) {
        self.cullMode = mode
    }

    public func preRenderStencilMask() {
        // No global stencil enable on Metal; binding a depth-stencil state activates it.
        // Must not touch stencil contents; read passes rely on bits written in earlier passes.
    }

    public func postRenderStencilMask() {
        encoder?.setDepthStencilState(defaultMask)
    }

    public func clearStencilMask(_ clearMask: Int32) {
        guard clearMask != 0 else { return }
        clearStencilBuffer(mask: UInt8(truncatingIfNeeded: clearMask))
    }

    public func setupStencilWriteMask(_ writeMask: Int32, reference: Int32) {
        let writeMask = UInt8(truncatingIfNeeded: writeMask)
        let reference = UInt8(truncatingIfNeeded: reference)
        let key = UInt32(writeMask) << 8 | UInt32(reference)
        let state: MTLDepthStencilState?
        if let cached = stencilWriteStates[key] {
            state = cached
        } else {
            let descriptor = MTLStencilDescriptor()
            descriptor.stencilCompareFunction = .always
            descriptor.stencilFailureOperation = .keep
            descriptor.depthFailureOperation = .keep
            descriptor.depthStencilPassOperation = .replace
            descriptor.writeMask = UInt32(writeMask)
            let depthStencilDescriptor = MTLDepthStencilDescriptor()
            depthStencilDescriptor.frontFaceStencil = descriptor
            depthStencilDescriptor.backFaceStencil = descriptor
            state = MetalContext.current.device.makeDepthStencilState(descriptor: depthStencilDescriptor)
            guard let state else {
                return
            }
            stencilWriteStates[key] = state
        }
        encoder?.setDepthStencilState(state)
        encoder?.setStencilReferenceValue(UInt32(reference))
    }

    public func setupDrawFrame(
        _ vpMatrix: Int64,
        origin: MCVec3D,
        screenPixelAsRealMeterFactor: Double,
        logarithmicDepthSettings: MCLogarithmicDepthSettings
    ) {
        currentPipeline = nil
        updateGlobalBuffers(
            vpMatrix: vpMatrix,
            origin: origin,
            screenPixelAsRealMeterFactor: screenPixelAsRealMeterFactor
        )
        updateLogarithmicDepthBuffers(logarithmicDepthSettings)
        updateIdentityVpMatrixBuffer()
        bindGlobalRenderBuffers()
        if let cullMode {
            /*
             Set the cullMode inverse in order to be consistent with opengl
             */
            switch cullMode {
                case .BACK:
                    encoder?.setCullMode(.front)
                case .FRONT:
                    encoder?.setCullMode(.back)
                case .NONE:
                    encoder?.setCullMode(.none)
                @unknown default:
                    assertionFailure()
            }
        }
    }

    public func setupComputeFrame(_ vpMatrix: Int64, origin: MCVec3D, screenPixelAsRealMeterFactor: Double) {
        updateGlobalBuffers(
            vpMatrix: vpMatrix,
            origin: origin,
            screenPixelAsRealMeterFactor: screenPixelAsRealMeterFactor
        )
        bindGlobalComputeBuffers()
    }

    public func bindGlobalRenderVpMatrix(isScreenSpaceCoords: Bool) {
        // `encoder` is weak, so reading it takes a lock and an exclusivity check.
        // Most draws stay in the same coordinate space and must not pay that.
        guard isScreenSpaceCoords != globalRenderVpMatrixUsesIdentity else { return }
        guard let encoder else { return }

        if isScreenSpaceCoords {
            updateIdentityVpMatrixBuffer()
            let identityVpMatrixBuffer = globalIdentityVpMatrixBuffers.getNextBuffer(self)
            encoder.setVertexBuffer(identityVpMatrixBuffer, offset: 0, index: MetalBufferIndex.globalVpMatrix)
            encoder.setFragmentBuffer(identityVpMatrixBuffer, offset: 0, index: MetalBufferIndex.globalVpMatrix)
            encoder.setFragmentBuffer(
                globalDisabledLogarithmicDepthBuffers.getNextBuffer(self),
                offset: 0,
                index: MetalBufferIndex.globalLogarithmicDepth)
            globalRenderVpMatrixUsesIdentity = true
            return
        }

        let frameVpMatrixBuffer = globalVpMatrixBuffers.getNextBuffer(self)
        encoder.setVertexBuffer(frameVpMatrixBuffer, offset: 0, index: MetalBufferIndex.globalVpMatrix)
        encoder.setFragmentBuffer(frameVpMatrixBuffer, offset: 0, index: MetalBufferIndex.globalVpMatrix)
        encoder.setFragmentBuffer(
            globalLogarithmicDepthBuffers.getNextBuffer(self),
            offset: 0,
            index: MetalBufferIndex.globalLogarithmicDepth)
        globalRenderVpMatrixUsesIdentity = false
    }

    private func updateGlobalBuffers(
        vpMatrix: Int64,
        origin: MCVec3D,
        screenPixelAsRealMeterFactor: Double
    ) {
        let vpMatrixBuffer = globalVpMatrixBuffers.getNextBuffer(self)
        if let matrixPointer = UnsafeRawPointer(bitPattern: Int(vpMatrix)) {
            vpMatrixBuffer?.contents().copyMemory(from: matrixPointer, byteCount: MemoryLayout<simd_float4x4>.stride)
        } else if let bufferPointer = vpMatrixBuffer?.contents().assumingMemoryBound(to: simd_float4x4.self) {
            bufferPointer.pointee = matrix_identity_float4x4
        }

        if let originPointer = globalOriginBuffers.getNextBuffer(self)?.contents().assumingMemoryBound(to: simd_float4.self) {
            originPointer.pointee = simd_float4(Float(origin.x), Float(origin.y), Float(origin.z), 0.0)
        }

        var screenPixelAsRealMeterFactor = simd_float1(Float(screenPixelAsRealMeterFactor))
        globalScreenPixelAsRealMeterFactorBuffers
            .getNextBuffer(self)?
            .copyMemory(bytes: &screenPixelAsRealMeterFactor, length: MemoryLayout<simd_float1>.stride)

        var currentTime = simd_float1(time)
        globalTimeBuffers
            .getNextBuffer(self)?
            .copyMemory(bytes: &currentTime, length: MemoryLayout<simd_float1>.stride)
    }

    private func updateIdentityVpMatrixBuffer() {
        if let bufferPointer = globalIdentityVpMatrixBuffers.getNextBuffer(self)?.contents().assumingMemoryBound(to: simd_float4x4.self) {
            bufferPointer.pointee = matrix_identity_float4x4
        }
    }

    private func updateLogarithmicDepthBuffers(_ settings: MCLogarithmicDepthSettings) {
        let valid = settings.enabled && settings.nearDistance > 0.0 && settings.farDistance > settings.nearDistance
        let logNear = valid ? log2(Float(settings.nearDistance)) : 0.0
        let inverseLogRange = valid ? 1.0 / log2(Float(settings.farDistance / settings.nearDistance)) : 1.0
        var parameters = simd_float4(valid ? 1.0 : 0.0, logNear, inverseLogRange, 0.0)
        globalLogarithmicDepthBuffers
            .getNextBuffer(self)?
            .copyMemory(bytes: &parameters, length: MemoryLayout<simd_float4>.stride)

        var disabledParameters = simd_float4(0.0, 0.0, 1.0, 0.0)
        globalDisabledLogarithmicDepthBuffers
            .getNextBuffer(self)?
            .copyMemory(bytes: &disabledParameters, length: MemoryLayout<simd_float4>.stride)
    }

    private func bindGlobalRenderBuffers() {
        guard let encoder else { return }
        globalRenderVpMatrixUsesIdentity = false
        let bufferBindings: [(MTLBuffer?, Int)] = [
            (globalVpMatrixBuffers.getNextBuffer(self), MetalBufferIndex.globalVpMatrix),
            (globalOriginBuffers.getNextBuffer(self), MetalBufferIndex.globalOrigin),
            (globalScreenPixelAsRealMeterFactorBuffers.getNextBuffer(self), MetalBufferIndex.globalScreenPixelAsRealMeterFactor),
            (globalTimeBuffers.getNextBuffer(self), MetalBufferIndex.globalTime),
            (globalLogarithmicDepthBuffers.getNextBuffer(self), MetalBufferIndex.globalLogarithmicDepth),
        ]

        for (buffer, index) in bufferBindings {
            encoder.setVertexBuffer(buffer, offset: 0, index: index)
            encoder.setFragmentBuffer(buffer, offset: 0, index: index)
        }
        bindTerrainField(encoder)
    }

    private func bindTerrainField(_ encoder: MTLRenderCommandEncoder) {
        guard currentBufferIndex < terrainFieldParamsBuffers.count else { return }
        let buffer = terrainFieldParamsBuffers[currentBufferIndex]
        let levelCount = min(terrainFieldTextures.count, terrainFieldWindows.count, MetalTerrainField.maxLevels)
        let windows = buffer.contents().assumingMemoryBound(to: SIMD4<Float>.self)
        for level in 0..<MetalTerrainField.maxLevels {
            windows[level] = level < levelCount ? terrainFieldWindows[level] : SIMD4<Float>(0, 0, 1, -1)
        }
        let tail = buffer.contents().advanced(by: MetalTerrainField.maxLevels * MemoryLayout<SIMD4<Float>>.stride)
        tail.assumingMemoryBound(to: UInt32.self).pointee = UInt32(levelCount)
        tail.advanced(by: 4).assumingMemoryBound(to: Float.self).pointee = MetalTerrainField.blendBand
        tail.advanced(by: 8).assumingMemoryBound(to: UInt32.self).pointee = TerrainHeightFieldBlitShader.usesManualFiltering ? 1 : 0
        tail.advanced(by: 12).assumingMemoryBound(to: Float.self).pointee = 0
        encoder.setVertexBuffer(buffer, offset: 0, index: MetalBufferIndex.globalTerrainField)

        // every slot must hold a texture of the declared type; pad with the coarsest level or a dummy
        let fallback: MTLTexture? = terrainFieldTextures.last ?? terrainFieldDummyTexture
        let textures: [MTLTexture?] = (0..<MetalTerrainField.maxLevels).map { $0 < levelCount ? terrainFieldTextures[$0] : fallback }
        encoder.setVertexTextures(textures, range: MetalTerrainField.textureIndex..<(MetalTerrainField.textureIndex + MetalTerrainField.maxLevels))
    }

    public func setTerrainHeightField(_ textures: [any MCTextureHolderInterface], windows: [MCRectD], maximumHeight: Float) {
        terrainFieldTextures = textures.compactMap { ($0 as? TextureHolder)?.texture }
        terrainFieldWindows = windows.map { SIMD4<Float>(Float($0.x), Float($0.y), Float($0.width), Float($0.height)) }
        terrainFieldMaximumHeight = maximumHeight
    }

    private func bindGlobalComputeBuffers() {
        guard let computeEncoder else { return }
        let bufferBindings: [(MTLBuffer?, Int)] = [
            (globalVpMatrixBuffers.getNextBuffer(self), MetalBufferIndex.globalVpMatrix),
            (globalOriginBuffers.getNextBuffer(self), MetalBufferIndex.globalOrigin),
            (globalScreenPixelAsRealMeterFactorBuffers.getNextBuffer(self), MetalBufferIndex.globalScreenPixelAsRealMeterFactor),
            (globalTimeBuffers.getNextBuffer(self), MetalBufferIndex.globalTime),
        ]

        for (buffer, index) in bufferBindings {
            computeEncoder.setBuffer(buffer, offset: 0, index: index)
        }
    }

    public func onSurfaceCreated() {
    }

    public func setViewportSize(_ newSize: MCVec2I) {
        viewportState.setViewportSize(x: newSize.x, y: newSize.y)
    }

    public func getViewportSize() -> MCVec2I {
        viewportState.viewportSize
    }

    public func setBackgroundColor(_ color: MCColor) {
        Task { @MainActor in
            self.sceneView?.clearColor = color.metalColor
        }
    }

    public func applyScissorRect(_ scissorRect: MCRectI?) {
        if let sr = scissorRect {
            activeScissorRect = sr.scissorRect
            encoder?.setScissorRect(sr.scissorRect)
            isScissoringDirty = true
        } else if isScissoringDirty {
            var s = CGSize(width: 1.0, height: 1.0)
            if Thread.isMainThread {
                MainActor.assumeIsolated {
                    s =
                        self.sceneView?.frame.size
                        ?? CGSize(width: 1.0, height: 1.0)
                    let scale = MCDisplayMetrics.nativeScale(for: self.sceneView)
                    s.width = scale * s.width
                    s.height = scale * s.height
                }
            } else {
                DispatchQueue.main.sync {
                    s =
                        self.sceneView?.frame.size
                        ?? CGSize(width: 1.0, height: 1.0)
                    let scale = MCDisplayMetrics.nativeScale(for: self.sceneView)
                    s.width = scale * s.width
                    s.height = scale * s.height
                }
            }

            var size = getViewportSize().scissorRect
            size.width = min(size.width, Int(s.width))
            size.height = min(size.height, Int(s.height))

            activeScissorRect = size
            encoder?.setScissorRect(size)
            isScissoringDirty = false
        }
    }
}

extension MCRectI {
    fileprivate var scissorRect: MTLScissorRect {
        MTLScissorRect(
            x: Int(x), y: Int(y), width: Int(width), height: Int(height))
    }
}

extension MCVec2I {
    fileprivate var scissorRect: MTLScissorRect {
        MTLScissorRect(x: 0, y: 0, width: Int(x), height: Int(y))
    }
}
