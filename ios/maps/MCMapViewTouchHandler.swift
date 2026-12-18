import MapCoreSharedModule
@preconcurrency import MetalKit

/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#if canImport(UIKit)
    import UIKit
#elseif canImport(AppKit) && !canImport(UIKit)
    import AppKit
#endif

@MainActor
open class MCMapViewTouchHandler: NSObject {
    private var touchHandler: MCTouchHandlerInterface?

    weak var mapView: MCPlatformView!

    #if canImport(UIKit)
        private var activeTouches: [UITouch] = []
        private var isHovering = false
        private var originalTouchLocations: [UITouch: CGPoint] = [:]
        private var indirectTransform = MCIndirectTransformGesture()
        private var indirectTiltCamera: MCMapCamera3dInterface?
        private var indirectTiltLastY: CGFloat = 0
        private var secondaryMouseTouch: UITouch?

        private var availableTiltCamera: MCMapCamera3dInterface? {
            guard let camera = (mapView as? MCMapView)?.camera3d,
                camera.isTiltGestureEnabled()
            else { return nil }
            return camera
        }

        private func track(_ touch: UITouch) {
            if !activeTouches.contains(touch) { activeTouches.append(touch) }
        }

    #endif

    init(touchHandler: MCTouchHandlerInterface?) {
        self.touchHandler = touchHandler
        super.init()
    }

    #if canImport(UIKit)
        func touchesBegan(_ touches: Set<UITouch>, with _: UIEvent?) {
            guard let touchHandler, let mapView else { return }
            for touch in touches {
                track(touch)
                isHovering = false
                originalTouchLocations[touch] = touch.location(in: mapView)
                touchHandler.onTouchEvent(activeTouches.asMCTouchEvent(in: mapView, scale: Float(mapView.contentScaleFactor), action: .DOWN))
            }
        }

        func touchesEnded(_ touches: Set<UITouch>, with _: UIEvent?) {
            guard let touchHandler, let mapView else { return }
            let isDirect = activeTouches.allSatisfy { $0.type == .direct }
            for touch in touches {
                if !isDirect {
                    touchHandler.onTouchEvent(activeTouches.asMCTouchEvent(in: mapView, scale: Float(mapView.contentScaleFactor), action: .UP))
                }
                activeTouches.removeAll { $0 === touch }
                originalTouchLocations.removeValue(forKey: touch)
            }
            if isDirect {
                touchHandler.onTouchEvent(activeTouches.asMCTouchEvent(in: mapView, scale: Float(mapView.contentScaleFactor), action: .UP))
            }
        }

        func touchesCancelled(_ touches: Set<UITouch>, with _: UIEvent?) {
            cancelAllTouches()
        }

        func touchesMoved(_ touches: Set<UITouch>, with _: UIEvent?) {
            guard let touchHandler, let mapView else { return }
            // Ignore late events from fingers cancelled by the platform.
            guard touches.allSatisfy({ activeTouches.contains($0) }) else { return }
            touchHandler.onTouchEvent(activeTouches.asMCTouchEvent(in: mapView, scale: Float(mapView.contentScaleFactor), action: .MOVE))
        }

        func cancelAllTouches() {
            forwardIndirectSamples(indirectTransform.cancel())
            indirectTiltCamera = nil
            secondaryMouseTouch = nil
            if let touchHandler, let mapView, !activeTouches.isEmpty {
                touchHandler.onTouchEvent(activeTouches.asMCTouchEvent(in: mapView, scale: Float(mapView.contentScaleFactor), action: .CANCEL))
            }
            activeTouches.removeAll()
            originalTouchLocations.removeAll()
            cancelHover()
        }

        func cancelHover() {
            guard let touchHandler, isHovering else { return }
            touchHandler.onTouchEvent(MCTouchEvent(pointers: [], scrollDelta: 0, touchAction: .HOVER_EXIT, directTouchScale: nil))
            isHovering = false
        }

