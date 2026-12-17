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

class TextShader: BaseShader, @unchecked Sendable {
    private var opacity: Float = 1.0
    // Packed Metal half4 components, using Half for Intel compatibility.
    private var color = SIMD4<UInt16>(repeating: 0)
    private var haloColor = SIMD4<UInt16>(repeating: 0)
    private var haloWidth: Float = 0.0

    init() {
        super.init(shader: .textShader)
    }

    override func setupProgram(_: MCRenderingContextInterface?) {
        if pipeline == nil {
            pipeline = MetalContext.current.pipelineLibrary.value(Pipeline(type: shader, blendMode: blendMode))
        }
    }

    override func preRender(encoder: MTLRenderCommandEncoder, context: RenderingContext) {
        guard let pipeline = activePipeline else { return }

        context.setRenderPipelineStateIfNeeded(pipeline)

        encoder.setFragmentBytes(&color, length: MemoryLayout<SIMD4<UInt16>>.stride, index: 1)

        encoder.setFragmentBytes(&haloColor, length: MemoryLayout<SIMD4<UInt16>>.stride, index: 2)

        encoder.setFragmentBytes(&opacity, length: MemoryLayout<Float>.stride, index: 3)
        encoder.setFragmentBytes(&haloWidth, length: MemoryLayout<Float>.stride, index: 4)
    }
}

extension TextShader: MCTextShaderInterface {
    func setHaloColor(_ color: MCColor, width: Float, blur: Float) {
        self.haloColor = SIMD4(Half(color.r).bits, Half(color.g).bits, Half(color.b).bits, Half(color.a).bits)
        self.haloWidth = Float(width)
    }

    func setOpacity(_ opacity: Float) {
        self.opacity = opacity
    }

    func setColor(_ color: MCColor) {
        self.color = SIMD4(Half(color.r).bits, Half(color.g).bits, Half(color.b).bits, Half(color.a).bits)
    }

    func asShaderProgram() -> MCShaderProgramInterface? {
        self
    }
}
