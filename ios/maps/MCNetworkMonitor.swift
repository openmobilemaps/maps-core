/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */

import Combine
import Foundation
import MapCoreSharedModule
import Network

// State and subscriptions are locked; listener callbacks run on the main queue.
public final class MCNetworkMonitor: NSObject, MCNetworkMonitorInterface, @unchecked Sendable {
    public static let shared = MCNetworkMonitor()

    private let lock = NSLock()
    private let state = CurrentValueSubject<Bool?, Never>(nil)
    private var subscriptions: [Int64: AnyCancellable] = [:]
    private var nextID: Int64 = 0

    /// Nil until the first path update. Safe to read from any thread.
    public var isConnected: Bool? { lock.withLock { state.value } }

    /// Current state followed by changes, delivered on the main queue.
    public var publisher: AnyPublisher<Bool?, Never> {
        state.receive(on: DispatchQueue.main).eraseToAnyPublisher()
    }

    private let monitor: NWPathMonitor?

    public override convenience init() {
        self.init(monitor: NWPathMonitor())
    }

    init(monitor: NWPathMonitor?) {
        self.monitor = monitor
        super.init()
        guard let monitor else { return }
        monitor.pathUpdateHandler = { [weak self] path in
            self?.update(path.status == .satisfied)
        }
        monitor.start(queue: DispatchQueue(label: "io.openmobilemaps.connectivity"))
    }

    deinit {
        monitor?.cancel()
    }

    public func getIsConnected() -> NSNumber? { isConnected.map(NSNumber.init(value:)) }

    public func add(_ listener: (any MCNetworkMonitorListener)?) -> Int64 {
        guard let listener else { return 0 }
        return lock.withLock {
            nextID += 1
            subscriptions[nextID] = publisher.sink { connected in
                listener.onNetworkChanged(connected.map(NSNumber.init(value:)))
            }
            return nextID
        }
    }

    public func removeListener(_ subscriptionId: Int64) {
        let subscription = lock.withLock { subscriptions.removeValue(forKey: subscriptionId) }
        subscription?.cancel()
    }

    func update(_ connected: Bool) {
        lock.withLock {
            guard state.value != connected else { return }
            state.send(connected)
        }
    }
}
