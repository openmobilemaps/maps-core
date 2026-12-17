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

struct PolygonExtrusionVertex {
    static func descriptor(tessellated: Bool) -> MTLVertexDescriptor {
        let descriptor = MTLVertexDescriptor()
        for index in 0..<4 {
            descriptor.attributes[index].bufferIndex = 0
            descriptor.attributes[index].format = .float4
            descriptor.attributes[index].offset = index * MemoryLayout<SIMD4<Float>>.stride
        }
        descriptor.layouts[0].stride = 4 * MemoryLayout<SIMD4<Float>>.stride
        if tessellated {
            descriptor.layouts[0].stepRate = 1
            descriptor.layouts[0].stepFunction = .perPatchControlPoint
        }
        return descriptor
    }
}
