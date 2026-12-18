# Shared touchscreen gestures

The default touch handler recognizes two-finger tilt in C++ for iOS, Android and
web touch input. The 3D camera handles the resulting pitch change. Applications
opt in by setting different minimum and maximum pitch limits, for example
`setPitchLimits(0, 70)`. By default, no limits are set: camera-config pitch
(including zoom interpolation) is preserved, but tilt gestures are disabled.
Limit getters return no value in this state. Pass two absent values to
`setPitchLimits` to clear the limits and restore this behavior. A single absent
bound is invalid. Explicit limits persist across camera-config changes; equal
limits fix the pitch and disable tilt gestures.
Pose cameras, custom view matrices and frozen cameras do not accept this tilt.

Small movements can combine tilt with pinch/rotation. A clearly dominant vertical
movement locks tilt; a clearly dominant relative or horizontal movement locks the
normal transform. Vertical motion consumed by tilt is removed from the pan input.
The normal camera preserves the surface point at the viewport center when tilting,
and a simultaneous pinch continues from its updated surface anchor.
Touch listeners registered ahead of the camera keep their priority: they receive
the raw two-finger movement first, and a listener that consumes it owns the gesture
for the rest of the touch stream, so the camera neither tilts nor transforms.

## Platform adapter contract

`TouchEvent.directTouchScale` identifies direct touchscreen input and supplies
pixels per logical point: iOS content scale, Android display density, or web device
pixel ratio. Coordinates remain in viewport pixels. Recognition normalizes them to
logical points, keeping thresholds and pitch sensitivity independent of pixel scale.

For these direct events:

- Keep finger order stable for the stream (track platform finger identifiers).
- `DOWN` and `MOVE` contain all active fingers belonging to the map.
- `UP` contains the remaining active fingers after removing the ended ones.
- `CANCEL` terminates the complete stream.
- After a two-finger gesture ends or gains a third finger, remaining fingers are
  suppressed until all fingers have lifted. A new gesture can then start normally.

Mouse/trackpad and legacy callers leave `directTouchScale` absent. They retain the
existing event contract and never enter direct tilt recognition. This also applies
to the synthetic two-pointer events produced by Catalyst pinch and rotation.
Native record constructors now require the new optional argument (`nil`/`null`/
`std::nullopt` for legacy input); TypeScript callers can omit the property.

Mac Catalyst vertical secondary-button dragging uses the same shared camera tilt
action as touchscreen input, including sensitivity, limits and interaction notifications.
`MapCamera3dInterface.isTiltGestureEnabled()` and `applyTiltGesture(deltaPoints)`
expose this shared behavior through the generated platform bindings. Zero and
non-finite deltas are ignored. No application callback is required. Use `MCMapWindow` for the application window:
Catalyst filters secondary-button touch events before they reach gesture recognizers.
Applications with their own window subclass can instead forward touch events to
`MCMapView.handleSecondaryMouseEvent(_:)` before calling `super.sendEvent(_:)`, and
skip `super` when the map returns `true`. Forward the complete stream, including
release/cancellation events whose button mask is empty. Only drags beginning on
the map with an eligible orbit camera and non-fixed pitch limits are consumed.
Changing the camera or disabling tilt cancels a captured drag.
This replaces Option + two-finger panning; Option and Control no longer activate
tilt. Direct iOS tilt does not require this window integration.
Camera listeners can keep application sliders synchronized with shared touch tilt.
Browser adapters prevent browser pan/zoom only for touches belonging to the map,
and restore the canvas touch-action style when disposed.

## Validation

Shared recognizer/routing regressions are part of the C++ test executable under
`[tilt]`. The existing iPhone rendering tests exercise real camera pitch changes
through UIKit touch forwarding. Run `pnpm test:touch` in `web` for browser-adapter
routing tests; these tests do not substitute for a browser/WASM rendering check.
