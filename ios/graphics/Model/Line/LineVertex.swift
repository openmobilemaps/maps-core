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
@preconcurrency import MetalKit

public struct LineVertex: Equatable {
    nonisolated(unsafe) public static let descriptor = makeDescriptor(is3d: false, compact: false)
    nonisolated(unsafe) public static let descriptorUnitSphere = makeDescriptor(is3d: true, compact: false)
    nonisolated(unsafe) public static let descriptorSimple = makeDescriptor(is3d: false, compact: true)
    nonisolated(unsafe) public static let descriptorSimpleUnitSphere = makeDescriptor(is3d: true, compact: true)

    private static func makeDescriptor(is3d: Bool, compact: Bool) -> MTLVertexDescriptor {
        let descriptor = MTLVertexDescriptor()
        let dimensions = is3d ? 3 : 2
        var offset = 0

        // Position
        descriptor.attributes[0].bufferIndex = 0
        descriptor.attributes[0].format = is3d ? .float3 : .float2
        descriptor.attributes[0].offset = offset
        offset += dimensions * MemoryLayout<Float>.stride

        // Packed stroke/offset extrusion (signed 16-bit pairs)
        descriptor.attributes[1].bufferIndex = 0
        descriptor.attributes[1].format = is3d ? .uint3 : .uint2
        descriptor.attributes[1].offset = offset
        offset += dimensions * MemoryLayout<UInt32>.stride

        // Length Prefix
        // Compact vertices alias unused distance inputs to the finite style field.
        descriptor.attributes[2].bufferIndex = 0
        descriptor.attributes[2].format = .float
        descriptor.attributes[2].offset = offset
        if !compact { offset += MemoryLayout<Float>.stride }

        // Length Correction
        descriptor.attributes[3].bufferIndex = 0
        descriptor.attributes[3].format = .float
        descriptor.attributes[3].offset = offset
        if !compact { offset += MemoryLayout<Float>.stride }

        // Line Style Info (packed: styleIndex * 100 + side)
        descriptor.attributes[4].bufferIndex = 0
        descriptor.attributes[4].format = .float
        descriptor.attributes[4].offset = offset
        offset += MemoryLayout<Float>.stride

        descriptor.layouts[0].stride = offset
        return descriptor
    }
}
