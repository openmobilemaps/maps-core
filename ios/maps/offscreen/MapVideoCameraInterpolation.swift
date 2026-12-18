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

    /// Catmull-Rom interpolation of a sorted camera keyframe path and the
    /// application of an interpolated keyframe as an orbit camera pose.
    enum MapVideoCameraInterpolation {
        /// Returns the interpolated keyframe at `time` for a keyframe list that
        /// is already sorted by ascending `time`.
        ///
        /// - Parameters:
        ///   - keyframes: Camera keyframes sorted by ascending time.
        ///   - time: The timeline position to interpolate, in seconds.
        /// - Returns: The interpolated camera pose, or a default pose when the
        ///   keyframe array is empty.
        static func interpolate(
            _ keyframes: [MapVideoCameraKeyframe],
            at time: TimeInterval
        ) -> MapVideoCameraKeyframe {
            guard let first = keyframes.first else {
                return MapVideoCameraKeyframe(
                    time: 0,
                    center: MCCoord(systemIdentifier: MCCoordinateSystemIdentifiers.epsg4326(), x: 0, y: 0, z: 0),
                    zoom: 1,
                    rotationDegrees: 0,
                    pitchDegrees: 0)
            }
            guard keyframes.count > 1 else {
                return first
            }
            if time <= first.time {
                return first
            }
            guard let last = keyframes.last, time < last.time else {
                return keyframes[keyframes.count - 1]
            }

            let upperIndex = keyframes.firstIndex { $0.time > time } ?? keyframes.count - 1
            let lowerIndex = max(0, upperIndex - 1)
            let lower = keyframes[lowerIndex]
            let upper = keyframes[upperIndex]
            let t = normalizedTime(time, lower.time, upper.time)

            let p0 = keyframes[max(0, lowerIndex - 1)]
            let p3 = keyframes[min(keyframes.count - 1, upperIndex + 1)]
            let center = MCCoord(
                systemIdentifier: lower.center.systemIdentifier,
                x: catmullRom(p0.center.x, lower.center.x, upper.center.x, p3.center.x, t),
                y: catmullRom(p0.center.y, lower.center.y, upper.center.y, p3.center.y, t),
                z: catmullRom(p0.center.z, lower.center.z, upper.center.z, p3.center.z, t))

            return MapVideoCameraKeyframe(
                time: time,
                center: center,
                zoom: catmullRom(p0.zoom, lower.zoom, upper.zoom, p3.zoom, t),
                rotationDegrees: Float(
                    catmullRom(
                        Double(p0.rotationDegrees),
                        Double(lower.rotationDegrees),
                        Double(upper.rotationDegrees),
                        Double(p3.rotationDegrees),
                        t)),
                pitchDegrees: Float(
                    catmullRom(
                        Double(p0.pitchDegrees),
                        Double(lower.pitchDegrees),
                        Double(upper.pitchDegrees),
                        Double(p3.pitchDegrees),
                        t)),
                verticalDisplacement: Float(
                    catmullRom(
                        Double(p0.verticalDisplacement),
                        Double(lower.verticalDisplacement),
                        Double(upper.verticalDisplacement),
                        Double(p3.verticalDisplacement),
                        t)))
        }

        /// Applies a keyframe as a non-animated 2D or orbit-camera pose.
        ///
        /// - Parameters:
        ///   - keyframe: The camera values to apply.
        ///   - mapInterface: The map whose camera is updated and invalidated.
        static func applyOrbitCamera(_ keyframe: MapVideoCameraKeyframe, to mapInterface: MCMapInterface) {
            if let camera3d = mapInterface.getCamera()?.asMapCamera3d() {
                camera3d.clearPoseCamera()
                camera3d.setCameraMode(.ORBIT)
                let pitchInterpolation = MCCameraInterpolation(stops: [
                    MCCameraInterpolationValue(stop: 0.0, value: keyframe.pitchDegrees),
                    MCCameraInterpolationValue(stop: 1.0, value: keyframe.pitchDegrees),
                ])
                let displacementInterpolation = MCCameraInterpolation(stops: [
                    MCCameraInterpolationValue(stop: 0.0, value: keyframe.verticalDisplacement),
                    MCCameraInterpolationValue(stop: 1.0, value: keyframe.verticalDisplacement),
                ])
                let config = MCCamera3dConfig(
                    key: "map_video_renderer_orbit",
                    allowUserInteraction: false,
                    rotationSpeed: nil,
                    animationDurationMs: 0,
                    minZoom: 200_000_000,
                    maxZoom: 1_000,
                    pitchInterpolationValues: pitchInterpolation,
                    verticalDisplacementInterpolationValues: displacementInterpolation)
                camera3d.setCameraConfig(config, durationSeconds: nil, targetZoom: nil, targetCoordinate: nil)
            }
            mapInterface.getCamera()?
                .move(
                    toCenterPositionZoom: keyframe.center,
                    zoom: keyframe.zoom,
                    animated: false)
            mapInterface.getCamera()?.setRotation(keyframe.rotationDegrees, animated: false)
            mapInterface.invalidate()
        }

        private static func normalizedTime(_ time: TimeInterval, _ lower: TimeInterval, _ upper: TimeInterval) -> Double {
            guard upper > lower else { return 0 }
            return max(0, min(1, (time - lower) / (upper - lower)))
        }

        private static func catmullRom(_ p0: Double, _ p1: Double, _ p2: Double, _ p3: Double, _ t: Double) -> Double {
            let t2 = t * t
            let t3 = t2 * t
            return 0.5 * ((2.0 * p1) + (-p0 + p2) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3)
        }
    }
#endif
