#if canImport(UIKit)
    import Foundation
    import Metal
    import XCTest

    @testable import MapCore

    @MainActor
    final class MCMapViewPowerStateTests: XCTestCase {
        func testBackgroundPowerStateNotificationUpdatesFrameRateOnMainActor() async throws {
            guard MTLCreateSystemDefaultDevice() != nil else { throw XCTSkip("Metal device required") }
            let view = MCMapView()
            view.isPaused = true
            view.preferredFramesPerSecond = 30

            // Exercise the Objective-C notification entry point, not a direct Swift call.
            await Task.detached {
                XCTAssertFalse(Thread.isMainThread)
                NotificationCenter.default.post(name: .NSProcessInfoPowerStateDidChange, object: nil)
            }
            .value

            for _ in 0..<100 {
                if view.preferredFramesPerSecond == 60 { break }
                try await Task.sleep(nanoseconds: 10_000_000)
            }
            XCTAssertEqual(view.preferredFramesPerSecond, 60)
        }
    }
#endif
