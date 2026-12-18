# omm-render

Native macOS/Metal offscreen map renderer for images (PNG) and camera-path videos (MOV).

For the agent-oriented process, default image profile, scene-selection
principles, and visual QA checklist, see
[Agent-Assisted Visual Testing with MapRenderCLI](../../docs/map-render-cli-visual-testing.md).

```sh
swift build --product omm-render
.build/debug/omm-render (--style <input> | --layer <input>)... [--config <input>] [options]
```

These commands run from the repository root. `omm-render` belongs to the root
package, not the standalone `maps-core` package. You can also build and run in one
step with `swift run omm-render --help`. When working inside `maps-core`, use
`swift run --package-path .. omm-render --help`.

The root package also supports macOS library builds, with
[documented platform limitations](../../../docs/swift-packages.md).

The Linux/OpenGL launcher and macOS Docker wrapper also use the name `omm-render`.
Select the backend by its path; see the [OpenGL CLI documentation](../../jvm/readme.md).
The examples below assume the native binary is on `PATH`; otherwise use
`.build/debug/omm-render` from the repository root.

Every `<input>` is either inline JSON (starts with `{`), an http(s) URL, or a
file path. The tool works with three kinds of JSON:

| Kind | Flag | Contents |
|---|---|---|
| Style JSON | `--style` | a plain MapLibre style — no custom extensions |
| Layer JSON | `--layer` | one MapSDK layer definition (`vector`, `line`, `raster`, `elevated-raster`, `peak`, `solar-path`, `mountain-shadow`) |
| Config JSON | `--config` | the render configuration (camera, 3d, bounds, video, ...) |

`--style X` is a shortcut for `--layer '{"type": "vector", ...X...}'`. Both
flags are repeatable; layers are drawn in the order given on the command line.

## Examples

```sh
# 2d vector map, framing given by bounds
omm-render --style https://example.com/style.json --bounds 7.99,46.35,8.15,46.45 --output map.png

# Hermetic render with all referenced resources loaded from a fixture directory
omm-render --style fixtures/style.json --fixtures fixtures \
  --bounds 7.99,46.35,8.15,46.45 --output map.png

# 2d plain raster layer, inline layer JSON
omm-render --layer '{"type": "raster", "url": "https://.../{z}/{x}/{y}.jpeg", "maxZoom": 20}' \
  --bounds 7.99,46.35,8.15,46.45 --output map.png

# 3d terrain (elevated raster) still and camera flight video
omm-render --layer luftbild-layer.json --config flight-config.json --output map.png
omm-render --layer luftbild-layer.json --config flight-config.json --video --output flight.mov

# 3d terrain with a vector style drawn on top
omm-render --layer luftbild-layer.json --style https://example.com/style.json --config flight-config.json
```

A pose-camera video keeps its configured position, pitch and elevation and rotates one full turn over
the requested duration. This is useful for checking screen-space layers under continuous camera motion:

```sh
omm-render --layer terrain.json --layer peaks.json --config pose-camera.json \
  --video --duration 10 --framerate 30 --output rotation.mov
```

## Raster sampling output

On Metal, `--output-mode sampling` encodes the weakest sampling direction as
logarithmic grayscale. It works with explicit raster layers and raster sources
in map styles, including imagery draped on terrain. Use one opaque raster layer
and a magenta clear color (`--clear-color 1,0,1,1`) for measurements.

For source texels per screen pixel, the linear 8-bit PNG code is
`clamp(128 + floor(31 * log2(ratio)), 3, 252)`. Code 128 starts the 1:1 bin.
Codes 3 and 252 mark values below 1/16 and at or above 16. Decoders count
covered screen pixels and exclude the clear color.

`--sampling-metric <raster|dem|mesh>` selects what the code measures: raster
texels (default), terrain height-field texels, or mesh vertices per pixel
(from each rasterized triangle's screen area; rejected on devices without
barycentric coordinate support). Mesh densities are encoded times 8, so mesh
codes cover 1/128 to 2 vertices per pixel: density = 2^((code − 128) / 31) / 8.
Black (code 0) marks DEM pixels of surfaces that do not follow the terrain. `--sampling-mesh-lines`
darkens the triangle edges of the mesh metric, for viewing rather than
decoding. The iOS sample app's Tile Density Lab shows these metrics live with
a color palette.

## Fixture resources

