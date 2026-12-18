/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

import MapCoreSharedModule
@preconcurrency import Metal
import OSLog

public enum PipelineDescriptorFactory {
    public static func pipelineDescriptor(
        vertexDescriptor: MTLVertexDescriptor,
        label: String,
        vertexShader: String,
        fragmentShader: String,
        blendMode: MCBlendMode,
        device: MTLDevice,
        library: MTLLibrary,
        constants: MTLFunctionConstantValues? = nil,
        tessellation: MCTessellationMode = MCTessellationMode.NONE,
        tessellationFactorStepFunction: MTLTessellationFactorStepFunction = .constant,
        tessellationControlPointIndexType: MTLTessellationControlPointIndexType = .none,
        tessellationOutputWindingOrder: MTLWinding = .clockwise,
        colorWriteMask: PipelineColorWriteMask = .all
    ) -> MTLRenderPipelineDescriptor {
        let pipelineDescriptor = MTLRenderPipelineDescriptor()
        pipelineDescriptor.colorAttachments[0].pixelFormat = MetalContext.colorPixelFormat
        pipelineDescriptor.vertexDescriptor = vertexDescriptor

        pipelineDescriptor.rasterSampleCount = 1  // samples per pixel

        let renderbufferAttachment = pipelineDescriptor.colorAttachments[0]
        renderbufferAttachment?.pixelFormat = MetalContext.colorPixelFormat
        renderbufferAttachment?.isBlendingEnabled = true
        renderbufferAttachment?.writeMask = colorWriteMask.metalMask

        switch blendMode {
            case .NORMAL:
                renderbufferAttachment?.rgbBlendOperation = .add
                renderbufferAttachment?.alphaBlendOperation = .add
                renderbufferAttachment?.sourceRGBBlendFactor = .one
                renderbufferAttachment?.sourceAlphaBlendFactor = .one
                renderbufferAttachment?.destinationRGBBlendFactor = .oneMinusSourceAlpha
                renderbufferAttachment?.destinationAlphaBlendFactor = .oneMinusSourceAlpha

            case .MULTIPLY:
                renderbufferAttachment?.rgbBlendOperation = .add
                renderbufferAttachment?.alphaBlendOperation = .add
                renderbufferAttachment?.sourceRGBBlendFactor = .destinationColor
                renderbufferAttachment?.sourceAlphaBlendFactor = .destinationAlpha
                renderbufferAttachment?.destinationRGBBlendFactor = .oneMinusSourceAlpha
                renderbufferAttachment?.destinationAlphaBlendFactor = .oneMinusSourceAlpha

            case .SCREEN:
                renderbufferAttachment?.rgbBlendOperation = .add
                renderbufferAttachment?.alphaBlendOperation = .add
                renderbufferAttachment?.sourceRGBBlendFactor = .one
                renderbufferAttachment?.sourceAlphaBlendFactor = .one
                renderbufferAttachment?.destinationRGBBlendFactor = .oneMinusSourceColor
                renderbufferAttachment?.destinationAlphaBlendFactor = .oneMinusSourceColor

            case .DARKEN:
                // .min/.max ignore the blend factors entirely; only the operation matters.
                renderbufferAttachment?.rgbBlendOperation = .min
                renderbufferAttachment?.alphaBlendOperation = .min
                renderbufferAttachment?.sourceRGBBlendFactor = .one
                renderbufferAttachment?.sourceAlphaBlendFactor = .one
                renderbufferAttachment?.destinationRGBBlendFactor = .one
                renderbufferAttachment?.destinationAlphaBlendFactor = .one

            case .LIGHTEN:
                renderbufferAttachment?.rgbBlendOperation = .max
                renderbufferAttachment?.alphaBlendOperation = .max
                renderbufferAttachment?.sourceRGBBlendFactor = .one
                renderbufferAttachment?.sourceAlphaBlendFactor = .one
                renderbufferAttachment?.destinationRGBBlendFactor = .one
                renderbufferAttachment?.destinationAlphaBlendFactor = .one

            @unknown default:
                fatalError("blendMode not implemented")
        }

        pipelineDescriptor.stencilAttachmentPixelFormat = MetalContext.depthPixelFormat
        pipelineDescriptor.depthAttachmentPixelFormat = MetalContext.depthPixelFormat
        pipelineDescriptor.label = label

        if let constants = constants {
            guard let vertexFunction = try? library.makeFunction(name: vertexShader, constantValues: constants),
                let fragmentFunction = try? library.makeFunction(name: fragmentShader, constantValues: constants)
            else {
                fatalError("Cannot locate the shaders for \(label)")
            }

            pipelineDescriptor.vertexFunction = vertexFunction
            pipelineDescriptor.fragmentFunction = fragmentFunction
        } else {
            guard let vertexFunction = library.makeFunction(name: vertexShader),
                let fragmentFunction = library.makeFunction(name: fragmentShader)
            else {
                fatalError("Cannot locate the shaders for \(label)")
            }

            pipelineDescriptor.vertexFunction = vertexFunction
            pipelineDescriptor.fragmentFunction = fragmentFunction
        }

        if tessellation != MCTessellationMode.NONE {
            pipelineDescriptor.maxTessellationFactor = maxSupportedTessellationFactor(for: device)
            pipelineDescriptor.tessellationPartitionMode = .pow2
            pipelineDescriptor.tessellationFactorFormat = .half
            pipelineDescriptor.tessellationFactorStepFunction = tessellationFactorStepFunction
            pipelineDescriptor.tessellationOutputWindingOrder = tessellationOutputWindingOrder
            pipelineDescriptor.tessellationControlPointIndexType = .none
            pipelineDescriptor.isTessellationFactorScaleEnabled = false

            if tessellation == MCTessellationMode.TRIANGLE {
                pipelineDescriptor.tessellationControlPointIndexType = tessellationControlPointIndexType
            }
        }
        return pipelineDescriptor
    }

