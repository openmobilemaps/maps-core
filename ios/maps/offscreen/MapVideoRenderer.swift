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

    /// Renders a sequence of offscreen map images for video encoding.
    ///
    /// The renderer serializes access to one ``MapImageRenderer`` and supports
    /// either per-frame map configuration or an interpolated camera-keyframe path.
    /// After the first successful frame, a frame error repeats the previous image
    /// so callers can preserve timing without a gap.
    public actor MapVideoRenderer {
        private let imageRenderer: MapImageRenderer

        /// Creates an offscreen video renderer.
        ///
        /// - Parameters:
        ///   - outputSize: The size of every rendered frame, in pixels.
        ///   - mapConfig: The coordinate system and other core map configuration.
        ///   - pixelsPerInch: The pixel density reported to the map. When `nil`, a
        ///     platform-specific default is used.
        ///   - is3D: Whether to create the map with 3D rendering enabled.
        ///   - visualizeRasterSampling: Render raster imagery as grayscale sampling density.
        ///   - samplingVisualization: Render raster imagery as the configured sampling visualization;
        ///     takes precedence over `visualizeRasterSampling`.
        /// - Throws: `MapImageRendererError.mapCreationFailed` if the underlying
        ///   image renderer cannot create its map interface.
        public init(
            outputSize: CGSize,
            mapConfig: MCMapConfig = MCMapConfig(
                mapCoordinateSystem: MCCoordinateSystemFactory.getEpsg3857System()),
            pixelsPerInch: Float? = nil,
            is3D: Bool = false,
            visualizeRasterSampling: Bool = false,
            samplingVisualization: SamplingVisualizationSettings? = nil
        ) throws {
            imageRenderer = try MapImageRenderer(
                outputSize: outputSize,
                mapConfig: mapConfig,
                pixelsPerInch: pixelsPerInch,
                is3D: is3D, visualizeRasterSampling: visualizeRasterSampling,
                samplingVisualization: samplingVisualization)
        }

        /// Releases the underlying map resources.
        ///
        /// Calling this method more than once has no effect. The renderer cannot be
        /// prepared, resized, or rendered after it has been destroyed.
        public func destroy() async {
            await imageRenderer.destroy()
        }

        /// Applies map configuration and performs one preparation pass.
        ///
        /// This method does not wait for asynchronous layer data to become ready.
        ///
        /// - Parameter configure: A closure that configures the renderer's map interface.
        /// - Returns: The current aggregate layer readiness state after preparation.
        /// - Throws: `MapImageRendererError.destroyed` if the renderer was destroyed,
        ///   or an error thrown by `configure`.
        @discardableResult
        public func prepare(
            _ configure: @Sendable (MCMapInterface) throws -> Void
        ) async throws -> MCLayerReadyState {
            try await imageRenderer.prepare(configure)
        }

        /// Changes the pixel dimensions used by subsequent video frames.
        ///
        /// - Parameter size: The new frame size, in pixels.
        /// - Throws: `MapImageRendererError.destroyed` if the renderer was destroyed.
        public func setOutputSize(_ size: CGSize) async throws {
            try await imageRenderer.setOutputSize(size)
        }

        /// Renders a video segment into an in-memory array of frames.
        ///
        /// `configureFrame` is invoked before each frame. If rendering fails after
        /// at least one successful frame, the last successful image is repeated and
        /// the returned frame has `framesRendered == 0`. An error on the first frame
        /// terminates the operation.
        ///
        /// - Parameters:
        ///   - duration: The video segment duration, in seconds.
        ///   - framerate: The requested number of frames per second.
        ///   - timeoutPerFrame: The maximum time, in seconds, to wait for map layers
        ///     before each frame.
        ///   - clearColor: The color used to clear each frame's render target.
        ///   - commandBufferTimeout: The maximum time, in seconds, to wait for each
        ///     Metal command buffer to complete.
        ///   - progress: An optional callback for render progress updates.
        ///   - configureFrame: A closure receiving the map interface, zero-based
        ///     frame index, and frame time in seconds.
        /// - Returns: All rendered and repeated fallback frames in timeline order.
        /// - Throws: The first-frame render error or an error thrown by
        ///   `configureFrame` before any frame has rendered successfully.
        public func render(
            duration: TimeInterval,
            framerate: Double,
            timeoutPerFrame: TimeInterval = 30,
            clearColor: MTLClearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 0),
            commandBufferTimeout: TimeInterval = 60,
            progress: (@Sendable (MapVideoRenderProgress) -> Void)? = nil,
            _ configureFrame: @Sendable (MCMapInterface, Int, TimeInterval) throws -> Void
        ) async throws -> [MapVideoRenderFrame] {
            let count = frameCount(duration: duration, framerate: framerate)
            var frames: [MapVideoRenderFrame] = []
            frames.reserveCapacity(count)
            var lastSuccessfulFrame: MapVideoRenderFrame?
            progress?(
                MapVideoRenderProgress(
                    phase: .started,
                    frameIndex: 0,
                    frameCount: count,
                    time: 0,
                    duration: duration))

            for index in 0..<count {
                let time = frameTime(index: index, framerate: framerate, duration: duration)
                progress?(
                    MapVideoRenderProgress(
                        phase: .frameStarted,
                        frameIndex: index,
                        frameCount: count,
                        time: time,
                        duration: duration))
                let frame: MapVideoRenderFrame
                do {
                    let result = try await imageRenderer.render(
                        timeout: timeoutPerFrame,
                        clearColor: clearColor,
                        commandBufferTimeout: commandBufferTimeout
                    ) { mapInterface in
                        try configureFrame(mapInterface, index, time)
                    }
                    frame = MapVideoRenderFrame(
                        image: result.image,
                        time: time,
                        frameIndex: index,
                        state: result.state,
                        framesRendered: 1)
                    lastSuccessfulFrame = frame
                } catch {
                    guard let fallback = lastSuccessfulFrame else {
                        throw error
                    }
                    frame = MapVideoRenderFrame(
                        image: fallback.image,
                        time: time,
                        frameIndex: index,
                        state: fallback.state,
                        framesRendered: 0)
                }
                frames.append(frame)
                progress?(
                    MapVideoRenderProgress(
                        phase: .frameFinished,
                        frameIndex: index,
                        frameCount: count,
                        time: time,
                        duration: duration,
                        state: frame.state))
            }

            progress?(
                MapVideoRenderProgress(
                    phase: .finished,
                    frameIndex: count - 1,
                    frameCount: count,
                    time: duration,
                    duration: duration))
            return frames
        }

        /// Renders a video segment and delivers each frame to a callback.
        ///
        /// Frames are delivered in timeline order and are not retained by the
        /// renderer. After the first successful frame, a render error repeats the
        /// previous image with `framesRendered == 0`.
        ///
        /// - Parameters:
        ///   - duration: The video segment duration, in seconds.
        ///   - framerate: The requested number of frames per second.
        ///   - timeoutPerFrame: The maximum time, in seconds, to wait for map layers
        ///     before each frame.
        ///   - clearColor: The color used to clear each frame's render target.
        ///   - commandBufferTimeout: The maximum time, in seconds, to wait for each
        ///     Metal command buffer to complete.
        ///   - progress: An optional callback for render progress updates.
        ///   - frameRendered: A synchronous sink invoked once for each output frame.
        ///   - configureFrame: A closure receiving the map interface, zero-based
        ///     frame index, and frame time in seconds.
        /// - Returns: The number of frames delivered to `frameRendered`.
        /// - Throws: The first-frame render error, or an error thrown by
        ///   `configureFrame` or `frameRendered`.
        @discardableResult
        public func renderStreaming(
            duration: TimeInterval,
            framerate: Double,
            timeoutPerFrame: TimeInterval = 30,
            clearColor: MTLClearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 0),
            commandBufferTimeout: TimeInterval = 60,
            progress: (@Sendable (MapVideoRenderProgress) -> Void)? = nil,
            frameRendered: @Sendable (MapVideoRenderFrame) throws -> Void,
            _ configureFrame: @Sendable (MCMapInterface, Int, TimeInterval) throws -> Void
        ) async throws -> Int {
            let count = frameCount(duration: duration, framerate: framerate)
            var lastSuccessfulFrame: MapVideoRenderFrame?
            progress?(
                MapVideoRenderProgress(
                    phase: .started,
                    frameIndex: 0,
                    frameCount: count,
                    time: 0,
                    duration: duration))

            for index in 0..<count {
                let time = frameTime(index: index, framerate: framerate, duration: duration)
                progress?(
                    MapVideoRenderProgress(
                        phase: .frameStarted,
                        frameIndex: index,
                        frameCount: count,
                        time: time,
                        duration: duration))
                let renderStart = Date()
                let frame: MapVideoRenderFrame
                do {
                    let result = try await imageRenderer.render(
                        timeout: timeoutPerFrame,
                        clearColor: clearColor,
                        commandBufferTimeout: commandBufferTimeout
                    ) { mapInterface in
                        try configureFrame(mapInterface, index, time)
                    }
                    frame = MapVideoRenderFrame(
                        image: result.image,
                        time: time,
                        frameIndex: index,
                        state: result.state,
                        framesRendered: 1)
                    lastSuccessfulFrame = frame
                } catch {
                    guard let fallback = lastSuccessfulFrame else {
                        throw error
                    }
                    frame = MapVideoRenderFrame(
                        image: fallback.image,
                        time: time,
                        frameIndex: index,
                        state: fallback.state,
                        framesRendered: 0)
                }
                if MapRenderProfiling.isEnabled {
                    MapRenderProfiling.log(
                        "frame \(index + 1)/\(count) render_ms=\(MapRenderProfiling.elapsedMilliseconds(since: renderStart)) state=\(frame.state) rendered_frames=\(frame.framesRendered)")
                }
                let sinkStart = Date()
                try frameRendered(frame)
                if MapRenderProfiling.isEnabled {
                    MapRenderProfiling.log("frame \(index + 1)/\(count) sink_ms=\(MapRenderProfiling.elapsedMilliseconds(since: sinkStart))")
                }
                progress?(
                    MapVideoRenderProgress(
                        phase: .frameFinished,
                        frameIndex: index,
                        frameCount: count,
                        time: time,
                        duration: duration,
                        state: frame.state))
            }

            progress?(
                MapVideoRenderProgress(
                    phase: .finished,
                    frameIndex: count - 1,
                    frameCount: count,
                    time: duration,
                    duration: duration))
            return count
        }

        /// Renders an interpolated camera path into an in-memory array of frames.
        ///
        /// Keyframes are sorted by time and interpolated with a Catmull-Rom spline.
        /// The supplied duration defaults to the time of the last keyframe.
        ///
        /// - Parameters:
        ///   - keyframes: Camera poses along the video timeline.
        ///   - framerate: The requested number of frames per second.
        ///   - duration: The video duration, or `nil` to use the last keyframe time.
        ///   - timeoutPerFrame: The maximum time, in seconds, to wait for map layers
        ///     before each frame.
        ///   - clearColor: The color used to clear each frame's render target.
        ///   - commandBufferTimeout: The maximum time, in seconds, to wait for each
        ///     Metal command buffer to complete.
        ///   - progress: An optional callback for render progress updates.
        /// - Returns: All rendered and repeated fallback frames in timeline order.
        /// - Throws: The first-frame render error.
        public func render(
            cameraKeyframes keyframes: [MapVideoCameraKeyframe],
            framerate: Double,
            duration: TimeInterval? = nil,
            timeoutPerFrame: TimeInterval = 30,
            clearColor: MTLClearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 0),
            commandBufferTimeout: TimeInterval = 60,
            progress: (@Sendable (MapVideoRenderProgress) -> Void)? = nil
        ) async throws -> [MapVideoRenderFrame] {
            let sortedKeyframes = keyframes.sorted { $0.time < $1.time }
            let renderDuration = duration ?? sortedKeyframes.last?.time ?? 0
            return try await render(
                duration: renderDuration,
                framerate: framerate,
                timeoutPerFrame: timeoutPerFrame,
                clearColor: clearColor,
                commandBufferTimeout: commandBufferTimeout,
                progress: progress
            ) { mapInterface, _, time in
                let camera = MapVideoCameraInterpolation.interpolate(sortedKeyframes, at: time)
                MapVideoCameraInterpolation.applyOrbitCamera(camera, to: mapInterface)
            }
        }

        /// Streams frames from an interpolated camera path to a callback.
        ///
        /// Keyframes are sorted by time and interpolated with a Catmull-Rom spline.
        /// Rendering begins at `startTime`; `frameCountLimit` can restrict the
        /// number of frames without changing their timeline positions.
        ///
        /// - Parameters:
        ///   - keyframes: Camera poses along the video timeline.
        ///   - framerate: The requested number of frames per second.
        ///   - duration: The video duration, or `nil` to use the last keyframe time.
        ///   - startTime: The timeline position, in seconds, of the first frame.
        ///   - frameCountLimit: The maximum number of frames to deliver, or `nil`
        ///     to render through the end of the duration.
        ///   - timeoutPerFrame: The maximum time, in seconds, to wait for map layers
        ///     before each frame.
        ///   - clearColor: The color used to clear each frame's render target.
        ///   - commandBufferTimeout: The maximum time, in seconds, to wait for each
        ///     Metal command buffer to complete.
        ///   - progress: An optional callback for render progress updates.
        ///   - frameRendered: A synchronous sink invoked once for each output frame.
        /// - Returns: The number of frames delivered to `frameRendered`.
        /// - Throws: The first-frame render error or an error thrown by
        ///   `frameRendered`.
        @discardableResult
        public func renderStreaming(
            cameraKeyframes keyframes: [MapVideoCameraKeyframe],
            framerate: Double,
            duration: TimeInterval? = nil,
            startTime: TimeInterval = 0,
            frameCountLimit: Int? = nil,
            timeoutPerFrame: TimeInterval = 30,
            clearColor: MTLClearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 0),
            commandBufferTimeout: TimeInterval = 60,
            progress: (@Sendable (MapVideoRenderProgress) -> Void)? = nil,
            frameRendered: @Sendable (MapVideoRenderFrame) throws -> Void
        ) async throws -> Int {
            let sortedKeyframes = keyframes.sorted { $0.time < $1.time }
            let renderDuration = duration ?? sortedKeyframes.last?.time ?? 0
            let clampedStartTime = max(0, min(startTime, renderDuration))
            let localDuration =
                frameCountLimit.map { TimeInterval(max(1, $0)) / max(0.001, framerate) }
                ?? max(0, renderDuration - clampedStartTime)
            return try await renderStreaming(
                duration: localDuration,
                framerate: framerate,
                timeoutPerFrame: timeoutPerFrame,
                clearColor: clearColor,
                commandBufferTimeout: commandBufferTimeout,
                progress: progress,
                frameRendered: frameRendered
            ) { mapInterface, _, time in
                let camera = MapVideoCameraInterpolation.interpolate(
                    sortedKeyframes,
                    at: min(renderDuration, clampedStartTime + time))
                MapVideoCameraInterpolation.applyOrbitCamera(camera, to: mapInterface)
            }
        }

        private func frameCount(duration: TimeInterval, framerate: Double) -> Int {
            max(1, Int((max(0, duration) * max(0.001, framerate)).rounded(.up)))
        }

        private func frameTime(index: Int, framerate: Double, duration: TimeInterval) -> TimeInterval {
            min(duration, TimeInterval(index) / max(0.001, framerate))
        }
    }
#endif
