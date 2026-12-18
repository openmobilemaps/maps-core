/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

@preconcurrency import Metal

struct PolygonExtrusionPatternVertex {
    static func descriptor(tessellated: Bool) -> MTLVertexDescriptor {
        let descriptor = PolygonExtrusionVertex.descriptor(tessellated: tessellated)
        descriptor.attributes[4].bufferIndex = 0
        descriptor.attributes[4].format = .float4
        descriptor.attributes[4].offset = 4 * MemoryLayout<SIMD4<Float>>.stride
        descriptor.layouts[0].stride = 5 * MemoryLayout<SIMD4<Float>>.stride
        return descriptor
    }
}