    private static func maxSupportedTessellationFactor(for device: MTLDevice) -> Int {
        if #available(iOS 13.0, macOS 10.15, tvOS 13.0, *) {
            if device.supportsFamily(.apple5) || device.supportsFamily(.mac2) {
                return 64
            }
        }
        return 16
    }
}

extension PipelineDescriptorFactory {
    public static func pipelineDescriptor(pipeline: Pipeline, device: MTLDevice, library: MTLLibrary) -> MTLRenderPipelineDescriptor {
        pipelineDescriptor(
            vertexDescriptor: pipeline.type.vertexDescriptor,
            label: pipeline.type.label,
            vertexShader: pipeline.type.vertexShader,
            fragmentShader: pipeline.type.fragmentShader,
            blendMode: pipeline.blendMode,
            device: device,
            library: library,
            tessellation: pipeline.type.tessellation,
            tessellationFactorStepFunction: pipeline.terrainTessellation ? .perPatch : pipeline.type.tessellationFactorStepFunction,
            tessellationControlPointIndexType: pipeline.terrainTessellation ? .none : pipeline.type.tessellationControlPointIndexType,
            tessellationOutputWindingOrder: pipeline.type.tessellationOutputWindingOrder,
            colorWriteMask: pipeline.colorWriteMask
        )
    }
}

public enum PipelineColorWriteMask: String, Codable, CaseIterable, Hashable, Sendable {
    case all
    case none

    var metalMask: MTLColorWriteMask {
        switch self {
            case .all:
                return .all
            case .none:
                return []
        }
    }
}

public struct Pipeline: Codable, CaseIterable, Hashable, Sendable {
    let type: PipelineType
    let terrainTessellation: Bool
    let blendMode: MCBlendMode
    let colorWriteMask: PipelineColorWriteMask

    public init(type: PipelineType, blendMode: MCBlendMode, colorWriteMask: PipelineColorWriteMask = .all, terrainTessellation: Bool = false) {
        self.terrainTessellation = terrainTessellation
        self.type = type
        self.blendMode = blendMode
        self.colorWriteMask = colorWriteMask
    }

    // Conform to `Hashable` by implementing the `hash(into:)` method
    public func hash(into hasher: inout Hasher) {
        hasher.combine(terrainTessellation)
        hasher.combine(type)
        hasher.combine(blendMode)
        hasher.combine(colorWriteMask)
    }

    // Conform to `Equatable` (needed for `Hashable`)
    public static func == (lhs: Pipeline, rhs: Pipeline) -> Bool {
        return lhs.terrainTessellation == rhs.terrainTessellation && lhs.type == rhs.type && lhs.blendMode == rhs.blendMode && lhs.colorWriteMask == rhs.colorWriteMask
    }

