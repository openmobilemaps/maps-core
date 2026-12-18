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

class StretchInstancedShader: BaseShader, @unchecked Sendable {
    private let unitSphere: Bool

    init(unitSphere: Bool = false) {
        self.unitSphere = unitSphere
        super.init(shader: unitSphere ? .unitSphereStretchInstancedShader : .stretchInstancedShader)
    }

    override func setupProgram(_: MCRenderingContextInterface?) {
        if pipeline == nil {
            pipeline = MetalContext.current.pipelineLibrary.value(Pipeline(type: shader, blendMode: blendMode))
        }
    }

    override func preRender(encoder: MTLRenderCommandEncoder, context: RenderingContext) {
        guard let pipeline = activePipeline else { return }

        context.setRenderPipelineStateIfNeeded(pipeline)
        if unitSphere {
            var aspectRatio = context.aspectRatio
            encoder.setVertexBytes(&aspectRatio, length: MemoryLayout<Float>.stride, index: 11)
        }
    }
}

extension StretchInstancedShader: MCStretchInstancedShaderInterface {
    func asShaderProgram() -> MCShaderProgramInterface? {
        self
    }
}
