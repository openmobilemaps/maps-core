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

    /// A generation-based, one-shot async signal used by offscreen rendering.
    ///
    /// The lock protects both generation changes and waiter registration, making
    /// it safe to signal from map invalidation and Metal completion callbacks.
    final class MapRenderSignal: @unchecked Sendable {
        private struct Waiter {
            let continuation: CheckedContinuation<Bool, Never>
            let timeout: DispatchWorkItem
        }

        private let lock = NSLock()
        private var generation: UInt64 = 0
        private var waiters: [UUID: Waiter] = [:]

        /// Returns the current signal generation for a subsequent wait.
        func snapshot() -> UInt64 {
            lock.lock()
            defer { lock.unlock() }
            return generation
        }

        /// Advances the generation and resumes all currently registered waiters.
        func signal() {
            lock.lock()
            generation &+= 1
            let pendingWaiters = waiters.values
            waiters.removeAll()
            lock.unlock()

            for waiter in pendingWaiters {
                waiter.timeout.cancel()
                waiter.continuation.resume(returning: true)
            }
        }

        /// Waits for the generation to advance or for the deadline to pass.
        ///
        /// - Parameters:
        ///   - observedGeneration: The generation returned by ``snapshot()`` before
        ///     starting the operation that may signal.
        ///   - deadline: The absolute time at which the wait expires.
        /// - Returns: `true` if a signal occurred, or `false` if the deadline passed.
        func wait(after observedGeneration: UInt64, until deadline: DispatchTime) async -> Bool {
            guard deadline.uptimeNanoseconds > DispatchTime.now().uptimeNanoseconds else {
                return false
            }

            return await withCheckedContinuation { continuation in
                let id = UUID()
                let timeout = DispatchWorkItem { [weak self] in
                    self?.timeoutWaiter(id)
                }

                lock.lock()
                if generation != observedGeneration {
                    lock.unlock()
                    continuation.resume(returning: true)
                    return
                }
                waiters[id] = Waiter(continuation: continuation, timeout: timeout)
                lock.unlock()

                DispatchQueue.global(qos: .userInitiated)
                    .asyncAfter(
                        deadline: deadline,
                        execute: timeout)
            }
        }

        private func timeoutWaiter(_ id: UUID) {
            lock.lock()
            let waiter = waiters.removeValue(forKey: id)
            lock.unlock()
            waiter?.continuation.resume(returning: false)
        }
    }
#endif
