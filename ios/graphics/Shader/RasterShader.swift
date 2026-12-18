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

struct RasterShaderStyle: Equatable {
    let opacity: Float
    let brightnessMin: Float
    let brightnessMax: Float
    let contrast: Float
    let saturation: Float
    let gamma: Float
    let brightnessShift: Float

    init(style: MCRasterShaderStyle) {
        self.opacity = style.opacity
        if style.brightnessMin < 0 {
            // Negative brightnessMin is the internal texture-lookup sentinel.
            self.brightnessMin = style.brightnessMin
            // Lookup mode reuses the remaining style fields without color-adjustment transforms:
            self.brightnessMax = style.brightnessMax  // lookupU
            self.contrast = style.contrast  // lookupV
            self.saturation = style.saturation  // lookupWidth
            self.gamma = style.gamma  // lookupHeight
            self.brightnessShift = style.brightnessShift  // normalized zoom
            return
        }
        self.brightnessMin = style.brightnessMin
        self.brightnessMax = style.brightnessMax
        self.contrast = style.contrast > 0 ? (1 / (1 - style.contrast)) : (1 + style.contrast)
        self.saturation = style.saturation > 0 ? (1.0 - 1.0 / (1.001 - style.saturation)) : (-style.saturation)
        self.gamma = style.gamma
        self.brightnessShift = style.brightnessShift
    }
}

open class RasterShader: BaseShader, @unchecked Sendable {
    private var rasterStyle = RasterShaderStyle(style: .default())
    // see setDrapedDepth: objects drawn with this shader read these to pick their depth state
    public private(set) var drapedDepthWritesDepth = true
    private var drapedDepthToleranceMeters: Float = 0.0

    /// Identifies this shader's draws in tile-identifier captures (see
    /// `SamplingVisualizationSettings.tileIdentifiers`). Raster tiles each own a shader. Never 0.
    public let tileIdentifier: UInt32 = RasterShader.nextTileIdentifier()

    private static let identifierLock = NSLock()
    private nonisolated(unsafe) static var lastTileIdentifier: UInt32 = 0

    private static func nextTileIdentifier() -> UInt32 {
        identifierLock.withLock {
            // 24 bits fit the RGB output.
            lastTileIdentifier = lastTileIdentifier % 0xFF_FFFF + 1
            return lastTileIdentifier
        }
    }

    /// Parameters for sampling visualization pipelines; ignored by the other pipelines.
    public var samplingVisualization: SamplingVisualizationSettings = .grayscaleRaster

    override public init(shader: PipelineType = .rasterShader) {
        super.init(shader: shader)
    }

    override open func setupProgram(_: MCRenderingContextInterface?) {
        preparePipeline(type: shader)
    }

    override open func preRender(encoder: MTLRenderCommandEncoder, context: RenderingContext) {
        guard var pipeline = activePipeline else { return }

        if let key = activeColorPipelineKey, key.type.isSamplingVisualization {
            var snapshot = samplingVisualization.snapshot()
            if snapshot.metric == .meshVertices {
                // Fall back to the raster density where the device lacks barycentric coordinates.
                if let meshPipeline = MeshDensityPipelineCache.pipeline(for: key) {
                    pipeline = meshPipeline
                } else {
                    snapshot.params[0] = SamplingVisualizationSettings.Metric.rasterTexels.rawValue
                }
            }
            snapshot.params[5] = tileIdentifier
            encoder.setFragmentBytes(
                &snapshot.params, length: MemoryLayout<SIMD8<UInt32>>.stride, index: MetalBufferIndex.samplingVisualization)
            snapshot.palette.withUnsafeBytes {
                encoder.setFragmentBytes(
                    $0.baseAddress!, length: $0.count, index: MetalBufferIndex.samplingVisualizationPalette)
            }
        }

        context.setRenderPipelineStateIfNeeded(pipeline)
        // Snapshot the style for this draw; later frames may change it before the GPU finishes.
        encoder.setFragmentBytes(&rasterStyle, length: MemoryLayout<RasterShaderStyle>.stride, index: 1)
        var toleranceMeters = context.hasTerrainHeightField ? drapedDepthToleranceMeters : 0
        encoder.setFragmentBytes(
            &toleranceMeters, length: MemoryLayout<Float>.stride, index: MetalBufferIndex.drapedDepthTolerance)
    }

    // Keep this customization point on the class: protocol calls must dispatch
    // to specialized raster shaders as well as direct Swift calls.
    open func setStyle(_ style: MCRasterShaderStyle) {
        rasterStyle = RasterShaderStyle(style: style)
    }
}

extension RasterShader: MCRasterShaderInterface {
    open func setDrapedDepth(_ writesDepth: Bool, toleranceMeters: Float) {
        drapedDepthWritesDepth = writesDepth
        drapedDepthToleranceMeters = toleranceMeters
    }

    open func asShaderProgram() -> MCShaderProgramInterface? {
        self
    }
}
