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

class LineGroupShader: BaseShader, @unchecked Sendable {
    private static let disabledTrim = [Float](repeating: 0, count: 8)

    private(set) var rendersVerticalLines = false

    var lineStyleBuffer: MTLBuffer?
    var gradientTexture: MTLTexture?
    var gradientEnabled: Int32 = 0
    private var trim: [Float]?

    var dashingScaleFactor: Float = 1.0

    override init(shader: PipelineType = .lineGroupShader) {
        super.init(shader: shader)
    }

    func pipelineType(for layout: IndexedGeometry.VertexLayout) -> PipelineType {
        switch shader {
            case .lineGroupShader where layout == .compactLine: return .compactLineGroupShader
            case .unitSphereLineGroupShader where layout == .compactLine: return .unitSphereCompactLineGroupShader
            case .simpleLineGroupShader where layout == .standard: return .fullSimpleLineGroupShader
            case .unitSphereSimpleLineGroupShader where layout == .standard: return .unitSphereFullSimpleLineGroupShader
            default: return shader
        }
    }

    func preRender(_ context: RenderingContext, isScreenSpaceCoords: Bool, vertexLayout: IndexedGeometry.VertexLayout) {
        guard let encoder = context.encoder else { return }
        context.bindGlobalRenderVpMatrix(isScreenSpaceCoords: isScreenSpaceCoords)
        preparePipeline(type: pipelineType(for: vertexLayout))
        preRender(encoder: encoder, context: context)
    }

    override func preRender(encoder: MTLRenderCommandEncoder, context: RenderingContext) {
        guard let pipeline = activePipeline else { return }

        context.setRenderPipelineStateIfNeeded(pipeline)

        bindStyles(encoder: encoder)
    }

    private func bindStyles(encoder: MTLRenderCommandEncoder) {
        encoder.setVertexBuffer(lineStyleBuffer, offset: 0, index: 3)

        encoder.setFragmentBuffer(lineStyleBuffer, offset: 0, index: 1)

        encoder.setFragmentBytes(&dashingScaleFactor, length: MemoryLayout<Float>.stride, index: 4)
        // -1 skips all progress operations for ordinary lines; 0 enables trim only.
        var gradientState: Int32 = trim == nil ? -1 : gradientEnabled
        let trimValues = trim ?? Self.disabledTrim
        encoder.setFragmentBytes(&gradientState, length: MemoryLayout<Int32>.stride, index: 6)
        encoder.setFragmentBytes(trimValues, length: 8 * MemoryLayout<Float>.stride, index: 7)
        encoder.setFragmentTexture(gradientTexture, index: 0)

    }
}

extension LineGroupShader: MCLineGroupShaderInterface {
    func setLineTrim(_ properties: MCSharedBytes) {
        precondition(properties.elementCount == 8 && properties.bytesPerElement == 4)
        let values = UnsafePointer<Float>(bitPattern: Int(properties.address))!
        trim = Array(UnsafeBufferPointer(start: values, count: 8))
    }

    func setGradient(_ colors: MCSharedBytes) {
        precondition(colors.elementCount == 0 || (colors.elementCount == 256 && colors.bytesPerElement == 16))
        gradientEnabled = colors.elementCount == 0 ? 0 : 1
        if gradientEnabled == 0 { gradientTexture = nil }
        if gradientEnabled != 0 {
            // Never overwrite a texture that an in-flight command buffer may sample.
            let descriptor = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: 256, height: 1, mipmapped: false)
            descriptor.usage = .shaderRead
            guard let texture = MetalContext.current.device.makeTexture(descriptor: descriptor) else {
                gradientEnabled = 0
                gradientTexture = nil
                return
            }
            let samples = UnsafePointer<Float>(bitPattern: Int(colors.address))!
            let pixels = (0..<1024).map { UInt8((max(0, min(1, samples[$0])) * 255).rounded()) }
            pixels.withUnsafeBytes { bytes in
                texture.replace(
                    region: MTLRegionMake2D(0, 0, 256, 1), mipmapLevel: 0,
                    withBytes: bytes.baseAddress!, bytesPerRow: 1024)
            }
            gradientTexture = texture
        }
    }

    func setStyles(_ styles: MCSharedBytes) {
        // ShaderLineStyle's packed Metal ABI: vertical is half at byte 54,
        // with a total stride of 60. Simple styles have a separate, smaller ABI.
        rendersVerticalLines = false
        if styles.bytesPerElement == 60, let bytes = UnsafeRawPointer(bitPattern: Int(styles.address)) {
            rendersVerticalLines = (0..<Int(styles.elementCount))
                .contains { index in
                    let bits = bytes.loadUnaligned(fromByteOffset: index * 60 + 54, as: UInt16.self)
                    return bits == 0x3c00  // The boolean flag is encoded as half(1).
                }
        }
        lineStyleBuffer.copyOrCreate(from: styles, device: MetalContext.current.device)
    }

    func setDashingScaleFactor(_ factor: Float) {
        dashingScaleFactor = factor
    }

    func asShaderProgram() -> MCShaderProgramInterface? {
        self
    }
}
