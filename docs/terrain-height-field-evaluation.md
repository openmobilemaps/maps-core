# Shared terrain height field (prototype evaluation)

Historical implementation names below describe the evaluated versions. The current
implementation uses `Tiled2dMapRasterLayer` for imagery and `TerrainGeometryLayer`
for global DEM geometry; the displaced layer/source classes have been removed.

Status: the only terrain mode on this branch (Metal and OpenGL). Not a shipping feature yet.

Terrain-draped rendering used to bind one raster-dem tile texture per data tile. This document
records the evaluation of the alternative that replaced it on this branch: the loaded DEM tiles are
rendered into a shared offscreen height field, and the vertex shaders of the data tiles look their
heights up in that field. The sections up to "Field-only" describe the evaluation as it was made,
with the per-tile binding as the baseline; the last sections describe the state after the per-tile
binding was removed.

## Problems of the per-tile binding

Both problems named in the task are confirmed in the code.

- **Paired loading and synchronisation.** `TiledDisplacedRasterLayer` loads the imagery and the
  DEM tile of the same x/y/z together (`DualTileLoadState` in the former
  `TiledDisplacedRasterSource.cpp`);
  a tile is unusable until both arrived. The vector layer runs a separate raster-dem source, but every
  DEM update broadcasts `onElevationTilesUpdated` to all tile managers, re-resolves the covering DEM
  tile for every data tile and re-uploads the elevation binding
  ([Tiled2dMapVectorSourceTileDataManager.cpp](../shared/src/map/layers/tiled/vector/sourcemanagers/Tiled2dMapVectorSourceTileDataManager.cpp)).
- **Coupled zoom levels.** The displaced raster layer clips both configs to the largest zoom level
  both sources share (`limitDisplacedConfigsToSharedZoomLevelDepth` in the former
  `TiledDisplacedRasterLayer.cpp`),
  so imagery detail beyond the DEM depth is lost. In the vector layer a data tile can only use a DEM
  tile that covers it completely (`Tiled2dMapElevationProvider::getElevationFor`), so a coarse data
  tile never profits from finer DEM tiles, and a data tile without any covering DEM tile stays flat.

The coverage channel added for partial-loading correctness doubles field texture storage relative
to the earlier single-channel prototype measurements below.

## Design of the prototype

`TerrainHeightField` ([header](../shared/public/TerrainHeightField.h),
[implementation](../shared/src/map/layers/tiled/raster/TerrainHeightField.cpp)) owns a small
pyramid of retained offscreen targets ("levels"):

- Every level is a square two-channel float32 (`rg32Float`) render target. Red stores height
  and green stores DEM coverage; unfilled samples fall back to a covered coarser level. Its window is a rectangle in render
  system coordinates (equirectangular: longitude and colatitude in radians), centred on the finest
  currently loaded DEM tiles and snapped to its own texel grid, so a texel keeps its content while
  the finest tiles move. Its height is the width times the cosine of the latitude, so the texels
  are square on the ground like those of the (mercator) DEM tiles instead of 1.45 times coarser
  north-south at 46 degrees. Level 0 has `OMM_TERRAIN_HEIGHT_FIELD_SIZE` texels per side (default
  1024) at the texel size of the finest DEM tile; every further level doubles the extent. Once a
  level's texel is more than 32 times the finest one the target halves per level down to 256 texels, and
  the levels stop as soon as one covers the loaded tiles (or the world).
- The levels are retained: when the DEM tile set or a level window changes, blit objects draw
  the affected target again, one per DEM tile and level it intersects, coarse to fine, as a
  screen-space `Quad2d` with the `TerrainHeightFieldBlitShader`
  ([Swift](../ios/graphics/Shader/TerrainHeightFieldBlitShader.swift),
  [Metal](../ios/graphics/Shader/Metal/TerrainHeightFieldShader.metal)). Unchanged levels keep
  their rendered texture. Web Mercator tiles are warped into the equirectangular
  window by the mercator subdivision of `Quad2d`, with segments proportional to the tile's size in
  texels (a single quad below 8 texels), and tiles smaller than half a texel of a level are left
  out of it. The fragment stage decodes the packed rgb heights with the provider's factors and
  writes heights in render system units (metres times exaggeration divided by the earth radius),
  so the field can be filtered linearly.