    public static var allCases: [Pipeline] {
        let colorPipelines = PipelineType.allCases.flatMap { type in
            MCBlendMode.allCases.map { blendMode in
                Pipeline(type: type, blendMode: blendMode)
            }
        }
        let maskPipelines = PipelineType.maskColorWriteDisabledTypes.flatMap { type in
            MCBlendMode.allCases.map { blendMode in
                Pipeline(type: type, blendMode: blendMode, colorWriteMask: .none)
            }
        }
        let standardPipelines = colorPipelines + maskPipelines
        let terrainTypes: Set<PipelineType> = [
            .quadTessellatedDisplaced, .quadTessellatedDisplacedSamplingVisualization,
            .texturedPolygonTessellatedShader, .texturedPolygonTessellatedWireframeShader,
            .texturedPolygonTessellatedSamplingVisualization, .texturedPolygonTessellatedDisplacedShader,
            .texturedPolygonTessellatedDisplacedWireframeShader, .texturedPolygonTessellatedDisplacedSamplingVisualization,
        ]
        let allPipelines =
            standardPipelines
            + standardPipelines.filter { terrainTypes.contains($0.type) }
            .map {
                Pipeline(type: $0.type, blendMode: $0.blendMode, colorWriteMask: $0.colorWriteMask, terrainTessellation: true)
            }
        #if targetEnvironment(simulator)
            return allPipelines.filter {
                $0.type.tessellation == MCTessellationMode.NONE
            }
        #else
            return allPipelines
        #endif
    }
}

public enum PipelineType: String, CaseIterable, Codable, Sendable {
    case alphaShader
    case alphaInstancedShader
    case lineGroupShader
    case compactLineGroupShader
    case unitSphereCompactLineGroupShader
    case simpleLineGroupShader
    case fullSimpleLineGroupShader
    case unitSphereFullSimpleLineGroupShader
    case unitSphereSimpleLineGroupShader
    case unitSphereLineGroupShader
    case polygonGroupShader
    case polygonExtrusionGroupShader
    case polygonExtrusionPatternGroupShader
    case polygonStripedGroupShader
    case polygonGroupTessellatedShader
    case polygonExtrusionGroupTessellatedShader
    case polygonExtrusionPatternGroupTessellatedShader
    case polygonStripedGroupTessellatedShader
    case polygonPatternGroupShader
    case polygonPatternFadeInGroupShader
    case maskShader
    case maskTessellatedShader
    case colorShader
    case meshLitShader
    case polygonTessellatedShader
    case polygonTessellatedWireframeShader
    case texturedPolygonTessellatedShader
    case texturedPolygonTessellatedWireframeShader
    case texturedPolygonTessellatedSamplingVisualization
    case texturedPolygonTessellatedDisplacedShader
    case texturedPolygonTessellatedDisplacedWireframeShader
    case texturedPolygonTessellatedDisplacedSamplingVisualization
    case roundColorShader
    case clearStencilShader
    case textShader
    case textInstancedShader
    case rasterShader
    case rasterSamplingVisualization
    case quadTessellatedShader
    case quadTessellatedSamplingVisualization
    case quadTessellatedWireframeShader
    case quadTessellatedDisplaced
    case quadTessellatedDisplacedSamplingVisualization
    case quadTessellatedDisplacedColor
    case stretchShader
    case stretchInstancedShader
    case unitSphereStretchInstancedShader
    case unitSphereAlphaShader
    case unitSphereRoundColorShader
    case unitSphereAlphaInstancedShader
    case unitSphereTextInstancedShader
    case sphereEffectShader
    case skySphereShader
    case skySphereLocalShader
    case elevationInterpolation

    static let maskColorWriteDisabledTypes: [PipelineType] = [
        .alphaShader,
        .alphaInstancedShader,
        .colorShader,
        .meshLitShader,
        .maskShader,
        .maskTessellatedShader,
        .polygonGroupShader,
        .polygonExtrusionGroupShader,
        .polygonExtrusionPatternGroupShader,
        .polygonStripedGroupShader,
        .polygonGroupTessellatedShader,
        .polygonExtrusionGroupTessellatedShader,
        .polygonExtrusionPatternGroupTessellatedShader,
        .polygonStripedGroupTessellatedShader,
        .polygonTessellatedShader,
        .texturedPolygonTessellatedSamplingVisualization,
        .texturedPolygonTessellatedDisplacedSamplingVisualization,
        .quadTessellatedShader,
        .quadTessellatedDisplaced,
        .quadTessellatedDisplacedSamplingVisualization,
        .quadTessellatedDisplacedColor,
        .rasterShader,
        .rasterSamplingVisualization,
        .roundColorShader,
        .stretchShader,
        .stretchInstancedShader,
        .unitSphereStretchInstancedShader,
        .unitSphereAlphaShader,
        .unitSphereAlphaInstancedShader,
        .unitSphereRoundColorShader,
    ]

