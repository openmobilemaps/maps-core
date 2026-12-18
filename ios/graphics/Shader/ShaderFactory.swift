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

class ShaderFactory: MCShaderFactoryInterface {
    /// Non-nil when raster imagery renders as a sampling visualization.
    private let samplingVisualization: SamplingVisualizationSettings?

    init(samplingVisualization: SamplingVisualizationSettings? = nil) {
        self.samplingVisualization = samplingVisualization
    }

    convenience init(visualizeRasterSampling: Bool) {
        self.init(samplingVisualization: visualizeRasterSampling ? SamplingVisualizationSettings() : nil)
    }

    private func rasterShader(_ normal: PipelineType, sampling: PipelineType) -> RasterShader {
        samplingShader(samplingVisualization == nil ? normal : sampling)
    }

    private func samplingShader(_ type: PipelineType) -> RasterShader {
        let shader = RasterShader(shader: type)
        if let samplingVisualization {
            shader.samplingVisualization = samplingVisualization
        }
        return shader
    }

    func createSkySphereShader() -> (any MCSkySphereShaderInterface)? {
        SkySphereShader()
    }

    func createSkySphereLocalShader() -> (any MCSkySphereShaderInterface)? {
        SkySphereShader(useLocal: true)
    }

    func createStretchInstancedShader(_ unitSphere: Bool) -> (any MCStretchInstancedShaderInterface)? {
        StretchInstancedShader(unitSphere: unitSphere)
    }

    func createUnitSphereRasterShader() -> MCRasterShaderInterface? {
        rasterShader(.rasterShader, sampling: .rasterSamplingVisualization)
    }

    func createQuadTessellatedShader() -> MCRasterShaderInterface? {
        rasterShader(.quadTessellatedShader, sampling: .quadTessellatedSamplingVisualization)
    }

    func createQuadTessellatedDisplacedShader() -> MCRasterShaderInterface? {
        rasterShader(.quadTessellatedDisplaced, sampling: .quadTessellatedDisplacedSamplingVisualization)
    }

    func createQuadTessellatedDisplacedColorShader() -> MCColorShaderInterface? {
        ColorShader(shader: .quadTessellatedDisplacedColor)
    }

    func createRasterSamplingVisualizationShader() -> MCRasterShaderInterface? {
        samplingShader(.rasterSamplingVisualization)
    }

    func createUnitSphereRasterSamplingVisualizationShader() -> MCRasterShaderInterface? {
        samplingShader(.rasterSamplingVisualization)
    }

    func createQuadTessellatedSamplingVisualizationShader() -> MCRasterShaderInterface? {
        samplingShader(.quadTessellatedSamplingVisualization)
    }

    func createQuadTessellatedDisplacedSamplingVisualizationShader() -> MCRasterShaderInterface? {
        samplingShader(.quadTessellatedDisplacedSamplingVisualization)
    }

    func createTextShader() -> MCTextShaderInterface? {
        TextShader()
    }

    func createPolygonGroupShader(_ isStriped: Bool, unitSphere: Bool) -> MCPolygonGroupShaderInterface? {
        PolygonGroupShader(isStriped: isStriped, isUnitSphere: unitSphere)
    }

    func createPolygonExtrusionGroupShader(_ unitSphere: Bool) -> MCPolygonGroupShaderInterface? {
        PolygonGroupShader(isStriped: false, isUnitSphere: unitSphere, isExtruded: true)
    }

    func createPolygonExtrusionPatternGroupShader(_ unitSphere: Bool) -> MCPolygonGroupShaderInterface? {
        PolygonExtrusionPatternGroupShader(isUnitSphere: unitSphere)
    }

    func createPolygonPatternGroupShader(_ fadeInPattern: Bool, unitSphere: Bool) -> MCPolygonPatternGroupShaderInterface? {
        PolygonPatternGroupShader(fadeInPattern: fadeInPattern, isUnitSphere: unitSphere)
    }

    func createColorCircleShader() -> MCColorCircleShaderInterface? {
        ColorCircleShader()
    }

    func createUnitSphereColorCircleShader() -> (any MCColorCircleShaderInterface)? {
        ColorCircleShader(shader: .unitSphereRoundColorShader)
    }

    func createAlphaShader() -> MCAlphaShaderInterface? {
        AlphaShader()
    }

    func createUnitSphereAlphaShader() -> MCAlphaShaderInterface? {
        AlphaShader(shader: .unitSphereAlphaShader)
    }

    func createAlphaInstancedShader() -> MCAlphaInstancedShaderInterface? {
        AlphaInstancedShader()
    }

    func createUnitSphereAlphaInstancedShader() -> (any MCAlphaInstancedShaderInterface)? {
        AlphaInstancedShader(shader: .unitSphereAlphaInstancedShader, unitSphere: true)
    }

    func createLineGroupShader() -> MCLineGroupShaderInterface? {
        LineGroupShader()
    }

    func createUnitSphereLineGroupShader() -> (any MCLineGroupShaderInterface)? {
        LineGroupShader(shader: .unitSphereLineGroupShader)
    }

    func createSimpleLineGroupShader() -> MCLineGroupShaderInterface? {
        LineGroupShader(shader: .simpleLineGroupShader)
    }

    func createUnitSphereSimpleLineGroupShader() -> (any MCLineGroupShaderInterface)? {
        LineGroupShader(shader: .unitSphereSimpleLineGroupShader)
    }

    func createUnitSphereColorShader() -> MCColorShaderInterface? {
        ColorShader()
    }

    func createColorShader() -> MCColorShaderInterface? {
        ColorShader()
    }

    func createPolygonTessellatedShader(_ unitSphere: Bool) -> MCColorShaderInterface? {
        ColorShader(shader: .polygonTessellatedShader)
    }

    func createRasterShader() -> MCRasterShaderInterface? {
        rasterShader(.rasterShader, sampling: .rasterSamplingVisualization)
    }

    func createStretchShader() -> MCStretchShaderInterface? {
        StretchShader()
    }

    func createTextInstancedShader() -> MCTextInstancedShaderInterface? {
        TextInstancedShader()
    }

    func createUnitSphereTextInstancedShader() -> (any MCTextInstancedShaderInterface)? {
        TextInstancedShader(unitSphere: true)
    }

    func createStretchInstancedShader() -> MCStretchInstancedShaderInterface? {
        StretchInstancedShader()
    }

    func createIcosahedronColorShader() -> MCColorShaderInterface? {
        IcosahedronShader()
    }

    func createMeshLitShader() -> MCMeshLitShaderInterface? {
        MeshLitShader()
    }

    func createSphereEffectShader() -> (any MCSphereEffectShaderInterface)? {
        SphereEffectShader()
    }

    func createElevationInterpolationShader() -> (any MCElevationInterpolationShaderInterface)? {
        ElevationInterpolationShader()
    }

    func createTerrainHeightFieldBlitShader() -> (any MCTerrainHeightFieldBlitShaderInterface)? {
        TerrainHeightFieldBlitShader()
    }
}
