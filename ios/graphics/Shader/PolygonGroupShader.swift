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

class PolygonGroupShader: BaseShader, @unchecked Sendable {
    var polygonStyleBuffer: MTLBuffer?

    let isExtruded: Bool

    let isStriped: Bool
    let isUnitSphere: Bool
    let isTessellated: Bool

    convenience init(isStriped: Bool, isUnitSphere: Bool = false, isExtruded: Bool = false) {
        let isTessellated = isUnitSphere && MetalContext.current.device.supportsHardwareTessellation

        let shader: PipelineType
        if isExtruded {
            shader = isTessellated ? .polygonExtrusionGroupTessellatedShader : .polygonExtrusionGroupShader
        } else if isTessellated {
            shader = isStriped ? .polygonStripedGroupTessellatedShader : .polygonGroupTessellatedShader
        } else {
            shader = isStriped ? .polygonStripedGroupShader : .polygonGroupShader
        }
        self.init(isStriped: isStriped, isUnitSphere: isUnitSphere, isExtruded: isExtruded, pipeline: shader)
    }

    init(isStriped: Bool, isUnitSphere: Bool, isExtruded: Bool, pipeline: PipelineType) {
        self.isExtruded = isExtruded
        self.isStriped = isStriped
        self.isUnitSphere = isUnitSphere
        self.isTessellated = isUnitSphere && MetalContext.current.device.supportsHardwareTessellation
        super.init(shader: pipeline)
    }

    override func setupProgram(_: MCRenderingContextInterface?) {
        if pipeline == nil {
            pipeline = MetalContext.current.pipelineLibrary.value(Pipeline(type: shader, blendMode: blendMode))
        }
    }

    override func preRender(encoder: MTLRenderCommandEncoder, context: RenderingContext) {
        guard let encoder = context.encoder,
            let pipeline = activePipeline
        else { return }

        context.setRenderPipelineStateIfNeeded(pipeline)
        encoder.setFragmentBuffer(polygonStyleBuffer, offset: 0, index: 1)
        if isExtruded {
            encoder.setVertexBuffer(polygonStyleBuffer, offset: 0, index: 1)
            var sphere = isUnitSphere
            encoder.setVertexBytes(&sphere, length: MemoryLayout<Bool>.stride, index: 7)
        }
    }
}

extension PolygonGroupShader: MCPolygonGroupShaderInterface {
    func setStyles(_ styles: MCSharedBytes) {
        polygonStyleBuffer.copyOrCreate(from: styles, device: MetalContext.current.device)
    }

    func asShaderProgram() -> MCShaderProgramInterface? {
        self
    }
}