- The levels are bound once per frame for every draw, like the view-projection matrix:
  `RenderingContext.setupDrawFrame` binds the level textures to the vertex texture slots 16 to 27
  and a `TerrainFieldParams` buffer (windows, level count, blend band) to buffer index 25
  (`setTerrainHeightField` in [core.djinni](../djinni/graphics/core.djinni)). The draped vertex
  shaders (lines, polygon groups, tessellated quads and masks) call `drapedElevation` in
  [DataStructures.metal](../ios/graphics/Shader/Metal/DataStructures.metal), which picks the finest
  level containing the vertex and blends towards the next coarser level in a band along the window
  edge (15 % of the window). A data tile therefore samples the best available resolution at every
  vertex, independent of its own zoom level.
- Data tiles opted in through their existing elevation binding during the evaluation (a sentinel
  reference with an elevation tile of zero width). Since the per-tile binding was removed, objects
  carry a plain on/off flag and a height offset instead (`set_terrain_displacement`, see "Field-only"
  below). CPU consumers (label anchors, collision, camera clearance, peak visibility) keep sampling
  the DEM tiles.
- A displaced raster tile has at most 32 mesh segments per edge. A tile far coarser than the finest
  DEM tiles cannot follow the field: its chords cut through ridges and valleys and, writing depth,
  bury the finer draped geometry despite the draped depth tolerance of 100 m (an overzoomed z8
  raster under a z14 camera has 5 km chords). `TerrainHeightField::isDraped` keeps such tiles on
  the sphere, the same flat result the per-tile binding produced when no DEM tile of the tile's
  zoom was loaded. Tiles are draped when their chords, after the patch grid split, are shorter than
  about 650 m or at most four times the chord of the finest DEM tiles.
- The levels are drawn as offscreen passes before the main pass (`RenderPassConfig.renderTarget`),
  only when the DEM tile set changed (`RenderTargetInterface.invalidate`). Readiness for offscreen
  rendering waits until the blit objects reflect the current tile set.

Integration:

- `TiledDisplacedRasterLayer`: imagery and elevation are two independent sources
  (`TiledDisplacedRasterSource` for the imagery plus a `Tiled2dMapRasterDemSource`), DEM tiles feed
  the clearance provider and the field, imagery tiles follow the field. The XR outline layers use
  the same path.
- `Tiled2dMapVectorLayer`: the field is fed from the existing raster-dem source; symbols still use
  `getElevationFor` on the CPU.
- Backends without float render targets return null from the two contracts
  (`shader_factory_interface.create_terrain_height_field_blit_shader`,
  `rendering_context_interface.get_create_terrain_height_field_target`); draped objects then stay
  on the sphere.

During the evaluation the field was enabled with `OMM_TERRAIN_HEIGHT_FIELD=1`; it is now always on.
`OMM_TERRAIN_HEIGHT_FIELD_DEBUG=1` prints the level windows; `OMM_TERRAIN_HEIGHT_FIELD_SIZE` sets
the texel count per level side.

## Results

All scenes rendered with `omm-render` (Metal, macOS) at 1179 x 2556, Google satellite imagery
("imagery"), the Ridian style with an injected mapterhorn terrarium `raster-dem` source ("Ridian")
or the UZH style with the same source ("UZH"), once with the per-tile binding ("baseline") and once
with the field. The numbers are the mean absolute pixel difference and the share of pixels that
differ by more than 8 (of 255) between the two modes.

| Scene | Layer | Camera | Mean | Pixels > 8 |
|---|---|---|---|---|
| A: Bernese Oberland, zoom 320 000, pitch 76 | imagery | orbit | 10.0 | 30 % |
| B: Eiger from Männlichen, 2400 m, pitch -8 | imagery | pose | 2.8 | 8 % |
| C: zoom 60 000, imagery to z20, DEM limited to z12 | imagery | orbit | 19.0 | 74 % |
| D: zoom 60 000, pitch 45 | UZH | orbit | 0.7 | 2 % |
| R: Bernese Oberland, zoom 320 000, pitch 76 | Ridian | orbit | 8.1 | 14 % |
| E: Eiger north face, zoom 12 000, pitch 65 | imagery | orbit | 3.0 | 8 % |
| E: Eiger north face, zoom 12 000, pitch 65 | Ridian | orbit | 1.6 | 5 % |
| P: above Kleine Scheidegg, 2350 m, pitch -4 | imagery | pose | 2.8 | 8 % |
| P: above Kleine Scheidegg, 2350 m, pitch -4 | Ridian | pose | 5.4 | 25 % |