        @available(iOS 13.4, *)
        func handleSecondaryMouseEvent(_ event: UIEvent, enabled: Bool) -> UIGestureRecognizer.State? {
            guard let mapView, let touches = event.allTouches else { return nil }
            if secondaryMouseTouch == nil {
                guard enabled, !indirectTransform.isActive, activeTouches.isEmpty,
                    event.buttonMask.contains(.secondary),
                    let touch = touches.first(where: { $0.phase == .began && ($0.view === mapView || $0.view?.isDescendant(of: mapView) == true) }),
                    let camera = availableTiltCamera
                else { return nil }
                let y = touch.location(in: mapView).y
                guard y.isFinite else { return nil }
                secondaryMouseTouch = touch
                indirectTiltCamera = camera
                indirectTiltLastY = y
                cancelHover()
                return .began
            }
            guard let touch = secondaryMouseTouch, touches.contains(touch) else { return nil }
            guard enabled, let camera = indirectTiltCamera, availableTiltCamera === camera else {
                secondaryMouseTouch = nil
                indirectTiltCamera = nil
                return .cancelled
            }
            switch touch.phase {
                case .moved, .ended:
                    let y = touch.location(in: mapView).y
                    if y.isFinite {
                        camera.applyTiltGesture(Float(y - indirectTiltLastY))
                        indirectTiltLastY = y
                    }
                    if touch.phase == .ended {
                        secondaryMouseTouch = nil
                        indirectTiltCamera = nil
                        return .ended
                    }
                    return .changed
                case .cancelled:
                    secondaryMouseTouch = nil
                    indirectTiltCamera = nil
                    return .cancelled
                default:
                    return .changed
            }
        }

