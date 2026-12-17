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

    /// Lightweight timing instrumentation for the offscreen renderers, gated
    /// behind the `OMM_MAP_VIDEO_PROFILE` environment variable.
    enum MapRenderProfiling {
        /// Whether offscreen render profiling is enabled for the current process.
        static var isEnabled: Bool {
            ProcessInfo.processInfo.environment["OMM_MAP_VIDEO_PROFILE"] == "1"
        }

        /// Formats the elapsed time since `start` as milliseconds.
        ///
        /// - Parameter start: The start of the measured interval.
        /// - Returns: A decimal millisecond value with one fractional digit.
        static func elapsedMilliseconds(since start: Date) -> String {
            String(format: "%.1f", Date().timeIntervalSince(start) * 1_000.0)
        }

        /// Writes a profiling message to standard output immediately.
        ///
        /// - Parameter message: The message to prefix and write.
        static func log(_ message: String) {
            print("[VideoProfile] \(message)")
            fflush(stdout)
        }
    }
#endif
