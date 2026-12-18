# Cached layer groups

`LayerGroupInterface.create(layers, cached)` wraps existing layers as one ordered
layer. Opt a stable background into caching and leave frequently changing
layers above it:

```swift
let background = MCLayerGroupInterface.create([raster.asLayerInterface()!], cached: true)!
mapView.add(layer: background)
mapView.add(layer: gps.asLayerInterface())
mapView.add(layer: animation.asLayerInterface())
```

```kotlin
val background = LayerGroupInterface.create(arrayListOf(raster.asLayerInterface()), cached = true)
mapView.addLayer(background.asLayerInterface())
mapView.addLayer(gps.asLayerInterface())
mapView.addLayer(animation.asLayerInterface())
```

Several compatible background layers can share one group. Each render-pass index
gets its own retained color texture; child passes at the same index share that target. Separate cached groups invalidate independently. `cached = false`
forwards child passes without an intermediate texture. Keep the original layer
references for their normal GPS, timestamp, style, and data APIs. Children must
not also be attached individually or shared between groups; nested groups are
rejected. Within each render-pass index, a group is one contiguous stack item. Each cached
image is composited at its original index, preserving ordering with ungrouped layers.

## Architecture and ownership

The public API is defined in `djinni/map/core.djinni`; generated platform bindings
expose the same immutable group on both platforms. No changes to GPS, raster, or
animation layer APIs are needed.

- `LayerGroup.cpp` owns child lifecycle, scoped invalidation, and eligibility for
  caching. All children update before render/compute passes are collected, matching
  the normal map preparation order. Child invalidation is atomic; attachment access
  is synchronized with removal.
- `ScopedMapInterface.h` forwards the existing map API and redirects child
  invalidation and touch registration. `LayerGroupTouchHandler` registers one
  listener at the group’s map index and dispatches to children in local priority
  order. `MapScene` distinguishes a layer requesting another frame from an
  application or camera invalidating the whole map.
- `LayerRenderCache` owns one index’s retained target, fullscreen quad, and camera/viewport
  snapshot. It contains the backend-specific target and UV handling. All GPU
  resource access stays on the rendering thread. Hide, pause, removal, and fallback
  to direct rendering release those resources; showing/resuming rebuilds them.
- Native render targets own allocation and retained-image validity. Platform frame
  loops draw dirty targets before the main scene. Metal marks targets rendered only
  once the frame reaches submission, so an abandoned encoding is retried.

Group lifecycle and property mutations follow the existing layer threading
contract. `invalidate()` can be called by asynchronous tile or animation work.
Use the normal map removal/destroy lifecycle to detach children and release their
map references. Membership is fixed; create a new group to change its children.

Hiding a group suppresses its rendering and input, clears in-progress child touch
state, and makes the group ready for offscreen rendering regardless of child
loading state. Showing it restores group input without changing which children
were individually hidden. Children continue updating while the group is hidden.

## Invalidation

Each child receives a scoped `MapInterface`. Its existing `invalidate()` call
marks only its group's image dirty and schedules a frame. No GPS or animation
specific cache API is needed. Graphics task wakeups schedule frames without
invalidating unrelated images. Tile arrivals, fades, and child style changes
refresh the group through the same mechanism.

Camera matrix/origin/scale and viewport changes refresh cached groups. Camera
following that moves or rotates the map therefore still renders the background.
Calling the application's `mapInterface.invalidate()` explicitly refreshes all
groups. `background.invalidate()` is available for custom layers whose external
state changes do not already invalidate the map. Layer implementations must
invalidate whenever their visible output changes, including hide/show.

Caching retains CPU layer updates and pass construction; the saving
is unchanged groups' GPU drawing. On a cache hit, the frame samples the retained
texture and draws the live overlays. On a miss, both passes run in the same GPU
submission, with no CPU readback or intentional frame of delay.

## Supported scope

- Metal and OpenGL, isolated 2D and 3D groups supporting transparent content with normal source-over alpha blending.
  Child geometry uses the normal camera transform; only the final composite is in screen space.
- One retained color texture and one depth/stencil attachment per active render-pass index;
  existing unrelated offscreen targets retain their original buffering behavior.
  This is not yet the color-only minimum-memory implementation.
- Compute-producing groups, explicit render-target dependencies, external depth-test
  targets, depth snapshot consumers, and cross-index stencil reads use direct rendering
  instead. Nested groups are unsupported.
- Do not cache multiply/screen or other effects that depend on pixels outside the
  group, nor stencil/depth relationships across group boundaries. Retained color images do
  not export depth into the main scene or other pass indices: use direct rendering
  for content that requires shared depth (including terrain occluding live overlays).
- Removed pass indices release their targets; an empty group retains no textures.
- Continuous camera motion refreshes the cache every frame and adds compositing
  overhead. Automatic bypass during gestures and skipping CPU updates are deferred.
- Cached targets clear to transparent black, preserving layers beneath each group.
  Transparent GPS and animation layers may be cached independently too.
- Metal uses the existing alpha shader with a per-draw premultiplied-texture flag;
  no additional pipeline or conversion pass is needed. OpenGL framebuffer UVs are
  flipped for its texture origin. Group opacity forwards to child opacity APIs.


The Android GPS WMTS example opts in to background caching and retains FOLLOW
mode. The iOS weather example caches its optional raster background.

Device battery savings and frame-time improvements have not been measured.