    var label: String {
        switch self {
            case .alphaShader: return "Alpha shader with texture"
            case .alphaInstancedShader: return "Alpha instanced shader with texture"
            case .lineGroupShader, .compactLineGroupShader: return "Line Group shader"
            case .unitSphereLineGroupShader, .unitSphereCompactLineGroupShader: return "Unit sphere line Group shader"
            case .simpleLineGroupShader, .fullSimpleLineGroupShader: return "Simple Line Group shader"
            case .unitSphereSimpleLineGroupShader, .unitSphereFullSimpleLineGroupShader: return "Unit sphere simple line Group shader"
            case .polygonGroupShader: return "Polygon Group shader"
            case .polygonExtrusionGroupShader: return "Polygon Extrusion Group shader"
            case .polygonExtrusionPatternGroupShader: return "Polygon Extrusion Pattern Group shader"
            case .polygonStripedGroupShader: return "Polygon Group (striped) shader"
            case .polygonGroupTessellatedShader: return "Polygon Group Tessellated shader"
            case .polygonExtrusionGroupTessellatedShader: return "Polygon Extrusion Group Tessellated shader"
            case .polygonExtrusionPatternGroupTessellatedShader: return "Polygon Extrusion Pattern Group Tessellated shader"
            case .polygonStripedGroupTessellatedShader: return "Polygon Group Tessellated (striped) shader"
            case .polygonPatternGroupShader: return "Polygon Group Pattern shader"
            case .polygonPatternFadeInGroupShader: return "Polygon Group Pattern (fade in) shader"
            case .maskShader: return "Mask shader"
            case .maskTessellatedShader: return "Mask Tessellated shader"
            case .colorShader: return "Color shader"
            case .meshLitShader: return "Mesh lit shader"
            case .polygonTessellatedShader: return "Polygon Tessellated shader"
            case .polygonTessellatedWireframeShader: return "Polygon Tessellated Wireframe shader"
            case .texturedPolygonTessellatedShader: return "Textured Polygon Tessellated shader"
            case .texturedPolygonTessellatedWireframeShader: return "Textured Polygon Tessellated Wireframe shader"
            case .texturedPolygonTessellatedSamplingVisualization: return "Textured Polygon Tessellated Sampling Visualization shader"
            case .texturedPolygonTessellatedDisplacedShader: return "Textured Polygon Tessellated Displaced shader"
            case .texturedPolygonTessellatedDisplacedWireframeShader: return "Textured Polygon Tessellated Displaced Wireframe shader"
            case .texturedPolygonTessellatedDisplacedSamplingVisualization: return "Textured Polygon Tessellated Displaced Sampling Visualization shader"
            case .roundColorShader: return "Round color shader"
            case .clearStencilShader: return "Clear stencil shader"
            case .textShader: return "Text shader"
            case .textInstancedShader: return "Text Instanced shader"
            case .rasterShader: return "Raster shader"
            case .rasterSamplingVisualization: return "Raster Sampling Visualization shader"
            case .quadTessellatedShader: return "Quad Tessellated shader"
            case .quadTessellatedSamplingVisualization: return "Quad Tessellated Sampling Visualization shader"
            case .quadTessellatedWireframeShader: return "Quad Tessellated Wireframe shader"
            case .quadTessellatedDisplaced: return "Quad Tessellated Displaced shader"
            case .quadTessellatedDisplacedSamplingVisualization: return "Quad Tessellated Displaced Sampling Visualization shader"
            case .quadTessellatedDisplacedColor: return "Quad Tessellated Displaced Color shader"
            case .stretchShader: return "Stretch shader"
            case .stretchInstancedShader: return "Stretch Instanced shader"
            case .unitSphereStretchInstancedShader: return "Unit Sphere Stretch Instanced shader"
            case .unitSphereAlphaShader: return "Unit Sphere Alpha shader with texture"
            case .unitSphereRoundColorShader: return "Unit Sphere Round color shader"
            case .unitSphereAlphaInstancedShader: return "Unit Sphere Alpha instanced shader with texture"
            case .unitSphereTextInstancedShader: return "Unit Sphere Text Instanced shader"
            case .sphereEffectShader: return "Sphere Effect Shader"
            case .skySphereShader: return "Sky Effect Shader"
            case .skySphereLocalShader: return "Sky Effect Local Shader"
            case .elevationInterpolation: return "Elevation Interpolation"
        }
    }

