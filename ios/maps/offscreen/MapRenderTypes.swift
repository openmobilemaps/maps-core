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

    import Foundation
    @_exported import MapCoreSharedModule

    #if canImport(UIKit)
        import UIKit
    #elseif canImport(AppKit)
        import AppKit
    #endif

    /// The image and layer state produced by an offscreen render.
    public struct MapImageRenderResult: Sendable {
        /// The rendered platform image.
        public let image: MCPlatformImage

        /// The terminal aggregate layer state at render time.
        public let state: MCLayerReadyState

        /// Creates an image render result.
        ///
        /// - Parameters:
        ///   - image: The rendered platform image.
        ///   - state: The terminal aggregate layer state.
        public init(image: MCPlatformImage, state: MCLayerReadyState) {
            self.image = image
            self.state = state
        }
    }

    /// Which render attachment should be read back by ``MapImageRenderer``.
    public enum MapImageRenderOutputMode: String, Sendable {
        /// Return the normal color attachment.
        case color

        /// Visualize the final depth attachment as a grayscale image.
        case depth

        /// Visualize logarithmic depth. Perspective 3D renders use the stored logarithmic
        /// attachment directly; conventional projections receive a logarithmic contrast curve.
        case depthLog

        /// Visualize logarithmic depth with contour and gradient lines.
        case depthContours

        var isDepthVisualization: Bool {
            self != .color
        }
    }

    /// How strictly ``MapImageRenderer`` should gate rendering on layer readiness.
    public enum MapImageRenderReadinessMode: Sendable {
        /// Render only when every layer reports `READY`.
        case strict

        /// Render even if layers reached `ERROR`, preserving whatever tiles loaded.
        case ignoreFailedTiles

        /// Diagnostics: render whatever has loaded when the timeout expires, even while layers
        /// are still loading.
        case renderAtTimeout

        func isTerminal(state: MCLayerReadyState) -> Bool {
            switch self {
                case .strict:
                    return state != .READY && state != .NOT_READY
                case .ignoreFailedTiles, .renderAtTimeout:
                    return state != .READY && state != .NOT_READY && state != .ERROR
            }
        }

        func allowsRender(state: MCLayerReadyState) -> Bool {
            switch self {
                case .strict:
                    return state == .READY
                case .ignoreFailedTiles:
                    return state == .READY || state == .ERROR
                case .renderAtTimeout:
                    return state == .READY || state == .ERROR || state == .NOT_READY
            }
        }
    }

    /// A rendered video frame or a repeated fallback frame.
    public struct MapVideoRenderFrame: Sendable {
        /// The image to append at this point in the video.
        public let image: MCPlatformImage

        /// The frame time relative to the rendered video segment, in seconds.
        public let time: TimeInterval

        /// The zero-based frame index within the rendered segment.
        public let frameIndex: Int

        /// The layer state associated with the image.
        public let state: MCLayerReadyState

        /// `1` when this frame was rendered, or `0` when it repeats the last
        /// successfully rendered image after a recoverable frame error.
        public let framesRendered: Int

        /// Creates a video frame value.
        ///
        /// - Parameters:
        ///   - image: The image to append at this point in the video.
        ///   - time: The frame time relative to the rendered segment, in seconds.
        ///   - frameIndex: The zero-based frame index.
        ///   - state: The layer state associated with the image.
        ///   - framesRendered: Whether this value contains a newly rendered image.
        public init(
            image: MCPlatformImage,
            time: TimeInterval,
            frameIndex: Int,
            state: MCLayerReadyState,
            framesRendered: Int
        ) {
            self.image = image
            self.time = time
            self.frameIndex = frameIndex
            self.state = state
            self.framesRendered = framesRendered
        }
    }

    /// A stage reported while rendering a video.
    public enum MapVideoRenderProgressPhase: String, Sendable {
        /// Video rendering is about to start.
        case started

        /// Rendering of one frame is about to start.
        case frameStarted

        /// Rendering of one frame has finished.
        case frameFinished

        /// All requested frames have been processed.
        case finished
    }

    /// A progress update emitted by ``MapVideoRenderer``.
    public struct MapVideoRenderProgress: Sendable {
        /// The stage represented by this update.
        public let phase: MapVideoRenderProgressPhase

        /// The zero-based frame index associated with the update.
        public let frameIndex: Int

        /// The total number of frames in the render operation.
        public let frameCount: Int

        /// The frame time relative to the rendered segment, in seconds.
        public let time: TimeInterval

        /// The requested video duration, in seconds.
        public let duration: TimeInterval

        /// The frame's layer state, available for completed-frame updates.
        public let state: MCLayerReadyState?

        /// The completed fraction represented by this progress update.
        public var fractionComplete: Double {
            guard frameCount > 0 else { return 1.0 }
            switch phase {
                case .started:
                    return 0.0
                case .frameStarted:
                    return Double(frameIndex) / Double(frameCount)
                case .frameFinished:
                    return Double(frameIndex + 1) / Double(frameCount)
                case .finished:
                    return 1.0
            }
        }

        /// Creates a video-render progress update.
        ///
        /// - Parameters:
        ///   - phase: The stage represented by the update.
        ///   - frameIndex: The zero-based frame index associated with the update.
        ///   - frameCount: The total number of frames in the operation.
        ///   - time: The frame time relative to the rendered segment, in seconds.
        ///   - duration: The requested video duration, in seconds.
        ///   - state: The layer state for a completed frame, when available.
        public init(
            phase: MapVideoRenderProgressPhase,
            frameIndex: Int,
            frameCount: Int,
            time: TimeInterval,
            duration: TimeInterval,
            state: MCLayerReadyState? = nil
        ) {
            self.phase = phase
            self.frameIndex = frameIndex
            self.frameCount = frameCount
            self.time = time
            self.duration = duration
            self.state = state
        }
    }

    /// A camera pose at a specific point on a video timeline.
    public struct MapVideoCameraKeyframe: Sendable {
        /// The keyframe time, in seconds.
        public let time: TimeInterval

        /// The camera center coordinate.
        public let center: MCCoord

        /// The raw map-camera zoom value.
        public let zoom: Double

        /// The map rotation, in degrees.
        public let rotationDegrees: Float

        /// The 3D camera pitch, in degrees.
        public let pitchDegrees: Float

        /// The 3D orbit camera's vertical displacement.
        public let verticalDisplacement: Float

        /// Creates a camera keyframe.
        ///
        /// - Parameters:
        ///   - time: The keyframe time, in seconds.
        ///   - center: The camera center coordinate.
        ///   - zoom: The raw map-camera zoom value.
        ///   - rotationDegrees: The map rotation, in degrees.
        ///   - pitchDegrees: The 3D camera pitch, in degrees.
        ///   - verticalDisplacement: The 3D orbit camera's vertical displacement.
        public init(
            time: TimeInterval,
            center: MCCoord,
            zoom: Double,
            rotationDegrees: Float,
            pitchDegrees: Float,
            verticalDisplacement: Float = 0.0
        ) {
            self.time = time
            self.center = center
            self.zoom = zoom
            self.rotationDegrees = rotationDegrees
            self.pitchDegrees = pitchDegrees
            self.verticalDisplacement = verticalDisplacement
        }
    }

    /// Errors produced while creating, preparing, or drawing an offscreen map.
    public enum MapImageRendererError: Error, CustomStringConvertible {
        /// The map interface or scheduler could not be created.
        case mapCreationFailed

        /// Metal could not create a command buffer.
        case commandBufferCreationFailed

        /// Metal could not create a render or compute command encoder.
        case commandEncoderCreationFailed

        /// The Metal command buffer did not complete before its deadline.
        case commandBufferTimedOut(status: Int, errorDescription: String?)

        /// The rendered Metal texture could not be converted to a platform image.
        case imageConversionFailed

        /// The map reached a terminal state other than `READY`.
        case notReady(MCLayerReadyState, String)

        /// An operation was attempted after the renderer was destroyed.
        case destroyed

        /// A human-readable description of the rendering error.
        public var description: String {
            switch self {
                case .mapCreationFailed:
                    return "Could not create MCMapInterface"
                case .commandBufferCreationFailed:
                    return "Could not create Metal command buffer"
                case .commandEncoderCreationFailed:
                    return "Could not create Metal command encoder"
                case let .commandBufferTimedOut(status, errorDescription):
                    return "Timed out waiting for Metal command buffer status=\(status) error=\(errorDescription ?? "-")"
                case .imageConversionFailed:
                    return "Could not convert rendered texture to image"
                case let .notReady(state, report):
                    return "Map was not ready to render: \(state) \(report)"
                case .destroyed:
                    return "MapImageRenderer has already been destroyed"
            }
        }
    }
#endif
