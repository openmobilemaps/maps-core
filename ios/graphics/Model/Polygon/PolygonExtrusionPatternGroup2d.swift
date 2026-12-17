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

final class PolygonExtrusionPatternGroup2d: PolygonGroup2d, MCPolygonExtrusionPatternGroup2dInterface, @unchecked Sendable {
    private var texture: MTLTexture?
    private let patternSampler = MetalContext.current.samplerLibrary.value(Sampler.magLinear.rawValue)!
    override var vertexStride: Int { 5 }

    func asPolygonGroup2dInterface() -> MCPolygonGroup2dInterface? { self }

    func loadTexture(_ context: MCRenderingContextInterface?, textureHolder: MCTextureHolderInterface?) {
        lock.withCritical { texture = (textureHolder as? TextureHolder)?.texture }
    }

    func removeTexture() {
        lock.withCritical { texture = nil }
    }

    override func render(
        encoder: MTLRenderCommandEncoder, context: RenderingContext,
        renderPass pass: MCRenderPassConfig, vpMatrix: Int64, mMatrix: Int64, origin: MCVec3D,
        isMasked: Bool, screenPixelAsRealMeterFactor: Double, isScreenSpaceCoords: Bool
    ) {
        lock.withCritical {
            encoder.setFragmentTexture(texture, index: 1)
            encoder.setFragmentSamplerState(patternSampler, index: 1)
        }
        super
            .render(
                encoder: encoder, context: context, renderPass: pass,
                vpMatrix: vpMatrix, mMatrix: mMatrix, origin: origin, isMasked: isMasked,
                screenPixelAsRealMeterFactor: screenPixelAsRealMeterFactor, isScreenSpaceCoords: isScreenSpaceCoords)
    }
}