`--fixtures <dir>` disables network resource loading. Fonts are loaded from
`<dir>/fonts/<font-name>.json` and `<dir>/fonts/<font-name>.png`. Other URLs map
to files below the fixture root:

| Resource URL | Fixture path |
|---|---|
| `fixture://tiles/7/66/44.pbf` | `tiles/7/66/44.pbf` |
| `local://ch.geojson` | `ch.geojson` |
| `https://example.com/tiles/7/66/44.pbf` | `example.com/tiles/7/66/44.pbf` |

Vector sprites can additionally be stored as `sprites/<sprite-id>[@2x|@3x].png`
and `.json`. External GeoJSON can be stored as
`geojson/<source-name>.geojson` or `<source-name>.geojson`. Absolute `file://`
URLs are accepted only when they remain inside the fixture root.

## Layer JSON

Raster layers default to `maskTile: true` and `useMaskTileGeometry: true`.
Explicit values in layer JSON override these defaults.

One JSON object per `--layer`, selected by `type`:

```jsonc
{ "type": "vector",
  "name": "basemap",                 // optional
  "styleUrl": "https://example.com/style.json" }
  // ...or an inline style: "style": { "version": 8, ... }

{ "type": "raster",
  "url": "https://.../{z}/{x}/{y}.jpeg",
  "minZoom": 0, "maxZoom": 20,
  "zoomInfo": {
    "zoomLevelScaleFactor": 1.0,
    "numDrawPreviousLayers": 0,
    "numDrawPreviousOrLaterTLayers": 0,
    "adaptScaleToScreen": false,
    "maskTile": false,
    "underzoom": true,
    "overzoom": true
  },
  "useMaskTileGeometry": false }

{ "type": "elevated-raster",         // raster imagery draped over the map terrain (3d)
  "url": "https://mt1.google.com/vt/lyrs=s&x={x}&y={y}&z={z}",
  "maxZoom": 20,
  "elevationUrl": "https://tiles.mapterhorn.com/{z}/{x}/{y}.webp",
  "elevationMinZoom": 0, "elevationMaxZoom": 17,
  "elevationAvailabilityUrl": "https://example.com/dem.tav", // optional; DEM only
  "elevationZoomInfo": { ... },          // optional; falls back to zoomInfo
  "subdivisionFactor": 5,
  "terrainPresentation": "mix",
  "terrainRasterMix": 0.5 }

{ "type": "elevated-raster",         // outline-only: no raster imagery URL or requests
  "elevationUrl": "https://tiles.mapterhorn.com/{z}/{x}/{y}.webp",
  "elevationMinZoom": 0, "elevationMaxZoom": 17,
  "subdivisionFactor": 5,
  "terrainPresentation": "outline-only" }

{ "type": "solar-path",             // Sun/moon paths, horizon time labels and selected sun/moon (3d)
  "timeZone": "Europe/Zurich",
  "dateTime": "2026-06-21T11:30:00+02:00",
  "style": {
    "sunPathColor": [1.0, 0.86, 0.18, 1.0],
    "sunPathWidthPixels": 3.0,
    "sunMinimumDiameterPixels": 32.0,
    "occludedOpacity": 0.0,
    "labelFontSizePixels": 32.0,
    "moonColor": [0.65, 0.80, 1.0, 0.90],
    "moonAngularDiameterDegrees": 0.5,
    "moonMinimumDiameterPixels": 18.0,
    "moonPathWidthPixels": 3.0
  } }
```

```jsonc
{ "type": "mountain-shadow",          // MapsXR mountain shadows from horizon tiles (3d)
  "url": "https://example.com/horizon/v3/{z}/{x}/{y}.webp",
  "minZoom": 0, "maxZoom": 12,         // zoom range of the horizon tile set
  "azimuths": 36,                      // azimuth count of the tile set, a square
  "time": "2026-09-27T15:30:00Z",      // optional; the current time otherwise
  "shadowStrength": 0.6, "skyOcclusion": 0.5 }
```

When no vector style declares `terrain` with a `raster-dem` source, the CLI uses
the first `elevated-raster` elevation descriptor to add one map-wide Terrarium
source. A terrain-enabled vector style takes precedence. The elevated layer's
elevation descriptor does not load a second DEM; imagery, outlines, peaks and
shadows consume the shared source. All `elevated-raster` entries in one render
must specify the same elevation URL, zoom range and effective DEM availability URL.
Use `elevationAvailabilityUrl` for the DEM index and `availabilityUrl` for the
imagery index. This keeps imagery detail independent of DEM coverage: for example,
a Mapterhorn index ending at zoom 17 must not suppress valid Swissimage tiles at
zooms 18 and 19. When `elevationAvailabilityUrl` is omitted, `availabilityUrl`
also applies to the DEM for compatibility with existing configurations. To use
a DEM index without restricting imagery, set only `elevationAvailabilityUrl`.

