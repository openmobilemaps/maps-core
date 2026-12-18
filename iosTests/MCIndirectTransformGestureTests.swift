import XCTest

@testable import MapCore

final class MCIndirectTransformGestureTests: XCTestCase {
    private let center = CGPoint(x: 240, y: 320)

    func testRotationSeedsPointersAndKeepsAnchor() throws {
        var gesture = MCIndirectTransformGesture()
        let start = gesture.update(component: .rotation, phase: .began, value: 0, center: center)
        XCTAssertEqual(start.map(\.phase), [.began, .changed, .changed])
        XCTAssertEqual(start[0].points, start[1].points)
        let move = try XCTUnwrap(gesture.update(component: .rotation, phase: .changed, value: .pi / 2, center: .zero).last)
        XCTAssertEqual(move.points[0].x, center.x, accuracy: 0.0001)
        XCTAssertEqual(move.points[0].y, center.y - 100, accuracy: 0.0001)
        XCTAssertEqual(move.points[1].y, center.y + 100, accuracy: 0.0001)
        let end = gesture.update(component: .rotation, phase: .ended, value: .pi / 2, center: center)
        XCTAssertEqual(end.map(\.phase), [.changed, .ended])
        XCTAssertFalse(gesture.isActive)
    }

    func testPinchAndRotationShareOneLifetimeInEitherOrder() throws {
        for first in [MCIndirectTransformGesture.Component.rotation, .pinch] {
            var gesture = MCIndirectTransformGesture()
            let second: MCIndirectTransformGesture.Component = first == .rotation ? .pinch : .rotation
            _ = gesture.update(component: first, phase: .began, value: first == .pinch ? 1 : 0, center: center)
            let joined = gesture.update(component: second, phase: .began, value: second == .pinch ? 1 : 0, center: center)
            XCTAssertEqual(joined.map(\.phase), [.changed])
            _ = gesture.update(component: .rotation, phase: .changed, value: .pi / 3, center: center)
            let scaled = try XCTUnwrap(gesture.update(component: .pinch, phase: .changed, value: 1.2, center: center).last)
            let radius = 100 * pow(1.2, 2.414)
            XCTAssertEqual(scaled.points[1].x, center.x + radius * cos(.pi / 3), accuracy: 0.0001)
            XCTAssertEqual(scaled.points[1].y, center.y + radius * sin(.pi / 3), accuracy: 0.0001)
            let partialEnd = gesture.update(component: first, phase: .ended, value: first == .pinch ? 1.2 : .pi / 3, center: center)
            XCTAssertEqual(partialEnd.map(\.phase), [.changed])
            XCTAssertTrue(gesture.isActive)
            let finalEnd = gesture.update(component: second, phase: .ended, value: second == .pinch ? 1.2 : .pi / 3, center: center)
            XCTAssertEqual(finalEnd.map(\.phase), [.changed, .ended])
            XCTAssertEqual(finalEnd.last?.points, scaled.points)
            XCTAssertFalse(gesture.isActive)
        }
    }

    func testRecognizerRejoiningDoesNotResetTransform() throws {
        var gesture = MCIndirectTransformGesture()
        _ = gesture.update(component: .rotation, phase: .began, value: 0, center: center)
        _ = gesture.update(component: .pinch, phase: .began, value: 1, center: center)
        let before = gesture.update(component: .pinch, phase: .ended, value: 1.2, center: center).last
        let rejoined = gesture.update(component: .pinch, phase: .began, value: 1, center: center)
        XCTAssertEqual(rejoined.map(\.phase), [.changed])
        XCTAssertEqual(rejoined.last?.points, before?.points)
        let beforeRotation = gesture.update(component: .rotation, phase: .ended, value: .pi / 4, center: center).last
        let rejoinedRotation = gesture.update(component: .rotation, phase: .began, value: 0, center: center)
        XCTAssertEqual(rejoinedRotation.last?.points, beforeRotation?.points)
    }

    func testCancellationDiscardsRemainingEventsAndResetsAnchor() throws {
        var gesture = MCIndirectTransformGesture()
        _ = gesture.update(component: .rotation, phase: .began, value: 0, center: center)
        _ = gesture.update(component: .pinch, phase: .began, value: 1, center: center)
        XCTAssertEqual(gesture.update(component: .rotation, phase: .cancelled, value: 0, center: center).map(\.phase), [.cancelled])
        XCTAssertFalse(gesture.isActive)
        XCTAssertTrue(gesture.update(component: .pinch, phase: .changed, value: 1.3, center: center).isEmpty)
        XCTAssertTrue(gesture.update(component: .pinch, phase: .ended, value: 1.3, center: center).isEmpty)
        let fresh = try XCTUnwrap(gesture.update(component: .pinch, phase: .began, value: 1, center: .zero).first)
        XCTAssertEqual(fresh.points[0], CGPoint(x: -100, y: 0))
        XCTAssertEqual(gesture.cancel().map(\.phase), [.cancelled])
        XCTAssertTrue(gesture.cancel().isEmpty)
    }

    func testInvalidScaleCancelsAndInactiveFailureDoesNotCancelOtherRecognizer() {
        for invalid in [CGFloat.nan, .infinity, 0, -1, .greatestFiniteMagnitude] {
            var gesture = MCIndirectTransformGesture()
            _ = gesture.update(component: .pinch, phase: .began, value: 1, center: center)
            XCTAssertEqual(gesture.update(component: .pinch, phase: .changed, value: invalid, center: center).map(\.phase), [.cancelled])
            XCTAssertFalse(gesture.isActive)
        }
        var gesture = MCIndirectTransformGesture()
        _ = gesture.update(component: .rotation, phase: .began, value: 0, center: center)
        XCTAssertTrue(gesture.update(component: .pinch, phase: .cancelled, value: 1, center: center).isEmpty)
        XCTAssertTrue(gesture.isActive)
    }
}
