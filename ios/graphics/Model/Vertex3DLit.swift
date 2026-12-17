/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

@preconcurrency import MetalKit

/// Position, face normal and material color. Each value is a float4 for `Vertex3D` alignment.
/// `position.w` holds uv.x and `normal.w` holds uv.y when a texture is bound.
struct Vertex3DLit: Equatable {
    var position: SIMD4<Float>
    var normal: SIMD4<Float>
    var materialColor: SIMD4<Float>

    nonisolated(unsafe) static let descriptor: MTLVertexDescriptor = {
        let vertexDescriptor = MTLVertexDescriptor()

        vertexDescriptor.attributes[0].bufferIndex = 0
        vertexDescriptor.attributes[0].format = .float4
        vertexDescriptor.attributes[0].offset = 0

        vertexDescriptor.attributes[1].bufferIndex = 0
        vertexDescriptor.attributes[1].format = .float4
        vertexDescriptor.attributes[1].offset = MemoryLayout<SIMD4<Float>>.stride

        vertexDescriptor.attributes[2].bufferIndex = 0
        vertexDescriptor.attributes[2].format = .float4
        vertexDescriptor.attributes[2].offset = MemoryLayout<SIMD4<Float>>.stride * 2

        vertexDescriptor.layouts[0].stride = MemoryLayout<Vertex3DLit>.stride
        return vertexDescriptor
    }()
}
