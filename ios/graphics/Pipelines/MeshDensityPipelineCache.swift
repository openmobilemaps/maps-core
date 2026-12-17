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
@preconcurrency import Metal
import OSLog

/// Sampling visualization pipelines with the barycentric mesh density fragment shader. Built on first
/// use only, since devices without barycentric coordinate support cannot create them.
enum MeshDensityPipelineCache {
    private static let lock = NSLock()
    nonisolated(unsafe) private static var pipelines: [Pipeline: MTLRenderPipelineState] = [:]
    nonisolated(unsafe) private static var failed: Set<Pipeline> = []

    static func pipeline(for samplingPipeline: Pipeline) -> MTLRenderPipelineState? {
        lock.lock()
        defer { lock.unlock() }
        if let pipeline = pipelines[samplingPipeline] { return pipeline }
        guard !failed.contains(samplingPipeline), SamplingVisualizationSettings.supportsMeshDensity else { return nil }

        let context = MetalContext.current
        let type = samplingPipeline.type
        let descriptor = PipelineDescriptorFactory.pipelineDescriptor(
            vertexDescriptor: type.vertexDescriptor,
            label: type.label + " (mesh density)",
            vertexShader: type.vertexShader,
            fragmentShader: "rasterMeshDensityFragmentShader",
            blendMode: samplingPipeline.blendMode,
            device: context.device,
            library: context.library,
            tessellation: type.tessellation,
            tessellationFactorStepFunction: samplingPipeline.terrainTessellation ? .perPatch : type.tessellationFactorStepFunction,
            tessellationControlPointIndexType: samplingPipeline.terrainTessellation ? .none : type.tessellationControlPointIndexType,
            tessellationOutputWindingOrder: type.tessellationOutputWindingOrder,
            colorWriteMask: samplingPipeline.colorWriteMask)
        do {
            let pipeline = try context.device.makeRenderPipelineState(descriptor: descriptor)
            pipelines[samplingPipeline] = pipeline
            return pipeline
        } catch {
            os_log("Cannot create mesh density pipeline for %{public}@: %{public}@", type: .error, type.rawValue, String(describing: error))
            failed.insert(samplingPipeline)
            return nil
        }
    }
}