    var vertexShaderUsesModelMatrix: Bool {
        switch self {
            case .rasterShader,
                .rasterSamplingVisualization,
                .texturedPolygonTessellatedShader,
                .texturedPolygonTessellatedWireframeShader,
                .texturedPolygonTessellatedSamplingVisualization,
                .texturedPolygonTessellatedDisplacedShader,
                .texturedPolygonTessellatedDisplacedWireframeShader,
                .texturedPolygonTessellatedDisplacedSamplingVisualization,
                .quadTessellatedShader,
                .quadTessellatedSamplingVisualization,
                .quadTessellatedWireframeShader,
                .quadTessellatedDisplaced,
                .quadTessellatedDisplacedSamplingVisualization,
                .quadTessellatedDisplacedColor,
                .roundColorShader,
                .unitSphereRoundColorShader,
                .alphaShader,
                .unitSphereAlphaShader,
                .sphereEffectShader,
                .skySphereShader,
                .skySphereLocalShader,
                .elevationInterpolation,
                .meshLitShader:
                return true
            default:
                return false
        }
    }

    var vertexShader: String {
        switch self {
            case .alphaShader: return "baseVertexShaderModel"
            case .alphaInstancedShader: return "alphaInstancedVertexShader"
            case .lineGroupShader, .compactLineGroupShader: return "lineGroupVertexShader"
            case .unitSphereLineGroupShader, .unitSphereCompactLineGroupShader: return "unitSphereLineGroupVertexShader"
            case .simpleLineGroupShader, .fullSimpleLineGroupShader: return "simpleLineGroupVertexShader"
            case .unitSphereSimpleLineGroupShader, .unitSphereFullSimpleLineGroupShader: return "unitSphereSimpleLineGroupVertexShader"
            case .polygonGroupShader: return "polygonGroupVertexShader"
            case .polygonExtrusionGroupShader: return "polygonExtrusionGroupVertexShader"
            case .polygonExtrusionPatternGroupShader: return "polygonExtrusionPatternGroupVertexShader"
            case .polygonStripedGroupShader: return "polygonStripedGroupVertexShader"
            case .polygonGroupTessellatedShader: return "polygonGroupTessellationVertexShader"
            case .polygonExtrusionGroupTessellatedShader: return "polygonExtrusionGroupTessellationVertexShader"
            case .polygonExtrusionPatternGroupTessellatedShader: return "polygonExtrusionPatternGroupTessellationVertexShader"
            case .polygonStripedGroupTessellatedShader: return "polygonStripedGroupTessellationVertexShader"
            case .polygonPatternGroupShader: return "polygonPatternGroupVertexShader"
            case .polygonPatternFadeInGroupShader: return "polygonPatternGroupVertexShader"
            case .maskShader: return "colorVertexShader"
            case .maskTessellatedShader: return "polygonTessellationVertexShader"
            case .colorShader: return "colorVertexShader"
            case .meshLitShader: return "meshLitVertexShader"
            case .polygonTessellatedShader: return "polygonTessellationVertexShader"
            case .polygonTessellatedWireframeShader: return "polygonTessellationVertexShader"
            case .texturedPolygonTessellatedShader: return "texturedPolygonTessellationVertexShader"
            case .texturedPolygonTessellatedWireframeShader: return "texturedPolygonTessellationVertexShader"
            case .texturedPolygonTessellatedSamplingVisualization:
                return "texturedPolygonTessellationSamplingVisualizationVertexShader"
            case .texturedPolygonTessellatedDisplacedShader: return "texturedPolygonTessellationDisplacementVertexShader"
            case .texturedPolygonTessellatedDisplacedWireframeShader: return "texturedPolygonTessellationDisplacementVertexShader"
            case .texturedPolygonTessellatedDisplacedSamplingVisualization:
                return "texturedPolygonTessellationDisplacementSamplingVisualizationVertexShader"
            case .roundColorShader: return "roundColorVertexShader"
            case .clearStencilShader: return "stencilClearVertexShader"
            case .textShader: return "textVertexShader"
            case .textInstancedShader: return "textInstancedVertexShader"
            case .rasterShader: return "baseVertexShaderModel"
            case .rasterSamplingVisualization: return "rasterSamplingVisualizationVertexShader"
            case .quadTessellatedShader: return "quadTessellationVertexShader"
            case .quadTessellatedSamplingVisualization:
                return "quadTessellationSamplingVisualizationVertexShader"
            case .quadTessellatedWireframeShader: return "quadTessellationVertexShader"
            case .quadTessellatedDisplaced: return "quadTessellationDisplacementVertexShader"
            case .quadTessellatedDisplacedColor: return "quadTessellationDisplacementVertexShader"
            case .quadTessellatedDisplacedSamplingVisualization:
                return "quadTessellationDisplacementSamplingVisualizationVertexShader"
            case .stretchShader: return "stretchVertexShader"
            case .stretchInstancedShader: return "stretchInstancedVertexShader"
            case .unitSphereStretchInstancedShader: return "unitSphereStretchInstancedVertexShader"
            case .unitSphereAlphaShader: return "baseVertexShader"
            case .unitSphereRoundColorShader: return "unitSphereRoundColorVertexShader"
            case .unitSphereAlphaInstancedShader: return "unitSphereAlphaInstancedVertexShader"
            case .unitSphereTextInstancedShader: return "unitSphereTextInstancedVertexShader"
            case .sphereEffectShader: return "baseVertexShader"
            case .skySphereShader: return "baseVertexShader"
            case .skySphereLocalShader: return "baseVertexShader"
            case .elevationInterpolation: return "baseVertexShaderModel"
        }
    }