The macOS integration test exercises legacy, DEM-only and separate indices against
a local tile server using the built Metal renderer:

```sh
python3 maps-core/ios/cli/tests/test_elevated_raster_availability.py /absolute/path/to/omm-render
```

`mountain-shadow` requires `is3d: true` and follows the `elevated-raster` layer it lies on: it
uses its own horizon raster grid and the map-wide terrain height field, with the preceding
layer's mesh settings. Horizon and elevation select independent zoom levels. The shadow
multiplies the colour drawn so far. See the
[MapsXR mountain shadow layer](../../../maps-xr/docs/mountain-shadow.md).

`solar-path` requires `is3d: true`. The observer comes from the active 3D
camera: a pose camera uses its geographic position, while an orbit camera uses
its center coordinate. The sun uses the configured path style; the moon uses
a pale blue line with the same width. Sun and moon time labels follow the curve at
terrain crossings calculated from loaded CPU DEM elevations, with sun/crescent
icons and ↑/↓ arrows for rising/setting, using the bundled `Figtree-SemiBold` font
(or the matching atlas in `--fixtures`). The same terrain visibility splits bright
path sections from the faint covered sections, without depth readback or GPU depth
testing. Event times are cached by observer position/altitude and terrain data;
camera rotation only reprojects them. Missing DEM coverage delays terrain labels,
and sampling resolution can make them differ from the rendered skyline. These
geometric path-crossing times are distinct from astronomical sunrise/sunset;
see the [layer contract](../../../maps-xr/docs/solar-path-layer.md#rendering).
The CLI supplies the sun, moon, and arrow assets through `SolarIconProviderInterface`, using SF Symbols.

`timeZone` is a required IANA identifier. Omit both `dateTime` and
`timestampMillis` to start at the current instant, matching the runtime API.
To select another day, provide an explicit ISO-8601 `dateTime` including time
and UTC offset, or an epoch `timestampMillis`; a date without a time is not
accepted. The supported interval is 2010–2110; 2026–2050 is the primary target
range. An optional `atmosphere` object requires both `pressureHpa` and
`temperatureCelsius`; `deltaTSeconds` is optional. Every `style` field is
optional and falls back to the runtime layer default.

`terrainPresentation` defaults to `raster-only`. `mix` requires a
`terrainRasterMix` value between `0` and `1`; `outline-only` uses just the
elevation source. These are options of the root `omm-render` tool, not a
separate MapsXR executable.

```jsonc
{ "type": "peak",                    // peak labels read from a vector tile source (3d, pose camera)
  "url": "https://example.com/base/{z}/{x}/{y}",
  "sourceLayers": ["peaks", "places"], // named point layers to include
  "zoom": 9,                         // the lowest zoom that carries them
  "glyphsUrl": "https://example.com/font/{fontstack}/{range}",
  "nameFont": "Inter-Bold", "elevationFont": "Inter-Regular" }
```

The peak layer is provided by MapsXR, which the CLI links alongside map core.
The peak layer needs terrain to decide which summits a viewpoint can see, so pair it with an
`elevated-raster` layer and a pose camera. A `vector` layer whose style has a `terrain` source works
in the app but never reports itself ready to an offscreen render at a pose camera's horizon, so it
needs `--ignore-failed-tiles` or the render times out. The CLI draws peak pills and text;
icons are supplied by the platform samples.

Visibility follows a terrain profile using the renderer's existing decoded DEM grids, without a
GPU depth capture or a separate elevation download. Profiles apply Earth curvature with a fixed
refraction adjustment, a 2 m eye offset, and a near-observer terrain tolerance fading from 20 m to
zero over 1 km. Peaks allow a summit shoulder within 1.4 km with less than 15 m of descent;
volcanoes use 2.5 km and 400 m. The mountain target uses the greater of its surveyed elevation and surrounding 3×3 DEM maximum.
Sampling is bilinear at the loaded DEM resolution. Anchor and summit-height samples are cached
per peak: unchanged grids reuse the numeric result, finer or replaced grids refresh it, and coarser
or missing tiles retain the best known value. The cache does not keep evicted DEM pixels alive.
Changing terrain providers clears cached elevations and visibility. Full profiles record their
sampled geographic bounds and grid identities; unrelated DEM changes reuse the result. Coverage
bounds are conservative, so nearby changes can still trigger tracing. Moving the observer 25 m
invalidates profiles; incoming peak tiles retain existing results. Recalculations run continuously on one computation worker against immutable DEM snapshots.
Each completed profile is published immediately without waiting for another render frame.
Profiles request redraws only when visibility or a visible/debug anchor changes; completion also
requests one update to settle readiness or restart cancelled work.
Observer, source and ground-type changes stop obsolete work. Focus changes interrupt only when
the new focus still needs profiling; the next update schedules
remaining candidates with the current focus first. Confirmed visibility is retained
across DEM updates, while anchors refresh to the new terrain.
Missing coverage or
the 32,768-sample profile limit leaves a candidate hidden. Profiles support distances up to
320 km. The vector source queries up to 128 nearby tiles and caches at most 128, including pending requests.
Panorama row assignments follow source priority and remain fixed while turning; the default is one
row 30% down the screen. Projected pills can rise above that row to stay above their summit. If their
visible bounds overlap, the lower-priority label is temporarily hidden without changing its row.
Text clipped above the viewport does not reserve collision space. Partly visible tilted pills remain
until their full bounds leave the viewport.
Text layouts are reused until the font atlas changes. With debug anchors disabled, unchanged
camera and layer inputs skip collision layout and graphics uploads.

Glyph failures retry after 1, 2 and 4 seconds, retaining successful ranges. Vector tile failures
retry twice at five-second intervals. These scheduled retries work without camera movement;
exhaustion reports an error rather than leaving readiness pending indefinitely.

The same source may contain city orientation pins. Give those point features `type: "city"` (or
`place: "city"`): they are anchored at their DEM ground position, draw with a short leader and no
elevation, and require an unobstructed terrain profile without the summit exemption or target
maximum. `score`, then `population`, controls their collision
priority.

Native lines can use `type: "line"` with explicit coordinates and `LineStyle`
properties; see the [native line test examples](../../../tests/geometry/native-lines/planar/lines.json).
With DEM displacement, lines also subdivide and sample height across their width;
see [line terrain displacement](../../docs/line-terrain-displacement.md) for the density factor.
For styled point/line/polygon/text annotations,
MapLibre's `geojson` source accepts inline feature data directly, so express
those as a `vector` layer with an inline style instead:

```jsonc
{ "type": "vector",
  "style": {
    "version": 8,
    "sources": {
      "annotations": {
        "type": "geojson",
        "data": { "type": "FeatureCollection", "features": [
          { "type": "Feature", "geometry": { "type": "Point", "coordinates": [8.5417, 47.3769] },
            "properties": { "title": "Zürich" } }
        ] }
      }
    },
    "layers": [
      { "id": "labels", "type": "symbol", "source": "annotations",
        "layout": { "text-field": ["get", "title"], "text-size": 14 } }
    ]
  } }
```

## Config JSON

All render configuration lives here (not in the style JSON):

```jsonc
{
  "width": 1024, "height": 768,          // output size (default 1024x768)
  "is3d": true,                          // render on the 3d globe
  "camera": {
    "center": [8.0415, 46.4699],
    "zoom": 11.5,                        // style zoom level, or:
    "cameraZoom": 320000,                // raw camera zoom (takes precedence)
    "bearing": -20,
    "pitch": 76,
    "verticalDisplacement": -0.05,       // 3d orbit camera offset
    "warmupPitch": 45                    // optional tile-prefetch pass at this pitch
  },
  // For a 3d pose-camera still image, use this camera object instead:
  // "camera": {
  //   "mode": "pose",
  //   "position": [8.0415, 46.4699, 5200], // longitude, latitude, altitude in metres
  //   "yaw": 225, "pitch": -18, "roll": 0,
  //   "verticalFov": 60
  // },
  "bounds": [7.99, 46.35, 8.15, 46.45],  // 2d framing: minLon, minLat, maxLon, maxLat
  "boundsPaddingPc": 0.05,
  "clearColor": [0.86, 0.97, 1.0, 1.0],
  "outputMode": "sampling",             // e.g. color, sampling or depthLog
  "tileScaleFactor": 2,                  // raise tile LOD, e.g. for 2x-resolution output
  "video": {                             // camera path for --video
    "duration": 10,
    "framerate": 30,
    "keyframes": [
      { "time": 0, "center": [8.0415, 46.4699], "cameraZoom": 210000, "bearing": -20, "pitch": 77, "verticalDisplacement": -0.05 },
      { "time": 10, "center": [8.5417, 47.3769], "cameraZoom": 190000, "bearing": -4, "pitch": 71, "verticalDisplacement": -0.03 }
    ]
  }
}
```

`sampling` replaces all raster imagery with a source-texel density diagnostic:
blue marks magnified imagery (fewer than one source texel per screen pixel),
green is approximately 1:1, and red marks minified imagery (multiple source
texels per screen pixel). Tile edges fade to black to make LOD boundaries
visible. Sampling output requires at least one raster or elevated-raster layer.

Notes:

- Camera precedence: CLI flags > config `camera` > the standard MapLibre root
  properties (`center`, `zoom`, `bearing`, `pitch`) of the first `--style` input.
- Zoom values: `zoom` (config, keyframes, `--zoom`) is a standard style zoom
  level and is converted to the camera zoom via `559082264 / 2^zoom`;
  `cameraZoom` (config, keyframes, `--camera-zoom`) sets the raw value directly.
- Orbit camera `center` accepts `[longitude, latitude, altitudeMeters]` to set
  the focus altitude; omitting altitude keeps the existing sea-level focus.
  Video keyframes accept the same optional third coordinate.
- Video keyframe `time` is in seconds; camera parameters are interpolated
  between keyframes. Without keyframes, `--video` renders a static camera.
- CLI flags always override config values:
  `--fixtures --output --width --height --timeout --is3d/--is2d --center lon,lat --zoom
  --camera-zoom --bearing --pitch --vertical-displacement --warmup-pitch
  --bounds a,b,c,d --padding --clear-color r,g,b[,a] --tile-scale-factor
  --video --duration --framerate --video-start-time --video-frame-count`

Ground-pin types are configurable through `peakLayer.setGroundTypes(["city", "town", "village"])`
in Swift (`setGroundTypes(arrayListOf("city", "town", "village"))` in Kotlin). The default is `["city"]`;
an empty list presents every type as a peak. The CLI peak-layer JSON accepts the same list as
`"groundTypes": ["city", "town", "village"]`. Ground pins omit elevation text and use a short leader
with 12 density-independent pixels visible below the icon. Changes apply immediately.

The vector source accepts a list of source layers: use `["peaks", "places"]` to include mountains and
settlements from the same tiles, or `["places"]` for settlements only. Tiles are downloaded and parsed
once for the whole list. Configure `groundTypes` independently to choose their presentation.
The CLI also accepts the previous single `sourceLayer` string.

For still 3D images, `bounds` can also fit an orbit camera when no complete
center/zoom camera is supplied. The CLI applies `camera.pitch` and
`camera.verticalDisplacement` before fitting, then explicit center, zoom and
bearing overrides. See the [native globe test](../../../tests/geometry/native-lines/globe/_test.json).

## Offline MapsXR packages

Use an installed region directory containing `manifest.json`, `6/x/y.sqlite`
and `glyphs/`. The same MapsXR package reader and texture loader used by the app
run in the native Mac CLI; the selected package is verified before rendering.

```sh
omm-render --offline-directory /path/to/downloads --offline-region 6/33/22 \
  --layer '{"type":"elevated-raster","elevationUrl":"offline-terrain://dem/{z}/{x}/{y}","elevationMinZoom":8,"elevationMaxZoom":11,"terrainPresentation":"outline-only"}' \
  --config pose-camera.json --output skyline.png
```

Outline-only and outline-mix layers use fixed 512 terrain subdivisions by default.
Set `"subdivisionFactor": 7` in the layer JSON for 128 subdivisions, or `9` for 512.
Factors 0...5 use the legacy detail path. Raster-only layers default to factor 5
when the field is omitted.
`--offline-directory` and
`--offline-region` must be supplied together and cannot be combined with
`--fixtures`. A `peak` layer uses the selected package's labels and can use
`"glyphsUrl":"offline-glyphs://{fontstack}/{range}"`. Place the terrain layer
before the peak layer so label connectors receive its depth target.
