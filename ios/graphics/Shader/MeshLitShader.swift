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

class MeshLitShader: BaseShader, @unchecked Sendable {
    private var color = SIMD4<Float>(1.0, 1.0, 1.0, 1.0)
    private var sunDirection = SIMD4<Float>(0.7, 0.4, 0.35, 0.0)
    private var cameraPosition = SIMD4<Float>(0, 0, 0, 0)
    private var shadingParameters = SIMD4<Float>.zero

    init() {
        super.init(shader: .meshLitShader)
        setShadingParameters(MCMeshShadingParameters.default())
    }

    override func setupProgram(_: MCRenderingContextInterface?) {
        if pipeline == nil {
            pipeline = MetalContext.current.pipelineLibrary.value(Pipeline(type: shader, blendMode: blendMode))
        }
    }

    override func preRender(encoder: MTLRenderCommandEncoder, context: RenderingContext) {
        guard let pipeline = activePipeline else { return }
        context.setRenderPipelineStateIfNeeded(pipeline)
        encoder.setFragmentBytes(&color, length: MemoryLayout<SIMD4<Float>>.stride, index: 1)
        encoder.setFragmentBytes(&sunDirection, length: MemoryLayout<SIMD4<Float>>.stride, index: 2)
        encoder.setFragmentBytes(&cameraPosition, length: MemoryLayout<SIMD4<Float>>.stride, index: 3)
        encoder.setFragmentBytes(&shadingParameters, length: MemoryLayout<SIMD4<Float>>.stride, index: 4)
    }
}

extension MeshLitShader: MCMeshLitShaderInterface {
    func setShadingParameters(_ parameters: MCMeshShadingParameters) {
        shadingParameters = SIMD4(
            Float(parameters.ambientStrength), Float(parameters.specularStrength), Float(parameters.shininess), 0)
    }

    func setColor(_ red: Float, green: Float, blue: Float, alpha: Float) {
        color = [red, green, blue, alpha]
    }

    func setSunPosition(_ direction: MCVec3D) {
        sunDirection = SIMD4(Float(direction.x), Float(direction.y), Float(direction.z), 0)
    }

    func setCameraPosition(_ position: MCVec3D) {
        cameraPosition = SIMD4(Float(position.x), Float(position.y), Float(position.z), 0)
    }

    func asShaderProgram() -> MCShaderProgramInterface? { self }
}
