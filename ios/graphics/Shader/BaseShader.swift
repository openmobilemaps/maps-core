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

open class BaseShader: MCShaderProgramInterface, @unchecked Sendable {
    private let requestedBlendMode = AtomicValue<Int>(MCBlendMode.NORMAL.rawValue)

    open var blendMode: MCBlendMode {
        get {
            // Only the enum value is published; pipeline objects remain render-owned.
            return MCBlendMode(rawValue: requestedBlendMode.load()) ?? .NORMAL
        }
        set {
            requestedBlendMode.store(newValue.rawValue)
        }
    }
    internal let shader: PipelineType

    // Pipeline state is owned by the serialized graphics path, never by setBlendMode.
    private var pipelineBlendMode: MCBlendMode = .NORMAL
    private var pipelineType: PipelineType?
    open var pipeline: MTLRenderPipelineState?
    open var maskPipeline: MTLRenderPipelineState?
    private var usesMaskPipeline = false
    /// Backend pipeline layout, set by the terrain graphics object before drawing.
    public var terrainTessellationEnabled = false {
        didSet {
            if oldValue != terrainTessellationEnabled {
                pipeline = nil
                maskPipeline = nil
            }
        }
    }

    public init(shader: PipelineType) {
        self.shader = shader
    }

    open func getProgramName() -> String {
        ""
    }

    open func usesModelMatrix() -> Bool {
        return shader.vertexShaderUsesModelMatrix
    }

    open func setupProgram(_: MCRenderingContextInterface?) {
        preparePipeline(type: shader)
    }

    // Called only on the graphics path. Snapshot the requested mode once for both caches.
    internal func preparePipeline(type: PipelineType) {
        if pipelineType != type {
            pipelineType = type
            pipeline = nil
            maskPipeline = nil
        }
        _ = activePipeline
    }

    open func setupMaskProgram(_: MCRenderingContextInterface?) {
        usesMaskPipeline = true
        _ = activePipeline
    }

    open func finishMaskProgram() {
        usesMaskPipeline = false
    }

    /// Key of the color pipeline that activePipeline resolves, nil while drawing a mask.
    internal var activeColorPipelineKey: Pipeline? {
        guard !usesMaskPipeline else { return nil }
        return Pipeline(type: pipelineType ?? shader, blendMode: pipelineBlendMode, terrainTessellation: terrainTessellationEnabled)
    }

    internal var activePipeline: MTLRenderPipelineState? {
        let requested = blendMode
        if pipelineBlendMode != requested {
            pipelineBlendMode = requested
            pipeline = nil
            maskPipeline = nil
        }
        if usesMaskPipeline {
            if maskPipeline == nil {
                maskPipeline = MetalContext.current.pipelineLibrary.value(
                    Pipeline(type: pipelineType ?? shader, blendMode: pipelineBlendMode, colorWriteMask: .none, terrainTessellation: terrainTessellationEnabled))
            }
            return maskPipeline
        }
        if pipeline == nil {
            pipeline = MetalContext.current.pipelineLibrary.value(
                Pipeline(type: pipelineType ?? shader, blendMode: pipelineBlendMode, terrainTessellation: terrainTessellationEnabled))
        }
        return pipeline
    }

    open func preRender(
        _ context: MCRenderingContextInterface?,
        isScreenSpaceCoords: Bool
    ) {
        guard let context = context as? RenderingContext,
            let encoder = context.encoder
        else { return }
        context.bindGlobalRenderVpMatrix(isScreenSpaceCoords: isScreenSpaceCoords)
        preRender(encoder: encoder, context: context)
    }

    open func preRender(
        encoder _: MTLRenderCommandEncoder,
        context: RenderingContext
    ) {
        guard let pipeline = activePipeline else { return }

        context.setRenderPipelineStateIfNeeded(pipeline)
    }

    open func setBlendMode(_ newBlendMode: MCBlendMode) {
        // Publication is synchronous; only the graphics path touches pipeline objects.
        blendMode = newBlendMode
    }
}

extension MCShaderProgramInterface {
    func setupMaskProgram(_ context: MCRenderingContextInterface?) {
        if let shader = self as? BaseShader {
            shader.setupMaskProgram(context)
        } else {
            setupProgram(context)
        }
    }

    func finishMaskProgram() {
        (self as? BaseShader)?.finishMaskProgram()
    }
}
