import XCTest

@testable import MapCore

final class SharedNetworkListener: NSObject, MCNetworkMonitorListener {
    var states: [Bool?] = []
    let changed: XCTestExpectation
    init(_ changed: XCTestExpectation) { self.changed = changed }
    func onNetworkChanged(_ connected: NSNumber?) {
        XCTAssertTrue(Thread.isMainThread)
        states.append(connected?.boolValue)
        changed.fulfill()
    }
}
