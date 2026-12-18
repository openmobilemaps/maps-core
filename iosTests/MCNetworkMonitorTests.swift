import Combine
import Metal
import XCTest

@testable import MapCore

@MainActor
final class MCNetworkMonitorTests: XCTestCase {
    func testNativeMonitorPublishesOnMainQueue() async {
        let monitor = MCNetworkMonitor()
        let updated = expectation(description: "Native path update")
        let subscription = monitor.publisher.compactMap { $0 }.prefix(1)
            .sink { _ in
                XCTAssertTrue(Thread.isMainThread)
                updated.fulfill()
            }
        await fulfillment(of: [updated], timeout: 5)
        subscription.cancel()
    }

    func testSubscriptionsAndCleanup() async {
        var monitor: MCNetworkMonitor? = MCNetworkMonitor(monitor: nil)
        let isReleased = { [weak monitor] in monitor == nil }
        var changes: [Bool?] = []
        let published = expectation(description: "Combine snapshots and changes")
        published.expectedFulfillmentCount = 4
        let status = monitor!.publisher
            .sink {
                XCTAssertTrue(Thread.isMainThread)
                changes.append($0)
                published.fulfill()
            }
        let changed = expectation(description: "Djinni snapshots and changes")
        changed.expectedFulfillmentCount = 4
        let listener = SharedNetworkListener(changed)
        let subscription = monitor!.add(listener)
        XCTAssertNil(monitor!.getIsConnected())

        monitor!.update(true)
        monitor!.update(true)
        monitor!.update(false)
        monitor!.update(false)
        monitor!.update(true)
        monitor!.update(true)
        await fulfillment(of: [published, changed], timeout: 5)
        XCTAssertEqual(changes, [nil, true, false, true])
        XCTAssertEqual(listener.states, changes)
        XCTAssertEqual(monitor!.getIsConnected()?.boolValue, true)

        let lateChanged = expectation(description: "Late snapshot and later changes")
        lateChanged.expectedFulfillmentCount = 3
        let lateListener = SharedNetworkListener(lateChanged)
        let lateSubscription = monitor!.add(lateListener)
        monitor!.removeListener(subscription)
        status.cancel()
        monitor!.update(false)
        monitor!.update(true)
        await fulfillment(of: [lateChanged], timeout: 5)
        XCTAssertEqual(lateListener.states, [true, false, true])
        XCTAssertEqual(listener.states, [nil, true, false, true])
        monitor!.removeListener(lateSubscription)
        monitor = nil
        XCTAssertTrue(isReleased(), "Subscriptions and the native callback must not retain the monitor")
    }

    func testMapRetainsNativeProviderThroughDjinni() throws {
        guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
        let view = MCMapView()
        view.isPaused = true
        var monitor: MCNetworkMonitor? = MCNetworkMonitor(monitor: nil)
        let isReleased = { [weak monitor] in monitor == nil }
        monitor!.update(true)
        autoreleasepool {
            view.mapInterface.setNetworkMonitor(monitor)
            monitor = nil
            XCTAssertFalse(isReleased())
            XCTAssertEqual(view.mapInterface.getNetworkMonitor()?.getIsConnected()?.boolValue, true)
            view.mapInterface.setNetworkMonitor(nil)
        }
        XCTAssertTrue(isReleased())
    }
}