    var fragmentShader: String {
        switch self {
            case .alphaShader: return "baseFragmentShader"
            case .alphaInstancedShader: return "alphaInstancedFragmentShader"
            case .lineGroupShader, .compactLineGroupShader: return "lineGroupFragmentShader"
            case .unitSphereLineGroupShader, .unitSphereCompactLineGroupShader: return "lineGroupFragmentShader"
            case .simpleLineGroupShader, .fullSimpleLineGroupShader: return "simpleLineGroupFragmentShader"
            case .unitSphereSimpleLineGroupShader, .unitSphereFullSimpleLineGroupShader: return "simpleLineGroupFragmentShader"
            case .polygonGroupShader: return "polygonGroupFragmentShader"
            case .polygonExtrusionGroupShader: return "polygonExtrusionGroupFragmentShader"
            case .polygonExtrusionPatternGroupShader: return "polygonExtrusionPatternGroupFragmentShader"
            case .polygonStripedGroupShader: return "polygonGroupStripedFragmentShader"
            case .polygonGroupTessellatedShader: return "polygonGroupFragmentShader"
            case .polygonExtrusionGroupTessellatedShader: return "polygonExtrusionGroupFragmentShader"
            case .polygonExtrusionPatternGroupTessellatedShader: return "polygonExtrusionPatternGroupFragmentShader"
            case .polygonStripedGroupTessellatedShader: return "polygonGroupStripedFragmentShader"
            case .polygonPatternGroupShader: return "polygonPatternGroupFragmentShader"
            case .polygonPatternFadeInGroupShader: return "polygonPatternGroupFadeInFragmentShader"
            case .maskShader: return "maskFragmentShader"
            case .maskTessellatedShader: return "maskFragmentShader"
            case .colorShader: return "colorFragmentShader"
            case .meshLitShader: return "meshLitFragmentShader"
            case .polygonTessellatedShader: return "colorFragmentShader"
            case .polygonTessellatedWireframeShader: return "wireframeFragmentShader"
            case .texturedPolygonTessellatedShader: return "rasterFragmentShader"
            case .texturedPolygonTessellatedWireframeShader: return "wireframeFragmentShader"
            case .texturedPolygonTessellatedSamplingVisualization: return "rasterSamplingVisualizationFragmentShader"
            case .texturedPolygonTessellatedDisplacedShader: return "rasterFragmentShader"
            case .texturedPolygonTessellatedDisplacedWireframeShader: return "wireframeFragmentShader"
            case .texturedPolygonTessellatedDisplacedSamplingVisualization: return "rasterSamplingVisualizationFragmentShader"
            case .roundColorShader: return "roundColorFragmentShader"
            case .clearStencilShader: return "stencilClearFragmentShader"
            case .textShader: return "textFragmentShader"
            case .textInstancedShader: return "textInstancedFragmentShader"
            case .rasterShader: return "rasterFragmentShader"
            case .rasterSamplingVisualization: return "rasterSamplingVisualizationFragmentShader"
            case .quadTessellatedShader: return "rasterFragmentShader"
            case .quadTessellatedSamplingVisualization: return "rasterSamplingVisualizationFragmentShader"
            case .quadTessellatedWireframeShader: return "wireframeFragmentShader"
            case .quadTessellatedDisplaced: return "rasterFragmentShader"
            case .quadTessellatedDisplacedColor: return "colorDisplacedFragmentShader"
            case .quadTessellatedDisplacedSamplingVisualization: return "rasterSamplingVisualizationFragmentShader"
            case .stretchShader: return "stretchFragmentShader"
            case .stretchInstancedShader: return "stretchInstancedFragmentShader"
            case .unitSphereStretchInstancedShader: return "stretchInstancedFragmentShader"
            case .unitSphereAlphaShader: return "baseFragmentShader"
            case .unitSphereRoundColorShader: return "roundColorFragmentShader"
            case .unitSphereAlphaInstancedShader: return "unitSphereAlphaInstancedFragmentShader"
            case .unitSphereTextInstancedShader: return "unitSphereTextInstancedFragmentShader"
            case .sphereEffectShader: return "sphereEffectFragmentShader"
            case .skySphereShader: return "skySphereFragmentShader"
            case .skySphereLocalShader: return "skySphereLocalFragmentShader"
            case .elevationInterpolation: return "elevationInterpolationFragmentShader"
        }
    }

