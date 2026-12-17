#if canImport(UIKit) || (canImport(AppKit) && !canImport(UIKit))
    /*
     * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
     *
     *  This Source Code Form is subject to the terms of the Mozilla Public
     *  License, v. 2.0. If a copy of the MPL was not distributed with this
     *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
     *
     *  SPDX-License-Identifier: MPL-2.0
     */

    import CoreGraphics
    import Foundation
    @_exported import MapCoreSharedModule
    @preconcurrency import Metal

    #if canImport(UIKit)
        import UIKit
    #elseif canImport(AppKit)
        import AppKit
    #endif

    /// Renders a configured map into a platform image using an offscreen Metal target.
    ///
    /// The renderer owns its map interface and serializes access to it through actor
    /// isolation. Layer animations are disabled before rendering so the image uses
    /// the final, post-animation layer state.
    public actor MapImageRenderer {
        private let mapInterface: MCMapInterface
        private let renderingContext: RenderingContext
        private let renderPass: RenderToImageRenderPass
        private let callbackHandler = MCMapViewCallbackHandler()
        private let invalidationSignal: MapRenderSignal
        private var outputSize: CGSize
        private var isDestroyed = false

        /// Creates an offscreen map renderer.
        ///
        /// - Parameters:
        ///   - outputSize: The image size, in pixels, used for subsequent renders.
        ///   - mapConfig: The coordinate system and other core map configuration.
        ///   - pixelsPerInch: The pixel density reported to the map. When `nil`, a
        ///     platform-specific default is used.
        ///   - is3D: Whether to create the map with 3D rendering enabled.
        ///   - visualizeRasterSampling: Render raster imagery as grayscale sampling density.
        ///   - samplingVisualization: Render raster imagery as the configured sampling visualization;
        ///     takes precedence over `visualizeRasterSampling`.
        /// - Throws: `MapImageRendererError.mapCreationFailed` if the map interface
        ///   or its scheduler cannot be created.
        public init(
            outputSize: CGSize,
            mapConfig: MCMapConfig = MCMapConfig(
                mapCoordinateSystem: MCCoordinateSystemFactory.getEpsg3857System()),
            pixelsPerInch: Float? = nil,
            is3D: Bool = false,
            visualizeRasterSampling: Bool = false,
            samplingVisualization: SamplingVisualizationSettings? = nil
        ) throws {
            let renderingContext = RenderingContext()
            let invalidationSignal = MapRenderSignal()
            guard let scheduler = MCThreadPoolScheduler.create(),
                let mapInterface = MCMapInterface.create(
                    GraphicsFactory(),
                    shaderFactory: ShaderFactory(
                        samplingVisualization: samplingVisualization
                            ?? (visualizeRasterSampling ? SamplingVisualizationSettings() : nil)),
                    renderingContext: renderingContext,
                    mapConfig: mapConfig,
                    scheduler: scheduler,
                    pixelDensity: pixelsPerInch ?? Self.defaultPixelsPerInch,
                    is3D: is3D)
            else {
                throw MapImageRendererError.mapCreationFailed
            }
            self.mapInterface = mapInterface
            self.renderingContext = renderingContext
            self.renderPass = RenderToImageRenderPass(device: MetalContext.current.device)
            self.invalidationSignal = invalidationSignal
            self.outputSize = outputSize

            callbackHandler.invalidateCallback = { [weak mapInterface, invalidationSignal] in
                mapInterface?.resetIsInvalidated()
                invalidationSignal.signal()
            }
            mapInterface.setCallbackHandler(callbackHandler)
            mapInterface.setViewportSize(outputSize.vec2)
            mapInterface.resume()
        }

        deinit {
            if !isDestroyed {
                mapInterface.destroy()
            }
        }

        /// Releases the underlying map resources.
        ///
        /// Calling this method more than once has no effect. The renderer cannot be
        /// prepared, resized, or rendered after it has been destroyed.
        public func destroy() {
            guard !isDestroyed else { return }
            isDestroyed = true
            invalidationSignal.signal()
            mapInterface.destroy()
        }

        /// Applies map configuration and performs one preparation pass.
        ///
        /// This method does not wait for asynchronous layer data to become ready.
        /// Use ``waitUntilReady(timeout:)`` or ``render(timeout:clearColor:commandBufferTimeout:_:)``
        /// when readiness is required.
        ///
        /// - Parameter configure: A closure that configures the renderer's map interface.
        /// - Returns: The current aggregate layer readiness state after preparation.
        /// - Throws: `MapImageRendererError.destroyed` if the renderer was destroyed,
        ///   or an error thrown by `configure`.
        @discardableResult
        public func prepare(
            _ configure: @Sendable (MCMapInterface) throws -> Void
        ) throws -> MCLayerReadyState {
            try assertNotDestroyed()
            try configure(mapInterface)
            setViewportSize(outputSize)
            mapInterface.invalidate()
            advanceReadiness()
            return currentReadyState()
        }

        /// Changes the pixel dimensions used by subsequent renders.
        ///
        /// - Parameter size: The new output size, in pixels.
        /// - Throws: `MapImageRendererError.destroyed` if the renderer was destroyed.
        public func setOutputSize(_ size: CGSize) throws {
            try assertNotDestroyed()
            outputSize = size
            setViewportSize(size)
            mapInterface.invalidate()
        }

        /// Configures the map, waits for all layers, and renders one image.
        ///
        /// Layer animations are disabled after readiness is reached, ensuring that
        /// animated properties such as symbol opacity use their final values.
        ///
        /// - Parameters:
        ///   - timeout: The total time, in seconds, allowed for layer readiness
        ///     across both passes when terrain depth requires a second draw.
        ///   - clearColor: The color used to clear the output render target.
        ///   - commandBufferTimeout: The maximum time, in seconds, to wait for the
        ///     Metal command buffer to complete.
        ///   - configure: A closure that configures the renderer's map interface.
        /// - Returns: The rendered image and terminal layer readiness state.
        /// - Throws: A `MapImageRendererError` if the renderer is destroyed, the map
        ///   does not become ready, or the frame cannot be rendered, or an error
        ///   thrown by `configure`.
        public func render(
            timeout: TimeInterval = 30,
            clearColor: MTLClearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 0),
            outputMode: MapImageRenderOutputMode = .color,
            readinessMode: MapImageRenderReadinessMode = .strict,
            commandBufferTimeout: TimeInterval = 60,
            _ configure: @Sendable (MCMapInterface) throws -> Void = { _ in }
        ) async throws -> MapImageRenderResult {
            try assertNotDestroyed()
            try configure(mapInterface)
            setViewportSize(outputSize)
            mapInterface.invalidate()

            let readinessDeadline = DispatchTime.now() + max(0, timeout)
            var state = try await waitUntilReady(
                until: readinessDeadline,
                readinessMode: readinessMode)
            guard readinessMode.allowsRender(state: state) else {
                throw MapImageRendererError.notReady(state, readyStateReport())
            }
            for layer in mapInterface.getLayers() {
                layer.enableAnimations(false)
            }

            var image = try await renderSingleFrame(
                size: outputSize,
                clearColor: clearColor,
                outputMode: outputMode,
                commandBufferTimeout: commandBufferTimeout)

            // Preparation alone cannot provide terrain depth: the first draw captures it.
            // Once that draw has completed, place symbols against the captured terrain
            // before exporting the image, including when the camera has not moved.
            let depthSize = renderingContext.getDepthSnapshotSize()
            if depthSize.x > 0, depthSize.y > 0 {
                mapInterface.invalidate()
                state = try await waitUntilReady(until: readinessDeadline, readinessMode: readinessMode)
                guard readinessMode.allowsRender(state: state) else {
                    throw MapImageRendererError.notReady(state, readyStateReport())
                }
                image = try await renderSingleFrame(
                    size: outputSize,
                    clearColor: clearColor,
                    outputMode: outputMode,
                    commandBufferTimeout: commandBufferTimeout)
            }
            return MapImageRenderResult(image: image, state: state)
        }

        /// Waits until all map layers are ready for offscreen rendering.
        ///
        /// - Parameter timeout: The maximum time, in seconds, to wait for readiness.
        /// - Returns: The terminal readiness state reported by the map core.
        /// - Throws: `MapImageRendererError.destroyed` if the renderer was destroyed.
        @discardableResult
        public func waitUntilReady(
            timeout: TimeInterval,
            readinessMode: MapImageRenderReadinessMode = .strict
        ) async throws -> MCLayerReadyState {
            let deadline = DispatchTime.now() + max(0, timeout)
            return try await waitUntilReady(until: deadline, readinessMode: readinessMode)
        }

        private func waitUntilReady(
            until deadline: DispatchTime,
            readinessMode: MapImageRenderReadinessMode
        ) async throws -> MCLayerReadyState {
            while true {
                try assertNotDestroyed()
                let generation = invalidationSignal.snapshot()
                advanceReadiness()

                let state = currentReadyState()
                let invalidatedDuringUpdate = invalidationSignal.snapshot() != generation
                if state == .READY, !invalidatedDuringUpdate {
                    return state
                }
                if readinessMode.isTerminal(state: state) {
                    return state
                }
                guard DispatchTime.now() < deadline else {
                    return readinessMode.allowsRender(state: state) ? state : .TIMEOUT_ERROR
                }
                if invalidatedDuringUpdate {
                    continue
                }

                // Pending animations and graphics work can require another preparation pass
                // without a new external invalidation. Wake at frame cadence, bounded by timeout.
                let nextFrame = min(deadline, DispatchTime.now() + .milliseconds(16))
                _ = await invalidationSignal.wait(after: generation, until: nextFrame)
            }
        }

        private func renderSingleFrame(
            size: CGSize,
            clearColor: MTLClearColor,
            outputMode: MapImageRenderOutputMode,
            commandBufferTimeout: TimeInterval
        ) async throws -> MCPlatformImage {
            let encodedFrame = try autoreleasepool {
                let prepareStart = Date()
                setViewportSize(size)

                renderingContext.beginFrame()
                mapInterface.prepare()
                let prepareMs = MapRenderProfiling.elapsedMilliseconds(since: prepareStart)

                let encodeStart = Date()
                guard let commandBuffer = MetalContext.current.commandQueue.makeCommandBuffer() else {
                    throw MapImageRendererError.commandBufferCreationFailed
                }

                var renderedTargets: [RenderTargetTexture] = []
                let viewportSize = size.vec2
                for offscreenTarget in renderingContext.getOffscreenRenderTargets().compactMap({ $0 as? RenderTargetTexture }) where offscreenTarget.needsRender() {
                    guard
                        let renderEncoder = offscreenTarget.prepareOffscreenEncoder(
                            commandBuffer,
                            size: viewportSize,
                            context: renderingContext
                        )
                    else {
                        throw MapImageRendererError.commandEncoderCreationFailed
                    }
                    renderingContext.encoder = renderEncoder
                    renderingContext.renderTarget = offscreenTarget
                    renderingContext.isDepthPrepass = offscreenTarget.isDepthPrepass
                    mapInterface.drawOffscreenFrame(offscreenTarget)
                    renderedTargets.append(offscreenTarget)
                    renderingContext.isDepthPrepass = false
                    renderingContext.encoder?.endEncoding()
                }

                if mapInterface.getNeedsCompute() {
                    guard let computeEncoder = commandBuffer.makeComputeCommandEncoder() else {
                        throw MapImageRendererError.commandEncoderCreationFailed
                    }
                    renderingContext.computeEncoder = computeEncoder
                    mapInterface.compute()
                    computeEncoder.endEncoding()
                }

                guard
                    let renderPassDescriptor = renderPass.getRenderpass(
                        size: size,
                        clearColor: clearColor,
                        outputMode: outputMode)
                else {
                    throw MapImageRendererError.commandEncoderCreationFailed
                }
                renderingContext.prepareMainRenderPass(commandBuffer: commandBuffer, descriptor: renderPassDescriptor)
                guard let renderEncoder = commandBuffer.makeRenderCommandEncoder(descriptor: renderPassDescriptor) else {
                    throw MapImageRendererError.commandEncoderCreationFailed
                }

                renderingContext.encoder = renderEncoder
                renderingContext.renderTarget = nil
                mapInterface.drawFrame()
                renderingContext.encoder?.endEncoding()
                if outputMode.isDepthVisualization {
                    try renderPass.encodeDepthVisualization(
                        commandBuffer: commandBuffer,
                        outputMode: outputMode,
                        logarithmicDepthEnabled: mapInterface.getCamera()?
                            .asCameraInterface()?
                            .getLogarithmicDepthSettings().enabled ?? false)
                }
                let encodeMs = MapRenderProfiling.elapsedMilliseconds(since: encodeStart)

                let completionSignal = MapRenderSignal()
                let completionGeneration = completionSignal.snapshot()
                commandBuffer.addCompletedHandler { _ in
                    completionSignal.signal()
                }
                renderedTargets.forEach { $0.didRender() }
                commandBuffer.commit()
                return (commandBuffer, completionSignal, completionGeneration, prepareMs, encodeMs)
            }

            let waitStart = Date()
            try await waitForCompletion(
                encodedFrame.0,
                signal: encodedFrame.1,
                generation: encodedFrame.2,
                timeout: commandBufferTimeout)
            let waitMs = MapRenderProfiling.elapsedMilliseconds(since: waitStart)

            return try autoreleasepool {
                let imageStart = Date()
                guard let image = renderPass.getImage() else {
                    throw MapImageRendererError.imageConversionFailed
                }
                let imageMs = MapRenderProfiling.elapsedMilliseconds(since: imageStart)
                if MapRenderProfiling.isEnabled {
                    MapRenderProfiling.log("single_frame prepare_ms=\(encodedFrame.3) encode_ms=\(encodedFrame.4) gpu_wait_ms=\(waitMs) image_ms=\(imageMs)")
                }
                return image
            }
        }

        private func waitForCompletion(
            _ commandBuffer: MTLCommandBuffer,
            signal: MapRenderSignal,
            generation: UInt64,
            timeout: TimeInterval
        ) async throws {
            let completed = await signal.wait(
                after: generation,
                until: DispatchTime.now() + max(0, timeout))
            guard completed, commandBuffer.status == .completed else {
                throw MapImageRendererError.commandBufferTimedOut(
                    status: Int(commandBuffer.status.rawValue),
                    errorDescription: commandBuffer.error?.localizedDescription)
            }
        }

        private func currentReadyState() -> MCLayerReadyState {
            for layer in mapInterface.getLayers() {
                let state = layer.isReadyToRenderOffscreen()
                if state != .READY {
                    return state
                }
            }
            return .READY
        }

        private func readyStateReport() -> String {
            let states = mapInterface.getLayers().enumerated()
                .map { index, layer in
                    "layer[\(index)]=\(layer.isReadyToRenderOffscreen())"
                }
            return states.joined(separator: " ")
        }

        private func advanceReadiness() {
            renderingContext.beginFrame()
            for layer in mapInterface.getLayers() {
                layer.enableAnimations(false)
            }
            mapInterface.prepare()
        }

        private func setViewportSize(_ size: CGSize) {
            mapInterface.setViewportSize(size.vec2)
        }

        private func assertNotDestroyed() throws {
            if isDestroyed {
                throw MapImageRendererError.destroyed
            }
        }

        private static var defaultPixelsPerInch: Float {
            #if canImport(UIKit)
                326.0
            #else
                Float(MCDisplayMetrics.pixelsPerInch(for: nil))
            #endif
        }

    }
#endif