        func handlePan(panGestureRecognizer: UIPanGestureRecognizer) {
            guard let touchHandler, let mapView, !indirectTransform.isActive, indirectTiltCamera == nil else { return }

            let contentScale = Float(mapView.contentScaleFactor)
            let touches = [panGestureRecognizer.location(in: mapView)]

            switch panGestureRecognizer.state {
                case .began:
                    isHovering = false
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .DOWN)
                    touchHandler.onTouchEvent(te)
                case .changed:
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .MOVE)
                    touchHandler.onTouchEvent(te)
                case .ended:
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .UP)
                    touchHandler.onTouchEvent(te)
                case .failed, .cancelled:
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .CANCEL)
                    touchHandler.onTouchEvent(te)
                default:
                    break
            }
        }

        func handlePinch(pinchGestureRecognizer: UIPinchGestureRecognizer) {
            handleIndirectTransform(
                component: .pinch, state: pinchGestureRecognizer.state,
                value: pinchGestureRecognizer.scale, recognizer: pinchGestureRecognizer)
        }

        func handleRotation(rotationGestureRecognizer: UIRotationGestureRecognizer) {
            handleIndirectTransform(
                component: .rotation, state: rotationGestureRecognizer.state,
                value: rotationGestureRecognizer.rotation, recognizer: rotationGestureRecognizer)
        }

        private func handleIndirectTransform(
            component: MCIndirectTransformGesture.Component, state: UIGestureRecognizer.State,
            value: CGFloat, recognizer: UIGestureRecognizer
        ) {
            guard let mapView, indirectTiltCamera == nil else { return }
            let phase: MCIndirectTransformGesture.Phase
            switch state {
                case .began: phase = .began
                case .changed: phase = .changed
                case .ended: phase = .ended
                case .cancelled, .failed: phase = .cancelled
                default: return
            }
            isHovering = false
            let samples = indirectTransform.update(
                component: component, phase: phase, value: value,
                center: recognizer.location(in: mapView))
            forwardIndirectSamples(samples)
        }

        private func forwardIndirectSamples(_ samples: [MCIndirectTransformGesture.Sample]) {
            guard let touchHandler, let mapView else { return }
            for sample in samples {
                let action: MCTouchAction
                switch sample.phase {
                    case .began: action = .DOWN
                    case .changed: action = .MOVE
                    case .ended: action = .UP
                    case .cancelled: action = .CANCEL
                }
                touchHandler.onTouchEvent(
                    sample.points.asMCTouchEvent(scale: Float(mapView.contentScaleFactor), action: action))
            }
        }

        @available(iOS 13.4, *)
        func handleHover(hoverGestureRecognizer: UIHoverGestureRecognizer) {
            guard let touchHandler, let mapView, activeTouches.isEmpty, indirectTiltCamera == nil, !indirectTransform.isActive else { return }

            let contentScale = Float(mapView.contentScaleFactor)
            let touches = [hoverGestureRecognizer.location(in: mapView)]

            switch hoverGestureRecognizer.state {
                case .began, .changed:
                    isHovering = true
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .HOVER)
                    touchHandler.onTouchEvent(te)
                case .ended, .cancelled, .failed:
                    cancelHover()
                default:
                    break
            }
        }
    #elseif canImport(AppKit) && !canImport(UIKit)
        func cancelAllTouches() {
            // No touch tracking state on macOS gesture recognizers.
        }

        private func normalizedMapPoint(_ point: CGPoint, in mapView: MCPlatformView) -> CGPoint {
            CGPoint(x: point.x, y: mapView.bounds.height - point.y)
        }

        func handlePan(panGestureRecognizer: NSPanGestureRecognizer) {
            guard let touchHandler, let mapView else { return }

            let contentScale = Float(MCDisplayMetrics.nativeScale(for: mapView as? MTKView))
            let touches = [normalizedMapPoint(panGestureRecognizer.location(in: mapView), in: mapView)]

            switch panGestureRecognizer.state {
                case .began:
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .DOWN)
                    touchHandler.onTouchEvent(te)
                case .changed:
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .MOVE)
                    touchHandler.onTouchEvent(te)
                case .ended:
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .UP)
                    touchHandler.onTouchEvent(te)
                case .failed, .cancelled:
                    let te = touches.asMCTouchEvent(scale: contentScale, action: .CANCEL)
                    touchHandler.onTouchEvent(te)
                default:
                    break
            }
        }

        func handleMagnification(magnificationGestureRecognizer: NSMagnificationGestureRecognizer) {
            guard let touchHandler, let mapView else { return }

            let contentScale = Float(MCDisplayMetrics.nativeScale(for: mapView as? MTKView))
            let scale = pow(1.0 + magnificationGestureRecognizer.magnification, 2.414)
            let touch = normalizedMapPoint(magnificationGestureRecognizer.location(in: mapView), in: mapView)
            let halfWidth = 100.0

            let t0 = CGPoint(x: touch.x - halfWidth * scale, y: touch.y)
            let t1 = CGPoint(x: touch.x + halfWidth * scale, y: touch.y)
            let touches = [t0, t1]

            switch magnificationGestureRecognizer.state {
                case .began:
                    touchHandler.onTouchEvent(touches.asMCTouchEvent(scale: contentScale, action: .DOWN))
                case .changed:
                    touchHandler.onTouchEvent(touches.asMCTouchEvent(scale: contentScale, action: .MOVE))
                case .ended:
                    touchHandler.onTouchEvent(touches.asMCTouchEvent(scale: contentScale, action: .UP))
                case .failed, .cancelled:
                    touchHandler.onTouchEvent(touches.asMCTouchEvent(scale: contentScale, action: .CANCEL))
                default:
                    break
            }
        }

        func handleScroll(point: CGPoint, deltaY: CGFloat) {
            guard let touchHandler, let mapView else { return }
            let contentScale = Float(MCDisplayMetrics.nativeScale(for: mapView as? MTKView))
            let normalizedPoint = normalizedMapPoint(point, in: mapView)
            let pointers = [MCVec2F(x: Float(normalizedPoint.x) * contentScale, y: Float(normalizedPoint.y) * contentScale)]
            let event = MCTouchEvent(
                pointers: pointers,
                scrollDelta: Float(deltaY),
                touchAction: .SCROLL, directTouchScale: nil
            )
            touchHandler.onTouchEvent(event)
        }

        func handleClick(point: CGPoint) {
            guard let touchHandler, let mapView else { return }
            let contentScale = Float(MCDisplayMetrics.nativeScale(for: mapView as? MTKView))
            let normalizedPoint = normalizedMapPoint(point, in: mapView)
            let touches = [normalizedPoint]
            touchHandler.onTouchEvent(touches.asMCTouchEvent(scale: contentScale, action: .DOWN))
            touchHandler.onTouchEvent(touches.asMCTouchEvent(scale: contentScale, action: .UP))
        }
    #endif
}

#if canImport(UIKit)
    @MainActor
    private extension [UITouch] {
        func asMCTouchLocation(in view: UIView, scale: Float) -> [MCVec2F] {
            map {
                let location = $0.location(in: view)
                let x = Float(location.x) * scale
                let y = Float(location.y) * scale
                return MCVec2F(x: x, y: y)
            }
        }

        func asMCTouchEvent(in view: UIView, scale: Float, action: MCTouchAction) -> MCTouchEvent {
            MCTouchEvent(pointers: asMCTouchLocation(in: view, scale: scale), scrollDelta: 0, touchAction: action, directTouchScale: allSatisfy { $0.type == .direct } ? NSNumber(value: scale) : nil)
        }
    }
#endif

private extension [CGPoint] {
    func asMCTouchLocation(scale: Float) -> [MCVec2F] {
        map {
            let x = Float($0.x) * scale
            let y = Float($0.y) * scale
            return MCVec2F(x: x, y: y)
        }
    }

    func asMCTouchEvent(scale: Float, action: MCTouchAction) -> MCTouchEvent {
        MCTouchEvent(pointers: asMCTouchLocation(scale: scale), scrollDelta: 0, touchAction: action, directTouchScale: nil)
    }
}