    var vertexDescriptor: MTLVertexDescriptor {
        switch self {
            case .polygonExtrusionGroupShader:
                return PolygonExtrusionVertex.descriptor(tessellated: false)
            case .polygonExtrusionPatternGroupShader:
                return PolygonExtrusionPatternVertex.descriptor(tessellated: false)
            case .polygonExtrusionGroupTessellatedShader:
                return PolygonExtrusionVertex.descriptor(tessellated: true)
            case .polygonExtrusionPatternGroupTessellatedShader:
                return PolygonExtrusionPatternVertex.descriptor(tessellated: true)
            case .textShader:
                let descriptor = Vertex.descriptor.copy() as! MTLVertexDescriptor
                // TextInterface uses x, y, u, v and two reserved floats on both backends.
                descriptor.layouts[0].stride = 6 * MemoryLayout<Float>.stride
                return descriptor
            case .lineGroupShader, .fullSimpleLineGroupShader:
                return LineVertex.descriptor
            case .simpleLineGroupShader, .compactLineGroupShader:
                return LineVertex.descriptorSimple
            case .unitSphereLineGroupShader, .unitSphereFullSimpleLineGroupShader:
                return LineVertex.descriptorUnitSphere
            case .unitSphereSimpleLineGroupShader, .unitSphereCompactLineGroupShader:
                return LineVertex.descriptorSimpleUnitSphere
            case .polygonPatternGroupShader,
                .polygonPatternFadeInGroupShader:
                return PolygonPatternVertex.descriptor
            case .polygonGroupShader,
                .polygonStripedGroupShader,
                .colorShader, .maskShader:
                return Vertex3D.descriptor
            case .polygonGroupTessellatedShader,
                .polygonStripedGroupTessellatedShader:
                return Vertex3D.tessellatedDescriptor
            case .meshLitShader:
                return Vertex3DLit.descriptor
            case .rasterShader,
                .rasterSamplingVisualization,
                .clearStencilShader,
                .alphaShader,
                .unitSphereAlphaShader,
                .unitSphereRoundColorShader,
                .sphereEffectShader,
                .skySphereShader,
                .skySphereLocalShader,
                .roundColorShader,
                .elevationInterpolation:
                return Vertex3DTexture.descriptor
            case .maskTessellatedShader,
                .polygonTessellatedShader,
                .polygonTessellatedWireframeShader:
                return Vertex3DTessellated.descriptor
            case .quadTessellatedShader,
                .quadTessellatedSamplingVisualization,
                .texturedPolygonTessellatedShader,
                .texturedPolygonTessellatedWireframeShader,
                .texturedPolygonTessellatedSamplingVisualization,
                .texturedPolygonTessellatedDisplacedShader,
                .texturedPolygonTessellatedDisplacedWireframeShader,
                .texturedPolygonTessellatedDisplacedSamplingVisualization,
                .quadTessellatedWireframeShader,
                .quadTessellatedDisplaced,
                .quadTessellatedDisplacedSamplingVisualization,
                .quadTessellatedDisplacedColor:
                return Vertex3DTextureTessellated.descriptor
            default:
                return Vertex.descriptor
        }
    }

    var isSamplingVisualization: Bool {
        switch self {
            case .rasterSamplingVisualization,
                .quadTessellatedSamplingVisualization,
                .quadTessellatedDisplacedSamplingVisualization,
                .texturedPolygonTessellatedSamplingVisualization,
                .texturedPolygonTessellatedDisplacedSamplingVisualization:
                return true
            default:
                return false
        }
    }

