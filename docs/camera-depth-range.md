# Automatic 3D camera depth range

Orbit and pose cameras derive near/far internally after computing the final view
matrix, including terrain clearance and custom view transforms. Callers provide
position/orientation and optics. `setPoseCamera` and
`setPoseCameraWithProjection` no longer take near/far arguments. A custom
perspective projection with the standard divisor `w = -z` retains its x/y
calibration, offsets and padding; the camera replaces its depth row using the
platform's Metal or OpenGL convention. Orthographic and other non-standard
custom projections are preserved unchanged, including their caller-defined
clipping planes; automatic depth bounds do not apply to those matrices.

The model is the renderer's spherical Earth (radius 6,378,137 m), with a
conservative terrain envelope from -11,000 m to +10,000 m. These are engineering
bounds, including deep seafloor and mountain relief, not measurements of the
current tiles. Geometry outside this envelope is not covered by this contract.

## Far

An opaque sphere at the envelope's minimum elevation limits visibility. The
longest visible segment is bounded by the sum of two tangent lengths: camera to
that sphere plus maximum-height terrain to that sphere. This includes peaks past
the sea-level horizon. The camera-forward support of the outer sphere supplies
another bound. If every viewport ray intersects the inner sphere, the most
oblique viewport ray supplies a shorter bound for downward views. The smallest
of these conservative bounds is used, plus 0.1% and 10 m for numerical reserve.

All viewport corners participate, including asymmetric AR intrinsics, aspect
ratio and map padding. Camera position is Earth-centered: the inverse view
matrix's origin-relative eye must have the current render origin added back.

## Near and logarithmic precision

Outside the maximum-height sphere, radial clearance times the minimum forward
cosine of any viewport ray gives a conservative minimum depth. The outer
sphere's camera-forward near support plane provides a tighter bound in nadir
views. Near uses 99% of the stronger bound, with a 0.1 m floor. Inside the terrain envelope it stays at 0.1 m:
a height sample immediately below the camera does not prove that a nearby steep
slope or cliff is absent. Raising near on that evidence would clip valid terrain.
Geometry closer than 0.1 m is excluded.

Depth coefficients are rounded outwards for the actual float projection so
rounding cannot shorten the intended range. At extreme ratios the float matrix
may represent an infinite far plane; the finite heuristic is still used to
construct it and to parameterize logarithmic depth.

Perspective 3D fragments replace conventional projected depth with
`log(distance / near) / log(far / near)`, where distance is positive camera-space
depth (`clip.w` for the supported `w = -z` projections). Near maps to 0 and far
maps to 1. Equal ratios of distance therefore receive equal portions of the
depth buffer, giving each distance decade comparable precision. The depth
attachment formats, clear value 1, forward `lessEqual` test, and clipping planes
are unchanged; this is logarithmic forward-Z, not reverse-Z.

Every Metal and OpenGL scene fragment shader writes this value. Screen-space
geometry uses conventional depth so explicitly supplied z values remain valid;
world anchors copied into screen-space depth (such as XR peak leaders) are
encoded first. CPU terrain/symbol occlusion compares against the same mapping.
Picking and coordinate projection continue to use the ordinary view-projection
matrix because fragment depth does not change clip-space x/y or inverse
projection. Orthographic and non-standard custom projections keep conventional
depth together with their caller-defined clipping planes.

## Tile selection and migration

Tile selection tests the side planes and curved-globe bounds; it never infers
near/far from rounded matrix coefficients. This avoids the previous ARKit case
where `m[10] == -1` produced negative infinity as the extracted far plane. Pose
uses the same conservative curved-patch fallback as orbit, and side planes
include off-center calibration.

Remove near/far from tracking configurations, `TrackingFrame`,
`CameraProjection`, and projection-factory calls. Native ARKit/ARCore calls still
need placeholder depth arguments to retrieve x/y optics; these values do not
control map depth. The core computes depth from the final geographic camera,
not the AR session's local origin. Generated iOS, Android, KMP and web bindings
follow the new contracts.

Validation lives in `TestCameraDepthRange.cpp`, production-camera and tile
coverage tests in `TestTileSource.cpp`, and the XR projection/pose tests. The
ray matrix covers portrait/landscape, off-center optics, near-horizontal and
nadir views, below-sea-level through orbital camera heights, and both GPU depth
conventions. Visual rendering is an additional check, not a substitute for these
bounds tests.
