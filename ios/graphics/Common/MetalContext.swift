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
@preconcurrency import MetalKit

public final class MetalContext: Sendable {
    public static let current: MetalContext = {
        guard let device = MTLCreateSystemDefaultDevice() else {
            // Metal is available in iOS 13 and tvOS 13 simulators when running on macOS 10.15.
            fatalError("No GPU device found. Are you testing with iOS 12 Simulator?")
        }
        guard let commandQueue = device.makeCommandQueue() else {
            // Metal is available in iOS 13 and tvOS 13 simulators when running on macOS 10.15.
            fatalError("No command queue found. Are you testing with iOS 12 Simulator?")
        }
        let library: MTLLibrary
        do {
            library = try device.makeDefaultLibrary(bundle: Bundle.module)
        } catch {
            do {
                library = try MetalContext.makeRuntimeCompiledLibrary(device: device, bundle: Bundle.module)
            } catch {
                fatalError("No Default Metal Library found: \(error)")
            }
        }
        return MetalContext(device: device, commandQueue: commandQueue, library: library)
    }()

    /// Shared declarations precede the shaders that consume them. Only
    /// DataStructures preserves its standard-library header in the merged source.
    private static let prioritySourceFileNames = ["DataStructures.metal", "Common.metal", "PolygonExtrusionShaderCommon.metal"]

    private static func makeRuntimeCompiledLibrary(device: MTLDevice, bundle: Bundle) throws -> MTLLibrary {
        guard let resourceURL = bundle.resourceURL else {
            throw MetalContextError.missingResourceBundle
        }

        let discoveredFileURLs = try FileManager.default
            .contentsOfDirectory(at: resourceURL, includingPropertiesForKeys: nil)
            .filter { $0.pathExtension == "metal" }
            .sorted { $0.lastPathComponent < $1.lastPathComponent }
        guard !discoveredFileURLs.isEmpty else {
            throw MetalContextError.noShaderSourcesFound
        }

        guard discoveredFileURLs.contains(where: { $0.lastPathComponent == "DataStructures.metal" }) else {
            throw MetalContextError.missingDataStructuresShader
        }
        var remainingFileURLs = discoveredFileURLs
        let orderedFileURLs =
            prioritySourceFileNames.compactMap { name in
                remainingFileURLs.firstIndex(where: { $0.lastPathComponent == name }).map { remainingFileURLs.remove(at: $0) }
            } + remainingFileURLs

        var sourceParts: [String] = []
        for fileURL in orderedFileURLs {
            let fileName = fileURL.deletingPathExtension().lastPathComponent
            var source = try String(contentsOf: fileURL, encoding: .utf8)
            if fileURL.lastPathComponent != "DataStructures.metal" {
                source =
                    source
                    .components(separatedBy: .newlines)
                    .filter { line in
                        let trimmed = line.trimmingCharacters(in: .whitespaces)
                        return trimmed != "#include <metal_stdlib>"
                            && trimmed != "#include \"DataStructures.metal\""
                            && trimmed != "#include \"Common.metal\""
                            && trimmed != "#include \"PolygonExtrusionShaderCommon.metal\""
                            && trimmed != "using namespace metal;"
                    }
                    .joined(separator: "\n")
            }
            sourceParts.append("#line 1 \"\(fileName).metal\"\n" + source)
        }

        return try device.makeLibrary(source: sourceParts.joined(separator: "\n\n"), options: nil)
    }

    private enum MetalContextError: Error {
        case missingResourceBundle
        case noShaderSourcesFound
        case missingDataStructuresShader
    }

    public let device: MTLDevice
    let commandQueue: MTLCommandQueue
    public let library: MTLLibrary

    public static let colorPixelFormat: MTLPixelFormat = .bgra8Unorm
    public static let depthPixelFormat: MTLPixelFormat = .depth32Float_stencil8
    let textureLoader: MTKTextureLoader

    public let pipelineLibrary: PipelineLibrary
    public let samplerLibrary: SamplerLibrary
    let quadIndexBuffers: Quad2dIndexBuffers

    init(device: MTLDevice, commandQueue: MTLCommandQueue, library: MTLLibrary) {
        self.device = device
        self.commandQueue = commandQueue
        self.library = library
        self.quadIndexBuffers = Quad2dIndexBuffers(device: device)
        self.pipelineLibrary = try! PipelineLibrary(device: device, library: library)
        self.samplerLibrary = try! SamplerLibrary(device: device, library: library)
        textureLoader = MTKTextureLoader(device: device)
    }
}