- A, B, D and R are visually equivalent. The remaining differences are sub-pixel shifts of the
  imagery and of draped lines and labels on relief; the amplified difference images show no
  tile-grid lines, seams or cracks. In A the far tiles sample coarser levels than their own DEM
  zoom, which explains its larger share.
- C shows the intended decoupling: the baseline clips the imagery to z12, the field version draws
  z17 and finer imagery on the same z12 relief.
- D versus a no-terrain control differs by 15.1 (66 % of pixels), so the vector layer is draped in
  both modes. Its hillshade source answered 404 for the z10 tiles during the final renders, in
  both modes alike, so D was rendered with `--ignore-failed-tiles` and without hillshading.
- E is the close-up scene, rendered with both layer types (DEM tiles down to z14 to z17). With
  the first version of the prototype, which assigned one level per data tile on the CPU, the Ridian close-up broke (17.1
  mean, 46 % of pixels): base tiles bound level 0 or 1 while the four times larger hillshading tiles
  only fitted a level three to four steps coarser, which opened gaps between raster tiles and hid
  fills below the raster surface. The per-vertex lookup removed the gaps but left most forest fills
  hidden in the middle distance. Removing raster layers one by one showed the cause: the overzoomed
  z8 `ocean` and `natural_earth` tiles (the latter fully transparent at this zoom, but still
  writing depth) were now draped with 5 km chords cutting through the terrain, whereas the baseline
  had left them flat because no z8 DEM tile was loaded. With the flat fallback for such tiles and
  hidden transparent raster tiles, the Ridian close-up is identical to a control without the two
  layers (0.001 mean) and differs from the baseline by 1.6 mean. The field version additionally
  shows the buildings, roads and forests of Grindelwald in the foreground that the old baseline
  hid under the depth-writing transparent `natural_earth` tile; with the hidden transparent tiles
  the baseline shows them too.
