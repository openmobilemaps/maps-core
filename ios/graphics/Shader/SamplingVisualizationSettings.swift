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
@preconcurrency import Metal

/// Live parameters of the raster sampling visualization shaders.
///
/// Every raster drawn with a sampling visualization pipeline writes a density code per pixel:
/// `clamp(128 + floor(31 * log2(density * metric.encodingScale)), 3, 252)`, or 0 where the metric has no value. The palette
/// maps each code to an output color; the default identity palette keeps the grayscale encoding that
/// MapRenderCLI and the raster survey decode. Changes apply to the next frame.
public final class SamplingVisualizationSettings: @unchecked Sendable {
    public enum Metric: UInt32, CaseIterable, Sendable {
        /// Source raster texels per screen pixel in the weakest direction.
        case rasterTexels = 0
        /// Terrain height-field texels per screen pixel in the weakest direction (displaced surfaces only).
        case demTexels = 1
        /// Mesh vertices per screen pixel, from the screen area of each rasterized triangle.
        case meshVertices = 2

        /// Factor applied before encoding. Codes cover 1/16 to 16 for texel metrics and, shifted
        /// three octaves down, 1/128 to 2 vertices per pixel for the mesh.
        public var encodingScale: Double {
            self == .meshVertices ? 8 : 1
        }
    }

    /// Size of a palette: one RGBA color per 8-bit code.
    public static let paletteSize = 256
    /// Codes used for measured densities; 0 marks pixels without a value for the metric.
    public static let densityCodes: ClosedRange<Int> = 3...252
    public static let noValueCode = 0

    public static let identityPalette: [SIMD4<UInt8>] = (0..<paletteSize)
        .map {
            SIMD4<UInt8>(UInt8($0), UInt8($0), UInt8($0), 255)
        }

    /// Density of the lower bound of a code's bin.
    public static func density(forCode code: Int, metric: Metric = .rasterTexels) -> Double {
        exp2(Double(code - 128) / 31.0) / metric.encodingScale
    }

    /// Code of the bin that contains the density.
    public static func code(forDensity density: Double, metric: Metric = .rasterTexels) -> Int {
        let encoded = density * metric.encodingScale
        return Int(min(max(128.0 + floor(31.0 * log2(max(encoded, 1e-12))), 3.0), 252.0))
    }

    /// Settings shared by renderers that do not configure their own.
    static let grayscaleRaster = SamplingVisualizationSettings()

    private let lock = NSLock()
    private var storedMetric: Metric
    private var storedTileBorders: Bool
    private var storedMeshLines: Bool
    private var storedStrongestDirection = false
    private var storedTileIdentifiers = false
    private var storedPalette: [SIMD4<UInt8>]

    public init(
        metric: Metric = .rasterTexels, tileBorders: Bool = false, meshLines: Bool = false,
        palette: [SIMD4<UInt8>] = identityPalette
    ) {
        precondition(palette.count == Self.paletteSize)
        storedMetric = metric
        storedTileBorders = tileBorders
        storedMeshLines = meshLines
        storedPalette = palette
    }

    public var metric: Metric {
        get { lock.withLock { storedMetric } }
        set { lock.withLock { storedMetric = newValue } }
    }

    /// Darkens a 1.5 pixel band along each tile edge.
    public var tileBorders: Bool {
        get { lock.withLock { storedTileBorders } }
        set { lock.withLock { storedTileBorders = newValue } }
    }

    /// Darkens the triangle edges of `Metric.meshVertices` so the mesh shows on top of its density
    /// colors. Turn off for measurements, which decode every covered pixel.
    public var meshLines: Bool {
        get { lock.withLock { storedMeshLines } }
        set { lock.withLock { storedMeshLines = newValue } }
    }

    /// Texel metrics measure the strongest (most detailed) direction instead of the weakest. Shows
    /// detail that oblique surfaces waste along the view ray.
    public var strongestDirection: Bool {
        get { lock.withLock { storedStrongestDirection } }
        set { lock.withLock { storedStrongestDirection = newValue } }
    }

    /// Every raster draws its `RasterShader.tileIdentifier` as a 24-bit RGB color instead of the
    /// density color, so a captured frame attributes each pixel to a tile. For analysis captures.
    public var tileIdentifiers: Bool {
        get { lock.withLock { storedTileIdentifiers } }
        set { lock.withLock { storedTileIdentifiers = newValue } }
    }

    /// One color per code, `paletteSize` entries.
    public var palette: [SIMD4<UInt8>] {
        get { lock.withLock { storedPalette } }
        set {
            precondition(newValue.count == Self.paletteSize)
            lock.withLock { storedPalette = newValue }
        }
    }

    /// Whether the device can draw `Metric.meshVertices`.
    public static var supportsMeshDensity: Bool {
        MetalContext.current.device.supportsShaderBarycentricCoordinates
    }

    struct Snapshot {
        /// Layout of `SamplingVisualizationParams`; the shader fills in its tile identifier.
        var params: SIMD8<UInt32>
        var palette: [SIMD4<UInt8>]
        var metric: Metric
    }

    func snapshot() -> Snapshot {
        lock.withLock {
            Snapshot(
                params: SIMD8<UInt32>(
                    storedMetric.rawValue, storedTileBorders ? 1 : 0, storedMeshLines ? 1 : 0,
                    storedStrongestDirection ? 1 : 0, storedTileIdentifiers ? 1 : 0, 0, 0, 0),
                palette: storedPalette,
                metric: storedMetric)
        }
    }
}
