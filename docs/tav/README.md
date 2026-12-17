# TAV — tile availability

A TAV file states which tiles a tile source actually has, and nothing else. A client reads it once
and can then answer *"is there a tile here, and how deep does detail go"* before requesting
anything — for sources whose coverage is neither a rectangle nor uniform in depth.

It is a sidecar. It says nothing about where tile bytes live or how to fetch them: the source keeps
whatever URL template or archive format it already uses.

```json
"sources": {
  "terrain": {
    "type": "raster",
    "tiles": ["https://tiles.mapterhorn.com/{z}/{x}/{y}.webp"],
    "minzoom": 0,
    "maxzoom": 18,
    "availabilityUrl": "https://example.org/mapterhorn.tav"
  }
}
```

## Direct raster and outline layers

Layers created without style JSON can delegate the complete download and parse to the SDK:

```cpp
rasterLayer->setTileAvailabilityUrl("https://example.org/terrain.tav");
// For MapsXR outlines, use outlineLayer->asRasterLayerInterface().
```

The request uses the layer's existing loaders asynchronously, including their `NOOP` fallback order.
Call before or after adding the layer to a map. A successful index survives removal and reattachment.
Changing the URL clears the previous index and supersedes any pending request; passing `std::nullopt`
clears it without loading. Setting a parsed index with `setTileAvailability` also supersedes pending
requests. Completion never keeps a destroyed layer alive.

Network errors and invalid TAV data leave normal tile discovery enabled and are logged. Calling
`setTileAvailabilityUrl` again retries the request. A displaced/outline layer's index must describe
where both elevation and imagery are available. The SDK does not infer a TAV URL from tile URLs.

## Why

Global terrain and imagery sets are published as coverage that follows coastlines and goes deep only
where someone flew a survey. A client that does not know the shape either requests tiles that are
not there and eats the 404s, or is handed a list of rectangles that claims far more than exists.

Measured over the 439 PMTiles archives of the Mapterhorn global terrain set — 132,770,648 tiles
across z0–z18:

| | size | what it costs |
|---|---:|---|
| PMTiles root + leaf directories | 272.8 MiB | two thirds of it byte offsets and lengths, which tile selection never asks for |
| 141 fitted rectangles | tiny | claims 367 M tiles exist where 71 M do; 80.6% of requests would 404 |
| TAV | 80.8 KiB (36.6 KiB gzipped) | exact |

Availability is coherent over large areas, so a quadtree collapses it: those 132.8 M tiles become
116,649 nodes. A tile index cannot collapse the same way, because adjacent tiles have unrelated
byte layouts and each needs its own entry.

## The format in one paragraph

Eight bytes of header (`TAV1`, `minZoom`, `maxZoom`), then a depth-first walk of the tile pyramid
from z0/0/0 as a bit stream. Each node is two bits: `00` this subtree is empty, `01` followed by a
5-bit depth `M` — every tile from this level down to `M` exists here and none below, `10` this tile
exists and its four children say the rest. A lookup walks at most `z + 1` nodes. The per-node depth
is what keeps files small when depth varies by region: "the world to z13" stays a handful of nodes
instead of 67 million.

[**SPEC.md**](SPEC.md) has the wire format, the lookup and generation algorithms, what the format
deliberately cannot express, and a twelve-byte conformance vector.

## What is here

| | |
|---|---|
| [`SPEC.md`](SPEC.md) | the format |
| [`tools/`](tools) | the Python codec, and `pmtiles_to_tav.py` to build a file from PMTiles archives |

The reader the SDK uses is `maps-core/shared/public/TavIndex.h`. It and the Python codec are both
checked against the conformance vector in the spec, which is what keeps them describing the same
format.

## Making a file

```sh
python3 tools/pmtiles_to_tav.py terrain.pmtiles -o terrain.tav --gzip --verify
python3 tools/pmtiles_to_tav.py 'tiles/*.pmtiles' -o world.tav --gzip   # merges a published grid
```

Then look at it:

```sh
python3 tools/tav.py info terrain.tav
python3 tools/tav.py lookup terrain.tav 14 8582 5750
```

Serve it gzipped; it compresses well and every HTTP stack handles it.

## Using one in the map SDK

Point a source at it with `availabilityUrl`, as above. The URL goes through the layer's loaders, so
any scheme they accept works — including one an application defines for files it ships itself, which
is what the Mapterhorn examples in `example/` do.

Set the source's `maxzoom` to the deepest zoom it reaches *anywhere*: that is what lets tile
selection look that deep at all, and the TAV file then decides per tile what actually exists. Where
a source carries both `availabilityUrl` and the rectangle-based `availability` list, the file wins.
If it fails to load, the source keeps working and availability goes back to being discovered by
request.

The reader that does this lives in `maps-core/shared/public/TavIndex.h`.
