import MapCoreSharedModule
import XCTest

@testable import MapCore

final class MCTiltGestureTests: XCTestCase, MCMapCameraListenerInterface {
    private var interactions = 0

    @MainActor
    func testSharedMouseTiltSensitivityLimitsAndInteraction() throws {
        let map = MCMapView(is3D: true)
        let camera = try XCTUnwrap(map.camera3d)
        XCTAssertFalse(camera.isTiltGestureEnabled())
        camera.setPitchLimits(0, maxPitchDegrees: 70)
        camera.setPitch(40)
        map.camera.addListener(self)
        defer { map.camera.removeListener(self) }
        XCTAssertTrue(camera.isTiltGestureEnabled())
        camera.applyTiltGesture(20)
        XCTAssertEqual(camera.getPitch(), 36)
        XCTAssertEqual(interactions, 1)
        camera.applyTiltGesture(-1000)
        XCTAssertEqual(camera.getPitch(), 70)
        XCTAssertEqual(interactions, 2)
        for delta: Float in [0, .nan, .infinity, -.infinity] {
            camera.applyTiltGesture(delta)
        }
        XCTAssertEqual(camera.getPitch(), 70)
        XCTAssertEqual(interactions, 2)
        map.camera.freeze(true)
        XCTAssertFalse(camera.isTiltGestureEnabled())
        camera.applyTiltGesture(20)
        XCTAssertEqual(camera.getPitch(), 70)
        XCTAssertEqual(interactions, 2)
        map.camera.freeze(false)
        camera.setPitchLimits(30, maxPitchDegrees: 30)
        XCTAssertFalse(camera.isTiltGestureEnabled())
        camera.applyTiltGesture(20)
        XCTAssertEqual(camera.getPitch(), 30)
        XCTAssertEqual(interactions, 2)
    }

    @MainActor
    func testExternalCamerasRejectMouseTilt() throws {
        let map = MCMapView(is3D: true)
        let camera = try XCTUnwrap(map.camera3d)
        camera.setPitchLimits(0, maxPitchDegrees: 70)
        camera.setPitch(40)
        camera.setCustomViewMatrix([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1])
        XCTAssertFalse(camera.isTiltGestureEnabled())
        camera.applyTiltGesture(20)
        XCTAssertEqual(camera.getPitch(), 40)
        camera.clearCustomViewMatrix()
        camera.setPoseCamera(
            MCCoord(systemIdentifier: 4326, x: 8, y: 47, z: 1000), yawDegrees: 40,
            pitchDegrees: -20, rollDegrees: 0, verticalFovDegrees: 60)
        XCTAssertFalse(camera.isTiltGestureEnabled())
        camera.applyTiltGesture(20)
        XCTAssertTrue(camera.isPoseCameraActive())
        XCTAssertEqual(camera.getPitch(), 40)
        camera.clearPoseCamera()
        XCTAssertTrue(camera.isTiltGestureEnabled())
    }

    @MainActor
    func testTwoDimensionalCameraDoesNotAcceptTilt() {
        let map = MCMapView(is3D: false)
        XCTAssertNil(map.camera3d)
    }

    func onMapInteraction() { interactions += 1 }
    func onVisibleBoundsChanged(_ visibleBounds: MCRectCoord, zoom: Double) {}
    func onRotationChanged(_ angle: Float) {}
    func onCameraChange(
        _ viewMatrix: [NSNumber], projectionMatrix: [NSNumber], origin: MCVec3D,
        verticalFov: Float, horizontalFov: Float, width: Float, height: Float,
        focusPointAltitude: Float, focusPointPosition: MCCoord, zoom: Float
    ) {}
}
