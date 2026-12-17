# Explicit map terrain

A 3D map can load its DEM tiles directly, without creating a vector style layer.
Use the same `Tiled2dMapLayerConfig` and loaders as other tiled sources. Set the
encoding to match the DEM pixels: Mapbox terrain RGB or Terrarium.

```swift
let terrain = MCTerrainSourceInterface.create(
    demConfig, loaders: [loader], encoding: .TERRARIUM, exaggeration: 1,
    availabilityUrl: nil)!
mapView.setTerrainSource(terrain)

let imagery = MCTiled2dMapRasterLayerInterface.create(imageryConfig, loaders: [loader])!
mapView.add(layer: imagery.asLayerInterface())

// Restore terrain from vector styles, or flat rendering when none exists.
mapView.setTerrainSource(nil)
```

Kotlin uses the shared map API:

```kotlin
val terrain = TerrainSourceInterface.create(
    demConfig, arrayListOf(loader), RasterDemEncoding.TERRARIUM, 1.0, null)
map.setTerrainSource(terrain)
map.setTerrainSource(null)
```

For the web module:

```typescript
const terrain = sdk.TerrainSourceInterface.create(
  demConfig, [loader], RasterDemEncoding.TERRARIUM, 1, undefined);
map.setTerrainSource(terrain);
map.setTerrainSource(undefined);
```

`RasterDemEncoding` is exported from the generated terrain-source types. On the
web, import it from the SDK's public exports alongside the existing enums.

To use a TAV tile-availability index with explicit terrain, pass its URL to
the same `create` factory:

```swift
let terrain = MCTerrainSourceInterface.create(
    demConfig, loaders: [loader], encoding: .TERRARIUM, exaggeration: 1,
    availabilityUrl: "https://example.com/terrain/availability.tav")!
mapView.setTerrainSource(terrain)
```

Pass `nil` in Swift, `null` in Kotlin, or `undefined` in TypeScript as the last
argument when no index is configured. An empty URL also skips index loading.
Each map attachment loads
the index asynchronously through the supplied loaders, trying the next loader
when one returns `NOOP`. A valid index must use the DEM configuration's coordinate
system. Missing, invalid, failed, or incompatible indexes leave tiles discoverable
by request. Clearing or replacing terrain ignores late index results.

An explicit terrain source takes priority over all vector-style terrain sources.
Clearing it restores the current style-selected terrain, including DEM updates
that arrived while it was overridden. Attaching, replacing, and clearing sources
run on the graphics thread. The source is separate from the visible layer list.

The source configuration is immutable. Each map creates its own loading attachment
and owns its pause/resume, reload, cancellation, and readiness lifecycle. Raster
imagery, vector features, terrain outlines, and the camera use the same selected
map-wide height field. Existing style-based terrain continues to work.

Exaggeration must be finite and nonnegative; zero flattens the selected heights.
Attaching a non-null terrain source to a 2D map throws. Clearing the source is valid.
The map still needs a 3D-capable rendering backend to display displaced geometry.

## Single coverage for translucent fills

Set `"metadata": {"single-coverage": true}` on a vector style layer of type
`fill` to allow that terrain-displaced layer to contribute color at most once
per pixel. Coverage is shared across the layer's tiles. The first visible
fragment to pass the layer's depth and mask tests wins, and fully transparent
fragments leave coverage available.

The option defaults to false, so overlapping features blend normally. Enable
it on fills that should look continuous when their terrain-displaced triangles
overlap. The renderer skips coverage for opaque solid fills without
fading stripes. It treats visible patterns as potentially translucent because
their sprite texels can have alpha.

In the Kotlin vector style DSL, set the flag in the fill layer's metadata:

```kotlin
fillLayer("forest", forestSourceLayer) {
    metadata {
        singleCoverage { true }
    }
}
```
