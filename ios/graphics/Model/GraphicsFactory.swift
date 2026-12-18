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
import Metal

class GraphicsFactory: MCGraphicsObjectFactoryInterface {
    func supportsHardwareTessellation() -> Bool {
        MetalContext.current.device.supportsHardwareTessellation
    }

    func supportsTextureDecoding() -> Bool {
        true
    }

    /// Decode a read-only texture, optionally retaining its CPU pixels when supported.
    func decodeTexture(_ data: Data, retainCpuPixels: Bool) -> MCTextureHolderInterface? {
        if retainCpuPixels {
            return try? TextureHolder(retainingCpuPixelsFrom: data)
        }
        return try? TextureHolder(data)
    }

    func createMutableTextureHolder(_ rgbaBytes: Data, width: Int32, height: Int32) -> MCMutableTextureHolderInterface? {
        try? TextureHolder(rgbaData: rgbaBytes, width: Int(width), height: Int(height))
    }

    func createQuadMask(_ is3d: Bool) -> (any MCQuad2dInterface)? {
        let shader = ColorShader(shader: .colorShader)
        return Quad2d(shader: shader, metalContext: .current)
    }

    func createPolygonMask(_ is3d: Bool) -> (any MCPolygon2dInterface)? {
        let shader = MaskShader()
        return Polygon2d(shader: shader, metalContext: .current)
    }

    func createPolygonMaskTessellated(_ is3d: Bool) -> (any MCPolygon2dInterface)? {
        let shader = MaskShader(shader: .maskTessellatedShader)
        return Polygon2dTessellated(shader: shader, metalContext: .current)
    }

    func createPolygonGroup(_ shader: MCShaderProgramInterface?) -> MCPolygonGroup2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return PolygonGroup2d(shader: shader, metalContext: .current)
    }

    func createPolygonExtrusionPatternGroup(_ shader: MCShaderProgramInterface?) -> MCPolygonExtrusionPatternGroup2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return PolygonExtrusionPatternGroup2d(shader: shader, metalContext: .current)
    }

    func createPolygonPatternGroup(_ shader: MCShaderProgramInterface?) -> MCPolygonPatternGroup2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return PolygonPatternGroup2d(shader: shader, metalContext: .current)
    }

    func createQuad(_ shader: MCShaderProgramInterface?) -> MCQuad2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Quad2d(shader: shader, metalContext: .current)
    }

    func createTexturedPolygon(_ shader: MCShaderProgramInterface?) -> MCTexturedPolygonInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return TexturedPolygon(shader: shader, metalContext: .current)
    }

    func createQuadTessellated(_ shader: MCShaderProgramInterface?) -> MCQuad2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Quad2dTessellated(shader: shader, metalContext: .current)
    }

    func createQuadTessellatedDisplaced(_ shader: MCShaderProgramInterface?) -> MCQuad2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Quad2dTessellatedDisplaced(shader: shader, metalContext: .current)
    }

    func createQuadInstanced(_ shader: MCShaderProgramInterface?) -> MCQuad2dInstancedInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Quad2dInstanced(shader: shader, metalContext: .current)
    }

    func createQuadStretchedInstanced(_ shader: MCShaderProgramInterface?) -> MCQuad2dStretchedInstancedInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Quad2dStretchedInstanced(shader: shader, metalContext: .current)
    }

    func createLineGroup(_ shader: MCShaderProgramInterface?) -> MCLineGroup2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return LineGroup2d(shader: shader, metalContext: .current)
    }

    func createPolygon(_ shader: MCShaderProgramInterface?) -> MCPolygon2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Polygon2d(shader: shader, metalContext: .current)
    }

    func createPolygonTessellated(_ shader: MCShaderProgramInterface?) -> MCPolygon2dInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Polygon2dTessellated(shader: shader, metalContext: .current)
    }

    func createText(_ shader: MCShaderProgramInterface?) -> MCTextInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Text(shader: shader, metalContext: .current)
    }

    func createTextInstanced(_ shader: MCShaderProgramInterface?) -> MCTextInstancedInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return TextInstanced(shader: shader, metalContext: .current)
    }

    func createIcosahedronObject(_ shader: MCShaderProgramInterface?) -> MCIcosahedronInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return Icosahedron(shader: shader, metalContext: .current)
    }

    func createTriangleMesh(_ shader: MCShaderProgramInterface?) -> MCTriangleMeshInterface? {
        guard let shader else { fatalError("No Shader provided") }
        return TriangleMesh(shader: shader, metalContext: .current)
    }

    func createRenderTargetComposite() -> MCRenderTargetCompositeInterface? {
        RenderTargetComposite(metalContext: .current)
    }
}