    var tessellation: MCTessellationMode {
        switch self {
            case .quadTessellatedShader,
                .quadTessellatedSamplingVisualization,
                .quadTessellatedWireframeShader,
                .quadTessellatedDisplaced,
                .quadTessellatedDisplacedSamplingVisualization,
                .quadTessellatedDisplacedColor:
                return MCTessellationMode.QUAD
            case .maskTessellatedShader,
                .polygonTessellatedShader,
                .polygonGroupTessellatedShader,
                .polygonExtrusionGroupTessellatedShader,
                .polygonExtrusionPatternGroupTessellatedShader,
                .polygonStripedGroupTessellatedShader,
                .texturedPolygonTessellatedShader,
                .texturedPolygonTessellatedWireframeShader,
                .texturedPolygonTessellatedSamplingVisualization,
                .texturedPolygonTessellatedDisplacedShader,
                .texturedPolygonTessellatedDisplacedWireframeShader,
                .texturedPolygonTessellatedDisplacedSamplingVisualization,
                .polygonTessellatedWireframeShader:
                return MCTessellationMode.TRIANGLE
            default:
                return MCTessellationMode.NONE
        }
    }

    var tessellationControlPointIndexType: MTLTessellationControlPointIndexType {
        switch self {
            case .maskTessellatedShader,
                .polygonTessellatedShader,
                .polygonGroupTessellatedShader,
                .polygonExtrusionGroupTessellatedShader,
                .polygonExtrusionPatternGroupTessellatedShader,
                .polygonStripedGroupTessellatedShader,
                .texturedPolygonTessellatedShader,
                .texturedPolygonTessellatedWireframeShader,
                .texturedPolygonTessellatedSamplingVisualization,
                .texturedPolygonTessellatedDisplacedShader,
                .texturedPolygonTessellatedDisplacedWireframeShader,
                .texturedPolygonTessellatedDisplacedSamplingVisualization,
                .polygonTessellatedWireframeShader:
                return .uint16
            default:
                return .none
        }
    }

    var tessellationFactorStepFunction: MTLTessellationFactorStepFunction {
        switch self {
            case .polygonGroupTessellatedShader,
                .polygonExtrusionGroupTessellatedShader,
                .polygonExtrusionPatternGroupTessellatedShader,
                .polygonStripedGroupTessellatedShader:
                return .perPatch
            default:
                return .constant
        }
    }

    var tessellationOutputWindingOrder: MTLWinding {
        switch self {
            case .maskTessellatedShader,
                .polygonTessellatedShader,
                .polygonGroupTessellatedShader,
                .polygonExtrusionGroupTessellatedShader,
                .polygonExtrusionPatternGroupTessellatedShader,
                .polygonStripedGroupTessellatedShader,
                .texturedPolygonTessellatedShader,
                .texturedPolygonTessellatedWireframeShader,
                .texturedPolygonTessellatedSamplingVisualization,
                .texturedPolygonTessellatedDisplacedShader,
                .texturedPolygonTessellatedDisplacedWireframeShader,
                .texturedPolygonTessellatedDisplacedSamplingVisualization,
                .polygonTessellatedWireframeShader:
                return .counterClockwise
            default:
                return .clockwise
        }
    }
}

public typealias PipelineLibrary = StaticMetalLibrary<Pipeline, MTLRenderPipelineState>

extension PipelineLibrary {
    init(device: MTLDevice, library: MTLLibrary) throws {
        try self
            .init(
                Pipeline.allCases.filter {
                    $0.type.tessellation == MCTessellationMode.NONE || device.supportsHardwareTessellation
                }
            ) { pipeline -> MTLRenderPipelineState in
                do {
                    let pipelineDescriptor = PipelineDescriptorFactory.pipelineDescriptor(pipeline: pipeline, device: device, library: library)
                    return try device.makeRenderPipelineState(descriptor: pipelineDescriptor)
                } catch {
                    // Log the JSON (key) and the error
                    os_log(
                        "Error creating pipeline for: %{public}@, %{public}@, %{public}@ error: %{public}@", type: .error,
                        String(describing: pipeline.type.rawValue), String(describing: pipeline.blendMode.rawValue),
                        String(describing: pipeline.colorWriteMask.rawValue), String(describing: error))
                    throw error
                }
            }
    }
}

extension MCBlendMode: @retroactive Codable, @retroactive CaseIterable {
    public static var allCases: [MCBlendMode] {
        [.NORMAL, .MULTIPLY, .SCREEN, .DARKEN, .LIGHTEN]
    }
}