- P is a pose 300 m above the Kleine Scheidegg looking at the Eiger north face. The imagery
  version is equivalent in both modes. In the Ridian version the per-tile binding leaves the
  hillshading tiles near the camera flat: they are z12 tiles (the source's maximum), no DEM tile
  of that zoom is loaded for the pose camera, and the flat tiles are seen two kilometres below
  the surface as a pale, undisplaced texture. The field version drapes them on the z14 relief.
  This is the coupled-zoom-level problem in its worst form. In both modes the pose camera also
  requests landcover tiles below the source's `minzoom` (z0 to z7), which fail and delay the
  landcover tiles near the camera beyond the timeout, so both renders lack the fills there. A
  pose standing on the ground (2080 m, pitch 6) was not usable in either mode.
- The Ridian style exposed two readiness bugs of the vector layer that are independent of the
  height field and are fixed in this branch (see below). With the fixes it reports ready in both
  modes.

### Terrain-following background and a single depth reference

Until now the `background` layer of a style was a flat sphere at sea level in 3d. While the
hillshading tiles (the only opaque draped raster in the Ridian style) were still loading, the
terrain had no surface: fills and lines behind mountains showed through, and the white sphere was
visible between them. Every draped raster tile also wrote its own depth, so rasters, fills and lines
with meshes of different resolution fought each other at the surface (patches that flip while the
camera moves).

`Tiled2dMapVectorBackgroundSubLayer` now draws, in 3d with terrain, one opaque tile in the
background colour per loaded DEM tile, displaced like a raster tile (per-tile binding or field,
whichever is active) and drawn below every other style layer (`colorDisplacedFragmentShader`, the
new `create_quad_tessellated_displaced_color_shader`). Tiles of the far pyramid whose chords exceed
the limits in `TessellationSettings.h` stay on the sphere; without that rule the z8 DEM tiles, which
also span the near field, hid the content there in per-tile mode. The offscreen readiness waits for
the tile update.

These tiles are the only objects of the layer that write depth. Displaced raster tiles of a style
with such a background are set to `RasterShaderInterface::setDrapedDepth(false, 300 m)`: they pass
the depth test up to 300 m behind the terrain surface (the chord error of a z12 tile against the
finer background mesh) and do not write depth, exactly like fills and lines with their 100 m
tolerance. Draped layers therefore cannot fight each other any more; the style order decides what is
on top, as in 2d, and the terrain surface alone hides what lies behind mountains. Without a terrain
background (2d or no terrain) the raster tiles keep
writing depth as before.

Results on the Eiger close-up (field mode, full Ridian style): a control without any raster layers
shows a closed terrain surface with correct occlusion in both modes instead of the see-through map.
Flicker was measured by rendering twice with the camera rotated by 0.002 degrees and moved by
0.2 m, a shift well below a pixel: with the rasters writing their own depth 1.9 % of the pixels
changed between the two renders, with the single depth reference 0.6 % (label and line edges). The
static image changes by 0.4 mean (0.9 % of pixels) against the version with depth-writing rasters.

### Perspective variant (tried and removed)

A second lookup was tried on the user's suggestion: one viewport-sized float target rendered every
frame from undisplaced sphere quads of the DEM tiles through the frame's view-projection matrix
(clip x/y scaled by 0.6 as a guard band), with the draped shaders projecting their undisplaced
vertex with the same matrix to find the texel. It needs no level windows and gives many texels per
metre near the camera and few far away. On the Eiger scene it was equivalent to the level variant
in the static image (mean difference 1.7, 4.6 % of pixels over 8) but flickered more (1.32 % versus
0.62 % with the rotation proxy), since every camera change re-samples the whole field, and the
guard band had to be traded against resolution. The branch keeps only the level-window variant;
the perspective code (`OMM_TERRAIN_HEIGHT_FIELD=2`, its blit shader and the `vp`/`origin` fields
of the field parameters) was removed again.

### Patch grid for overzoomed raster tiles

Draped raster tiles were one tessellated quad of at most 32 segments (the hardware allows 64 per
patch), so a z12 hillshading tile shown at a z15 camera had 300 m chords against the 38 m chords of
the background tiles built from the z15 DEM tiles, and on steep slopes the coarse chord fell
behind the reference surface by more than the tolerance: the background showed through as slivers.
Over a terrain-depth background, `Quad2dTessellatedDisplaced` now splits the quad into a grid of
2^(factor - 5) patches per side, each with 32 segments, in one draw call; the raster tile asks for
one extra level per zoom level it is overzoomed against the finest loaded DEM tile (up to 16 x 16
patches), re-evaluated whenever its elevation reference changes, and tiles kept flat by the field
stay a single patch. The tile's stencil mask is subdivided the same way on the CPU before
tessellation, so its footprint matches. Skirts are not used on this path; the tiles overlap by
1/512 instead, and the background closes what remains.

### Silhouette slivers: a lowered depth reference

With a pink background colour for diagnosis, thin slivers remained along ridge crests, in the
per-tile binding as much as in field mode. They are not a tolerance problem: where a crest of the
reference mesh is a few metres higher than the draped raster's crest, the pixels above the raster's
silhouette contain no raster fragment at all, only the background behind them, and the raster's own
far side lies kilometres behind along that grazing view ray. Raising the tolerance to 500 m changed
nothing; matching the meshes exactly is only possible where both share the finest DEM tiles' grid.
Three changes remove the slivers:

- The background is drawn `DRAPED_REFERENCE_FLOOR_METERS` (20 m) below the terrain, so it stays
  behind the draped layers at every silhouette. With the field the sentinel reference carries the
  offset in its decode shift; with the per-tile binding the shift lowers the decoded height.
- Background tiles use the same patch grid as the draped raster tiles (one patch of 32 segments per
  finest-zoom DEM tile), so both sample identical heights at identical vertices wherever the finest
  DEM tiles reach; only coarser far tiles still differ, within the floor.
- The draped depth tolerance gains a slope-scaled part (two pixels of the surface's own depth
  gradient, `fragmentDepth` in DataStructures.metal), the analogue of a slope-scaled depth bias.

Zinal (`zinal-60000.json`, pitch 70, pink background), pink pixels of 3.0 M: hillshade only 14 518
-> 105 (field), 19 380 -> 2 647 (per-tile binding, whose coarse hillshade meshes cannot share the
grid); full Ridian style 12 210 -> 84. The flicker proxy rose slightly, 0.62 % -> 0.76 %, as
draped fragments within the floor band at silhouettes now depend on draw order. The floor lets
content up to 20 m behind a crest show through it in that band; on a phone screen this is at most a
pixel or two.

### Flicker from an undefined draw order

A screen recording on the phone (static camera) showed the image alternating between two states at
irregular intervals: a band along the near ridge silhouette and faint lines along tile edges. The
frame analysis (state after each flip equals the state two flips earlier) rules out progressive
loading. Draped raster tiles over the terrain-depth background carry no stencil mask and write no
depth, so wherever they overlap (parent under child, the 1/512 tile overlap, the floor band below a
silhouette) the last drawn tile wins. Their order came from the unordered tile map of the source
manager and an unstable sort by render index: every change of the tile set, and the phone keeps
loading and evicting tiles for a long time after a move, produced a different order. Console
instrumentation confirmed the order changing with each regeneration. The vector layer now orders
tiles of equal render index coarse to fine, then by x, y and t, which also puts parents under
children by construction. A static CLI video never showed the effect because its tile set does not
change once loaded.

### One-frame geometry flashes while tiles load after a move

A second recording showed, during the build-up after a move, a single map frame (two screen
frames at 60 Hz) in which all GPU-draped content, fills, lines and hillshading, was rendered with
wrong heights (the valley floor as if flat) while the CPU-placed labels stayed put, followed by a
return to the correct image. Console instrumentation on the phone showed the level windows
relocating during that phase (the finest tiles' union moves as DEM tiles arrive), and the blit
shader wrote its window uniform into a single Metal buffer in place. With triple buffering the
previous frame's blit pass can still read that buffer on the GPU, so that frame blits with the new
window while its bound level windows are the old ones: the heights land in the wrong texels for
one frame. The blit shaders and the displaced quad's elevation parameters now allocate a fresh
buffer per change instead of overwriting one that a frame in flight may read. A static CLI video
cannot show this: its frames are rendered one after the other. The readiness mode is now threaded
through `MapVideoRenderer`, so `--render-after-timeout` also renders unready video frames for such
loading experiments.

### White areas while moving: flat fallback tiles under the opaque background

While tiles load after a move, the coarser hillshading parents that the tile selection keeps as
fallbacks were often invisible: white showed instead. The flat rule kept every tile with chords
over `max(650 m, 4 x finest DEM chord)` on the sphere, and a flat tile lies below the opaque,
terrain-following background wherever the ground is above sea level, so z9 and coarser parents
were drawn but buried. The rule now measures the chord after the patch grid split (up to 16
patches per side), which is what the draped raster tile actually renders: under a z12 DEM, a z9
parent is draped with about 100 m chords and covers the terrain until its children arrive; only
z5 and coarser stay flat. The remaining white during a move is where no hillshading parent is
loaded at all.

### White areas while moving: the hillshading's mask dependency

The larger share of the white after a move was not terrain-related. The Ridian hillshading layer is
masked "outside" the ocean polygons of the `base` vector source, and the vector layer rendered such a
raster tile only once ready `base` tiles covered its whole area (`hasSatisfiedMaskDependency`). After
a move the z14 vector tiles take seconds, and a coarse hillshading parent needed the vector pyramid
of its entire, much larger area, so neither the parents nor the children bridged the gap. Tiles with
an "outside" mask are now drawn as soon as they are ready: the ready mask-source tiles clip them
where they exist and the rest shows uncut until they arrive. "Inside" masks (the ocean imagery)
still wait, since without their mask they would cover everything.

### Device measurements (iPhone 15 Pro, Release, field mode)

Timing probes in the vector tile pipeline and per-frame CPU/GPU times, measured on the Ridian
elevated sample while it zoomed from 60 000 to 8 000 over Zürich (2026-09-24):

- The tile pipeline is not the bottleneck: the first z14 base tiles arrived 160 to 230 ms after
  the zoom started and all 42 were ready after 0.7 to 0.9 s (median 270 ms from arrival to ready).
  Parsing a tile takes 2 ms, the draped tessellation of a building tile 3 ms (max 40 ms), of a
  forest tile 8 ms.
- Every DEM tile update re-resolved the elevation references of all tile managers, 2291 times in
  a minute (2.8 s of CPU plus one message per tile), although the field's sentinel never changes.
  The vector layer now skips that broadcast while the field provides references; symbol managers,
  which sample the DEM on the CPU, still receive it.
- The GPU is the limit at city zooms with a deep DEM: with mapterhorn tiles to z18 (about 290 DEM
  tiles, 200 field rebuilds per minute) 38 % of the frames after the zoom took longer than 16.7 ms
  on the GPU (median 14.5 ms, p90 19.9 ms); with the DEM limited to z15 only 2 % did (median
  12 ms, p90 13.2 ms), and the pipeline timings stayed the same. The sample keeps the style's
  `maxzoom` 18 nevertheless; cheaper background tiles for fine DEM tiles (fewer segments when the
  tile is only a few hundred metres wide) are the way to afford deep DEMs at city zooms.

### Readiness fixes found on the way

- `Mailbox` replaced queued messages by member function only. Several tile sources notifying one
  listener (a vector layer's raster sub-sources and its raster-dem source all call
  `onTilesUpdated`) could drop each other's notifications, leaving loaded tiles unknown to their
  managers forever. Raster sources now key the replacement by source name
  (`MemberFunctionWrapper::withDuplicationKey`).
- `Tiled2dMapVectorReadyManager` never confirmed a tile whose symbol groups were set up before the
  tile manager reported that it had nothing to draw: the outstanding counter reached zero, but only
  a later `setReady` could publish it. Readiness is now re-evaluated after every report, and
  confirming more items than announced no longer underflows the counter.
- Regression tests: `TestVectorReadyManager.cpp` and a keyed-replacement section in `TestActor.cpp`.
- Wall clock of a second (tile-cached) render: A 3.7 s vs 4.8 s, B 3.6 s vs 5.0 s, C 0.8 s vs
  1.0 s. The overhead is the rebuild of the blit objects on every DEM update while the pyramid loads
  (a few hundred updates per scene) and the additional DEM source; per-frame cost was not measured.
- Memory: a 1024-texel level costs 4 MB for the colour texture plus 4 MB for the depth/stencil
  attachment the shared pipeline layout requires; 12 levels are 96 MB. This is acceptable for the
  evaluation, not for devices.

### Field-only: the per-tile binding and its API were removed

After the evaluation the branch was reduced to the height field as the only terrain mode:

- Objects no longer receive elevation tile textures. The djinni interfaces of quads, textured
  polygons, lines, polygons and polygon groups replaced `load_elevation_texture` and
  `remove_elevation_texture` by `set_terrain_displacement(enabled, height_offset)`, and
  `load_textures` lost its elevation holder. The Metal objects bind a four-float
  `TerrainDisplacementParams` where the elevation parameters used to be, the shaders sample only the
  field (`drapedElevation`, `sphereElevationOffset` in DataStructures.metal).
- `Tiled2dMapElevationProvider` keeps only its CPU side. Vector tiles receive
  `updateTerrainDisplacement(optional<bool>)`: nullopt before the initial field build; a built empty
  selection resolves false. Otherwise displacement requires loaded sampling coverage and compatible
  mesh density. Incompatible vector tiles wait while the field is active; the tile managers and the
  background hold the field and re-resolve on `onTerrainDisplacementChanged`.
- `TiledDisplacedRasterLayer` lost the shared-zoom-depth clipping, the per-tile DEM download of
  `TiledDisplacedRasterSource` and the CPU grid cache; the DEM source feeds provider and field. The
  sampling visualisation still works, displaced by the field.
- OpenGL implements the field: `OpenGlRenderTarget` gained fixed-size RG32F targets (requires
  `EXT_color_buffer_float`, linear filtering with `OES_texture_float_linear`, otherwise nearest;
  without float targets the context returns null and objects stay on the sphere),
  `TerrainHeightFieldBlitShaderOpenGl` writes decoded heights and coverage, and
  `OpenGlContext::bindTerrainField` binds the twelve level textures at texture units 4 to 15 with
  their windows to every draped program. The GLSL block `TERRAIN_FIELD_DEFINITION` in
  `BaseShaderProgramOpenGl` mirrors the Metal lookup; sampler arrays cannot be indexed dynamically
  in GLSL ES, hence a switch over the levels. The OpenGL code was compiled through the emscripten
  web build only; it has not run on a device.
- The environment flag is gone; the field exists whenever a style terrain or a displaced raster
  layer exists.

### One terrain surface per map

`MapScene` owns one `MapTerrain` coordinator and submits the height-field passes once, before
the layer passes. Layers register DEM sources rather than constructing or clearing a field of
their own. A vector style's `terrain` reference is a source for the whole map: vector layers
without a `terrain` object, ordinary 3D raster layers, and displaced raster layers consume the
same selected field. Vector tile masks, raster tiles, labels, collision, the terrain background,
and camera clearance use the selected source's field or CPU elevation provider as appropriate.
The displaced raster DEM source remains a fallback when no vector style terrain is registered.
Automatic raster draping needs a backend with float render targets and terrain-capable tessellation;
otherwise the raster geometry stays on the sphere. A caller-supplied raster shader must implement
the terrain-displacement contract itself.
Tiles created before a terrain source appears keep their existing mesh. Fixed 32-segment raster
tiles and masks use that actual spacing to decide whether to drape; coarse ones stay on the sphere
instead of assuming the finer patch grid used by terrain-aware vector raster tiles.

Vector terrain sources take precedence over displaced raster sources. Within a kind, the source
highest in map draw order wins; a layer group's child index is compared after its parent group
index. A later registration breaks an exact order tie. Removing or changing the selected source
selects the next source, clears the old field, and tells every consumer to rebind and refresh its
terrain state. Removing a nonselected source leaves the bound field intact. Loaded DEM tiles from
nonselected sources remain with their source and become available if it is selected later.
Registration and source replacement run on the graphics scheduler so retained render targets and
consumer graphics objects are changed on the same thread. The coordinator retains the field only
while a source is selected and is cleared when the map is destroyed. The field is internal to
MapCore; this integration adds no generated API.

### Review follow-ups and remaining measurement work

The common surface has map lifetime, rather than layer lifetime. Source registration, replacement,
and DEM consumer updates use the graphics scheduler; tile snapshots may arrive on other threads.
Removing one source cannot clear another selected source's binding. OpenGL retains the target
texture holders and resolves their current texture IDs when drawing, including after context
recreation. A temporarily missing backing texture disables displacement for that draw.
Replacing a blit under the same tile key explicitly releases the old quad’s GPU resources on the
graphics thread, just as removing a tile does.
Unsupported background tessellation keeps the ordinary sphere background, and an unavailable
quad is skipped safely. Offscreen readiness waits for outstanding field revisions, including an
empty settled DEM selection, rather than requiring terrain content.

Retained height-field targets already skip drawing unchanged frames: identical DEM notifications
do not advance the field revision, while changed tiles invalidate the targets. Target recreation
also marks them dirty. Calling `buildRenderPasses()` every frame does not itself redraw them.
Longitude windows and blits must cover DEM tiles across the antimeridian in the same unwrapped
interval; the shaders wrap their sampling coordinates into that interval.

The maximum of twelve levels and default 1024 texels per side remain experimental. Levels stop
when loaded coverage fits, and distant levels shrink down to 256 texels per side. The constants
have not been tuned across supported devices. Camera-centred windows, fewer levels, smaller
textures, texture arrays/atlases, and lower binding overhead need controlled comparisons using
the same scenes and device profiles. Existing timing evidence above shows a real cost at the
highest DEM zooms; it does not establish which adjustment preserves sufficient detail. OpenGL
shader linking, sampler limits, context recreation, and sustained frame timing still need
hardware validation, especially on the lowest supported Android device classes.

### White arcs at close orbit zoom: flat parents drawn without depth

With PR 458's orbit distance policy the camera comes close enough for the elevated raster
layer to load z18 and z19 imagery over Grindelwald. The renders showed white slivers and arcs
across the terrain. They are pieces of the coarse parent tiles (z0 to z5 SWISSIMAGE tiles are
white outside Switzerland): the field keeps such tiles flat on the sphere because their chords
would cut through the terrain, and the textured polygon objects took part in the depth test only
while displaced, so the flat parents, drawn after the finer tiles, painted their mask polygons
over the terrain wherever the projection of the sea-level sheet and of the terrain differed.
Every tile of a displaced layer now uses the depth test and keeps the displaced pipeline, so a
flat parent is tested with the same logarithmic depth as the draped tiles and stays hidden
below them. The old telephoto orbit camera never showed the effect.

## Limitations of the prototype

- The OpenGL path is untested on hardware.
- The level count is limited to 12 texture slots and the blend band, the chord limits of the
  flat fallback and the level size are constants; none of them was tuned beyond the test scenes.
- Draped objects still displace their own meshes. Layers whose meshes differ in resolution
  (an overzoomed hillshading tile against z14 fills) rely on the draped depth tolerance, exactly as
  with the per-tile binding; the field only makes the heights consistent, not the meshes. Fully
  transparent raster tiles (`raster-opacity` 0) are now hidden instead of written to the depth
  buffer, in both modes.
- The sentinel reference is constant, so data tiles are rebound only when the field appears, is
  cleared or changes its finest DEM zoom (which moves the flat fallback threshold), not on every
  window change.
- The blit shader writes its parameter buffer without frame multi-buffering; an in-flight frame can
  see a newer window for one frame.
- Custom raster shaders must implement the terrain-displacement contract themselves; the ordinary
  raster layer's automatic terrain path applies to its built-in shader and geometry.
- DEM sources must be Web Mercator or EPSG:4326; other coordinate systems would need a different blit.
- Depth/stencil attachments are allocated for the levels only because the pipeline layout expects them.

## Next steps if the approach is pursued

1. View-dependent meshes for overzoomed raster tiles (several patches per tile with per-patch
   tessellation factors, or one shared terrain mesh with render-to-texture draping), so that coarse
   tiles can be draped instead of falling back to flat.
2. OpenGL: test on Android and WebGL2 hardware; a two-channel 16-bit encoding with `texelFetch`
   filtering would remove the float render target requirement.
3. Validate the OpenGL terrain-following background on hardware, including its quad tessellation
   and terrain-field binding for colour-only draws.
4. Level targets without depth/stencil attachments, smaller coarse levels, one texture array
   instead of separate targets.
5. Tests: window computation, flat fallback threshold, provider fallback, readiness.

## How to test

Scene inputs are ordinary CLI layer and config files. During the evaluation each command was run
twice, without and with `OMM_TERRAIN_HEIGHT_FIELD=1`; the field is now always on.

```sh
swift build --product omm-render
.build/debug/omm-render --layer luftbild.json --config pose.json --timeout 300 --output pose.png
```

```jsonc
// luftbild.json (set "elevationMaxZoom" to 12 for the decoupling scene)
{ "type": "elevated-raster", "url": "https://mt1.google.com/vt/lyrs=s&x={x}&y={y}&z={z}", "maxZoom": 20,
  "elevationUrl": "https://tiles.mapterhorn.com/{z}/{x}/{y}.webp", "elevationMinZoom": 0, "elevationMaxZoom": 17 }
// pose.json
{ "width": 1179, "height": 2556, "is3d": true,
  "camera": { "mode": "pose", "position": [7.94, 46.615, 2400], "yaw": 225, "pitch": -8, "roll": 0, "verticalFov": 60 } }
```

For the vector layer, add a `raster-dem` source and a `terrain` object to a style and pass it as a
`vector` layer. Two known tile-selection issues need `--ignore-failed-tiles` in some scenes: the
displaced tile selection requests a far-away imagery tile (12/2706/945) for the close-up orbit
camera, which Google answers with 404, and the pose camera looking towards the horizon requests
tiles below a source's `minzoom` (the Ridian landcover source starts at z8). Both happen in both
modes and are not part of this prototype. Large scenes need `--timeout 120`.

```jsonc
// orbit-eiger-face.json (close-up scene E)
{ "width": 1179, "height": 2556, "is3d": true,
  "camera": { "center": [7.998, 46.59], "cameraZoom": 12000, "bearing": 150, "pitch": 65, "verticalDisplacement": -0.05 } }
// pose-scheidegg.json (scene P)
{ "width": 1179, "height": 2556, "is3d": true,
  "camera": { "mode": "pose", "position": [7.9615, 46.5855, 2350], "yaw": 240, "pitch": -4, "roll": 0, "verticalFov": 60 } }
```
